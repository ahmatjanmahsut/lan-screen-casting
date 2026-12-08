package com.lanscreen.tv.ui

import android.content.Context
import android.graphics.drawable.GradientDrawable
import android.util.AttributeSet
import android.view.Gravity
import androidx.appcompat.widget.AppCompatTextView
import androidx.core.content.ContextCompat
import com.lanscreen.tv.R

/**
 * C07 状态胶囊（§6.7 唯一 7 态枚举）：
 * 圆角 999dp，内边距 pill_padding（6x12 / TV 8x16），字号 font_pill/600，最小高 pill_h。
 * 状态 → 底色/文字色映射完全按 §6.7 表。
 */
class PillView @JvmOverloads constructor(
    context: Context, attrs: AttributeSet? = null
) : AppCompatTextView(context, attrs) {

    enum class State { CONNECTED, PENDING_CONFIRM, WAITING_PC, REPIN_REQUIRED, FAILED, OFFLINE, SCANNING }

    init {
        // 底色统一由 setState() 生成（颜色来自 res/color/pill_bg_* 语义状态色 + radius_pill）；
        // 原先此处引用的 bg_pill_neutral drawable 已随 UI 改版并入 pill_bg_neutral 颜色资源，
        // 且 init 末尾 setState(OFFLINE) 会立即覆盖背景，故删除这条失效引用（不改变最终外观）。
        gravity = Gravity.CENTER
        maxLines = 1
        minHeight = resources.getDimensionPixelSize(R.dimen.pill_h)
        setPadding(
            resources.getDimensionPixelSize(R.dimen.pill_padding_h),
            resources.getDimensionPixelSize(R.dimen.pill_padding_v),
            resources.getDimensionPixelSize(R.dimen.pill_padding_h),
            resources.getDimensionPixelSize(R.dimen.pill_padding_v),
        )
        setTextSize(android.util.TypedValue.COMPLEX_UNIT_PX, resources.getDimension(R.dimen.font_pill))
        setTypeface(typeface, android.graphics.Typeface.BOLD)
        setState(State.OFFLINE)
    }

    fun setState(state: State, text: String? = null) {
        val (bg, fg) = when (state) {
            State.CONNECTED -> R.color.pill_bg_ok to R.color.ok
            State.PENDING_CONFIRM -> R.color.pill_bg_warn to R.color.warn
            State.WAITING_PC -> R.color.pill_bg_warn to R.color.warn
            State.REPIN_REQUIRED -> R.color.pill_bg_warn to R.color.warn
            State.FAILED -> R.color.pill_bg_error to R.color.error
            State.OFFLINE -> R.color.pill_bg_neutral to R.color.text_secondary
            State.SCANNING -> R.color.pill_bg_accent to R.color.accent_text
        }
        setTextColor(ContextCompat.getColor(context, fg))
        // 15%/12% 叠底色由 res/color 状态色列表（alpha）承担
        background = GradientDrawable().apply {
            shape = GradientDrawable.RECTANGLE
            cornerRadius = resources.getDimension(R.dimen.radius_pill)
            setColor(ContextCompat.getColor(context, bg))
        }
        if (text != null) this.text = text
    }

    fun setStateKey(key: String, text: String) {
        val state = when (key) {
            "connected" -> State.CONNECTED
            "pending_confirm" -> State.PENDING_CONFIRM
            "waiting_pc" -> State.WAITING_PC
            "repin_required" -> State.REPIN_REQUIRED
            "failed" -> State.FAILED
            "scanning" -> State.SCANNING
            else -> State.OFFLINE
        }
        setState(state, text)
    }
}
