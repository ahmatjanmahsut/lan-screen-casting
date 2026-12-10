package com.lanscreen.tv.update

/**
 * 测试访问桥：把 UpdateChecker 的 internal 成员暴露到测试可见范围
 * （internal 在同 module 的 test source set 可见；用显式桥便于单测命名清晰）。
 */
object UpdateCheckerTestAccess {
    fun pickAndroidRelease(pageJson: String): String? =
        UpdateChecker.pickAndroidRelease(pageJson)
}
