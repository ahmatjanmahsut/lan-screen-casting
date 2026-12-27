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
        /**
         * 大帧超时下限（真机根因，1.1.2 日志）：
         * 1080p60 H.265 关键帧约 300-400 分片（≥ 348KB），PC 端 token bucket 按码率摊开发送
         * （16Mbps ≈ 1400 包/秒），单帧传完需 250-350ms；而统一超时上限只有 100ms →
         * 每个关键帧都"必然超时"，组帧器在分片还没发完时就把它判死并触发 KEYFRAME_REQ，
         * 形成 IDR 风暴（关键帧永远缺 150+ 片，黑屏）。
         * 超时改为按分片数自适应：大帧给足接收时间，小帧保持低延迟。
         */
        private const val LARGE_FRAME_FRAG_THRESHOLD = 100  // 超过此分片数视为大帧
        private const val LARGE_FRAME_TIMEOUT_MIN_MS = 500L  // 大帧超时下限
        private const val LARGE_FRAME_TIMEOUT_MAX_MS = 1200L // 大帧超时基准上限（丢包高时）
        private const val LARGE_FRAME_TIMEOUT_ABS_MAX_MS = 4000L // 4K 超大帧的绝对上限
        private const val MAX_FRAG_COUNT = 8192              // 与 PC kMaxFragIndex 一致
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

    /**
     * 新会话 / 编码器重建：清空组帧状态与重排窗口。
     *
     * frameId 由发送端单调分配，但**进程/采集组重建后会从头开始**。旧实现不复位
     * highestFrameId，新 epoch 的所有分片都命中"窗口外旧帧"被永久丢弃——
     * 真机表现：重连后 rx 包数/解密都正常，fps=0、累计帧不增长，停在"等待视频流"。
     */
    @Synchronized
    fun reset() {
        pending.clear()
        highestFrameId = -1
    }

    /** 帧超时自适应：丢包率升高时放宽到 100ms */
    fun setAdaptiveTimeout(lostPermille: Int) {
        timeoutMs = when {
            lostPermille > 50 -> FRAME_TIMEOUT_MAX_MS
            lostPermille > 20 -> FRAME_TIMEOUT_MS
            else -> FRAME_TIMEOUT_MIN_MS
        }
    }

    /**
     * 按分片数算超时：大帧（关键帧/CONFIG）给足接收时间。
     * 小帧（< LARGE_FRAME_FRAG_THRESHOLD 分片）沿用自适应 timeoutMs。
     * 4K IDR 可达 1800+ 分片：固定 1200ms 上限在低码率（ABR 地板）下不够传完，
     * 会重演"关键帧必然超时→IDR 风暴"。大帧超时随分片数线性放大（3ms/片，
     * 400 片≈1200ms 与旧行为衔接），上限 4000ms；丢包高时再放宽。
     */
    private fun timeoutFor(frame: PendingFrame): Long {
        if (frame.fragCount <= LARGE_FRAME_FRAG_THRESHOLD) return timeoutMs
        val scaled = (frame.fragCount.toLong() * 3L)
            .coerceIn(LARGE_FRAME_TIMEOUT_MIN_MS, LARGE_FRAME_TIMEOUT_ABS_MAX_MS)
        val adaptive = if (timeoutMs >= FRAME_TIMEOUT_MAX_MS) {
            LARGE_FRAME_TIMEOUT_MAX_MS
        } else {
            LARGE_FRAME_TIMEOUT_MIN_MS
        }
        return maxOf(scaled, adaptive)
    }

    @Synchronized
    fun offer(frameId: Int, fragIndex: Int, fragCount: Int, payload: ByteArray,
              keyframe: Boolean, config: Boolean, marker: Boolean, sendTsUs: Long) {
        if (fragCount < 1 || fragIndex < 0 || fragIndex >= fragCount) return
        // 与 PC 端 kMaxFragIndex 一致：超大 fragCount 视为畸形帧（防 OOM）
        if (fragCount > MAX_FRAG_COUNT) return
        // 窗口外分片：
        // - 普通过期 P 帧 → 丢弃（真正的乱序旧包）
        // - 关键帧 / CONFIG 出现在窗口后方 → 新 epoch（编码器/采集组重建后 frameId
        //   从头开始），必须重置窗口；否则整条流被永久丢弃（真机：重连后 fps 恒 0）。
        if (highestFrameId >= 0 && frameId < highestFrameId - MAX_FRAMES) {
            if (config || keyframe) {
                reset()
            } else {
                return
            }
        }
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
            if (now - frame.createdAt > timeoutFor(frame)) {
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
