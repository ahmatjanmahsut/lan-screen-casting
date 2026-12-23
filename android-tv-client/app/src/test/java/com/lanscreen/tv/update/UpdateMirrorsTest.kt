package com.lanscreen.tv.update

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * GitHub 代理回退（UpdateMirrors / releases.atom 解析）JVM 单测。
 */
class UpdateMirrorsTest {

    @Test
    fun proxyPrefixes_contain_ghproxy_style_mirrors() {
        val prefixes = UpdateMirrors.PROXY_PREFIXES
        assertTrue(prefixes.contains("https://gh-proxy.com/"))
        assertTrue(prefixes.contains("https://ghproxy.net/"))
        assertTrue(prefixes.all { it.endsWith("/") })
    }

    @Test
    fun apiAndAtomUrls_keep_direct_first_then_proxies() {
        val api = UpdateMirrors.ATTEMPT_BASES.map { UpdateMirrors.apiUrl(it) }
        assertEquals(UpdateMirrors.REPO_RELEASES_API, api.first())
        assertEquals(
            UpdateMirrors.PROXY_PREFIXES[0] + UpdateMirrors.REPO_RELEASES_API,
            api[1],
        )
        assertEquals(UpdateMirrors.PROXY_PREFIXES.size + 1, api.size)

        val atom = UpdateMirrors.ATTEMPT_BASES.map { UpdateMirrors.atomUrl(it) }
        assertEquals(UpdateMirrors.RELEASES_ATOM_URL, atom.first())
        assertEquals(UpdateMirrors.PROXY_PREFIXES[0] + UpdateMirrors.RELEASES_ATOM_URL, atom[1])
    }

    @Test
    fun downloadCandidates_direct_then_proxies() {
        val url = "https://github.com/ahmatjanmahsut/lan-screen-casting/releases/download/android-v1.2.2/app-release.apk"
        val c = UpdateMirrors.downloadCandidates(url)
        assertEquals(UpdateMirrors.PROXY_PREFIXES.size + 1, c.size)
        assertEquals(url, c.first())
        assertEquals(UpdateMirrors.PROXY_PREFIXES[0] + url, c[1])
        assertTrue(UpdateMirrors.downloadCandidates("").isEmpty())
        assertTrue(UpdateMirrors.downloadCandidates("  ").isEmpty())
    }

    @Test
    fun assetUrl_built_from_tag_and_name() {
        assertEquals(
            "https://github.com/ahmatjanmahsut/lan-screen-casting/releases/download/android-v1.2.2/app-release.apk",
            UpdateMirrors.assetUrl("android-v1.2.2", "app-release.apk"),
        )
    }

    @Test
    fun pickAtomTag_skips_nonMatching_entries() {
        val xml = """
            <?xml version="1.0" encoding="UTF-8"?>
            <feed xmlns="http://www.w3.org/2005/Atom">
              <entry>
                <id>tag:github.com,2008:Repository/123456/windows-v1.5.2</id>
                <title>LanScreen Windows 1.5.2</title>
              </entry>
              <entry>
                <id>tag:github.com,2008:Repository/123456/android-v1.2.2</id>
                <title>LanScreen TV 1.2.2</title>
              </entry>
              <entry>
                <id>tag:github.com,2008:Repository/123456/android-v1.2.1</id>
                <title>LanScreen TV 1.2.1</title>
              </entry>
            </feed>
        """.trimIndent()
        assertEquals("android-v1.2.2", UpdateChecker.pickAtomTag(xml, "android-v"))
        assertEquals("windows-v1.5.2", UpdateChecker.pickAtomTag(xml, "windows-v"))
    }

    @Test
    fun pickAtomTag_none_found_or_malformed_returns_null() {
        val xml = """
            <feed>
              <entry><id>tag:github.com,2008:Repository/1/windows-v1.5.2</id></entry>
            </feed>
        """.trimIndent()
        assertNull(UpdateChecker.pickAtomTag(xml, "android-v"))
        assertNull(UpdateChecker.pickAtomTag("<feed><entry><id>broken", "android-v"))
        assertNull(UpdateChecker.pickAtomTag("", "android-v"))
    }
}
