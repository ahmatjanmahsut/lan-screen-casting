package com.lanscreen.tv.media

/**
 * 音频重排缓冲（纯 Kotlin，可单测）：对应「收到即播」的最简重排窗口。
 *
 * - 按 frameId 升序交付（相邻乱序时短暂等待 20ms 或缺口感）；
 * - 迟到/重复帧丢弃（frameId ≤ 已释放）；
 * - 队列上限（默认 16 帧 ≈ 320ms）溢出丢最旧；
 * - 首帧立即放行，不增加固定播放延迟。
 */
class AudioJitterBuffer(
    private val maxFrames: Int = 16,
    private val maxWaitMs: Long = 20L,
) {
    data class Frame(val frameId: Int, val data: ByteArray, val arrivalMs: Long)

    private val queue = ArrayDeque<Frame>()
    private var lastReleasedFrameId: Int = -1
    private var started = false

    /** 入队；返回是否接受（迟到/重复返回 false）。 */
    @Synchronized
    fun push(frameId: Int, data: ByteArray, nowMs: Long): Boolean {
        if (started && frameId <= lastReleasedFrameId) return false
        if (queue.any { it.frameId == frameId }) return false
        var idx = queue.size
        while (idx > 0 && queue[idx - 1].frameId > frameId) idx--
        queue.add(idx, Frame(frameId, data, nowMs))
        while (queue.size > maxFrames) {
            val dropped = queue.removeFirst()
            if (!started || dropped.frameId > lastReleasedFrameId) {
                lastReleasedFrameId = dropped.frameId
            }
            started = true
        }
        return true
    }

    /** 取下一帧：首帧立即返回；出现空洞时等 20ms 或等后续帧到达（说明前驱丢失）后按序放行。 */
    @Synchronized
    fun poll(nowMs: Long): Frame? {
        val head = queue.firstOrNull() ?: return null
        if (started && head.frameId > lastReleasedFrameId + 1 && queue.size < 2 &&
            nowMs - head.arrivalMs < maxWaitMs
        ) {
            return null
        }
        queue.removeFirst()
        lastReleasedFrameId = head.frameId
        started = true
        return head
    }

    @Synchronized
    fun size(): Int = queue.size

    @Synchronized
    fun clear() {
        queue.clear()
        lastReleasedFrameId = -1
        started = false
    }
}
