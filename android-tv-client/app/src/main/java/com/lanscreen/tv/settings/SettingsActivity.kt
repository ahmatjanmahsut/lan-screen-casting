package com.lanscreen.tv.settings

import android.os.Bundle
import android.view.View
import android.widget.Switch
import android.widget.Toast
import androidx.appcompat.app.AppCompatActivity
import com.lanscreen.tv.R
import com.lanscreen.tv.proto.Codec
import com.lanscreen.tv.security.KeystoreAeadStore
import com.lanscreen.tv.security.ServerPinStore
import com.lanscreen.tv.ui.DangerConfirmDialog
import com.lanscreen.tv.ui.FormResolver

/**
 * P-A5 设置页（§7.1）：C01→C02→C05 组×5→C09/C10→C17。
 * 危险行（忘记这台电脑 / 清空所有配对）必须经 C17 二次确认（§6.17；SettingsActivity.kt:49-50 旧实现迁移）。
 */
class SettingsActivity : AppCompatActivity(), com.lanscreen.tv.ui.DangerConfirmDialog.Listener {

    private lateinit var settings: SettingsStore
    private lateinit var pinStore: ServerPinStore

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        // TV 强制深色由 LanApp（Application）统一处理（G14 收敛 1 处）
        setContentView(FormResolver.layoutId(this, "page_settings"))
        settings = SettingsStore(this)
        pinStore = ServerPinStore(KeystoreAeadStore.getInstance(applicationContext))

        // 导航（rail/tv 变体含 SideRail；§7.3）
        val sideRail = findViewById<com.lanscreen.tv.ui.SideRail?>(R.id.side_rail)
        sideRail?.onItemSelected = { idx ->
            when (idx) {
                0 -> finish() // 回设备列表
                2 -> Unit // 当前页
                else -> {}
            }
        }
        sideRail?.select(2, notify = false)

        // C09 开关（§6.9）
        // 布局 page_settings_*.xml 用的是框架 android.widget.Switch（style=SettingSwitch 走
        // android:track/thumb），此处必须按同一类型取，强转 SwitchCompat 会 ClassCastException。
        val swAudio = findViewById<Switch>(R.id.sw_audio)
        val swAuto = findViewById<Switch>(R.id.sw_auto_connect)
        val swStats = findViewById<Switch>(R.id.sw_show_stats)

        swAudio.isChecked = settings.audioEnabled()
        swAuto.isChecked = settings.autoConnect()
        swStats.isChecked = settings.showStats()

        swAudio.setOnCheckedChangeListener { _, checked ->
            settings.setAudioEnabled(checked)
        }
        swAuto.setOnCheckedChangeListener { _, checked ->
            settings.setAutoConnect(checked)
        }
        swStats.setOnCheckedChangeListener { _, checked ->
            settings.setShowStats(checked)
        }

        // 显示组：画质入口 → P-A4（§7.1）
        findViewById<View>(R.id.row_quality_entry)?.setOnClickListener {
            startActivity(android.content.Intent(this, QualityActivity::class.java))
        }

        // 解码优先级值文本（C09 右侧值文本）
        val tvCodecPref = findViewById<android.widget.TextView?>(R.id.tv_codec_pref)
        fun refreshCodec() {
            tvCodecPref?.text = when (settings.codecPref()) {
                Codec.AUTO -> getString(R.string.settings_codec_auto)
                Codec.H264 -> getString(R.string.settings_codec_h264)
                Codec.H265 -> getString(R.string.settings_codec_h265)
            }
        }
        refreshCodec()
        tvCodecPref?.setOnClickListener {
            val next = when (settings.codecPref()) {
                Codec.AUTO -> Codec.H265
                Codec.H265 -> Codec.H264
                Codec.H264 -> Codec.AUTO
            }
            settings.setCodecPref(next)
            refreshCodec()
        }

        // C17 危险确认（§6.17）
        findViewById<View>(R.id.row_forget)?.setOnClickListener {
            DangerConfirmDialog.newInstance(
                tag = "forget",
                title = getString(R.string.danger_forget_title),
                body = getString(R.string.danger_forget_body),
                confirm = getString(R.string.danger_forget_confirm),
            ).show(supportFragmentManager, "danger_forget")
        }
        findViewById<View>(R.id.row_clear_pairing)?.setOnClickListener {
            DangerConfirmDialog.newInstance(
                tag = "clear",
                title = getString(R.string.danger_clear_title),
                body = getString(R.string.danger_clear_body),
                confirm = getString(R.string.danger_clear_confirm),
            ).show(supportFragmentManager, "danger_clear")
        }
    }

    /** C17 确认回调：执行不可逆动作并 Toast（§6.17） */
    override fun onDangerConfirmed(tag: String) {
        when (tag) {
            "forget", "clear" -> {
                pinStore.forgetPc()
                Toast.makeText(this, getString(R.string.danger_done_toast), Toast.LENGTH_LONG).show()
            }
        }
    }
}