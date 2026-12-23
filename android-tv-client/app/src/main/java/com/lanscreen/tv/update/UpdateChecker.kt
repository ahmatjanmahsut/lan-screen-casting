package com.lanscreen.tv.update

import android.util.Log
import java.io.IOException
import java.net.HttpURLConnection
import java.net.URL

/**
 * 在线更新检查（GitHub Releases API）。
 *
 * 设计约束（v1 无第三方依赖）：
 * - 网络层用 JDK 自带 HttpURLConnection；
 * - 项目没有 JSON 库也不引第三方，JSON 提取走"逐字符状态机扫字符串字面量"的最小解析
 *   （思路同 app/src/test/proto/TestJson.kt），只提取两个已知字段：
 *   顶层 "tag_name"（字符串）与 assets 数组内 name 以 ".apk" 结尾对象里的
 *   "browser_download_url"（字符串）。
 *
 * 边界说明（手写解析的取舍，见 UpdateCheckerParseTest）：
 * - 只识别 JSON 字符串字面量（含 \" \\ \/ \uXXXX 等转义），不构造完整语法树；
 *   GitHub Releases 响应里 tag_name / browser_download_url 均为不含换行的普通字符串，足够覆盖。
 * - 不做 schema 校验：字段缺失/截断返回 null，调用方按"无更新"处理，不弹错误。
 *
 * 版本比较：tag_name 形如 "android-vX.Y.Z"，与当前版本做三段数字比较；
 * 解析不出版本号或找不到 .apk asset 一律视为无更新。
 */
object UpdateChecker {

    private const val TAG = "UpdateChecker"

    /**
     * GitHub Releases 列表端点。
     * 注意不能用 releases/latest：本仓库同时发布 windows-v*（windows-ci.yml），
     * latest 是跨平台共享的，Windows release 更新时 tag_name 会是 windows-vX.Y.Z，
     * Android 端会被误判为"无更新"。因此拉 /releases 列表（每页 30 条），
     * 取其中最新的 android-v* release；首页没有（理论上极少：30 条历史都没有 android-v*）
     * 再翻下一页（Link rel=next，上限 3 页防死循环）。
     */
    const val RELEASES_LIST_URL: String =
        "https://api.github.com/repos/ahmatjanmahsut/lan-screen-casting/releases"

    /** 版本段最大位数（防段溢出：超过按无法比较处理，而不是 NumberFormatException） */
    const val MAX_SEGMENT_DIGITS = 9

    /** /releases 单页条数（GitHub 默认 30）+ 最多取几页 */
    private const val PER_PAGE_PARAM = "?per_page=30"
    private const val MAX_PAGES = 3

    /** 单候选（直连或某个镜像）的连接/读取超时：失败要尽快换下一个 */
    private const val CONNECT_TIMEOUT_MS = 6_000
    private const val READ_TIMEOUT_MS = 6_000

    /** 一轮检查总预算：多候选（直连 + 代理 + atom 回退）累计超时即放弃 */
    private const val TOTAL_BUDGET_MS = 30_000

    /** 检查结果三态：调用方据此区分「有更新」「无更新」「检查失败」（失败要提示稍后再试） */
    sealed class CheckOutcome {
        /** 有更新：全部字段非空 */
        data class Available(
            /** 远端版本号（已从 tag 剥离 android-v 前缀），如 "1.1.0" */
            val version: String,
            /** 原始 tag_name，如 "android-v1.1.0"（日志/展示用） */
            val tagName: String,
            /** assets 里 name 以 .apk 结尾对象的 browser_download_url */
            val apkUrl: String,
        ) : CheckOutcome()

        /** 无更新（远端 ≤ 当前或没有 android-v release） */
        object UpToDate : CheckOutcome()

        /** 检查失败：无网 / GitHub 不可达 / 解析异常（静默检查只吞日志） */
        data class Failed(val reason: String) : CheckOutcome()
    }

