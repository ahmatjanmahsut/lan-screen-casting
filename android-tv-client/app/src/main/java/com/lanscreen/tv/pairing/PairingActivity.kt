package com.lanscreen.tv.pairing

import android.app.AlertDialog
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.text.InputType
import android.util.Log
import android.view.KeyEvent
import android.view.View
import android.widget.Button
import android.widget.EditText
import android.widget.LinearLayout
import android.widget.TextView
import android.widget.Toast
import androidx.appcompat.app.AppCompatActivity
import com.lanscreen.tv.R
import com.lanscreen.tv.control.ControlClient
import com.lanscreen.tv.proto.Crypto
import com.lanscreen.tv.proto.DeviceInfo
import com.lanscreen.tv.proto.Protocol
import com.lanscreen.tv.security.KeystoreAeadStore
import com.lanscreen.tv.security.ServerPinStore
import com.lanscreen.tv.ui.FormResolver
import com.lanscreen.tv.ui.FingerprintCompat
import com.lanscreen.tv.ui.PillView
import com.lanscreen.tv.ui.TvFocus
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.cancel
import kotlinx.coroutines.launch

/**
 * P-A2 配对页（§7.1）：
 * C01→C02→C12 码块→C07 waiting_pc→C13 FP-FULL→C08 取消。
 * 状态：等待电脑确认 / 指纹变化（需重新配对）/ 超时 / 被拒绝 / 失败（§6.7 胶囊枚举）。
 * TV：OSD 提示「OK 继续 · 返回 取消」首次显示 5s（§6.15）；返回键取消。
 */
