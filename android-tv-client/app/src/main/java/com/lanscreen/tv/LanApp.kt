package com.lanscreen.tv

import android.app.Application
import android.util.Log
import androidx.appcompat.app.AppCompatDelegate

/**
 * 应用入口：TV 强制浅色的唯一声明处（Daylight v3 —— 门禁 G14 要求恰好 1 处夜间模式关闭声明）。
 * v3 重设计：TV 不再强制深色（v2 的纯黑界面是用户投诉的"暗黑"根源）；
 * 手机/平板跟随系统（DayNight），TV 固定浅色 Daylight 主题。
 */
class LanApp : Application() {
    override fun onCreate() {
        super.onCreate()
        // 日志总线最早期初始化：事件直写 + logcat 采集 + 定时上传（见 AppLog 注释）
        com.lanscreen.tv.diagnostics.AppLog.init(this)
        // 显示模式/硬解能力探测需要应用上下文（HELLO 0x002B 上报用）
        com.lanscreen.tv.media.DisplayCaps.init(this)
        com.lanscreen.tv.diagnostics.AppLog.event("app",
            "进程启动 pid=${android.os.Process.myPid()} version=${BuildConfig.VERSION_NAME}(${BuildConfig.VERSION_CODE})")
        installCrashLogger()
        resetPairingOnLaunch()
        val uiMode = resources.configuration.uiMode and android.content.res.Configuration.UI_MODE_TYPE_MASK
        val isTv = uiMode == android.content.res.Configuration.UI_MODE_TYPE_TELEVISION ||
            packageManager.hasSystemFeature("android.software.leanback")
        if (isTv) {
            AppCompatDelegate.setDefaultNightMode(AppCompatDelegate.MODE_NIGHT_NO)
        }
    }

    /**
     * 产品要求：配对不跨客户端重启保留。每次进程启动清掉 PC 的 PSK 与"上次设备"，
     * 下次连接必须重新走 6 位码比对；同时避免旧 PSK 与服务端不一致导致的
     * "已配对但解不开"重连死循环。
     *
     * 只清配对凭据，不清身份密钥（device_id / 身份公钥），否则 PC 端会把它当成新设备。
     */
    private fun resetPairingOnLaunch() {
        try {
            val store = com.lanscreen.tv.security.KeystoreAeadStore.getInstance(this)
            com.lanscreen.tv.security.ServerPinStore(store).forgetPc()
            // 清掉"上次设备"，避免启动即自动连接一台已经需要重新配对的电脑
            getSharedPreferences("lanscreen_settings", MODE_PRIVATE).edit()
                .remove("last_device_id")
                .apply()
            Log.i("LanApp", "启动清理：已清除本机保存的 PC 配对信息（每次启动需重新配对）")
            com.lanscreen.tv.diagnostics.AppLog.event("pairing", "启动清理：已清除 PC 配对信息")
        } catch (t: Throwable) {
            Log.e("LanApp", "启动清理失败: ${t.javaClass.name}: ${t.message}", t)
            com.lanscreen.tv.diagnostics.AppLog.event("pairing", "启动清理失败: ${t.message}")
        }
    }

    /**
     * 兜底崩溃日志：Activity/协程之外的异常（例如 Handler 线程里的 Error）原先只会
     * 在 TCL 上“直接回桌面”且无 ANR 对话框。这里保证 AndroidRuntime FATAL 之前
     * 先留一条带完整堆栈的 LanApp 日志，便于 logcat 归因。
     */
    private fun installCrashLogger() {
        val previous = Thread.getDefaultUncaughtExceptionHandler()
        Thread.setDefaultUncaughtExceptionHandler { thread, throwable ->
            try {
                Log.e(
                    "LanApp",
                    "FATAL uncaught in thread=${thread.name}: " +
                        "${throwable.javaClass.name}: ${throwable.message}",
                    throwable
                )
                com.lanscreen.tv.diagnostics.AppLog.event("crash",
                    "FATAL thread=${thread.name}: ${throwable.javaClass.name}: ${throwable.message}\n" +
                        android.util.Log.getStackTraceString(throwable))
            } catch (_: Throwable) {}
            previous?.uncaughtException(thread, throwable)
        }
    }
}