    /**
     * 一次成功解析的匹配结果（parse 的返回值；check 再包成 CheckOutcome）。
     * 注意命名为 ReleaseMatch 而非 Result：裸 Result 会与 kotlin.Result<T> 混淆。
     */
    data class ReleaseMatch(
        /** 远端版本号（已从 tag 剥离 android-v 前缀），如 "1.1.0" */
        val version: String,
        /** 原始 tag_name，如 "android-v1.1.0"（日志/展示用） */
        val tagName: String,
        /** assets 里 name 以 .apk 结尾对象的 browser_download_url */
        val apkUrl: String,
    )

    /**
     * 检查更新。必须在子线程调用（同步网络 IO）。
     * 网络与解析全部包进 try：任何异常都不外泄（调用方协程里没有兜底 catch）。
     *
     * 回退顺序（国内网络无法直连 GitHub）：
     * 1) GitHub API：直连 → 各 ghproxy 代理前缀 + API；
     * 2) releases.atom：直连 → 各 ghproxy 代理前缀 + atom（API 均不可达时兜底，
     *    只取最新 tag 并按约定拼 APK 直链：releases/download/<tag>/app-release.apk）。
     */
    fun check(currentVersion: String): CheckOutcome {
        val startedAt = System.currentTimeMillis()
        var lastError: Exception? = null
        // 1) GitHub API（直连 + 代理）
        for (base in UpdateMirrors.ATTEMPT_BASES) {
            if (System.currentTimeMillis() - startedAt > TOTAL_BUDGET_MS) break
            try {
                val json = findAndroidReleaseJson(base)
                parse(json, currentVersion)?.let {
                    return CheckOutcome.Available(it.version, it.tagName, it.apkUrl)
                } ?: return CheckOutcome.UpToDate
            } catch (t: Exception) {
                lastError = t
                Log.w(TAG, "检查更新 API 失败（base=${base.ifEmpty { "direct" }}）: " +
                    "${t.javaClass.simpleName}: ${t.message}")
            }
        }
        // 2) releases.atom 回退（直连 + 代理）
        for (base in UpdateMirrors.ATTEMPT_BASES) {
            if (System.currentTimeMillis() - startedAt > TOTAL_BUDGET_MS) break
            try {
                val xml = fetchText(UpdateMirrors.atomUrl(base))
                val tag = pickAtomTag(xml, "android-v") ?: return CheckOutcome.UpToDate
                val version = tagToVersion(tag) ?: return CheckOutcome.UpToDate
                val cmp = compareVersions(version, currentVersion) ?: return CheckOutcome.UpToDate
                if (cmp <= 0) return CheckOutcome.UpToDate
                return CheckOutcome.Available(
                    version = version,
                    tagName = tag,
                    apkUrl = UpdateMirrors.assetUrl(tag, "app-release.apk"),
                )
            } catch (t: Exception) {
                lastError = t
                Log.w(TAG, "检查更新 atom 失败（base=${base.ifEmpty { "direct" }}）: " +
                    "${t.javaClass.simpleName}: ${t.message}")
            }
        }
        return CheckOutcome.Failed(
            lastError?.message ?: "直连 GitHub 与镜像均不可用（可检查网络后重试）",
        )
    }

    /**
     * GET /releases 列表，找出第一个 tag 以 "android-v" 开头的 release 的原始 JSON 文本
     * （按 GitHub 返回顺序，即最新优先；首页没有则按 Link rel=next 翻页，上限 MAX_PAGES）。
     * base 为空串表示直连；非空为代理前缀（如 https://gh-proxy.com/）。
     * 找不到 / 网络失败 / 超时抛异常，由 [check] 收敛为 Failed/继续下一候选。
     */
    @Throws(IOException::class)
    private fun findAndroidReleaseJson(base: String): String {
        var url = UpdateMirrors.apiUrl(base) + PER_PAGE_PARAM
        // repeat 是 lambda 不是循环体，不能用 break —— 用 for 循环
        for (page in 0 until MAX_PAGES) {
            val (body, next) = fetchWithLinkHeader(url)
            val seg = pickAndroidRelease(body)
            if (seg != null) return seg
            if (next == null) break
            // 代理返回的 Link 仍是 api.github.com 绝对地址：继续套用当前前缀
            url = if (next.startsWith("https://") || next.startsWith("http://")) {
                base + next
            } else {
                URL(URL(url), next).toString()
            }
        }
        throw IOException("no android-v* release found")
    }

