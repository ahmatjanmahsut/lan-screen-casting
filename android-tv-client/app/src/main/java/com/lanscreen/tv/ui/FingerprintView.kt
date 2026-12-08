package com.lanscreen.tv.ui

import android.content.Context
import android.util.AttributeSet
import androidx.appcompat.widget.AppCompatTextView
import com.lanscreen.tv.R

/**
 * C13 指纹值（§6.13）：
 * FP-FULL = 64 位小写 hex、8 组×8、`-` 连接（71 字符，配对页/诊断用）；
 * FP-COMPACT = 前 16 位 hex、4 组×4（19 字符，列表身份列/日志用）。
 * 禁止 2 字符分组、禁止大写；排版 FP-FULL 固定 2 行、每行 ≤4 组。
 * 等宽字体 + 字距 0.05em（§3.3）。
 */
class FingerprintView @JvmOverloads constructor(
    context: Context, attrs: AttributeSet? = null
) : AppCompatTextView(context, attrs) {

    init {
        typeface = android.graphics.Typeface.MONOSPACE
        letterSpacing = 0.05f
        maxLines = 2
        setTextColor(androidx.core.content.ContextCompat.getColor(context, R.color.text_secondary))
        setTextSize(android.util.TypedValue.COMPLEX_UNIT_PX, resources.getDimension(R.dimen.font_fingerprint))
    }

    /** 任意 hex（大小写混杂/无分隔均可） → FP-FULL 排版（8 组×8，2 行） */
    fun showFull(hex: String) {
        text = FingerprintFormat.full(hex)
    }

    /** → FP-COMPACT 排版（前 16 位、4 组×4，单行） */
    fun showCompact(hex: String) {
        maxLines = 1
        text = FingerprintFormat.compact(hex)
    }
}

/** FP 格式化（§6.13；Kotlin 单一实现，供列表/配对/设置复用） */
object FingerprintFormat {

    /** 64 位小写 hex → 8 组×8 位、`-` 连接；排版上按 4 组换行 = 2 行固定 */
    fun full(hex: String): String {
        val clean = hex.lowercase().filter { it.isDigit() || it in 'a'..'f' }
        require(clean.length == 64) { "指纹必须为 64 位 hex，实际 ${clean.length}" }
        val groups = (0 until 8).map { clean.substring(it * 8, it * 8 + 8) }
        val line1 = groups.take(4).joinToString("-")
        val line2 = groups.drop(4).joinToString("-")
        return "$line1\n$line2"
    }

    /** FP-FULL 前 16 位 → 4 组×4 位（前缀一致性由调用方断言） */
    fun compact(hex: String): String {
        val clean = hex.lowercase().filter { it.isDigit() || it in 'a'..'f' }
        require(clean.length >= 16) { "指纹不足 16 位" }
        val head = clean.substring(0, 16)
        return (0 until 4).joinToString("-") { head.substring(it * 4, it * 4 + 4) }
    }

    /** 机器断言：FP-COMPACT 必须是 FP-FULL 的前缀（去分隔符后逐字符相等，§6.13 规则 1） */
    fun compactIsPrefixOfFull(full: String, compact: String): Boolean {
        val f = full.lowercase().filter { it.isDigit() || it in 'a'..'f' }
        val c = compact.lowercase().filter { it.isDigit() || it in 'a'..'f' }
        return f.startsWith(c)
    }

    /** 6 位配对码 → "123 456"（3+3 显示，§6.12） */
    fun pairingCodeDisplay(digits: String): String {
        require(digits.length == 6) { "配对码必须 6 位" }
        return "${digits.substring(0, 3)} ${digits.substring(3)}"
    }
}
