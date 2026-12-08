package com.lanscreen.tv.ui

import android.content.Context
import android.util.AttributeSet
import android.view.LayoutInflater
import android.widget.LinearLayout
import android.widget.TextView
import androidx.core.content.ContextCompat
import com.lanscreen.tv.R

/**
 * C11 步进器（§6.11）：[−] 值 [+]，两个 44dp 方形按钮（TV 56dp）+ 中间值 font_body/600 宽 96dp。
 * 按钮背景 bg_elevated_2、图标 accent_text；到边界时文字 text_tertiary 且不可聚焦。
 * 替代触摸滑杆：TV 禁止 SeekBar/Slider（G10），手机/平板也用步进器保证一致性。
 */
class Stepper @JvmOverloads constructor(
    context: Context, attrs: AttributeSet? = null
) : LinearLayout(context, attrs) {

    private lateinit var btnMinus: TextView
    private lateinit var btnPlus: TextView
    private lateinit var valueView: TextView
    private var current = 0
    private var min = 0
    private var max = 0
    var onValueChanged: ((value: Int) -> Unit)? = null

    init {
        orientation = HORIZONTAL
        gravity = android.view.Gravity.CENTER_VERTICAL
        LayoutInflater.from(context).inflate(R.layout.view_stepper, this, true)
        btnMinus = findViewById(R.id.stepper_minus)
        btnPlus = findViewById(R.id.stepper_plus)
        valueView = findViewById(R.id.stepper_value)
        btnMinus.setOnClickListener { setValue(current - 1, notify = true) }
        btnPlus.setOnClickListener { setValue(current + 1, notify = true) }
        TvFocus.apply(btnMinus)
        TvFocus.apply(btnPlus)
    }

    fun configure(value: Int, min: Int, max: Int, format: (Int) -> String) {
        this.min = min
        this.max = max
        valueFormatter = format
        setValue(value, notify = false)
    }

    private var valueFormatter: (Int) -> String = { it.toString() }

    fun setValue(v: Int, notify: Boolean) {
        current = v.coerceIn(min, max)
        valueView.text = valueFormatter(current)
        // 到边界：文字 text_tertiary 且不可聚焦（§6.11）
        val atMin = current <= min
        val atMax = current >= max
        btnMinus.setTextColor(color(if (atMin) R.color.text_tertiary else R.color.accent_text))
        btnPlus.setTextColor(color(if (atMax) R.color.text_tertiary else R.color.accent_text))
        btnMinus.isFocusable = !atMin
        btnPlus.isFocusable = !atMax
        btnMinus.isEnabled = !atMin
        btnPlus.isEnabled = !atMax
        if (notify) onValueChanged?.invoke(current)
    }

    fun currentValue(): Int = current

    private fun color(res: Int) = ContextCompat.getColor(context, res)
}