    /** GET 纯文本（releases.atom 用）；非 200 / IO 异常抛出，由 [check] 换下一候选 */
    @Throws(IOException::class)
    private fun fetchText(url: String): String {
        val conn = (URL(url).openConnection() as HttpURLConnection).apply {
            requestMethod = "GET"
            connectTimeout = CONNECT_TIMEOUT_MS
            readTimeout = READ_TIMEOUT_MS
            instanceFollowRedirects = true
            setRequestProperty("User-Agent", "LanScreen-TV")
            setRequestProperty("Accept", "application/atom+xml")
        }
        try {
            val code = conn.responseCode
            if (code != HttpURLConnection.HTTP_OK) throw IOException("HTTP $code")
            return conn.inputStream.use { it.readBytes().toString(Charsets.UTF_8) }
        } finally {
            conn.disconnect()
        }
    }

    /**
     * 从 GitHub releases.atom 中取第一个以 [prefix] 开头的 release tag。
     * entry id 形如 `tag:github.com,2008:Repository/<repoId>/<tag>`（最新 entry 在前）。
     */
    fun pickAtomTag(xml: String, prefix: String): String? {
        var pos = 0
        while (true) {
            val entryStart = xml.indexOf("<entry", pos)
            if (entryStart < 0) return null
            val entryEnd = xml.indexOf("</entry>", entryStart)
            if (entryEnd < 0) return null
            pos = entryEnd + "</entry>".length
            val entry = xml.substring(entryStart, entryEnd)
            val idStart = entry.indexOf("<id>")
            if (idStart < 0) continue
            val idEnd = entry.indexOf("</id>", idStart)
            if (idEnd < 0) continue
            val id = entry.substring(idStart + 4, idEnd).trim()
            val slash = id.lastIndexOf('/')
            if (slash < 0) continue
            val tag = id.substring(slash + 1)
            if (tag.startsWith(prefix)) return tag
        }
    }

    /** 在一页 /releases JSON 里按顺序找第一个 "tag_name":"android-v..." 的 release 对象 */
    internal fun pickAndroidRelease(pageJson: String): String? {
        val literals = scanStringLiterals(pageJson)
        var i = 0
        while (i < literals.size - 1) {
            val k = literals[i]
            val v = literals[i + 1]
            if (k.value == "tag_name" && v.value.startsWith("android-v") &&
                isColonSeparated(pageJson, k.endInclusive, v.start)
            ) {
                // 定位该 release 对象文本：从 tag_name 所在 "{" 到其配对 "}" 的粗提取——
                // 简化：release JSON 直接整页喂给 extractApkDownloadUrl 也能命中
                //（列表里第一个 android-v 的 apk asset 就是目标），无需切对象。
                // 但为避免误取后续 release 的 apk，这里截取 tag_name 位置到下一个
                // "tag_name"（下一个 release）之间的文本段。
                val nextTag = pageJson.indexOf("\"tag_name\"", v.endInclusive)
                val segEnd = if (nextTag < 0) pageJson.length else nextTag
                return pageJson.substring(k.start, segEnd)
            }
            i++
        }
        return null
    }

    /**
     * GET [url]，返回 (响应体, Link 头里的 rel=next URL 或 null)。
     * 非 200 / IO 异常抛出，由 [check] 转为 null。
     */
    @Throws(IOException::class)
    private fun fetchWithLinkHeader(url: String): Pair<String, String?> {
        val conn = (URL(url).openConnection() as HttpURLConnection).apply {
            requestMethod = "GET"
            connectTimeout = CONNECT_TIMEOUT_MS
            readTimeout = READ_TIMEOUT_MS
            // GitHub API 规范：Accept 固定响应格式；User-Agent 必填，缺失会被 403
            setRequestProperty("Accept", "application/vnd.github+json")
            setRequestProperty("User-Agent", "LanScreen-TV")
        }
        try {
            val code = conn.responseCode
            if (code != HttpURLConnection.HTTP_OK) throw IOException("HTTP $code")
            val next = conn.getHeaderField("Link")?.let { parseRelNext(it) }
            val body = conn.inputStream.use { it.readBytes().toString(Charsets.UTF_8) }
            return body to next
        } finally {
            conn.disconnect()
        }
    }

