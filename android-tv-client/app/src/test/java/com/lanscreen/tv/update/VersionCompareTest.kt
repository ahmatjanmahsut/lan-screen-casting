package com.lanscreen.tv.update

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 版本三段数字比较（UpdateChecker.compareVersions）JVM 单测：
 * 相等 / 新大 / 新小 / 段数不同 / 非法输入 / 溢出段。
 */
class VersionCompareTest {

    // ---- 相等 ----
    @Test
    fun equal_same() {
        assertEquals(0, UpdateChecker.compareVersions("1.1.0", "1.1.0"))
    }

    @Test
    fun equal_paddingZero() {
        // 段数不同按补 0 处理："1.2" 与 "1.2.0" 相等
        assertEquals(0, UpdateChecker.compareVersions("1.2", "1.2.0"))
        assertEquals(0, UpdateChecker.compareVersions("1.2.0.0", "1.2"))
    }

    // ---- 新版本更大 ----
    @Test
    fun newer_patch() {
        assertTrue(UpdateChecker.compareVersions("1.0.15", "1.0.14")!! > 0)
    }

    @Test
    fun newer_minor() {
        assertTrue(UpdateChecker.compareVersions("1.1.0", "1.0.15")!! > 0)
    }

    @Test
    fun newer_major() {
        assertTrue(UpdateChecker.compareVersions("2.0.0", "1.9.99")!! > 0)
    }

    @Test
    fun newer_multiDigitSegment() {
        // 数字段按数值比，不按字典序："1.0.10" > "1.0.9"
        assertTrue(UpdateChecker.compareVersions("1.0.10", "1.0.9")!! > 0)
    }

    @Test
    fun newer_segmentCountDiff() {
        // "1.2.1" vs "1.2"（补 0 后 1.2.0）：第三段 1 > 0
        assertTrue(UpdateChecker.compareVersions("1.2.1", "1.2")!! > 0)
    }

    // ---- 旧版本（负数） ----
    @Test
    fun older() {
        assertTrue(UpdateChecker.compareVersions("1.0.14", "1.1.0")!! < 0)
        assertTrue(UpdateChecker.compareVersions("0.9.9", "1.0.0")!! < 0)
    }

    // ---- 非法输入返回 null（无法比较 → 调用方不提示更新） ----
    @Test
    fun invalid_nonNumericSegment() {
        assertNull(UpdateChecker.compareVersions("1.a.0", "1.1.0"))
        assertNull(UpdateChecker.compareVersions("1.1.0-beta", "1.1.0"))
    }

    @Test
    fun invalid_emptySegment() {
        assertNull(UpdateChecker.compareVersions("1..0", "1.1.0"))
        assertNull(UpdateChecker.compareVersions("", "1.1.0"))
    }

    // ---- 溢出段（超过 MAX_SEGMENT_DIGITS 位）必须返回 null，绝不抛 NumberFormatException ----
    @Test
    fun overflow_segmentBeyondInt_returnsNull() {
        // 复核问题 10 的实测样例：数字段超过 Int.MAX
        assertNull(UpdateChecker.compareVersions("99999999999.0.0", "1.0.0"))
        assertNull(UpdateChecker.compareVersions("1.0.0", "99999999999.0.0"))
    }

    @Test
    fun overflow_atMaxDigitsStillCompares() {
        // 9 位（999999999 < 2^31）仍可比较
        assertEquals(1, UpdateChecker.compareVersions("999999999", "999999998"))
    }

    // ---- tag 剥前缀 ----
    @Test
    fun tagToVersion_strip() {
        assertEquals("1.2.3", UpdateChecker.tagToVersion("android-v1.2.3"))
        assertEquals("1.2.3", UpdateChecker.tagToVersion("v1.2.3"))
        assertEquals("1.2.3", UpdateChecker.tagToVersion("1.2.3"))
    }

    @Test
    fun tagToVersion_invalid() {
        assertNull(UpdateChecker.tagToVersion("android-v1.2.3-rc1"))
        assertNull(UpdateChecker.tagToVersion("android-vabc"))
        assertNull(UpdateChecker.tagToVersion("android-1.2.3"))
        // windows tag 也不能当 android 版本（列表选取必须只认 android-v 前缀）
        assertNull(UpdateChecker.tagToVersion("windows-v0.9.5"))
    }

    // ---- parse 集成：远端高/低/相等 ----
    private val sampleJson = """
        {"tag_name":"android-v1.1.0","assets":[
          {"name":"lanscreen-tv-1.1.0.apk","browser_download_url":"https://github.com/x/y/releases/download/android-v1.1.0/app.apk"}
        ]}
    """.trimIndent()

    @Test
    fun parse_newerThanCurrent() {
        val r = UpdateChecker.parse(sampleJson, "1.0.15")
        assertEquals("1.1.0", r?.version)
        assertEquals("android-v1.1.0", r?.tagName)
        assertEquals(
            "https://github.com/x/y/releases/download/android-v1.1.0/app.apk", r?.apkUrl)
    }

    @Test
    fun parse_sameVersionNoUpdate() {
        assertNull(UpdateChecker.parse(sampleJson, "1.1.0"))
    }

    @Test
    fun parse_olderNoUpdate() {
        assertNull(UpdateChecker.parse(sampleJson, "1.2.0"))
    }

    @Test
    fun parse_overflowSegmentNoUpdate() {
        // 溢出段 tag 视为无法比较 → 不提示（不抛异常）
        val bad = """{"tag_name":"android-v99999999999.0.0","assets":[{"name":"a.apk","browser_download_url":"https://x/a.apk"}]}"""
        assertNull(UpdateChecker.parse(bad, "1.0.0"))
    }
}
