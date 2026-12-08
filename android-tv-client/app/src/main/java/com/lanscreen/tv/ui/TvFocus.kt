package com.lanscreen.tv.ui

import android.view.View
import android.view.animation.AnimationUtils
import android.view.animation.Interpolator
import androidx.core.view.ViewCompat
import androidx.interpolator.view.animation.FastOutSlowInInterpolator
import com.lanscreen.tv.R

/**
 * TV 焦点/按压表现（规范 §1.3）：
 * - TV 焦点：外扩 3dp focus_ring 描边（foreground=tv_focus_glow）+ 中心锚点缩放 1.04，150ms。
 * - 按压：只变色不缩放（G15 禁 0.98）。
 * - 缓动统一 cubic-bezier(0.2,0,0,1)。
 */
object TvFocus {

    /** 平台标准缓动（对应 PathInterpolator(0.2f, 0f, 0f, 1f)） */
    val MOTION_INTERPOLATOR: Interpolator = FastOutSlowInInterpolator()

    fun isTv(view: View): Boolean = FormResolver.resolve(view.context) == Form.TV

    /**
     * 给 TV 上可聚焦控件挂焦点表现：focus_ring 前景 + 1.04 缩放。
     * 非 TV 形态不做任何事。
     */
    fun apply(view: View) {
        if (!isTv(view)) return
        view.setOnFocusChangeListener { v, hasFocus ->
            animateFocus(v, hasFocus)
        }
        animateFocus(view, view.hasFocus())
    }

    private fun animateFocus(view: View, focused: Boolean) {
        val target = if (focused) 1.04f else 1f
        view.animate()
            .scaleX(target)
            .scaleY(target)
            .setDuration(150) // motion_quick（§1.4）
            .setInterpolator(MOTION_INTERPOLATOR)
            .start()
        // 3dp focus_ring 描边以前景层叠加，父容器 clipChildren=false（§4.4）
        if (focused) {
            view.foreground = androidx.core.content.ContextCompat.getDrawable(view.context, R.drawable.tv_focus_glow)
        } else {
            view.foreground = null
        }
        ViewCompat.animate(view).withLayer().startDelay = 0
    }

    /** 播放/OSD 等淡入淡出统一 250ms（motion_standard） */
    fun fade(view: View, show: Boolean) {
        val ctx = view.context
        view.startAnimation(
            AnimationUtils.loadAnimation(ctx, if (show) R.anim.fade_in else R.anim.fade_out).apply {
                duration = 250
                interpolator = MOTION_INTERPOLATOR
            }
        )
    }
}