    /** 解析 GitHub Link 头（形如 <url>; rel="next", <url>; rel="last"）取 rel=next */
    private fun parseRelNext(link: String): String? {
        for (part in link.split(",")) {
            val lt = part.indexOf('<')
            val gt = part.indexOf('>')
            if (lt < 0 || gt <= lt) continue
            val u = part.substring(lt + 1, gt)
            if (part.substring(gt).contains("rel=\"next\"")) return u
        }
        return null
    }

    /**
     * 纯函数解析（可 JVM 单测）：从 release JSON 提 tag_name 与 apk 下载地址并比较版本。
     * 任何一步拿不到、或远端版本不高于当前版本，都返回 null（视为无更新）。
     */
    fun parse(json: String, currentVersion: String): ReleaseMatch? {
        val tagName = extractStringField(json, "tag_name") ?: return null
        val apkUrl = extractApkDownloadUrl(json) ?: return null
        val remote = tagToVersion(tagName) ?: return null
        // 只在远端 > 当前时提示；相等/更旧/无法比较都不提示
        val cmp = compareVersions(remote, currentVersion) ?: return null
        return if (cmp > 0)
            ReleaseMatch(version = remote, tagName = tagName, apkUrl = apkUrl)
        else null
    }

    /** "android-v1.2.3" / "v1.2.3" / "1.2.3" → "1.2.3"；格式不符返回 null */
    fun tagToVersion(tag: String): String? {
        val t = tag.trim()
        val stripped = when {
            t.startsWith("android-v") -> t.removePrefix("android-v")
            t.startsWith("v") -> t.removePrefix("v")
            else -> t
        }
        return if (isNumericVersion(stripped)) stripped else null
    }

    /**
     * 三段数字版本比较（x.y.z）：新 > 旧 返回正数，相等 0，旧 < 新返回负数。
     * 段数不同按较短的补 0 再比（"1.2" 与 "1.2.0" 相等）。
     * 返回 null = 无法比较（任一侧含非数字段/空段，或某段超过 [MAX_SEGMENT_DIGITS] 位
     * —— 超长段不进 toInt，避免溢出 NumberFormatException）。
     */
    fun compareVersions(a: String, b: String): Int? {
        val pa = a.split('.')
        val pb = b.split('.')
        val n = maxOf(pa.size, pb.size)
        var diff = 0
        for (i in 0 until n) {
            val va = pa.getOrNull(i)?.trim() ?: "0"
            val vb = pb.getOrNull(i)?.trim() ?: "0"
            if (va.isEmpty() || vb.isEmpty()) return null
            if (va.length > MAX_SEGMENT_DIGITS || vb.length > MAX_SEGMENT_DIGITS) return null
            if (va.any { !it.isDigit() } || vb.any { !it.isDigit() }) return null
            val d = va.toInt().compareTo(vb.toInt())
            if (diff == 0 && d != 0) diff = d
        }
        return diff
    }

    /** 全数字点分版本（1..4 段、每段 ≤ [MAX_SEGMENT_DIGITS] 位），用于 tagToVersion 收口 */
    private fun isNumericVersion(s: String): Boolean {
        if (s.isEmpty()) return false
        val parts = s.split('.')
        if (parts.size !in 1..4) return false
        return parts.all { p ->
            p.isNotEmpty() && p.length <= MAX_SEGMENT_DIGITS && p.all { it.isDigit() }
        }
    }

    // ------------------------- 最小 JSON 字符串提取 -------------------------

