package com.lanscreen.tv.ui

import android.content.Context
import android.util.AttributeSet
import android.view.LayoutInflater
import android.view.View
import android.widget.FrameLayout
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.TextView
import androidx.core.content.ContextCompat
import com.lanscreen.tv.R

/**
 * 底部标签栏（Daylight v3，仅 Compact）：3 项固定（设备/画面/设置）。
 * 选中 = accent_soft 圆角块 + accent 图标/文字（bg_tab_selected）；未选中 = 透明 + 涟漪。
 * TV 形态禁止出现 —— 由页面布局按形态选择，本控件自身不做判定。
 */
class BottomTabBar @JvmOverloads constructor(
    context: Context, attrs: AttributeSet? = null
) : FrameLayout(context, attrs) {

    /** 一级 3 项，index 对应 PAGE_DEVICES / PAGE_PLAYBACK / PAGE_SETTINGS */
    var onTabSelected: ((index: Int) -> Unit)? = null
    private val tabs = mutableListOf<TabHolder>()
    private var selected = 0

    private data class TabHolder(val root: LinearLayout, val icon: ImageView, val label: TextView, val index: Int)

    init {
        View.inflate(context, R.layout.view_bottom_tab_bar, this)
        val container = findViewById<LinearLayout>(R.id.tab_container)
        // DuplicateIds 门禁（lintVitalRelease）：同一布局内 id 必须唯一，icon/label 按页命名。
        val entries = listOf(
            Triple(R.id.tab_devices, R.drawable.ic_nav_devices, R.string.nav_devices),
            Triple(R.id.tab_playback, R.drawable.ic_nav_playback, R.string.nav_playback),
            Triple(R.id.tab_settings, R.drawable.ic_nav_settings, R.string.nav_settings),
        )
        val iconIds = intArrayOf(
            R.id.tab_icon, R.id.tab_icon_playback, R.id.tab_icon_settings)
        val labelIds = intArrayOf(
            R.id.tab_label, R.id.tab_label_playback, R.id.tab_label_settings)
        entries.forEachIndexed { index, (id, iconRes, labelRes) ->
            val root = findViewById<LinearLayout>(id)
            val holder = TabHolder(
                root,
                root.findViewById(iconIds[index]),
                root.findViewById(labelIds[index]),
                index,
            )
            holder.icon.setImageResource(iconRes)
            holder.label.text = context.getString(labelRes)
            root.setOnClickListener { select(index, notify = true) }
            tabs.add(holder)
        }
        check(tabs.size == 3) { "BottomTabBar 必须恰好 3 项（一级导航）" }
        container.minimumHeight = resources.getDimensionPixelSize(R.dimen.touch_target)
        select(0, notify = false)
    }

    fun select(index: Int, notify: Boolean) {
        selected = index
        tabs.forEach { t ->
            val active = t.index == index
            t.icon.setColorFilter(
                getColor(if (active) R.color.accent_text else R.color.text_secondary)
            )
            t.label.setTextColor(getColor(if (active) R.color.accent_text else R.color.text_secondary))
            t.root.setBackgroundResource(
                if (active) R.drawable.bg_tab_selected else R.drawable.bg_nav_item
            )
        }
        if (notify) onTabSelected?.invoke(index)
    }

    fun selectedIndex(): Int = selected

    private fun getColor(res: Int) = ContextCompat.getColor(context, res)

    companion object {
        fun inflateInto(parent: FrameLayout, form: Form): BottomTabBar? {
            if (form != Form.COMPACT) return null // TabBar 只存在于 Compact
            return LayoutInflater.from(parent.context)
                .inflate(R.layout.view_bottom_tab_bar, parent, false) as BottomTabBar
        }
    }
}