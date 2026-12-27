package com.lanscreen.tv.ui

import android.content.Context
import android.util.AttributeSet
import android.view.LayoutInflater
import android.widget.FrameLayout
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.TextView
import androidx.core.content.ContextCompat
import com.lanscreen.tv.R

/**
 * 侧边栏（Daylight v3）：品牌区 + 3 个一级导航项（设备/画面/设置）。
 * 选中 = 整块 accent 填充圆角块 + 图标/文字反白（bg_rail_selected）；
 * 未选中 = 透明 + 涟漪（bg_nav_item）。TV 上每项挂 TvFocus 焦点动效。
 * 宽度/行高按形态取自尺寸桶（rail_width / rail_row_h，TV 由 values-television 覆盖）。
 */
class SideRail @JvmOverloads constructor(
    context: Context, attrs: AttributeSet? = null
) : FrameLayout(context, attrs) {

    private class RailRow(
        val root: LinearLayout,
        val icon: ImageView,
        val label: TextView,
    )

    var onItemSelected: ((index: Int) -> Unit)? = null
    private var selected = 0
    private val rows = mutableListOf<RailRow>()

    init {
        LayoutInflater.from(context).inflate(R.layout.view_side_rail, this, true)
        val container = findViewById<LinearLayout>(R.id.rail_container)
        // DuplicateIds 门禁（lintVitalRelease）：同一布局内 id 必须唯一，icon/label 按页命名。
        val entries = listOf(
            Triple(R.id.rail_devices, R.drawable.ic_nav_devices, R.string.nav_devices),
            Triple(R.id.rail_playback, R.drawable.ic_nav_playback, R.string.nav_playback),
            Triple(R.id.rail_settings, R.drawable.ic_nav_settings, R.string.nav_settings),
        )
        val iconIds = intArrayOf(
            R.id.rail_icon, R.id.rail_icon_playback, R.id.rail_icon_settings)
        val labelIds = intArrayOf(
            R.id.rail_label, R.id.rail_label_playback, R.id.rail_label_settings)
        entries.forEachIndexed { index, (id, iconRes, labelRes) ->
            val row = findViewById<LinearLayout>(id)
            val icon = row.findViewById<ImageView>(iconIds[index])
            val label = row.findViewById<TextView>(labelIds[index])
            icon.setImageResource(iconRes)
            label.text = context.getString(labelRes)
            row.setOnClickListener { select(index, notify = true) }
            TvFocus.apply(row)
            rows.add(RailRow(row, icon, label))
        }
        check(rows.size == 3) { "SideRail 必须恰好 3 项（一级导航）" }
        container.minimumWidth = resources.getDimensionPixelSize(R.dimen.rail_width)
        select(0, notify = false)
    }

    fun select(index: Int, notify: Boolean) {
        selected = index
        rows.forEachIndexed { i, railRow ->
            val active = i == index
            // v3：选中 = accent 填充 + 反白；未选中 = 透明 + 次级文字色
            railRow.icon.setColorFilter(
                color(if (active) R.color.on_accent else R.color.text_secondary)
            )
            railRow.label.setTextColor(
                color(if (active) R.color.on_accent else R.color.text_secondary)
            )
            railRow.root.setBackgroundResource(
                if (active) R.drawable.bg_rail_selected else R.drawable.bg_nav_item
            )
        }
        if (notify) onItemSelected?.invoke(index)
    }

    fun selectedIndex(): Int = selected

    private fun color(res: Int) = ContextCompat.getColor(context, res)
}