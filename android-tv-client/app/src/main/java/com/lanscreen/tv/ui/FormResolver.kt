package com.lanscreen.tv.ui

import android.content.Context
import android.content.res.Configuration

/**
 * 形态判定（规范 §5.1 唯一算法）：
 * TV 优先于宽度（UI mode 分支，非第四档宽度断点 §5.2）；
 * 手机/平板按 screenWidthDp 分 Compact <600 / Medium 600–839 / Expanded ≥840。
 */
enum class Form { COMPACT, MEDIUM, EXPANDED, TV }

object FormResolver {

    fun isTelevision(ctx: Context): Boolean {
        val uiMode = ctx.resources.configuration.uiMode and Configuration.UI_MODE_TYPE_MASK
        return uiMode == Configuration.UI_MODE_TYPE_TELEVISION ||
            ctx.packageManager.hasSystemFeature("android.software.leanback")
    }

    fun resolve(ctx: Context): Form {
        if (isTelevision(ctx)) return Form.TV
        return when (ctx.resources.configuration.screenWidthDp) {
            in 0 until 600 -> Form.COMPACT
            in 600 until 840 -> Form.MEDIUM
            else -> Form.EXPANDED
        }
    }

    /** 布局变体后缀：compact / rail（Medium+Expanded 共用，差异由尺寸桶实现）/ tv（§5.3） */
    fun variantOf(form: Form): String = when (form) {
        Form.COMPACT -> "compact"
        Form.MEDIUM, Form.EXPANDED -> "rail"
        Form.TV -> "tv"
    }

    /** 布局名解析：R.layout 命名 page_devices_compact / page_devices_rail / page_devices_tv */
    fun layoutId(ctx: Context, baseName: String): Int {
        val variant = variantOf(resolve(ctx))
        val name = "${baseName}_$variant"
        val id = ctx.resources.getIdentifier(name, "layout", ctx.packageName)
        require(id != 0) { "布局变体缺失：$name" }
        return id
    }

    /** item 布局名解析：item_device_compact / item_device_rail / item_device_tv */
    fun itemLayoutId(ctx: Context, baseName: String): Int = layoutId(ctx, baseName)
}
