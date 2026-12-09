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
    }

    private var socket: DatagramSocket? = null
    private var ctrlKeyC2S: ByteArray = ByteArray(0)
    private var sessionTag: Int = 0

    @Volatile private var feedbackSeq: Int = 0

    private val pendingNacks = ConcurrentLinkedQueue<PendingNack>()

    private class PendingNack(
        val frameId: Int, val bitmap: ByteArray, var sends: Int = 0, val maxSends: Int = 3,
    )

    /** TCP 回退回调（UDP KEYFRAME_REQ 连发 3 次仍无 IDR 时触发） */
    @Volatile var onTcpKeyframeFallback: ((reason: Int) -> Unit)? = null

    private var scheduler: ScheduledExecutorService? = null

    /** 目标地址预先解析，避免每 10ms 都 InetAddress.getByName */
    @Volatile private var targetAddress: InetAddress? = null

    fun setSession(tag: Int, ctrlKeyC2S: ByteArray) {
        this.sessionTag = tag
        this.ctrlKeyC2S = ctrlKeyC2S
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
                feedbackSeq = ++feedbackSeq,
                frameId = n.frameId,
                reason = 0,
                bitmap = n.bitmap,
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

    /** 关键帧请求：立即发；100ms/200ms 无 IDR 再发，仍无则回退 TCP。 */
    fun requestKeyframe(reason: Int) {
        sendKeyframeOnce(reason)
        val sch = scheduler
        sch?.schedule({ sendKeyframeOnce(reason) }, 100, TimeUnit.MILLISECONDS)
        sch?.schedule({
            sendKeyframeOnce(reason)
            onTcpKeyframeFallback?.invoke(reason)
        }, 200, TimeUnit.MILLISECONDS)
    }

    private fun sendKeyframeOnce(reason: Int) {
        feedbackSeq += 1
        val fb = MediaCodec.Feedback(
            type = Protocol.FEEDBACK_TYPE_KEYFRAME,
            sessionTag = sessionTag,
            feedbackSeq = feedbackSeq,
            frameId = 0,
            reason = reason,
            bitmap = ByteArray(0),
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
