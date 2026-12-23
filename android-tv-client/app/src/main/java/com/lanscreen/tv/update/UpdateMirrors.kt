package com.lanscreen.tv.update

/**
 * GitHub 访问镜像（国内网络无法直连 GitHub 时回退 ghproxy 等代理）。
 *
 * - ghproxy 风格前缀：把原始 GitHub URL 整段接在前缀后
 *   （如 https://gh-proxy.com/https://github.com/.../releases/download/...）。
 * - 检查更新：直连 API → 各代理+API → 直连 releases.atom → 各代理+atom；
 * - 下载 APK：直连 → 各代理+下载直链。
 * - 全部为纯字符串规则，便于 JVM 单测。
 */
object UpdateMirrors {

    const val REPO_RELEASES_API: String =
        "https://api.github.com/repos/ahmatjanmahsut/lan-screen-casting/releases"

    const val GITHUB_REPO: String =
        "https://github.com/ahmatjanmahsut/lan-screen-casting"

    const val RELEASES_ATOM_URL: String = "$GITHUB_REPO/releases.atom"

    /**
     * ghproxy 风格镜像前缀（末尾带 /）。顺序即回退尝试顺序。
     * 说明：gh-proxy.com 同时代理 api.github.com 与 github.com；ghproxy.net 只代理
     * github.com releases 下载（API/atom 返回 403，按失败跳过）。
     */
    val PROXY_PREFIXES: List<String> = listOf(
        "https://gh-proxy.com/",
        "https://ghproxy.net/",
        "https://ghfast.top/",
        "https://github.moeyy.xyz/",
        "https://gh.llkk.cc/",
    )

    /** 各尝试的基址前缀：空串 = 直连，其余为镜像前缀 */
    val ATTEMPT_BASES: List<String> = listOf("") + PROXY_PREFIXES

    fun apiUrl(base: String): String = base + REPO_RELEASES_API

    fun atomUrl(base: String): String = base + RELEASES_ATOM_URL

    /** APK 等 Release 资源的下载直链（tag + 资源文件名） */
    fun assetUrl(tag: String, assetName: String): String =
        "$GITHUB_REPO/releases/download/$tag/$assetName"

    /** 下载候选：原始直链在前，其次各代理+直链（去重、忽略空串） */
    fun downloadCandidates(directUrl: String): List<String> {
        if (directUrl.isBlank()) return emptyList()
        val out = LinkedHashSet<String>()
        out.add(directUrl)
        for (prefix in PROXY_PREFIXES) out.add(prefix + directUrl)
        return out.toList()
    }
}
