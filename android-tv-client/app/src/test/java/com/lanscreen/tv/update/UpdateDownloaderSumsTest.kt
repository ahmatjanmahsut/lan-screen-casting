package com.lanscreen.tv.update

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test

/**
 * 更新包 SHA-256 校验的纯函数 JVM 单测（UpdateDownloader companion）：
 * sums 直链推导 + SHA256SUMS 文本解析。网络/文件哈希路径在真机覆盖。
 */
class UpdateDownloaderSumsTest {

    private val apkUrl =
        "https://github.com/ahmatjanmahsut/lan-screen-casting/releases/download/android-v1.2.2/app-release.apk"

    @Test
    fun sumsUrl_replaces_last_segment() {
        assertEquals(
            "https://github.com/ahmatjanmahsut/lan-screen-casting/releases/download/android-v1.2.2/SHA256SUMS.txt",
            UpdateDownloader.sha256SumsUrl(apkUrl),
        )
    }

    @Test
    fun sumsUrl_empty_without_slash() {
        assertEquals("", UpdateDownloader.sha256SumsUrl("app-release.apk"))
        assertEquals("", UpdateDownloader.sha256SumsUrl(""))
    }

    @Test
    fun parse_standard_two_space_format() {
        val hash = "a".repeat(64)
        val text = "$hash  app-release.apk\n"
        assertEquals(hash, UpdateDownloader.parseSha256Sums(text, "app-release.apk"))
    }

    @Test
    fun parse_tolerates_single_space_tab_crlf_and_uppercase() {
        val hash = "AbCdEf0123456789".repeat(4) // 64 字符，含大写
        val text = "$hash\tapp-release.apk\r\n" + "b".repeat(64) + "  other.bin\r\n"
        assertEquals(hash.lowercase(), UpdateDownloader.parseSha256Sums(text, "app-release.apk"))
    }

    @Test
    fun parse_multiple_entries_picks_matching_name() {
        val h1 = "1".repeat(64)
        val h2 = "2".repeat(64)
        val text = "$h1  LanScreen-Setup-1.5.5.exe\n$h2  app-release.apk\n"
        assertEquals(h2, UpdateDownloader.parseSha256Sums(text, "app-release.apk"))
        assertEquals(h1, UpdateDownloader.parseSha256Sums(text, "LanScreen-Setup-1.5.5.exe"))
    }

    @Test
    fun parse_missing_entry_returns_null() {
        val text = "1".repeat(64) + "  other.apk\n"
        assertNull(UpdateDownloader.parseSha256Sums(text, "app-release.apk"))
        assertNull(UpdateDownloader.parseSha256Sums("", "app-release.apk"))
        assertNull(UpdateDownloader.parseSha256Sums("1".repeat(64) + "  app-release.apk", ""))
    }

    @Test
    fun parse_rejects_malformed_hash() {
        // 长度不足 / 非 hex 字符 / 无分隔符
        assertNull(UpdateDownloader.parseSha256Sums("abc  app-release.apk", "app-release.apk"))
        assertNull(
            UpdateDownloader.parseSha256Sums("g".repeat(64) + "  app-release.apk", "app-release.apk"),
        )
        assertNull(UpdateDownloader.parseSha256Sums("1".repeat(64), "app-release.apk"))
    }
}