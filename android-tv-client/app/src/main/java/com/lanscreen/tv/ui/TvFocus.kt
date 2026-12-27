package com.lanscreen.tv.ui

import android.view.View
import android.view.animation.AnimationUtils
import android.view.animation.Interpolator
import androidx.interpolator.view.animation.FastOutSlowInInterpolator
import com.lanscreen.tv.R

/**
 * TV 焦点/按压表现（Daylight v3）：
 * - 焦点视觉主体由背景 selector 承担（bg_card_focused / bg_button / bg_button_secondary /
 *   bg_row_focused 的 state_focused 项：accent_soft 底 + 3dp focus_ring 描边）——
 *   即使动画被系统关闭，焦点态依然清晰可见（v2 的前景光圈方案在部分 TV 上不生效）。
 * - 本类只叠加动效：中心锚点缩放 tv_scale_active(1.06) + 抬升阴影，150ms。
 * - 按压：只变色不缩放（G15 禁 0.98）。
 * - 缓动统一 FastOutSlowIn（cubic-bezier(0.2,0,0,1)）。
 */
object TvFocus {

    /** 平台标准缓动（对应 PathInterpolator(0.2f, 0f, 0f, 1f)） */
    val MOTION_INTERPOLATOR: Interpolator = FastOutSlowInInterpolator()

    fun isTv(view: View): Boolean = FormResolver.resolve(view.context) == Form.TV

    /**
     * 给 TV 上可聚焦控件挂焦点动效。非 TV 形态不做任何事。
     * 背景焦点态由布局 selector 提供，这里不再设置 foreground（避免圆角不匹配/不生效）。
     */
    fun apply(view: View) {
        if (!isTv(view)) return
        view.setOnFocusChangeListener { v, hasFocus ->
            animateFocus(v, hasFocus)
        }
        animateFocus(view, view.hasFocus())
    }

    private fun animateFocus(view: View, focused: Boolean) {
        val scale = scaleOf(view, if (focused) R.dimen.tv_scale_active else R.dimen.tv_scale_normal)
        view.animate()
            .scaleX(scale)
            .scaleY(scale)
            .translationZ(if (focused) view.resources.getDimension(R.dimen.space_2) else 0f)
            .setDuration(150) // motion_quick
            .setInterpolator(MOTION_INTERPOLATOR)
            .start()
    }

    /**
     * 读取无单位浮点 dimen（tv_scale_active=1.06 / tv_scale_normal=1.0）。
     * 不能用 Resources.getDimension()：它只接受尺寸类型，对 TYPE_FLOAT 资源直接抛
     * Resources$NotFoundException（1.3.0 真机启动闪退根因，TCL Android 11 实测堆栈）。
     * 正确姿势是 getValue() 取 TypedValue.float。
     */
    private fun scaleOf(view: View, resId: Int): Float {
        val tv = android.util.TypedValue()
        view.resources.getValue(resId, tv, true)
        return if (tv.type == android.util.TypedValue.TYPE_FLOAT) tv.float else 1f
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