    /**
     * 取 JSON 文本中 `"key": "value"` 形态的字符串字段值（key 与 value 必须紧邻，中间仅空白+冒号）。
     * 实现：逐字符扫出全部 "..." 字面量（跳过转义）成对检查。
     *
     * 层级说明：GitHub release JSON 里 "tag_name" 只在顶层出现一次，assets 内对象没有
     * 同名字段，因此不需要区分对象层级。
     */
    fun extractStringField(json: String, key: String): String? {
        val literals = scanStringLiterals(json)
        var i = 0
        while (i < literals.size - 1) {
            val k = literals[i]
            val v = literals[i + 1]
            if (k.value == key && isColonSeparated(json, k.endInclusive, v.start)) return v.value
            i++
        }
        return null
    }

    /**
     * 从 assets 数组取第一个 name 以 ".apk" 结尾对象的 browser_download_url。
     * 策略：定位 `"name": "<x>.apk"` 对，在其后同对象范围内找第一个
     * `"browser_download_url": "..."` 对（遇到下一个 "name" 视为进入下一 asset，停止）。
     * GitHub asset JSON 中 browser_download_url 位于同一对象内且在 name 之后。
     */
    fun extractApkDownloadUrl(json: String): String? {
        val literals = scanStringLiterals(json)
        var i = 0
        while (i < literals.size - 1) {
            val nameKey = literals[i]
            val nameVal = literals[i + 1]
            val isApkName = nameKey.value == "name" &&
                nameVal.value.endsWith(".apk", ignoreCase = true) &&
                isColonSeparated(json, nameKey.endInclusive, nameVal.start)
            if (isApkName) {
                var j = i + 2
                while (j < literals.size - 1) {
                    val k2 = literals[j]
                    val v2 = literals[j + 1]
                    if (k2.value == "name" && isColonSeparated(json, k2.endInclusive, v2.start)) break
                    if (k2.value == "browser_download_url" &&
                        isColonSeparated(json, k2.endInclusive, v2.start)
                    ) {
                        return v2.value
                    }
                    j++
                }
            }
            i++
        }
        return null
    }

    /** 检查 json 的 [from, to) 区间去掉空白后是否恰为 ":"（key/value 相邻判据） */
    private fun isColonSeparated(json: String, from: Int, to: Int): Boolean {
        var s = from
        var e = to
        while (s < e && json[s].isWhitespace()) s++
        while (e > s && json[e - 1].isWhitespace()) e--
        return e - s == 1 && json[s] == ':'
    }

    /** 一个字符串字面量在原文中的位置与解码后的值；endInclusive 是"结束引号下标+1" */
    internal data class Literal(val start: Int, val endInclusive: Int, val value: String)

    /** 扫出 JSON 里全部字符串字面量（跳过 \" 等转义，值按 JSON 转义规则解码） */
    internal fun scanStringLiterals(json: String): List<Literal> {
        val out = ArrayList<Literal>()
        var i = 0
        val n = json.length
        while (i < n) {
            if (json[i] != '"') { i++; continue }
            val start = i
            i++
            val sb = StringBuilder()
            var closed = false
            while (i < n) {
                val c = json[i]
                if (c == '\\') {
                    if (i + 1 >= n) return out // 截断转义：保留已扫出的字面量
                    when (val e = json[i + 1]) {
                        '"' -> sb.append('"')
                        '\\' -> sb.append('\\')
                        '/' -> sb.append('/')
                        'b' -> sb.append('\b')
                        'f' -> sb.append('\u000C')
                        'n' -> sb.append('\n')
                        'r' -> sb.append('\r')
                        't' -> sb.append('\t')
                        'u' -> {
                            if (i + 5 >= n) return out
                            val hex = json.substring(i + 2, i + 6).toIntOrNull(16)
                            if (hex == null) return out // 非法 \u：保守截断
                            sb.append(hex.toChar())
                            i += 4 // 外层统一 +2，这里多消耗 4
                        }
                        else -> sb.append(e) // 保守：未知转义原样保留
                    }
                    i += 2
                } else if (c == '"') {
                    i++
                    closed = true
                    break
                } else {
                    sb.append(c)
                    i++
                }
            }
            if (closed) out.add(Literal(start, i, sb.toString()))
        }
        return out
    }
}
