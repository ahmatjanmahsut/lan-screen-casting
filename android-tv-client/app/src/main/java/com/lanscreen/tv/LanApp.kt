package com.lanscreen.tv

import android.app.Application
import androidx.appcompat.app.AppCompatDelegate

/**
 * 应用入口：TV 强制深色的唯一声明处（§2.6/G14 —— 门禁要求恰好 ≥1 处，收敛在此避免扩散）。
 * 手机/平板跟随系统（DayNight），TV 不提供亮色。
 */
class LanApp : Application() {
    override fun onCreate() {
        super.onCreate()
        val uiMode = resources.configuration.uiMode and android.content.res.Configuration.UI_MODE_TYPE_MASK
        val isTv = uiMode == android.content.res.Configuration.UI_MODE_TYPE_TELEVISION ||
            packageManager.hasSystemFeature("android.software.leanback")
        if (isTv) {
            AppCompatDelegate.setDefaultNightMode(AppCompatDelegate.MODE_NIGHT_YES)
        }
    }
}
