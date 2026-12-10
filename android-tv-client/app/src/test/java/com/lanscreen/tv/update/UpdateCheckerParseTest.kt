package com.lanscreen.tv.update

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * UpdateChecker 手写 JSON 提取 JVM 单测：
 * tag_name 提取、assets 内 .apk 的 browser_download_url 提取、
 * /releases 列表里 android-v* 选取、以及边界（缺字段/多 asset/转义/真实 payload）。
 *
 * 边界说明：项目无 JSON 库，UpdateChecker 用最小字符串字面量状态机代替完整 JSON 解析，
 * 只承诺覆盖 GitHub Releases 响应中的目标字段。
 */
class UpdateCheckerParseTest {

    /** 固定样本：模拟 releases/latest 响应骨架（真实响应还有 draft/prerelease/body 等字段） */
    private val fullSample = """
        {
          "url": "https://api.github.com/repos/ahmatjanmahsut/lan-screen-casting/releases/123",
          "tag_name": "android-v1.1.0",
          "name": "LanScreen TV 1.1.0",
          "draft": false,
          "prerelease": false,
          "assets": [
            {
              "name": "LanScreen-1.1.0-source.zip",
              "browser_download_url": "https://github.com/ahmatjanmahsut/lan-screen-casting/archive/refs/tags/android-v1.1.0.zip"
            },
            {
              "name": "app-release.apk",
              "browser_download_url": "https://github.com/ahmatjanmahsut/lan-screen-casting/releases/download/android-v1.1.0/app-release.apk"
            }
          ]
        }
    """.trimIndent()

    // ---- tag_name ----
    @Test
    fun tag_name_extracted() {
        assertEquals("android-v1.1.0", UpdateChecker.extractStringField(fullSample, "tag_name"))
    }

    @Test
    fun tag_name_missing() {
        assertNull(UpdateChecker.extractStringField("""{"url":"x"}""", "tag_name"))
    }

    // ---- apk asset url ----
    @Test
    fun apkUrl_extracted_fromAssets() {
        assertEquals(
            "https://github.com/ahmatjanmahsut/lan-screen-casting/releases/download/android-v1.1.0/app-release.apk",
            UpdateChecker.extractApkDownloadUrl(fullSample),
        )
    }

    @Test
    fun apkUrl_firstApkAssetWins() {
        // 两个 .apk：取第一个
        val json = """
            {"assets":[
              {"name":"a.apk","browser_download_url":"https://x/1.apk"},
              {"name":"b.apk","browser_download_url":"https://x/2.apk"}
            ]}
        """.trimIndent()
        assertEquals("https://x/1.apk", UpdateChecker.extractApkDownloadUrl(json))
    }

    @Test
    fun apkUrl_nonApkAssetsSkipped() {
        // 只有 zip / 没有任何 .apk → 视为无更新来源
        val json = """
            {"assets":[{"name":"src.zip","browser_download_url":"https://x/s.zip"}]}
        """.trimIndent()
        assertNull(UpdateChecker.extractApkDownloadUrl(json))
    }

    @Test
    fun apkUrl_noAssetsField() {
        assertNull(UpdateChecker.extractApkDownloadUrl("""{"tag_name":"android-v1.1.0"}"""))
    }

    // ---- 转义与杂项 ----
    @Test
    fun escapedQuoteInValue() {
        val json = """{"tag_name":"say \"hi\"","assets":[{"name":"a.apk","browser_download_url":"https://x/a.apk"}]}"""
        assertEquals("say \"hi\"", UpdateChecker.extractStringField(json, "tag_name"))
    }

    @Test
    fun whitespaceBetweenKeyAndValue() {
        val json = "{\n  \"tag_name\"  :  \"android-v1.1.0\"\n}"
        assertEquals("android-v1.1.0", UpdateChecker.extractStringField(json, "tag_name"))
    }

    @Test
    fun keySubstringNotMatched() {
        // "tag_name_x" 不能匹配 "tag_name" 的查询（key 全等比较）
        val json = """{"tag_name_x":"no","tag_name":"yes"}"""
        assertEquals("yes", UpdateChecker.extractStringField(json, "tag_name"))
    }

    @Test
    fun apkUrl_insideOtherObjectNotConfused() {
        // browser_download_url 出现在 .apk asset 之前（例如其他对象的）不影响：
        // 算法从 .apk 的 name 对向后找第一个 browser_download_url，遇到下一个 name 停止
        val json = """
            {"assets":[
              {"name":"other.zip","browser_download_url":"https://x/other.zip"},
              {"name":"app.apk","browser_download_url":"https://x/app.apk"}
            ]}
        """.trimIndent()
        assertEquals("https://x/app.apk", UpdateChecker.extractApkDownloadUrl(json))
    }

