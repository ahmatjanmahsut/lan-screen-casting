package com.lanscreen.tv

import android.app.Application
import android.util.Log
import androidx.appcompat.app.AppCompatDelegate

/**
 * 应用入口：TV 强制深色的唯一声明处（§2.6/G14 —— 门禁要求恰好 ≥1 处，收敛在此避免扩散）。
 * 手机/平板跟随系统（DayNight），TV 不提供亮色。
 */
class LanApp : Application() {
    override fun onCreate() {
        super.onCreate()
        installCrashLogger()
        val uiMode = resources.configuration.uiMode and android.content.res.Configuration.UI_MODE_TYPE_MASK
        val isTv = uiMode == android.content.res.Configuration.UI_MODE_TYPE_TELEVISION ||
            packageManager.hasSystemFeature("android.software.leanback")
        if (isTv) {
            AppCompatDelegate.setDefaultNightMode(AppCompatDelegate.MODE_NIGHT_YES)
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
            } catch (_: Throwable) {}
            previous?.uncaughtException(thread, throwable)
        }
    }
}
