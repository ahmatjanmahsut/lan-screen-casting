package com.lanscreen.tv.settings

import android.os.Bundle
import android.view.View
import android.widget.Switch
import android.widget.TextView
import android.widget.Toast
import androidx.appcompat.app.AppCompatActivity
import androidx.lifecycle.lifecycleScope
import com.lanscreen.tv.R
import com.lanscreen.tv.proto.Codec
import com.lanscreen.tv.security.KeystoreAeadStore
import com.lanscreen.tv.security.ServerPinStore
import com.lanscreen.tv.ui.DangerConfirmDialog
import com.lanscreen.tv.ui.FormResolver
import com.lanscreen.tv.update.UpdateChecker
import com.lanscreen.tv.update.UpdateDialog
import com.lanscreen.tv.update.UpdateFlow
import com.lanscreen.tv.update.UpdateInstallRouter
import com.lanscreen.tv.update.UpdateInstaller
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch

/**
 * P-A5 设置页（§7.1）：C01→C02→C05 组×5→C09/C10→C17。
 * 危险行（忘记这台电脑 / 清空所有配对）必须经 C17 二次确认（§6.17；SettingsActivity.kt:49-50 旧实现迁移）。
 * 「检查更新」行（row_check_update）：点击立即检查 GitHub Releases（/releases 列表取最新
 * android-v*），结果三态反馈（有更新弹 UpdateDialog / 已是最新 / 检查失败稍后再试）；
 * 确认后走 UpdateFlow 下载 + PackageInstaller 安装。
 */