    // ---- 真实 payload 回归（复核问题 17）：GitHub /releases 页面骨架，
    //      asset 对象含 uploader/label 等字段、browser_download_url 在 name 之后出现，
    //      覆盖"字段顺序依赖"假设；windows release 与 android release 混排。
    private val realShapedReleasesPage = """
        [
          {
            "url": "https://api.github.com/repos/ahmatjanmahsut/lan-screen-casting/releases/1",
            "tag_name": "v0.9.5-preview",
            "name": "LanScreen 0.9.5 preview",
            "draft": false,
            "prerelease": true,
            "assets": [
              {
                "url": "https://api.github.com/repos/ahmatjanmahsut/lan-screen-casting/releases/assets/11",
                "name": "LanScreen-TV-0.9.5.apk",
                "label": null,
                "uploader": {
                  "login": "someone",
                  "type": "User"
                },
                "content_type": "application/vnd.android.package-archive",
                "size": 52428800,
                "digest": "sha256:aaaabbbbcccc",
                "browser_download_url": "https://github.com/ahmatjanmahsut/lan-screen-casting/releases/download/v0.9.5-preview/LanScreen-TV-0.9.5.apk"
              },
              {
                "url": "https://api.github.com/repos/ahmatjanmahsut/lan-screen-casting/releases/assets/12",
                "name": "LanScreen-Windows-0.9.5-setup.exe",
                "label": null,
                "uploader": { "login": "someone", "type": "User" },
                "content_type": "application/octet-stream",
                "size": 104857600,
                "browser_download_url": "https://github.com/ahmatjanmahsut/lan-screen-casting/releases/download/v0.9.5-preview/LanScreen-Windows-0.9.5-setup.exe"
              }
            ]
          },
          {
            "url": "https://api.github.com/repos/ahmatjanmahsut/lan-screen-casting/releases/2",
            "tag_name": "android-v1.0.9",
            "name": "LanScreen TV 1.0.9",
            "draft": false,
            "prerelease": false,
            "assets": [
              {
                "url": "https://api.github.com/repos/ahmatjanmahsut/lan-screen-casting/releases/assets/21",
                "name": "LanScreen-TV-1.0.9-debug.apk",
                "label": null,
                "uploader": { "login": "someone", "type": "User" },
                "content_type": "application/vnd.android.package-archive",
                "size": 49807360,
                "digest": "sha256:dddd",
                "browser_download_url": "https://github.com/ahmatjanmahsut/lan-screen-casting/releases/download/android-v1.0.9/LanScreen-TV-1.0.9-debug.apk"
              },
              {
                "url": "https://api.github.com/repos/ahmatjanmahsut/lan-screen-casting/releases/assets/22",
                "name": "sources.zip",
                "browser_download_url": "https://github.com/ahmatjanmahsut/lan-screen-casting/archive/refs/tags/android-v1.0.9.zip"
              }
            ]
          },
          {
            "url": "https://api.github.com/repos/ahmatjanmahsut/lan-screen-casting/releases/3",
            "tag_name": "windows-v0.9.0",
            "name": "LanScreen Windows 0.9.0",
            "assets": [
              {
                "name": "setup.exe",
                "browser_download_url": "https://github.com/ahmatjanmahsut/lan-screen-casting/releases/download/windows-v0.9.0/setup.exe"
              }
            ]
          }
        ]
    """.trimIndent()

    @Test
    fun realPayload_pickAndroidRelease_whenLatestIsSharedPreview() {
        // /releases 第一页 latest 是 v0.9.5-preview（跨平台共享），
        // pickAndroidRelease 必须跳过它选中 android-v1.0.9
        val seg = UpdateCheckerTestAccess.pickAndroidRelease(realShapedReleasesPage)
        assertNotNull(seg)
        assertTrue(seg!!.contains("\"android-v1.0.9\""))
        // 选取的段落里不能包含别的 release 的 apk（windows/preview 的 asset）
        assertTrue(!seg.contains("setup.exe"))
    }

    @Test
    fun realPayload_apkUrl_fromAndroidSegment() {
        val seg = UpdateCheckerTestAccess.pickAndroidRelease(realShapedReleasesPage)!!
        assertEquals(
            "https://github.com/ahmatjanmahsut/lan-screen-casting/releases/download/android-v1.0.9/LanScreen-TV-1.0.9-debug.apk",
            UpdateChecker.extractApkDownloadUrl(seg),
        )
    }

    @Test
    fun realPayload_parse_endToEnd() {
        val seg = UpdateCheckerTestAccess.pickAndroidRelease(realShapedReleasesPage)!!
        val r = UpdateChecker.parse(seg, "1.0.5")
        assertEquals("1.0.9", r?.version)
        assertEquals("android-v1.0.9", r?.tagName)
        assertEquals(
            "https://github.com/ahmatjanmahsut/lan-screen-casting/releases/download/android-v1.0.9/LanScreen-TV-1.0.9-debug.apk",
            r?.apkUrl,
        )
    }

    @Test
    fun realPayload_windowsOnlyPage_hasNoAndroidRelease() {
        val windowsOnly = """
            [{"tag_name":"windows-v0.9.0","assets":[{"name":"setup.exe","browser_download_url":"https://x/setup.exe"}]}]
        """.trimIndent()
        assertNull(UpdateCheckerTestAccess.pickAndroidRelease(windowsOnly))
    }

    // ---- parse 端到端 ----
    @Test
    fun parse_full() {
        val r = UpdateChecker.parse(fullSample, "1.0.15")
        assertEquals("1.1.0", r?.version)
        assertEquals(
            "https://github.com/ahmatjanmahsut/lan-screen-casting/releases/download/android-v1.1.0/app-release.apk",
            r?.apkUrl,
        )
    }

    @Test
    fun parse_noApkAssetIsNull() {
        // 找不到 .apk asset 视为无更新（需求明确）
        val json = """{"tag_name":"android-v9.9.9","assets":[{"name":"src.zip","browser_download_url":"https://x/s.zip"}]}"""
        assertNull(UpdateChecker.parse(json, "1.0.15"))
    }

    @Test
    fun parse_badTagIsNull() {
        val json = """{"tag_name":"release-2024","assets":[{"name":"a.apk","browser_download_url":"https://x/a.apk"}]}"""
        assertNull(UpdateChecker.parse(json, "1.0.15"))
    }
}
