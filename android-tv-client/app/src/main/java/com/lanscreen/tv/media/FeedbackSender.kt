package com.lanscreen.tv.media

import com.lanscreen.tv.proto.MediaCodec
import com.lanscreen.tv.proto.Protocol
import java.net.DatagramPacket
import java.net.DatagramSocket
import java.net.InetAddress
import java.net.InetSocketAddress
import java.util.concurrent.ConcurrentLinkedQueue
import java.util.concurrent.Executors
import java.util.concurrent.ScheduledExecutorService
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicInteger

/**
 * UDP 反馈通道（A17）：NACK / KEYFRAME_REQ → PC 端 47824。
 * - 20B 头 + 8B HMAC(ctrlKeyC2S)
 * - 10ms 聚合（NACK 攒批），同包最多重发 3 次
 * - KEYFRAME_REQ 立即发，100ms 无 IDR 再发 2 次，仍无 → 回退 TCP（回调）
 * - fragCount > 3872 的帧（大 IDR）直接发 KEYFRAME_REQ（规范 §8）
 */
class FeedbackSender(
    private val serverHost: String,
    private val serverPort: Int,
) {
    companion object {
        /** 头 20 + HMAC 8 = 28B，512-28 = 484B → 3872 分片 */
        private const val MAX_NACK_FRAGMENTS = 3872
        /**
         * 关键帧请求全局最小间隔（跨 frameId）。
         *
         * 真机根因（1.1.2 日志）：WiFi 丢包 85% 时，每个超时的关键帧（frameId 各不相同）
         * 都触发一次 requestKeyframe，KeyframeRequestGate 只按 frameId 限流（每帧 2 次），
         * 于是每秒 8-10 个不同 frameId 的请求打给 PC；PC 每请求强制一个 300+ 分片的 IDR，
         * 带宽被 IDR 吃光 → 丢包更重 → 更多请求 = 死亡螺旋（rx pps 从 900 掉到 140，
         * 关键帧永远缺 150+ 片）。全局 1s 限流把 IDR 突发压回 ≤1 个/秒，给链路留出恢复窗口。
         */
        private const val KEYFRAME_GLOBAL_INTERVAL_MS = 1000L
    }

    private var socket: DatagramSocket? = null
    private var ctrlKeyC2S: ByteArray = ByteArray(0)
    private var sessionTag: Int = 0
    /** 会话协商版本（1 或 2）；V2 会话反馈包 version=2 且发送 STATS_FAST */
    @Volatile private var protoVersion: Int = Protocol.PROTO_V1

    /** 严格递增（多线程：10ms 聚合线程 / STATS_FAST 协程 / UDP 接收线程都会分配 seq） */
    private val feedbackSeq = AtomicInteger(0)

    private val pendingNacks = ConcurrentLinkedQueue<PendingNack>()

    private class PendingNack(
        val frameId: Int, val bitmap: ByteArray, var sends: Int = 0, val maxSends: Int = 3,
    )

    /** TCP 回退回调（UDP KEYFRAME_REQ 连发 3 次仍无 IDR 时触发） */
    @Volatile var onTcpKeyframeFallback: ((reason: Int) -> Unit)? = null

    private var scheduler: ScheduledExecutorService? = null

    /** 目标地址预先解析，避免每 10ms 都 InetAddress.getByName */
    @Volatile private var targetAddress: InetAddress? = null

    fun setSession(tag: Int, ctrlKeyC2S: ByteArray, protoVersion: Int = Protocol.PROTO_V1) {
        this.sessionTag = tag
        this.ctrlKeyC2S = ctrlKeyC2S
        this.protoVersion = protoVersion
    }

    @Volatile private var targetHost: String = serverHost
    @Volatile private var targetPort: Int = serverPort

    fun retarget(host: String, port: Int) {
        targetHost = host
        targetPort = port
        targetAddress = null
    }

    fun start() {
        if (socket != null) return
        socket = DatagramSocket(null).apply {
            reuseAddress = true
            bind(InetSocketAddress(0))
        }
        scheduler = Executors.newScheduledThreadPool(1) { r -> Thread(r, "lsc-feedback").apply { isDaemon = true } }
        scheduler?.scheduleWithFixedDelay({ try { drainNacks() } catch (_: Exception) {} }, 10, 10, TimeUnit.MILLISECONDS)
    }

    fun stop() {
        try { scheduler?.shutdownNow() } catch (_: Exception) {}
        scheduler = null
        try { socket?.close() } catch (_: Exception) {}
        socket = null
        pendingNacks.clear()
    }

    // ---- NACK：入队（10ms 聚合后发送）----
    fun sendNack(frameId: Int, fragCount: Int, missingFragIndices: IntArray) {
        if (missingFragIndices.isEmpty()) return
        // 超长帧不做逐片 NACK，直接请求关键帧（规范 §8）
        if (fragCount > MAX_NACK_FRAGMENTS) {
            requestKeyframe(2)
            return
        }
        val bitmap = MediaCodec.buildNackBitmap(fragCount, missingFragIndices)
        // bitmap 长度必须 = ceil(fragCount/8)，而不是按“最大缺失索引”估算
        if (!MediaCodec.validateNackBitmap(fragCount, bitmap)) return
        pendingNacks.add(PendingNack(frameId, bitmap))
    }

    private fun drainNacks() {
        val iter = pendingNacks.iterator()
        while (iter.hasNext()) {
            val n = iter.next()
            val fb = MediaCodec.Feedback(
                type = Protocol.FEEDBACK_TYPE_NACK,
                sessionTag = sessionTag,
                feedbackSeq = feedbackSeq.incrementAndGet(),
                frameId = n.frameId,
                reason = 0,
                bitmap = n.bitmap,
                version = protoVersion,
            )
            send(fb)
            n.sends++
            if (n.sends >= n.maxSends) iter.remove()
        }
    }

    /**
     * 包级空洞 NACK（单发）：重发节奏由 [GapNackTracker] 的 5/20/40/80ms 退避控制，
     * 这里只发一次，避免两条路径叠加重传风暴。
     */
    fun sendGapNack(frameId: Int, fragCount: Int, missingFragIndices: IntArray) {
        if (missingFragIndices.isEmpty()) return
        if (fragCount > MAX_NACK_FRAGMENTS) return
        val bitmap = MediaCodec.buildNackBitmap(fragCount, missingFragIndices)
        if (!MediaCodec.validateNackBitmap(fragCount, bitmap)) return
        // 同一帧同一位置在极短时间内可能被重复排队（tracker 已退避，这里再按 1 次限流）
        pendingNacks.add(PendingNack(frameId, bitmap, maxSends = 1))
    }

    /** 关键帧请求：立即发；100ms/200ms 无 IDR 再发，仍无则回退 TCP。
     *
     *  全局限流（KEYFRAME_GLOBAL_INTERVAL_MS）：距上次请求不足 1s 时整个请求（含重发排程与
     *  TCP 回退）直接丢弃——高丢包下"多 frameId 各自请求"是 IDR 风暴的源头。
     *  exception：reason=1（会话启动）不受限流，首次必须立刻拿到 IDR。
     */
    fun requestKeyframe(reason: Int) {
        val now = System.currentTimeMillis()
        if (reason != 1) {
            val last = lastKeyframeReqMs
            if (last != 0L && now - last < KEYFRAME_GLOBAL_INTERVAL_MS) {
                throttledKeyframeReqs++
                return
            }
        }
        lastKeyframeReqMs = now
        sendKeyframeOnce(reason)
        val sch = scheduler
        sch?.schedule({ sendKeyframeOnce(reason) }, 100, TimeUnit.MILLISECONDS)
        sch?.schedule({
            sendKeyframeOnce(reason)
            onTcpKeyframeFallback?.invoke(reason)
        }, 200, TimeUnit.MILLISECONDS)
    }

    /** 被全局限流丢弃的关键帧请求数（诊断用） */
    @Volatile var throttledKeyframeReqs: Long = 0L
        private set
    @Volatile private var lastKeyframeReqMs: Long = 0L

    /** 新会话：清限流窗口（会话开始的第一帧必须立刻请求） */
    fun resetKeyframeThrottle() {
        lastKeyframeReqMs = 0L
    }

    private fun sendKeyframeOnce(reason: Int) {
        val fb = MediaCodec.Feedback(
            type = Protocol.FEEDBACK_TYPE_KEYFRAME,
            sessionTag = sessionTag,
            feedbackSeq = feedbackSeq.incrementAndGet(),
            frameId = 0,
            reason = reason,
            bitmap = ByteArray(0),
            version = protoVersion,
        )
        send(fb)
    }

    /**
     * V2 STATS_FAST 快反馈（18B 载荷直接放 bitmap 区）：立即单发一次，不进 10ms NACK 聚合队列。
     * V1 会话（protoVersion < 2）不发送，保持 V1 线上行为不变。
     */
    fun sendStatsFast(
        lossPermille: Int, intervalLost: Int, intervalRecv: Int, jitterMs: Int,
        trendDelayMs: Int, decodeMsAvg: Int, bufferFrames: Int, highestFrameId: Int,
    ) {
        if (protoVersion < Protocol.PROTO_V2) return
        val payload = FastFeedbackCodec.encode(
            lossPermille = lossPermille,
            intervalLost = intervalLost,
            intervalRecv = intervalRecv,
            jitterScaled = (jitterMs.coerceAtLeast(0) * 10).coerceIn(0, 0xFFFF),
            trendDelayMs = trendDelayMs,
            decodeMsAvg = decodeMsAvg,
            bufferFrames = bufferFrames,
        )
        val fb = MediaCodec.Feedback(
            type = Protocol.FEEDBACK_TYPE_STATS,
            sessionTag = sessionTag,
            feedbackSeq = feedbackSeq.incrementAndGet(),
            frameId = highestFrameId,
            reason = 0,
            bitmap = payload,
            version = protoVersion,
        )
        send(fb)
    }

    /** 收到 IDR 后调用：由调用方决定是否取消 TCP 回退（当前实现简单忽略迟到回退）。 */
    fun onIdrArrived() {
        // 无法精确取消已排程任务；回退回调带 reason，宿主可去重。
    }

    private fun resolveTarget(): InetAddress? {
        targetAddress?.let { return it }
        return try {
            InetAddress.getByName(targetHost).also { targetAddress = it }
        } catch (_: Exception) {
            null
        }
    }

    private fun send(fb: MediaCodec.Feedback) {
        val s = socket ?: return
        val addr = resolveTarget() ?: return
        try {
            val data = MediaCodec.encodeFeedback(fb, ctrlKeyC2S)
            if (data.size > Protocol.FEEDBACK_MAX_PACKET) return
            s.send(DatagramPacket(data, data.size, addr, targetPort))
        } catch (e: Exception) {
            // 网络抖动忽略；TCP 回退由调用方处理
        }
    }
}
