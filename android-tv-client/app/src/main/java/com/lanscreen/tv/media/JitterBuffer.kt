package com.lanscreen.tv.media

import com.lanscreen.tv.proto.MediaCodec
import com.lanscreen.tv.proto.Protocol

/**
 * 抖动缓冲（A09）：
 * - 初始 1 帧（16.7ms @60fps）
 * - 首帧迟到/解码 >12ms 升 2 帧
 * - DEGRADED 最多 3 帧（50ms）
 * 帧按 sendTsUs 排序后顺序交付解码器。
 */
class JitterBuffer {

    companion object {
        private const val MAX_FRAMES = 3
        private const val FRAME_US_60FPS = 16_700L
    }

    /** 缓冲深度（1/2/3 帧） */
    @Volatile var targetDepth: Int = 1
        private set

    private val queue = ArrayDeque<VideoFrame>()

    data class VideoFrame(
        val frameId: Int, val data: ByteArray, val keyframe: Boolean,
        val sendTsUs: Long, val arrivalUs: Long,
    )

    /** 解码耗时反馈：>12ms 升 2 帧缓冲 */
    fun onDecodeTime(decodeMs: Int, firstFrameLate: Boolean) {
        targetDepth = if (decodeMs > 12 || firstFrameLate) 2 else 1
    }

    /** 进入 DEGRADED：放宽到 3 帧 */
    fun onDegraded(degraded: Boolean) {
        targetDepth = if (degraded) 3 else 1
    }

    /** 入帧（FrameAssembler 完成 → 抖动缓冲 → 解码器） */
    @Synchronized
    fun push(frame: VideoFrame) {
        // 按序插入（sendTs 升序）
        var inserted = false
        for (i in queue.indices.reversed()) {
            if (queue[i].sendTsUs <= frame.sendTsUs) {
                queue.add(i + 1, frame)
                inserted = true
                break
            }
        }
        if (!inserted) queue.addFirst(frame)
        // 上限保护：超 MAX_FRAMES 丢最旧
        while (queue.size > MAX_FRAMES) queue.removeFirst()
    }

    /** 取帧：缓冲深度达到 targetDepth 才出帧（关键帧/超时例外） */
    @Synchronized
    fun poll(): VideoFrame? {
        if (queue.isEmpty()) return null
        val depth = targetDepth.coerceIn(1, MAX_FRAMES)
        // 深度达标即出帧（targetDepth=1 时即时放行，这是低延迟档的预期行为）
        if (queue.size >= depth) return queue.removeFirst()
        // 关键帧是独立可解码起点：队首为关键帧时立即放行
        if (queue.first().keyframe) return queue.removeFirst()
        // 长时间无新帧也放行（防卡死）
        val head = queue.first()
        if (System.nanoTime() / 1000 - head.arrivalUs > 100_000) {
            return queue.removeFirst()
        }
        return null
    }

    @Synchronized
    fun depth(): Int = targetDepth

    @Synchronized
    fun size(): Int = queue.size
    @Synchronized
    fun clear() = queue.clear()
}
