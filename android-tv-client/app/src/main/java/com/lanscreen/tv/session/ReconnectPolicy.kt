package com.lanscreen.tv.session

import kotlin.math.min
import kotlin.random.Random

/**
 * 重连退避策略（A07）：0.5/1/2/4/8/10s ± 20% 抖动。
 * 网络恢复回调可立即重试（跳过当前退避）。
 */
class ReconnectPolicy(
    private val backoffs: LongArray = longArrayOf(500, 1000, 2000, 4000, 8000, 10_000),
) {
    private var attempt = 0

    /** 下一次重连等待时间（ms，含抖动） */
    fun nextDelayMs(): Long {
        val base = backoffs[min(attempt, backoffs.size - 1).toInt()]
        attempt++
        val jitter = (base * 0.2 * (Random.nextDouble() * 2 - 1)).toLong()
        return (base + jitter).coerceAtLeast(100)
    }

    /** 重置（连接成功后） */
    fun reset() { attempt = 0 }

    val attempts: Int get() = attempt
}
