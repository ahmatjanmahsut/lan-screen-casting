package com.lanscreen.tv.media

import java.util.concurrent.ConcurrentHashMap

/**
 * 帧组装器（A09）：分片 → 完整帧。
 * - 64 帧重排窗口；frameId 单调
 * - 全部分片到齐 → 回调 onFrameComplete
 * - 缺片超时（60ms 基准）→ 回调 onFrameTimeout（触发 NACK）
 * - RETRANSMIT 分片只补进仍在窗口内且缺片的帧
 */
class FrameAssembler(private val fragSize: Int, private val callback: Callback) {

    companion object {
        private const val MAX_FRAMES = 64                    // 重排窗口
        private const val FRAME_TIMEOUT_MS = 60L             // 基准帧超时
        private const val FRAME_TIMEOUT_MIN_MS = 40L
        private const val FRAME_TIMEOUT_MAX_MS = 100L
    }

    interface Callback {
        fun onFrameComplete(frameId: Int, data: ByteArray, keyframe: Boolean, config: Boolean, sendTsUs: Long)
        fun onFrameTimeout(frameId: Int, fragCount: Int, missingFrags: IntArray)

        /**
         * 关键帧缺片超时（黑屏根治）：onFrameTimeout 之后补充回调，携带该帧 keyframe 标志
         * （缺片帧可能是关键帧——丢一帧 IDR 就要等下一个 GOP）。仅缺片帧是关键帧时触发。
         */
        fun onKeyframeFrameTimeout(frameId: Int, fragCount: Int, missingFrags: IntArray) {}
        fun onDuplicateFragment()
    }

    /** 组帧中的帧 */
    private class PendingFrame(
        val frameId: Int, val fragCount: Int, val keyframe: Boolean, val config: Boolean, val sendTsUs: Long,
    ) {
        val frags = arrayOfNulls<ByteArray>(fragCount)
        val received = BooleanArray(fragCount)
        var receivedCount = 0
        val createdAt = System.currentTimeMillis()
    }

    private val pending = LinkedHashMap<Int, PendingFrame>()
    private var highestFrameId = -1
    @Volatile private var timeoutMs = FRAME_TIMEOUT_MS

    /** 帧超时自适应：丢包率升高时放宽到 100ms */
    fun setAdaptiveTimeout(lostPermille: Int) {
        timeoutMs = when {
            lostPermille > 50 -> FRAME_TIMEOUT_MAX_MS
            lostPermille > 20 -> FRAME_TIMEOUT_MS
            else -> FRAME_TIMEOUT_MIN_MS
        }
    }

    @Synchronized
    fun offer(frameId: Int, fragIndex: Int, fragCount: Int, payload: ByteArray,
              keyframe: Boolean, config: Boolean, marker: Boolean, sendTsUs: Long) {
        if (fragCount < 1 || fragIndex < 0 || fragIndex >= fragCount) return
        // 窗口外旧帧丢弃
        if (highestFrameId >= 0 && frameId < highestFrameId - MAX_FRAMES) return
        val existing = pending[frameId]
        // 同一 frameId 的 fragCount 前后不一致 → 视为畸形帧（与 C++ 行为一致）
        if (existing != null && existing.fragCount != fragCount) return
        val frame = existing ?: run {
            if (pending.size >= MAX_FRAMES) {
                // 踢掉最老的一帧（缺片丢帧策略）
                val oldest = pending.keys.firstOrNull()
                oldest?.let {
                    val f = pending.remove(it)
                    if (f != null) {
                        val missing = f.received.indices.filter { i -> !f.received[i] }
                        callback.onFrameTimeout(f.frameId, f.fragCount, missing.toIntArray())
                        if (f.keyframe) callback.onKeyframeFrameTimeout(f.frameId, f.fragCount, missing.toIntArray())
                    }
                }
            }
            PendingFrame(frameId, fragCount, keyframe, config, sendTsUs).also { pending[frameId] = it }
        }
        if (frame.received[fragIndex]) return   // 重复分片
        frame.frags[fragIndex] = payload
        frame.received[fragIndex] = true
        frame.receivedCount++
        if (frameId > highestFrameId) highestFrameId = frameId

        if (frame.receivedCount == frame.fragCount) {
            // 组帧完成
            val total = frame.frags.sumOf { it?.size ?: 0 }
            val out = ByteArray(total)
            var pos = 0
            for (f in frame.frags) {
                val b = f ?: continue
                System.arraycopy(b, 0, out, pos, b.size)
                pos += b.size
            }
            pending.remove(frameId)
            callback.onFrameComplete(frameId, out, frame.keyframe, frame.config, frame.sendTsUs)
        }
    }

    /** RETRANSMIT 分片：只接受仍缺片的帧 */
    @Synchronized
    fun offerIfMissing(frameId: Int, fragIndex: Int, fragCount: Int, payload: ByteArray,
                       keyframe: Boolean, config: Boolean, marker: Boolean, sendTsUs: Long): Boolean {
        val frame = pending[frameId] ?: return false
        // 用新包 fragIndex 索引按原始 fragCount 分配的数组前先做边界校验（防 AIOOBE）
        if (frame.fragCount != fragCount || fragIndex < 0 || fragIndex >= frame.fragCount) return false
        if (frame.received[fragIndex]) {
            callback.onDuplicateFragment()
            return false
        }
        return true
    }

    /** 周期调用（每 10ms）：触发缺片帧的 NACK 超时 */
    private class TimedOutFrame(val frameId: Int, val fragCount: Int, val missing: IntArray, val keyframe: Boolean)

    @Synchronized
    fun checkTimeouts() {
        val now = System.currentTimeMillis()
        val it = pending.entries.iterator()
        val timeouts = mutableListOf<TimedOutFrame>()
        while (it.hasNext()) {
            val (frameId, frame) = it.next()
            if (now - frame.createdAt > timeoutMs) {
                val missing = frame.received.indices.filter { i -> !frame.received[i] }
                it.remove()
                timeouts.add(TimedOutFrame(frameId, frame.fragCount, missing.toIntArray(), frame.keyframe))
            }
        }
        for (f in timeouts) {
            callback.onFrameTimeout(f.frameId, f.fragCount, f.missing)
            // 关键帧缺片：紧随常规 NACK 超时回调（携带 frameId，供按帧限流的关键帧请求）
            if (f.keyframe) callback.onKeyframeFrameTimeout(f.frameId, f.fragCount, f.missing)
        }
    }

    /** 关键帧缺片时立即丢帧并请求新 IDR（由解码器侧调用） */
    @Synchronized
    fun dropFrame(frameId: Int) {
        pending.remove(frameId)
    }

    @Synchronized
    fun pendingCount(): Int = pending.size
}
