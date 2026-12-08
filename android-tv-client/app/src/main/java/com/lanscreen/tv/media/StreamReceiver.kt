package com.lanscreen.tv.media

import com.lanscreen.tv.proto.MediaCodec
import com.lanscreen.tv.proto.MediaPacket
import com.lanscreen.tv.proto.Protocol
import com.lanscreen.tv.proto.ReplayWindow
import com.lanscreen.tv.proto.SessionKeys
import java.net.DatagramPacket
import java.net.DatagramSocket
import java.net.InetSocketAddress
import java.net.SocketTimeoutException
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicLong

/**
 * 媒体接收（A08）：UDP 47822/47823 收包 → sessionTag/payloadType 过滤 → 解密 →
 * 重放窗口去重 → 帧重排。
 * 视频/音频独立 socket + 独立密钥 + 独立 packetSeq。
 */
class StreamReceiver(
    private val preferredVideoPort: Int,
    private val preferredAudioPort: Int = preferredVideoPort + 1,
) {
    /** 接收统计（STATS_REPORT 用） */
    data class Stats(
        val recvPackets: Long, val lostPackets: Long, val recoveredPackets: Long,
        val jitterMs: Int, val lastArrivalDeltaUs: Long,
    )

    interface Listener {
        /** 已组装的完整帧（Annex-B：含起始码；CONFIG 包单独回调） */
        fun onVideoFrame(frameId: Int, data: ByteArray, keyframe: Boolean, sendTsUs: Long)
        fun onVideoConfig(configData: ByteArray)
        fun onAudioFrame(frameId: Int, data: ByteArray)
        fun onVideoFrameLost(frameId: Int, fragCount: Int, missingFrags: IntArray)
        fun onStats(stats: Stats)
    }

    @Volatile var listener: Listener? = null
    @Volatile var sessionTag: Int = 0
    @Volatile var videoKey: ByteArray = ByteArray(0)
    @Volatile var videoSalt: ByteArray = ByteArray(0)
    @Volatile var audioKey: ByteArray = ByteArray(0)
    @Volatile var audioSalt: ByteArray = ByteArray(0)

    /** 实际绑定端口（可能因冲突回退，必须用它通告 media_port） */
    @Volatile var actualVideoPort: Int = preferredVideoPort; private set
    @Volatile var actualAudioPort: Int = preferredAudioPort; private set

    private val running = AtomicBoolean(false)
    private var videoSocket: DatagramSocket? = null
    private var audioSocket: DatagramSocket? = null
    private var videoThread: Thread? = null
    private var audioThread: Thread? = null
    private var timeoutThread: Thread? = null

    // 重放窗口（按 payloadType 独立）
    private val videoReplay = ReplayWindow(Protocol.VIDEO_REPLAY_WINDOW)
    private val audioReplay = ReplayWindow(Protocol.AUDIO_REPLAY_WINDOW)

    // 统计
    private val recvCount = AtomicLong(0)
    private val lostCount = AtomicLong(0)
    private val recoveredCount = AtomicLong(0)
    private val lastArrivalUs = AtomicLong(0)
    private val jitterUs = AtomicLong(0)

    /** 帧组装器（视频） */
    private val videoAssembler: FrameAssembler = FrameAssembler(Protocol.FRAG_SIZE, object : FrameAssembler.Callback {
        override fun onFrameComplete(frameId: Int, data: ByteArray, keyframe: Boolean, config: Boolean, sendTsUs: Long) {
            val l = listener ?: return
            if (config) l.onVideoConfig(data) else l.onVideoFrame(frameId, data, keyframe, sendTsUs)
        }
        override fun onFrameTimeout(frameId: Int, fragCount: Int, missingFrags: IntArray) {
            lostCount.addAndGet(missingFrags.size.toLong())
            listener?.onVideoFrameLost(frameId, fragCount, missingFrags)
        }
        override fun onDuplicateFragment() {
            recoveredCount.incrementAndGet()
        }
    })

    /** 绑定 socket；端口冲突时按 ports.md 回退尝试 +1、+2。 */
    private fun bindSocket(preferred: Int): DatagramSocket? {
        for (offset in 0..2) {
            try {
                val s = DatagramSocket(null).apply {
                    reuseAddress = true
                    receiveBufferSize = 4 * 1024 * 1024
                    bind(InetSocketAddress(preferred + offset))
                }
                // 读回确认系统是否真的给了 ≥4MiB（部分设备会静默截断）
                if (s.receiveBufferSize < 2 * 1024 * 1024) {
                    try { s.receiveBufferSize = 4 * 1024 * 1024 } catch (_: Exception) {}
                }
                return s
            } catch (_: Exception) {
                // 端口占用 → 尝试下一个
            }
        }
        return null
    }

    /** 启动；返回实际视频端口（供 HELLO/AUTH_REQ 通告）。失败返回 -1。 */
    fun start(): Int {
        if (!running.compareAndSet(false, true)) return actualVideoPort
        val v = bindSocket(preferredVideoPort)
        if (v == null) { running.set(false); return -1 }
        actualVideoPort = v.localPort
        // 音频约定为 video_port + 1；冲突时同样 +1 回退
        val a = bindSocket(actualVideoPort + 1)
        if (a == null) {
            try { v.close() } catch (_: Exception) {}
            running.set(false)
            return -1
        }
        actualAudioPort = a.localPort
        videoSocket = v
        audioSocket = a
        videoThread = threadLoop("lsc-video-recv", v) { pkt -> handleVideo(pkt) }
        audioThread = threadLoop("lsc-audio-recv", a) { pkt -> handleAudio(pkt) }
        // 帧超时/NACK 主路径：每 10ms 触发 checkTimeouts（否则缺片帧永不超时）
        timeoutThread = Thread {
            Thread.currentThread().name = "lsc-frame-timeout"
            while (running.get()) {
                try { Thread.sleep(10) } catch (_: InterruptedException) { break }
                try { videoAssembler.checkTimeouts() } catch (_: Exception) {}
            }
        }.also { it.isDaemon = true; it.start() }
        return actualVideoPort
    }

    fun stop() {
        if (!running.compareAndSet(true, false)) return
        try { videoSocket?.close() } catch (_: Exception) {}
        try { audioSocket?.close() } catch (_: Exception) {}
        videoThread?.join(500)
        audioThread?.join(500)
        timeoutThread?.join(200)
        videoSocket = null; audioSocket = null
        videoThread = null; audioThread = null; timeoutThread = null
    }

    /** AUTH_OK/RESUME_OK 后注入会话标签与密钥；surface 重建后调用可恢复解码。 */
    fun applySession(tag: Int, keys: SessionKeys) {
        videoKey = keys.videoKey
        videoSalt = keys.videoSalt
        audioKey = keys.audioKey
        audioSalt = keys.audioSalt
        // 新 sessionTag 是新 epoch：清空重放窗口与组帧状态
        videoReplay.reset()
        audioReplay.reset()
        sessionTag = tag
    }

    /** 会话结束：清空标签与密钥，避免旧包被误收 */
    fun clearSession() {
        sessionTag = 0
        videoKey = ByteArray(0); videoSalt = ByteArray(0)
        audioKey = ByteArray(0); audioSalt = ByteArray(0)
        videoReplay.reset(); audioReplay.reset()
    }

    private fun threadLoop(name: String, socket: DatagramSocket, handler: (MediaPacket) -> Unit): Thread {
        return Thread {
            Thread.currentThread().name = name
            val buf = ByteArray(1500)
            val packet = DatagramPacket(buf, buf.size)
            while (running.get()) {
                try {
                    socket.receive(packet)
                    val data = packet.data
                    val len = packet.length
                    val pkt = try {
                        MediaCodec.parse(data, len)
                    } catch (e: Exception) {
                        continue    // 畸形包
                    }
                    handler(pkt)
                } catch (e: SocketTimeoutException) {
                    continue
                } catch (e: Exception) {
                    if (running.get() && e !is java.net.SocketException) {
                        try { Thread.sleep(5) } catch (_: InterruptedException) { break }
                    } else break
                }
            }
            try { socket.close() } catch (_: Exception) {}
        }.also { it.isDaemon = true; it.start() }
    }

    // ---- 视频处理：过滤 tag → 解密 → 重放窗口 → 组帧 ----
    private fun handleVideo(pkt: MediaPacket) {
        if (sessionTag == 0 || pkt.sessionTag != sessionTag) return   // 无会话/旧 sessionTag 直接丢弃
        if (pkt.payloadType != Protocol.PAYLOAD_H264 && pkt.payloadType != Protocol.PAYLOAD_H265) return
        // 抖动统计
        val now = System.nanoTime() / 1000
        val last = lastArrivalUs.getAndSet(now)
        if (last > 0) {
            val delta = now - last
            val cur = jitterUs.get()
            jitterUs.set((cur * 7 + delta) / 8)
        }
        recvCount.incrementAndGet()

        // 帧超时自适应：按累计丢包率放宽 40/60/100ms
        val totalPkts = recvCount.get() + lostCount.get()
        if (totalPkts > 0) {
            videoAssembler.setAdaptiveTimeout((lostCount.get() * 1000 / totalPkts).toInt())
        }

        // 解密（视频密钥，AAD=24B 头）
        val plain: ByteArray
        try {
            plain = MediaCodec.decryptPayload(pkt, videoKey, videoSalt)
        } catch (e: Exception) {
            // GCM 失败：丢弃并计数
            lostCount.incrementAndGet()
            return
        }
        val payload = plain

        // 重放窗口判定
        val seq64 = pkt.packetSeq.toLong() and 0xFFFFFFFFL
        val isNew = videoReplay.accept(seq64)
        val sendTs = pkt.sendTsUs.toLong() and 0xFFFFFFFFL
        if (!isNew) {
            // 已见过：仅 RETRANSMIT/CONFIG 且组帧仍缺失时接受（组帧器去重）
            if (!(pkt.retransmit || pkt.config)) return
            if (!videoAssembler.offerIfMissing(pkt.frameId, pkt.fragIndex, pkt.fragCount, payload, pkt.keyframe, pkt.config, pkt.marker, sendTs)) {
                return
            }
            recoveredCount.incrementAndGet()
        }
        videoAssembler.offer(pkt.frameId, pkt.fragIndex, pkt.fragCount, payload, pkt.keyframe, pkt.config, pkt.marker, sendTs)
    }

    private fun handleAudio(pkt: MediaPacket) {
        if (sessionTag == 0 || pkt.sessionTag != sessionTag) return
        if (pkt.payloadType != Protocol.PAYLOAD_OPUS) return
        val plain: ByteArray
        try {
            plain = MediaCodec.decryptPayload(pkt, audioKey, audioSalt)
        } catch (e: Exception) {
            return
        }
        val seq64 = pkt.packetSeq.toLong() and 0xFFFFFFFFL
        if (!audioReplay.accept(seq64)) return
        // 音频包不组帧：MARKER/单包即整帧（Opus 20ms 单包）
        listener?.onAudioFrame(pkt.frameId, plain)
    }

    fun currentStats(): Stats = Stats(
        recvPackets = recvCount.get(),
        lostPackets = lostCount.get(),
        recoveredPackets = recoveredCount.get(),
        jitterMs = (jitterUs.get() / 1000).toInt().coerceIn(0, 0xFFFF),
        lastArrivalDeltaUs = 0,
    )

    /** 通过 Listener 周期回调统计（由调用方定时触发） */
    fun emitStats() = listener?.onStats(currentStats())
}
