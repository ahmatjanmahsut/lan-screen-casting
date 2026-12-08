package com.lanscreen.tv.ui

import android.content.Context
import android.util.AttributeSet
import android.view.LayoutInflater
import android.view.View
import android.widget.FrameLayout
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.TextView
import com.lanscreen.tv.R

/**
 * C04 侧边栏（§6.4）：
 * Medium 200dp（图标 24 + font_body，行高 48，左缩进 16）；Expanded 280dp（行高 52，左缩进 20）；
 * TV 176dp（图标 32 在上 + 4dp + font_caption 标签在下，行高 72，焦点整行 bg_elevated_2 + 3dp focus_ring）。
 * 背景 bg_glass（Android），右缘 1dp separator。项数恒 3（一级，§7.3）。
 */
class SideRail @JvmOverloads constructor(
    context: Context, attrs: AttributeSet? = null
) : FrameLayout(context, attrs) {

    var onItemSelected: ((index: Int) -> Unit)? = null
    private var selected = 0
    private val rows = mutableListOf<LinearLayout>()

    init {
        LayoutInflater.from(context).inflate(R.layout.view_side_rail, this, true)
        val container = findViewById<LinearLayout>(R.id.rail_container)
        val entries = listOf(
            Triple(R.id.rail_devices, R.drawable.ic_nav_devices, R.string.nav_devices),
            Triple(R.id.rail_playback, R.drawable.ic_nav_playback, R.string.nav_playback),
            Triple(R.id.rail_settings, R.drawable.ic_nav_settings, R.string.nav_settings),
        )
        entries.forEachIndexed { index, (id, iconRes, labelRes) ->
            val row = findViewById<LinearLayout>(id)
            row.findViewById<ImageView>(R.id.rail_icon).setImageResource(iconRes)
            row.findViewById<TextView>(R.id.rail_label).text = context.getString(labelRes)
            row.setOnClickListener { select(index, notify = true) }
            rows.add(row)
        }
        check(rows.size == 3) { "SideRail 必须恰好 3 项（§7.3）" }
        container.minimumWidth = resources.getDimensionPixelSize(R.dimen.rail_width)
        select(0, notify = false)
        TvFocus.apply(this)
    }

    fun select(index: Int, notify: Boolean) {
        selected = index
        rows.forEachIndexed { i, row ->
            val active = i == index
            row.findViewById<ImageView>(R.id.rail_icon).setColorFilter(
                color(if (active) R.color.accent_text else R.color.text_secondary)
            )
            row.findViewById<TextView>(R.id.rail_label).setTextColor(
                color(if (active) R.color.accent_text else R.color.text_secondary)
            )
        }
        if (notify) onItemSelected?.invoke(index)
    }

    fun selectedIndex(): Int = selected

    private fun color(res: Int) = androidx.core.content.ContextCompat.getColor(context, res)
}
