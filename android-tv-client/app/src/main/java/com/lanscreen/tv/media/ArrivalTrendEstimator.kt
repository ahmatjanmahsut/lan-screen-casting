package com.lanscreen.tv.media

/**
 * 到达延迟趋势估计（trendline，P0-2②）：
 * 对每个视频包记录 (sendTsUs, arrivalUs)，当发包间隔落在 [1ms, 200ms]（过滤静止/跳变）时
 * 计算排队增量 sampleUs = deltaArrivalUs - deltaSendUs（正=到达被拉长/排队累积），
 * 对最近 [windowSize] 个样本做滑动平均；currentTrendDelayMs() 返回 avgUs/1000（有符号）。
 * 纯 Kotlin、线程安全，可 JVM 单测。
 */
class ArrivalTrendEstimator(private val windowSize: Int = 20) {
    private val samples = ArrayDeque<Long>()
    private var sumUs: Long = 0
    private var hasPrev = false
    private var prevSendUs: Long = 0
    private var prevArrivalUs: Long = 0

    /** 喂入一个包（sendTsUs 为展开后的 64 位单调时间戳，arrivalUs 为单调时钟微秒）。 */
    @Synchronized
    fun onPacket(sendTsUs: Long, arrivalUs: Long) {
        if (hasPrev) {
            val deltaSend = sendTsUs - prevSendUs
            val deltaArrival = arrivalUs - prevArrivalUs
            if (deltaSend in MIN_DELTA_SEND_US..MAX_DELTA_SEND_US) {
                var sample = deltaArrival - deltaSend
                // 异常到达间隔（丢包后突发 / 暂停恢复）：夹在 ±200ms，避免单点污染趋势
                sample = sample.coerceIn(-MAX_SAMPLE_US, MAX_SAMPLE_US)
                samples.addLast(sample)
                sumUs += sample
                while (samples.size > windowSize) {
                    sumUs -= samples.removeFirst()
                }
            }
        }
        prevSendUs = sendTsUs
        prevArrivalUs = arrivalUs
        hasPrev = true
    }

    /** 当前到达延迟趋势（ms）：正数=拥塞排队延迟上升，负数=追帧排空。 */
    @Synchronized
    fun currentTrendDelayMs(): Int {
        if (samples.isEmpty()) return 0
        val avg = sumUs / samples.size
        return (avg / 1000L).toInt()
    }

    @Synchronized
    fun reset() {
        samples.clear()
        sumUs = 0
        hasPrev = false
        prevSendUs = 0
        prevArrivalUs = 0
    }

    companion object {
        const val MIN_DELTA_SEND_US = 1_000L
        const val MAX_DELTA_SEND_US = 200_000L
        private const val MAX_SAMPLE_US = 200_000L
    }
}