class SettingsActivity : AppCompatActivity(),
    com.lanscreen.tv.ui.DangerConfirmDialog.Listener,
    UpdateDialog.Listener,
    UpdateFlow.Host {

    private lateinit var settings: SettingsStore
    private lateinit var pinStore: ServerPinStore

    /** 检查/下载状态文案（row_check_update 右侧值文本；tv/rail/compact 变体均带该 id） */
    private var tvCheckUpdateState: TextView? = null

    /** 检查更新重入保护：连续点击不叠加网络任务 */
    private var checkingUpdate = false

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        // Daylight v3：TV 强制浅色由 LanApp（Application）统一处理（G14 收敛 1 处）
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

        // 副屏模式强制音频（用户拍板）：开关固定勾选且禁用，用户不能再"关闭音频"；
        // 布局已设 enabled=false / checked=true，这里代码层再钉一次（防御布局变体遗漏），
        // 并挂空 listener 防外部（无障碍/TV 焦点服务）程序化改动生效。
        swAudio.isChecked = true
        swAudio.isEnabled = false
        swAudio.setOnCheckedChangeListener { _, _ -> swAudio.isChecked = true }
        swAudio.setOnClickListener {
            // 不可用时通常收不到 click；仍挂上兜底提示，避免用户误以为开关坏了
            Toast.makeText(this, R.string.settings_audio_locked_desc, Toast.LENGTH_SHORT).show()
        }
        swAuto.isChecked = settings.autoConnect()
        swStats.isChecked = settings.showStats()

        swAuto.setOnCheckedChangeListener { _, checked ->
            settings.setAutoConnect(checked)
        }
        swStats.setOnCheckedChangeListener { _, checked ->
            settings.setShowStats(checked)
        }

        // 关于页：版本号随 versionName 注入（不再硬编码 v1.0；端口见 strings.xml）
        findViewById<android.widget.TextView?>(R.id.tv_about_desc)?.text =
            getString(R.string.settings_desc, com.lanscreen.tv.BuildConfig.VERSION_NAME)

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
        // v3：整行可点击/可聚焦（TV D-pad 焦点落在整行，而不是右侧小字）
        findViewById<View?>(R.id.row_codec_pref)?.setOnClickListener {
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

        // 检查更新（row_forget 附近新增行）：点击立即检查；有更新弹 UpdateDialog
        tvCheckUpdateState = findViewById(R.id.tv_check_update_state)
        findViewById<View>(R.id.row_check_update)?.setOnClickListener {
            checkForUpdate(manual = true)
        }

        // v3 TV 焦点：全部可交互行/开关挂焦点动效（背景焦点态由布局 selector 承担）；
        // 初始焦点给第一个开关 —— 没有它 D-pad 首次按键不生效，用户看不出焦点在哪。
        listOf<View?>(
            findViewById(R.id.row_quality_entry),
            findViewById(R.id.row_codec_pref),
            findViewById(R.id.row_check_update),
            findViewById(R.id.row_forget),
            findViewById(R.id.row_clear_pairing),
            swAuto,
            swStats,
        ).forEach { v -> v?.let { com.lanscreen.tv.ui.TvFocus.apply(it) } }
        swAuto.requestFocus()
    }

    /**
     * 检查更新入口。manual=true（设置页点击）：三态反馈（检查中/已是最新/失败稍后再试）；
     * manual=false（启动静默检查）：失败与无更新都不打扰用户。
     * 网络在 IO 子线程，结果回主线程；UpdateChecker.check 内部已收敛全部异常。
     */
    private fun checkForUpdate(manual: Boolean) {
        if (checkingUpdate) return
        checkingUpdate = true
        if (manual) tvCheckUpdateState?.setText(R.string.update_checking)
        lifecycleScope.launch(Dispatchers.IO) {
            val outcome = UpdateChecker.check(com.lanscreen.tv.BuildConfig.VERSION_NAME)
            launch(Dispatchers.Main) {
                checkingUpdate = false
                when (outcome) {
                    is UpdateChecker.CheckOutcome.Failed -> {
                        // 三态：检查失败 ≠ 已是最新。手动点击时提示稍后再试；静默检查不弹。
                        if (manual) tvCheckUpdateState?.setText(R.string.update_check_failed)
                    }
                    UpdateChecker.CheckOutcome.UpToDate -> {
                        if (manual) tvCheckUpdateState?.setText(R.string.update_no_update)
                    }
                    is UpdateChecker.CheckOutcome.Available -> {
                        if (manual) tvCheckUpdateState?.text =
                            getString(R.string.update_found_title, outcome.version)
                        // 更新对话框：显示"发现新版本 X.Y.Z（当前 A.B.C）"，确认后下载并安装
                        UpdateDialog.newInstance(outcome.version, outcome.apkUrl)
                            .show(supportFragmentManager, "update_confirm")
                    }
                }
            }
        }
    }

    /** UpdateDialog 确认回调：走共享 UpdateFlow（下载 → 完整性校验 → PackageInstaller） */
    override fun onUpdateConfirmed(version: String, apkUrl: String) {
        UpdateFlow.start(this, applicationContext, this, apkUrl)
    }

    // ---- UpdateFlow.Host（回调已在主线程） ----

    override fun onDownloadStarted() {
        tvCheckUpdateState?.setText(R.string.update_downloading)
    }

    override fun onDownloadProgress(percent: Int) {
        tvCheckUpdateState?.text = getString(R.string.update_download_progress, percent)
    }

    override fun onDownloadFailed() {
        tvCheckUpdateState?.setText(R.string.update_download_failed)
        Toast.makeText(this, R.string.update_download_failed, Toast.LENGTH_LONG).show()
    }

    override fun onSessionCommitted() {
        UpdateFlow.markDone()
        // 不 Toast：系统确认页即将弹出，避免遮挡
    }

    override fun onNeedUnknownSourcePermission() {
        tvCheckUpdateState?.setText(R.string.update_need_unknown_source)
        Toast.makeText(this, R.string.update_need_unknown_source, Toast.LENGTH_LONG).show()
        UpdateInstaller(applicationContext).openUnknownSourceSettings()
    }

    override fun onFailed(message: String) {
        UpdateFlow.markDone()
        tvCheckUpdateState?.text = getString(R.string.update_install_failed, message)
        Toast.makeText(this,
            getString(R.string.update_install_failed, message), Toast.LENGTH_LONG).show()
    }

    /** 安装状态广播路由：本页在前台时由 manifest receiver 分发到这里 */
    override fun onStart() {
        super.onStart()
        UpdateInstallRouter.register(this)
    }

    override fun onStop() {
        UpdateInstallRouter.unregister(this)
        super.onStop()
    }

    /** C17 确认回调：执行不可逆动作并 Toast（§6.17） */
    override fun onDangerConfirmed(tag: String) {
        when (tag) {
            // B3：与 ui/MainActivity.kt 的清除配对保持一致 —— 除 forgetPc() 外还要清
            // "上次设备"，否则自动连接仍会拉起一台已清除凭据、需重新配对的电脑。
            "forget", "clear" -> {
                pinStore.forgetPc()
                settings.clearLastDeviceId()
                Toast.makeText(this, getString(R.string.danger_done_toast), Toast.LENGTH_LONG).show()
            }
        }
    }
}