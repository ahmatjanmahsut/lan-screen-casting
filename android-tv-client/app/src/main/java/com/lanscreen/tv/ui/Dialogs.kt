package com.lanscreen.tv.ui

import android.app.Dialog
import android.graphics.Color
import android.graphics.drawable.ColorDrawable
import android.os.Build
import android.view.ViewGroup
import android.view.Window
import androidx.core.content.ContextCompat
import com.lanscreen.tv.R

/**
 * 对话框窗口统一规格（Daylight v3）：
 * 宽 min(内容宽, 桶宽)、透明窗口背景（圆角由布局 bg_dialog 承担）、scrim 令牌、
 * 进出场缩放动画（dialog_enter / dialog_exit，200ms）。
 *
 * screenWidthCompat：API 30+ 用 currentWindowMetrics，低版本回退 displayMetrics ——
 * minSdk 28 的 Android 9/10 TV 盒子直接调 currentWindowMetrics 会 NoSuchMethodError
 * （v2 DangerConfirmDialog 的既有隐患，v3 收敛到此处统一修复）。
 */
object Dialogs {

    fun screenWidthCompat(dialog: Dialog): Int {
        val wm = dialog.window?.windowManager ?: return 0
        return if (Build.VERSION.SDK_INT >= 30) {
            wm.currentWindowMetrics.bounds.width()
        } else {
            @Suppress("DEPRECATION")
            wm.defaultDisplay.let { d ->
                val size = android.util.DisplayMetrics()
                d.getRealMetrics(size)
                size.widthPixels
            }
        }
    }

    /** 应用窗口规格；isTv 决定宽度桶（tv_dialog_width / dialog_width） */
    fun applyWindow(dialog: Dialog, isTv: Boolean) {
        val ctx = dialog.context
        val maxW = ctx.resources.getDimensionPixelSize(
            if (isTv) R.dimen.tv_dialog_width else R.dimen.dialog_width
        )
        val w = minOf(maxW, screenWidthCompat(dialog))
        dialog.window?.apply {
            setLayout(w, ViewGroup.LayoutParams.WRAP_CONTENT)
            setBackgroundDrawable(ColorDrawable(Color.TRANSPARENT))
            val scrimColor = ContextCompat.getColor(ctx, R.color.scrim)
            setDimAmount((scrimColor ushr 24) / 255f)
            setWindowAnimations(R.style.DialogAnimLanScreen)
        }
    }
}