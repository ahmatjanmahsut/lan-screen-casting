package com.lanscreen.tv.ui

import android.content.Context
import android.util.AttributeSet
import android.view.LayoutInflater
import android.view.View
import android.widget.LinearLayout
import android.widget.TextView
import androidx.core.content.ContextCompat
import com.lanscreen.tv.R

/**
 * C10 分段选择（§6.10）：
 * 容器圆角 12dp bg_elevated_2 内边距 2dp；每段高 40dp（TV 56dp）font_button；
 * 选中段：bg_elevated + text_primary + 1dp outline；未选中 text_secondary。
 * TV 焦点在段级：3dp focus_ring；D-pad 左右切换并立即生效。
 */
class SegmentedControl @JvmOverloads constructor(
    context: Context, attrs: AttributeSet? = null
) : LinearLayout(context, attrs) {

    private val labels = mutableListOf<String>()
    private val segmentViews = mutableListOf<TextView>()
    private var selected = 0
    var onSelectionChanged: ((index: Int) -> Unit)? = null

    init {
        orientation = HORIZONTAL
        background = ContextCompat.getDrawable(context, R.drawable.bg_block)
        val pad = resources.getDimensionPixelSize(R.dimen.space_1) // 2dp = 2×space_1 内边距（§6.10）
        setPadding(pad, pad, pad, pad)
    }

    fun setOptions(options: List<String>, initialIndex: Int = 0) {
        removeAllViews()
        labels.clear()
        segmentViews.clear()
        labels.addAll(options)
        options.forEachIndexed { index, label ->
            val v = LayoutInflater.from(context)
                .inflate(R.layout.view_segment, this, false) as TextView
            v.text = label
            v.setOnClickListener { select(index, notify = true) }
            addView(v, LayoutParams(0, LayoutParams.WRAP_CONTENT, 1f))
            segmentViews.add(v)
        }
        select(initialIndex.coerceIn(0, options.lastIndex), notify = false)
    }

    fun select(index: Int, notify: Boolean) {
        selected = index
        segmentViews.forEachIndexed { i, v ->
            val active = i == index
            v.background = ContextCompat.getDrawable(
                context, if (active) R.drawable.bg_segment_active else R.drawable.bg_segment_idle
            )
            v.setTextColor(
                ContextCompat.getColor(context, if (active) R.color.text_primary else R.color.text_secondary)
            )
            TvFocus.apply(v)
        }
        if (notify) onSelectionChanged?.invoke(index)
    }

    fun selectedIndex(): Int = selected

    fun currentSelection(): Int = selected
}