class PairingActivity : AppCompatActivity() {

    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.IO)
    private lateinit var pinStore: ServerPinStore
    private var client: ControlClient? = null
    private var device: DeviceInfo? = null

    private lateinit var fingerprintText: com.lanscreen.tv.ui.FingerprintView
    private lateinit var pairingCode: TextView
    private lateinit var trustPrompt: TextView
    private lateinit var codePrompt: TextView
    private lateinit var btnConfirm: Button
    private lateinit var btnCancel: Button
    private lateinit var status: TextView
    private lateinit var pill: PillView
    private var osdPrompt: View? = null
    private val handler = Handler(Looper.getMainLooper())
    private var osdShownThisSession = false

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        // Daylight v3：TV 强制浅色由 LanApp（Application）统一处理（G14 收敛 1 处）
        setContentView(FormResolver.layoutId(this, "page_pairing"))

        fingerprintText = findViewById(R.id.fingerprint_value)
        pairingCode = findViewById(R.id.pairing_code)
        trustPrompt = findViewById(R.id.code_hint)
        codePrompt = findViewById(R.id.status_text)
        btnConfirm = findViewById(R.id.btn_confirm)
        btnCancel = findViewById(R.id.btn_cancel)
        status = findViewById(R.id.status_text)
        pill = findViewById(R.id.pairing_pill)
        osdPrompt = findViewById(R.id.osd_prompt)

        val store = KeystoreAeadStore.getInstance(applicationContext)
        pinStore = ServerPinStore(store)

        device = DeviceInfo(
            id = intent.getStringExtra(EXTRA_ID) ?: "",
            name = intent.getStringExtra(EXTRA_NAME) ?: "PC",
            host = intent.getStringExtra(EXTRA_HOST) ?: "",
            controlPort = intent.getIntExtra(EXTRA_PORT, Protocol.PORT_CONTROL),
        )

        btnConfirm.setOnClickListener { onConfirm() }
        btnCancel.setOnClickListener { finish() }
        pill.setState(PillView.State.WAITING_PC, getString(R.string.pill_waiting_pc))
        TvFocus.apply(btnConfirm)
        TvFocus.apply(btnCancel)
        // TV 初始焦点：此前无 requestFocus()，D-pad 首次按键不生效，用户看不出焦点在哪
        // （tv_ui_dump 中 focused=true 为 0）。默认焦点给"取消"——与 C17 危险确认一致，
        // 避免误触"信任此电脑"。
        btnCancel.requestFocus()
        showOsdIfTv()

        startPairing()
    }

    /** C15 OSD：首次进入显示 5s，任意按键隐藏，同一会话不重复（§6.15） */
    private fun showOsdIfTv() {
        val osd = osdPrompt ?: return
        if (!osdShownThisSession) {
            osdShownThisSession = true
            osd.visibility = View.VISIBLE
            osd.alpha = 0f
            osd.animate().alpha(1f).setDuration(250).start() // motion_standard
            handler.postDelayed({ hideOsd() }, 5000)
        }
    }

    private fun hideOsd() {
        osdPrompt?.let { osd ->
            osd.animate().alpha(0f).setDuration(250).withEndAction { osd.visibility = View.GONE }.start()
        }
    }

    override fun onKeyDown(keyCode: Int, event: KeyEvent?): Boolean {
        if (osdPrompt?.visibility == View.VISIBLE) hideOsd()
        if (keyCode == KeyEvent.KEYCODE_BACK) {
            finish()
            return true
        }
        return super.onKeyDown(keyCode, event)
    }

    private fun startPairing() {
        val dev = device ?: return
        val c = ControlClient(pinStore)
        client = c
        scope.launch {
            c.events.collect { ev ->
                runOnUiThread { onEvent(ev) }
            }
        }
        scope.launch {
            try {
                c.start(dev)
                runOnUiThread { showEphemeralNoticeIfNeeded() }
            } catch (ce: kotlinx.coroutines.CancellationException) {
                throw ce   // 页面销毁导致的正常取消，不算配对失败
            } catch (t: Throwable) {
                // 配对链路任何失败（含 Error）都必须留痕：类名 + message + 完整堆栈。
                // 不再把 Error 重新抛出：否则 TCL 上会 FATAL 直接回桌面，连失败原因都看不到。
                Log.e(TAG, "pairing start failed: ${t.javaClass.name}: ${t.message}", t)
                runOnUiThread {
                    status.text = getString(R.string.pairing_pc_unreachable)
                    pill.setState(PillView.State.FAILED, getString(R.string.pill_failed))
                    showEphemeralNoticeIfNeeded()
                }
            }
        }
    }

    /** “本次配对不持久”提示：身份密钥/凭据只存在于内存时，UI 必须告知用户 */
    private fun showEphemeralNoticeIfNeeded() {
        if (!pinStore.isEphemeral()) return
        Log.w(TAG, "本次配对不持久：身份密钥/凭据仅保存在内存中")
        Toast.makeText(this, R.string.pairing_ephemeral_notice, Toast.LENGTH_LONG).show()
    }

    private fun onEvent(ev: com.lanscreen.tv.control.ControlEvent) {
        when (ev) {
            is com.lanscreen.tv.control.ControlEvent.TrustPrompt -> {
                trustPrompt.visibility = View.VISIBLE
                // C13 FP-FULL（§6.13）：配对页展示全量指纹
                fingerprintText.showFull(ev.fingerprint)
                btnConfirm.text = getString(R.string.pairing_trust_confirm)
                status.text = getString(R.string.pairing_trust_prompt)
                pill.setState(PillView.State.WAITING_PC, getString(R.string.pill_waiting_pc))
            }
            is com.lanscreen.tv.control.ControlEvent.PairingCode -> {
                // SAS：两端显示同一码；PIN：PC 显示、TV 输入并与本地派生码比对
                codePrompt.visibility = View.VISIBLE
                // C12（§6.12）：6 位分 3+3 显示，中间 1 空格
                pairingCode.text = FingerprintCompatPairing.codeDisplay(ev.digits)
                btnConfirm.text = getString(R.string.pairing_code_match)
                status.text = if (ev.policy == Protocol.POLICY_PIN)
                    getString(R.string.pairing_pin_title) else getString(R.string.pairing_sas_prompt)
                pill.setState(PillView.State.WAITING_PC, getString(R.string.pill_waiting_pc))
                if (ev.policy == Protocol.POLICY_PIN) promptPin(client)
            }
            is com.lanscreen.tv.control.ControlEvent.PairResult -> {
                pill.setState(PillView.State.CONNECTED, getString(R.string.pill_connected))
                setResult(RESULT_OK)
                finish()
            }
            // 已信任设备重连时服务端不会再回 PAIR_RESULT，而是直接 AUTH_OK/STREAM_START。
            // 若不在这里收尾，配对页会一直盖在播放页上面（真机复现：流已在推、页面卡在 SAS 码）。
            is com.lanscreen.tv.control.ControlEvent.AuthOk -> {
                Log.i(TAG, "认证成功（已信任设备），关闭配对页")
                pill.setState(PillView.State.CONNECTED, getString(R.string.pill_connected))
                setResult(RESULT_OK)
                finish()
            }
            is com.lanscreen.tv.control.ControlEvent.StreamStart -> {
                Log.i(TAG, "收到 STREAM_START，关闭配对页")
                setResult(RESULT_OK)
                finish()
            }
            is com.lanscreen.tv.control.ControlEvent.Error -> {
                Log.e(TAG, "配对失败事件 code=0x${Integer.toHexString(ev.code)}: ${ev.text}")
                status.text = when (ev.code) {
                    Protocol.ERR_CONSENT_DENIED -> getString(R.string.pairing_denied)
                    Protocol.ERR_IDENTITY_MISMATCH -> getString(R.string.pairing_identity_mismatch)
                    Protocol.ERR_PAIRING_TIMEOUT -> getString(R.string.pairing_timeout)
                    else -> "${getString(R.string.pairing_failed)}: ${ev.text}"
                }
                pill.setState(PillView.State.FAILED, getString(R.string.pill_failed))
            }
            is com.lanscreen.tv.control.ControlEvent.Disconnected -> {
                Log.w(TAG, "配对连接断开（Disconnected）")
                status.text = getString(R.string.pairing_pc_unreachable)
                pill.setState(PillView.State.FAILED, getString(R.string.pill_failed))
            }
            else -> {}
        }
    }

    /** PIN 模式：弹出 6 位输入框，比对本地派生码后再发 PAIR_CONFIRM */
    private fun promptPin(c: ControlClient?) {
        val input = EditText(this).apply {
            hint = getString(R.string.pairing_pin_hint)
            inputType = InputType.TYPE_CLASS_NUMBER
            filters = arrayOf(android.text.InputFilter.LengthFilter(6))
        }
        val box = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(48, 24, 48, 0)
            addView(input)
        }
        AlertDialog.Builder(this)
            .setTitle(getString(R.string.pairing_pin_title))
            .setView(box)
            .setPositiveButton(getString(R.string.action_ok)) { _, _ -> c?.submitPin(input.text.toString()) }
            .setNegativeButton(getString(R.string.action_cancel)) { _, _ -> finish() }
            .setCancelable(false)
            .show()
    }

    /** OK 按钮：指纹确认 / SAS 码一致确认 */
    private fun onConfirm() {
        val c = client ?: return
        if (trustPrompt.visibility == View.VISIBLE) {
            c.confirmTrust()
            trustPrompt.visibility = View.GONE
            status.text = getString(R.string.pairing_waiting_pc)
        } else if (pairingCode.text.isNotEmpty() && pairingCode.text != "000000") {
            // SAS 比对通过：客户端不需要再发消息（PAIR_CONFIRM 已在确认指纹后发送），
            // 这里仅提示等待 PAIR_RESULT
            status.text = getString(R.string.pairing_waiting_pc)
        } else {
            c.rejectTrust()
            finish()
        }
    }

    override fun onDestroy() {
        client?.close()
        scope.cancel()
        super.onDestroy()
    }

    companion object {
        private const val TAG = "PairingActivity"
        const val EXTRA_ID = "id"
        const val EXTRA_NAME = "name"
        const val EXTRA_HOST = "host"
        const val EXTRA_PORT = "port"
    }
}

/** C12 配对码展示辅助（§6.12）：3+3 显示 */
object FingerprintCompatPairing {
    fun codeDisplay(digits: String): String = com.lanscreen.tv.ui.FingerprintFormat.pairingCodeDisplay(digits)
}
