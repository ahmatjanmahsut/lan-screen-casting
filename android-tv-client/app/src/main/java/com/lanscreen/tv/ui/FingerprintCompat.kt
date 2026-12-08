package com.lanscreen.tv.ui

import com.lanscreen.tv.proto.Crypto

/**
 * 指纹格式统一入口（§6.13）：
 * 协议 fp = SHA-256(identity_pub) 64 位小写 hex。
 * FP-FULL：8 组×8 位、`-` 连接（配对页/诊断）；FP-COMPACT：前 16 位、4 组×4（列表/日志）。
 * 禁止 2 字符分组、禁止大写。
 */
object FingerprintCompat {

    /** FP-FULL 排版（8 组×8，固定 2 行、每行 ≤4 组） */
    fun full(hex: String): String = FingerprintFormat.full(hex)

    /** FP-COMPACT 排版（前 16 位、4 组×4，19 字符） */
    fun compact(hex: String): String = FingerprintFormat.compact(hex)

    /** 机器断言：COMPACT 必须是 FULL 的前缀 */
    fun compactIsPrefixOfFull(full: String, compact: String): Boolean =
        FingerprintFormat.compactIsPrefixOfFull(full, compact)

    /** 32B 指纹 → FP-FULL 字符串 */
    fun fullOf(fp: ByteArray): String = full(Crypto.toHex(fp))

    /** 32B 指纹 → FP-COMPACT 字符串 */
    fun compactOf(fp: ByteArray): String = compact(Crypto.toHex(fp))
}
