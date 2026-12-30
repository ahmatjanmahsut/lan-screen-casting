package com.lanscreen.tv.media

/**
 * 32 位 sendTsUs → 会话内单调 64 位微秒时间戳展开（协议 V2 §4，回绕安全）。
 *
 * 规则（与 vectors/v2/timestamp_wrap.json 一致）：
 * - 第一个值原样输出（epochHigh = 0）；
 * - 后续值向前跨过 32 位回绕点（无符号差 > 0x80000000）时 epochHigh += 0x100000000L；
 * - 同值/小步回退（乱序包）不推进 epoch，映射到当前 epoch 内正确的绝对时间。
 *
 * 纯 Kotlin、线程安全，可 JVM 单测。
 */
class TimestampUnwrapper {
    private var initialized = false
    private var prev32: Long = 0
    private var epochHigh: Long = 0

    @Synchronized
    fun unwrap(v32: Int): Long {
        val u = v32.toLong() and 0xFFFFFFFFL
        if (!initialized) {
            initialized = true
            prev32 = u
            epochHigh = 0
            return u
        }
        // 规范规则：v < prev 且无符号差 > 0x80000000 → 跨回绕，epoch += 2^32；输出 epoch + v
        if (u < prev32 && (prev32 - u) > 0x80000000L) {
            epochHigh += 0x100000000L
        }
        prev32 = u
        return epochHigh + u
    }

    @Synchronized
    fun reset() {
        initialized = false
        prev32 = 0
        epochHigh = 0
    }
}
