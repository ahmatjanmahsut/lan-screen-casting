package com.lanscreen.tv.media

import android.util.Log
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
 *
 * 诊断（issue #1 / T1）：所有日志以 `lsc.rx` 前缀输出，测试者可直接 grep：
 * - 每 2s 一行统计（pkts/bytes/decryptFail/frames/lastSeq/sessionTag）
 * - 首包来源/包长/payloadType/KEYFRAME
 * - 解密失败前 3 次、sessionTag 不匹配前 3 次、畸形包前 3 次
 * - 组帧首帧 + 每 60 帧一行
 */
class StreamReceiver(
    private val preferredVideoPort: Int,
    private val preferredAudioPort: Int = preferredVideoPort + 1,
) {
    companion object {
        private const val TAG = "StreamReceiver"
        private const val STATS_INTERVAL_MS = 2000L
        private const val MAX_LOGGED_FAILURES = 3

        /**
         * 关键帧缺片（黑屏根治）：KEYFRAME_REQ reason（protocol.md §7.2：
         * 1 启动 / 2 丢包 / 3 解码错误 / 4 配置变更 / 5 恢复）。缺片属于丢包。
         */
        const val KEYFRAME_REASON_PACKET_LOSS = 2
        /** 同一缺片关键帧最多请求 2 次，间隔 100ms（避免风暴；之后由解码器/心跳路径兜底） */
        const val KEYFRAME_REQUEST_MAX_ATTEMPTS = 2
        const val KEYFRAME_REQUEST_RETRY_MS = 100L
        /** 缺片请求记录的 TTL（组帧窗口仅 64 帧 ≈ 1s，超时即视为新事件） */
        const val KEYFRAME_REQUEST_TTL_MS = 1000L
    }

    /** 接收统计（STATS_REPORT 用） */
    data class Stats(
        val recvPackets: Long, val lostPackets: Long, val recoveredPackets: Long,
        val jitterMs: Int, val lastArrivalDeltaUs: Long,
    )

    /**
     * lsc.rx 诊断快照（与 Stats 分开，避免改变 STATS_REPORT 的语义）。
     * packets/bytes 统计**所有**解析成功的视频 UDP 包（在 sessionTag 过滤之前），
     * 这样才能区分"包没到"与"包到了但被过滤/解不开"。
     */
    data class RxSnapshot(
        val packets: Long, val bytes: Long, val decryptFail: Long,
        val frames: Long, val lastSeq: Int, val sessionTag: Int,
    )

    interface Listener {
        /** 已组装的完整帧（Annex-B：含起始码；CONFIG 包单独回调） */
        fun onVideoFrame(frameId: Int, data: ByteArray, keyframe: Boolean, sendTsUs: Long)
        fun onVideoConfig(configData: ByteArray, payloadType: Int)
        fun onAudioFrame(frameId: Int, data: ByteArray)
        fun onVideoFrameLost(frameId: Int, fragCount: Int, missingFrags: IntArray)

        /**
         * 包级空洞 NACK（RTT 级恢复）：收到包就发现序号缺口，等 5ms 仍缺就立即请求重传，
         * 之后 20/40/80ms 退避。与 [onVideoFrameLost]（帧超时后才发）互补：
         * 这条路径在帧还没过期时就把分片补回来。
         */
        fun onGapNackNeeded(frameId: Int, fragCount: Int, missingFrags: IntArray) {}

        /**
         * 关键帧缺片超时（黑屏根治）：缺片帧是关键帧 → 请求方应立即发 KEYFRAME_REQ（reason=2 丢包）。
         * 同一帧最多 2 次/间隔 100ms 由 StreamReceiver 限流；frameId 供诊断关联。
         */
        fun onKeyframeMissing(frameId: Int, missingCount: Int) {}
        fun onStats(stats: Stats)
    }

    @Volatile var listener: Listener? = null
    @Volatile var sessionTag: Int = 0
    @Volatile var videoKey: ByteArray = ByteArray(0)
    @Volatile var videoSalt: ByteArray = ByteArray(0)
    @Volatile var audioKey: ByteArray = ByteArray(0)
    @Volatile var audioSalt: ByteArray = ByteArray(0)

    /** 会话协商协议版本（1/2）；V2 启用 FEC 恢复与 V2 AAD 掩码语义（由 applySession 设置） */
    @Volatile var protoVersion: Int = 1
    @Volatile private var highestVideoFrameId: Int = -1

    /**
     * frameId → 该帧已展开的 64 位 sendTs 缓存（重传包复用原帧时间戳，不重复喂 unwrapper）。
     * 只在视频接收线程/IO 锁下访问，加锁保证与 FEC 恢复回调线程安全。
     */
    private val sendTsLock = Any()
    private val recentFrameSendTs = LinkedHashMap<Int, Long>()
    @Volatile private var lastUnwrappedSendTs: Long = 0L

    private fun recordFrameSendTs(frameId: Int, ts: Long) {
        synchronized(sendTsLock) {
            recentFrameSendTs[frameId] = ts
            while (recentFrameSendTs.size > 256) {
                val oldest = recentFrameSendTs.keys.firstOrNull() ?: break
                recentFrameSendTs.remove(oldest)
            }
        }
    }

    private fun lookupFrameSendTs(frameId: Int): Long? =
        synchronized(sendTsLock) { recentFrameSendTs[frameId] }

    /** 实际绑定端口（可能因冲突回退，必须用它通告 media_port） */
    @Volatile var actualVideoPort: Int = preferredVideoPort; private set
    @Volatile var actualAudioPort: Int = preferredAudioPort; private set

    /** 音频 socket 是否成功绑定（失败时上层应在 STREAM_CONFIG 请求 audio=0） */
    @Volatile var audioAvailable: Boolean = false; private set

    private val running = AtomicBoolean(false)
    private var videoSocket: DatagramSocket? = null
    private var audioSocket: DatagramSocket? = null
    private var videoThread: Thread? = null
    private var audioThread: Thread? = null
    private var timeoutThread: Thread? = null
    private var statsThread: Thread? = null

    // 重放窗口（按 payloadType 独立）
    private val videoReplay = ReplayWindow(Protocol.VIDEO_REPLAY_WINDOW)
    private val audioReplay = ReplayWindow(Protocol.AUDIO_REPLAY_WINDOW)

    // 统计
    private val recvCount = AtomicLong(0)
    private val lostCount = AtomicLong(0)
    private val recoveredCount = AtomicLong(0)
    private val lastArrivalUs = AtomicLong(0)
    private val jitterUs = AtomicLong(0)

    // ---- 丢包率（ABR 用）：应到包数由 packetSeq 跨度推算 ----
    // 收发两端 packetSeq 单调且连续，因此"本会话应到包数" = 已见最大序号 - 起始序号；
    // 与"唯一收到包数"做差即为真实丢包（含整帧全丢——那种情况组帧器根本看不到，无法用超时统计）。
    private val expectedPackets = AtomicLong(0)
    private val uniqueReceived = AtomicLong(0)
    @Volatile private var maxSeqSeen: Long = -1

    // ---- lsc.rx 诊断计数（只读快照，不影响上报语义）----
    private val rxPackets = AtomicLong(0)
    private val rxBytes = AtomicLong(0)
    private val decryptFailures = AtomicLong(0)
    private val assembledFrames = AtomicLong(0)
    private val malformedPackets = AtomicLong(0)
    private val tagDrops = AtomicLong(0)
    private val typeDrops = AtomicLong(0)
    private val timeoutLogs = AtomicLong(0)
    // 音频诊断计数（lsc.rx 统计行 additive 字段）
    private val audioPackets = AtomicLong(0)
    private val audioFrames = AtomicLong(0)
    private val audioDecryptFail = AtomicLong(0)
    @Volatile private var lastPacketSeq: Int = -1
    @Volatile private var firstVideoPacketLogged = false
    @Volatile private var firstConfigLogged = false
    /**
     * 最近一个 CONFIG 包的 payloadType。
     * 解码器必须按它选择 mime：客户端设置里的"优先 H.265"只是请求，
     * 服务端可能实际发 H.264（真机复现：按偏好建 HEVC 解码器解 H.264 → 黑屏）。
     * 配置包自身携带 payloadType，用它不存在时序竞态。
     */
    @Volatile private var lastConfigPayloadType: Int = 0

    /** 帧组装器（视频） */
    private val videoAssembler: FrameAssembler = FrameAssembler(Protocol.FRAG_SIZE, object : FrameAssembler.Callback {
        override fun onFrameComplete(frameId: Int, data: ByteArray, keyframe: Boolean, config: Boolean, sendTsUs: Long) {
            // 计数与日志不依赖 listener，先做诊断再分发
            if (config) {
                if (!firstConfigLogged) {
                    firstConfigLogged = true
                    Log.i(TAG, "lsc.rx: 首个 CONFIG 组装完成 frameId=$frameId bytes=${data.size}")
                }
            } else {
                val n = assembledFrames.incrementAndGet()
                if (n == 1L) {
                    Log.i(TAG, "lsc.rx: 首帧组装完成 frameId=$frameId bytes=${data.size} " +
                        "keyframe=$keyframe sendTsUs=$sendTsUs")
                } else if (n % 60L == 0L) {
                    Log.i(TAG, "lsc.rx: 已组装 $n 帧 lastFrameId=$frameId lastBytes=${data.size}")
                }
            }
            val l = listener ?: return
            if (config) l.onVideoConfig(data, lastConfigPayloadType)
            else {
                consecutiveLostFrames = 0
                l.onVideoFrame(frameId, data, keyframe, sendTsUs)
            }
        }
        override fun onFrameTimeout(frameId: Int, fragCount: Int, missingFrags: IntArray) {
            lostCount.addAndGet(missingFrags.size.toLong())
            val n = timeoutLogs.incrementAndGet()
            if (n <= MAX_LOGGED_FAILURES) {
                Log.w(TAG, "lsc.rx: 帧缺片超时 #$n frameId=$frameId fragCount=$fragCount " +
                    "missing=${missingFrags.size} firstMissing=${missingFrags.firstOrNull() ?: -1}")
            }
            // 链断裂检测：连续多帧组不全，后续 P 帧即使完整也参考了残缺帧。
            // 主动要一次 IDR 比让画面花 1s（下一个 GOP）更好，1s 内最多一次。
            consecutiveLostFrames++
            if (consecutiveLostFrames >= 3) {
                val now = System.currentTimeMillis()
                if (now - lastChainIdrMs >= 1000L) {
                    lastChainIdrMs = now
                    Log.i(TAG, "lsc.rx: 连续 ${consecutiveLostFrames} 帧组不全，请求 IDR 重建参考链")
                    listener?.onKeyframeMissing(frameId, missingFrags.size)
                }
                consecutiveLostFrames = 0
            }
            listener?.onVideoFrameLost(frameId, fragCount, missingFrags)
        }
        override fun onKeyframeFrameTimeout(frameId: Int, fragCount: Int, missingFrags: IntArray) {
            onKeyframeMissingTimeout(frameId, missingFrags)
        }
        override fun onDuplicateFragment() {
            recoveredCount.incrementAndGet()
        }
    })

    /** 关键帧缺片请求节流：同一帧最多 2 次/间隔 100ms */
    private val keyframeGate = KeyframeRequestGate(
        maxAttempts = KEYFRAME_REQUEST_MAX_ATTEMPTS,
        retryIntervalMs = KEYFRAME_REQUEST_RETRY_MS,
        ttlMs = KEYFRAME_REQUEST_TTL_MS,
    )

    /** 包级空洞检测（RTT 级 NACK） */
    private val gapNack = GapNackTracker()

    /** V2 FEC 恢复器（恢复出的缺失分片直接喂组帧器 + 消洞） */
    private val fecDecoder = FecDecoder(object : FecDecoder.Listener {
        override fun onRecoveredFragment(
            frameId: Int, fragIndex: Int, fragCount: Int, data: ByteArray,
            keyframe: Boolean, marker: Boolean, sendTsUs: Long, baseSeq: Int,
        ) {
            val wasMissing = videoAssembler.offerIfMissing(
                frameId, fragIndex, fragCount, data, keyframe, false, marker, sendTsUs,
            )
            if (wasMissing) recoveredCount.incrementAndGet()
            // 与重传路径一致：offerIfMissing 只做接受判定，实际写入仍走 offer
            videoAssembler.offer(frameId, fragIndex, fragCount, data, keyframe, false, marker, sendTsUs)
            gapNack.cancelHole(baseSeq + fragIndex)
        }
    })

    /** 到达延迟趋势（STATS_FAST trend_delay_ms） */
    private val trendEstimator = ArrivalTrendEstimator()

    /** 32 位 sendTsUs → 会话内单调 64 位微秒（回绕安全） */
    private val timestampUnwrapper = TimestampUnwrapper()

    /** 连续丢帧计数：≥3 帧组不出来说明参考链已断，主动要 IDR（否则要等下一个 GOP） */
    private var consecutiveLostFrames = 0
    private var lastChainIdrMs = 0L

    /**
     * 关键帧缺片超时（黑屏根治）：缺片帧是关键帧时立即请求 IDR——
     * 丢一帧 IDR 只能等下一个 GOP（桌面静止时编码器可能 30s 才有新 IDR）。
     * 同一 frameId 最多 2 次、间隔 100ms（keyframeGate），避免缺片风暴。
     */
    private fun onKeyframeMissingTimeout(frameId: Int, missingFrags: IntArray, nowMs: Long = System.currentTimeMillis()) {
        val attempt = keyframeGate.acquire(frameId, nowMs)
        if (attempt <= 0) return
        Log.i(TAG, "lsc.rx: 关键帧缺片请求 IDR frameId=$frameId missing=${missingFrags.size} " +
            "attempt=$attempt/$KEYFRAME_REQUEST_MAX_ATTEMPTS")
        listener?.onKeyframeMissing(frameId, missingFrags.size)
    }

    /** 仅供单元测试：直接驱动关键帧缺片路径，可注入时钟（生产代码不得调用） */
    fun onKeyframeMissingTimeoutForTest(frameId: Int, missingFrags: IntArray, nowMs: Long) {
        onKeyframeMissingTimeout(frameId, missingFrags, nowMs)
    }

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
        // 协议 ports.md：音频固定为 media_port + 1。绑定失败则禁用音频（不再占用 +2：
        // 服务端只会按 media_port+1 发送，占 +2 只会出现“端口看似可用却永远收不到包”）。
        val audioPort = actualVideoPort + 1
        val a = bindSocket(audioPort)
        if (a != null && a.localPort == audioPort) {
            actualAudioPort = a.localPort
            audioAvailable = true
            audioSocket = a
            audioThread = threadLoop("lsc-audio-recv", a, isVideo = false) { pkt -> handleAudio(pkt) }
        } else {
            try { a?.close() } catch (_: Exception) {}
            actualAudioPort = 0
            audioAvailable = false
            Log.w(TAG, "lsc.rx: 音频端口 $audioPort 绑定失败 → 音频禁用（视频照常）")
        }
        videoSocket = v
        videoThread = threadLoop("lsc-video-recv", v, isVideo = true) { pkt -> handleVideo(pkt) }
        // 帧超时/NACK 主路径：每 10ms 触发 checkTimeouts（否则缺片帧永不超时），
        // 同时驱动包级空洞 NACK 的 5ms/退避重发
        timeoutThread = Thread {
            Thread.currentThread().name = "lsc-frame-timeout"
            while (running.get()) {
                try { Thread.sleep(10) } catch (_: InterruptedException) { break }
                try { videoAssembler.checkTimeouts() } catch (_: Exception) {}
                try { flushGapNacks() } catch (_: Exception) {}
            }
        }.also { it.isDaemon = true; it.start() }
        // lsc.rx 每 2s 一行统计：测试者 grep 一行即可判断"包有没有到"
        statsThread = Thread {
            Thread.currentThread().name = "lsc-rx-stats"
            while (running.get()) {
                try { Thread.sleep(STATS_INTERVAL_MS) } catch (_: InterruptedException) { break }
                if (running.get()) logStats()
                // 缺片请求节流记录清理（组帧窗口仅 64 帧，超过 TTL 的记录不会再命中）
                try { keyframeGate.sweepExpired(System.currentTimeMillis()) } catch (_: Exception) {}
            }
        }.also { it.isDaemon = true; it.start() }
        return actualVideoPort
    }

    fun stop() {
        if (!running.compareAndSet(true, false)) return
        keyframeGate.reset()
        try { videoSocket?.close() } catch (_: Exception) {}
        try { audioSocket?.close() } catch (_: Exception) {}
        videoThread?.join(500)
        audioThread?.join(500)
        timeoutThread?.join(200)
        statsThread?.join(200)
        videoSocket = null; audioSocket = null
        videoThread = null; audioThread = null; timeoutThread = null; statsThread = null
    }

    /** AUTH_OK/RESUME_OK 后注入会话标签与密钥；surface 重建后调用可恢复解码。 */
    fun applySession(tag: Int, keys: SessionKeys, protoVersion: Int = 1) {
        this.protoVersion = protoVersion
        videoKey = keys.videoKey
        videoSalt = keys.videoSalt
        audioKey = keys.audioKey
        audioSalt = keys.audioSalt
        // 新 sessionTag 是新 epoch：清空重放窗口、组帧状态与缺片请求节流
        videoReplay.reset()
        audioReplay.reset()
        // 组帧窗口也必须复位：发送端重建后 frameId 从头开始，旧的 highestFrameId 会把
        // 新 epoch 的所有分片判成"窗口外旧帧"丢掉（重连后 fps 恒 0 的真机根因）。
        videoAssembler.reset()
        keyframeGate.reset()
        gapNack.reset()
        fecDecoder.reset()
        trendEstimator.reset()
        timestampUnwrapper.reset()
        highestVideoFrameId = -1
        synchronized(sendTsLock) { recentFrameSendTs.clear() }
        lastUnwrappedSendTs = 0L
        consecutiveLostFrames = 0
        expectedPackets.set(0)
        uniqueReceived.set(0)
        maxSeqSeen = -1
        audioPackets.set(0)
        audioFrames.set(0)
        audioDecryptFail.set(0)
        sessionTag = tag
        // 只打印长度，绝不打印密钥内容：用于判断"密钥没注入"导致的解密失败
        Log.i(TAG, "lsc.rx: 注入会话 tag=${hex32(tag)} proto=v$protoVersion videoKey=${keys.videoKey.size}B " +
            "videoSalt=${keys.videoSalt.size}B audioKey=${keys.audioKey.size}B " +
            "videoPort=$actualVideoPort")
    }

    /** 会话结束：清空标签与密钥，避免旧包被误收 */
    fun clearSession() {
        sessionTag = 0
        protoVersion = 1
        videoKey = ByteArray(0); videoSalt = ByteArray(0)
        audioKey = ByteArray(0); audioSalt = ByteArray(0)
        videoReplay.reset(); audioReplay.reset()
        videoAssembler.reset()
        keyframeGate.reset()
        gapNack.reset()
        fecDecoder.reset()
        trendEstimator.reset()
        timestampUnwrapper.reset()
        highestVideoFrameId = -1
        synchronized(sendTsLock) { recentFrameSendTs.clear() }
        lastUnwrappedSendTs = 0L
        consecutiveLostFrames = 0
        expectedPackets.set(0)
        uniqueReceived.set(0)
        maxSeqSeen = -1
    }

    private fun threadLoop(
        name: String,
        socket: DatagramSocket,
        isVideo: Boolean,
        handler: (MediaPacket) -> Unit,
    ): Thread {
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
                        // 畸形包：前 3 次打印长度与原因，避免"包到了但被 parse 丢掉"被误判成没网
                        if (isVideo) {
                            val n = malformedPackets.incrementAndGet()
                            if (n <= MAX_LOGGED_FAILURES) {
                                Log.w(TAG, "lsc.rx: 畸形视频包 #$n len=$len " +
                                    "src=${packet.address?.hostAddress}:${packet.port} " +
                                    "reason=${e.javaClass.simpleName}: ${e.message}")
                            }
                        }
                        continue
                    }
                    if (isVideo) {
                        // pkts/bytes 在过滤前统计：用于区分"包没到"与"包到了被丢"
                        rxPackets.incrementAndGet()
                        rxBytes.addAndGet(len.toLong())
                        lastPacketSeq = pkt.packetSeq
                        if (!firstVideoPacketLogged) {
                            firstVideoPacketLogged = true
                            Log.i(TAG, "lsc.rx: 首包到达 src=${packet.address?.hostAddress}:${packet.port} " +
                                "len=$len payloadType=${pkt.payloadType}(${payloadTypeName(pkt.payloadType)}) " +
                                "keyframe=${pkt.keyframe} config=${pkt.config} frameId=${pkt.frameId} " +
                                "frag=${pkt.fragIndex}/${pkt.fragCount} seq=${pkt.packetSeq} " +
                                "sessionTag=${hex32(pkt.sessionTag)} rxSessionTag=${hex32(sessionTag)}")
                        }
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
        if (sessionTag == 0 || pkt.sessionTag != sessionTag) {
            // 无会话/旧 sessionTag：包已到达但被过滤（黑屏常见原因之一）
            val n = tagDrops.incrementAndGet()
            if (n <= MAX_LOGGED_FAILURES) {
                Log.w(TAG, "lsc.rx: 丢弃 sessionTag 不匹配 #$n seq=${pkt.packetSeq} " +
                    "pktTag=${hex32(pkt.sessionTag)} rxTag=${hex32(sessionTag)}")
            }
            return
        }
        if (pkt.payloadType != Protocol.PAYLOAD_H264 && pkt.payloadType != Protocol.PAYLOAD_H265) {
            val n = typeDrops.incrementAndGet()
            if (n <= MAX_LOGGED_FAILURES) {
                Log.w(TAG, "lsc.rx: 丢弃非视频 payloadType #$n seq=${pkt.packetSeq} " +
                    "payloadType=${pkt.payloadType}")
            }
            return
        }
        // V2 FEC parity 包：恒明文；不走解密/重放窗口/空洞 NACK/丢包与抖动统计，直接进 FEC 恢复器
        if (pkt.fec) {
            if (!pkt.encrypted && protoVersion >= Protocol.PROTO_V2) {
                try {
                    // parity 包的 sendTs 不在 unwrapper 主序列里推进；优先复用同帧已展开时间戳，
                    // 无数据帧记录时退回最近展开值（最终兜底原始 u32）
                    val cachedTs = lookupFrameSendTs(pkt.frameId)
                    val paritySendTs = cachedTs
                        ?: lastUnwrappedSendTs.takeIf { it > 0L }
                        ?: (pkt.sendTsUs.toLong() and 0xFFFFFFFFL)
                    fecDecoder.offerParity(
                        frameId = pkt.frameId,
                        parityIndex = pkt.fragIndex,
                        payload = pkt.payload,
                        packetSeq = pkt.packetSeq,
                        nowMs = System.currentTimeMillis(),
                        keyframe = pkt.keyframe,
                        sendTsUs = paritySendTs,
                    )
                } catch (_: Exception) {
                }
            }
            return
        }

        // 抖动统计（仅正常数据分片；FEC parity 已在上方 return）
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

        // 解密（视频密钥，AAD=24B 头）；未带加密标志的包直通（规范 §7：
        // PC 对 4K/≥30Mbps 高码率会话关闭媒体加密，控制通道仍加密+认证）
        val plain: ByteArray
        if (!pkt.encrypted) {
            plain = pkt.payload
        } else {
            try {
                plain = MediaCodec.decryptPayload(pkt, videoKey, videoSalt)
            } catch (e: Exception) {
                // GCM 失败：丢弃并计数；前 3 次打印 seq 与原因（密钥错/包损坏都会走到这里）
                lostCount.incrementAndGet()
                val n = decryptFailures.incrementAndGet()
                if (n <= MAX_LOGGED_FAILURES) {
                    Log.w(TAG, "lsc.rx: 解密失败 #$n seq=${pkt.packetSeq} frameId=${pkt.frameId} " +
                        "frag=${pkt.fragIndex}/${pkt.fragCount} cipherLen=${pkt.payload.size} " +
                        "keyLen=${videoKey.size} saltLen=${videoSalt.size} " +
                        "reason=${e.javaClass.simpleName}: ${e.message}")
                }
                return
            }
        }
        val payload = plain
        // 记录配置包声明的编码类型（解码器据此选 mime，优先于任何本地偏好）
        if (pkt.config) lastConfigPayloadType = pkt.payloadType

        // 包级空洞检测（RTT 级恢复）：每个成功解密的包（含 RETRANSMIT）都送入，
        // 发现序号缺口就安排 5ms 后 NACK，由 10ms 定时线程驱动重发与退避。
        try {
            dispatchGapNacks(
                gapNack.onPacket(
                    pkt.packetSeq, pkt.frameId, pkt.fragIndex, pkt.fragCount,
                    System.currentTimeMillis(),
                )
            )
        } catch (_: Exception) {
        }

        // 重放窗口判定
        val seq64 = pkt.packetSeq.toLong() and 0xFFFFFFFFL
        // 丢包率统计：序号跨度 = 应到包数增量（重传复用同一序号，不会虚增）
        val prevMax = maxSeqSeen
        if (prevMax < 0) {
            maxSeqSeen = seq64
            expectedPackets.addAndGet(1)
        } else if (seq64 > prevMax) {
            expectedPackets.addAndGet(seq64 - prevMax)
            maxSeqSeen = seq64
        }
        val isNew = videoReplay.accept(seq64)
        if (isNew) uniqueReceived.incrementAndGet()
        if (!isNew) {
            // 已见过：仅 RETRANSMIT/CONFIG 且组帧仍缺失时接受（组帧器去重）
            if (!(pkt.retransmit || pkt.config)) return
            // 重传包重新用已缓存的该帧 64 位 sendTs（绝不重复喂 unwrapper 打乱基准）
            val sendTsRetx = lookupFrameSendTs(pkt.frameId)
                ?: lastUnwrappedSendTs.takeIf { it > 0L }
                ?: (pkt.sendTsUs.toLong() and 0xFFFFFFFFL)
            if (!videoAssembler.offerIfMissing(pkt.frameId, pkt.fragIndex, pkt.fragCount, payload, pkt.keyframe, pkt.config, pkt.marker, sendTsRetx)) {
                return
            }
            recoveredCount.incrementAndGet()
            if (protoVersion >= Protocol.PROTO_V2) {
                fecDecoder.offerData(
                    pkt.frameId, pkt.fragIndex, pkt.fragCount, payload, pkt.keyframe,
                    sendTsRetx, pkt.packetSeq - pkt.fragIndex, System.currentTimeMillis(),
                )
            }
            videoAssembler.offer(pkt.frameId, pkt.fragIndex, pkt.fragCount, payload, pkt.keyframe, pkt.config, pkt.marker, sendTsRetx)
            return
        }
        // 32 位 sendTsUs 展开为会话内单调 64 位微秒（回绕安全，JitterBuffer 按 Long 比较天然免疫回绕）
        val sendTs = timestampUnwrapper.unwrap(pkt.sendTsUs)
        lastUnwrappedSendTs = sendTs
        recordFrameSendTs(pkt.frameId, sendTs)
        if (pkt.frameId > highestVideoFrameId) highestVideoFrameId = pkt.frameId
        // 到达延迟趋势（trendline）：记录到达时刻与展开后的发送时刻
        trendEstimator.onPacket(sendTs, now)
        // V2：数据分片喂给 FEC 恢复器（正常组帧路径仍走 videoAssembler.offer）
        if (protoVersion >= Protocol.PROTO_V2) {
            fecDecoder.offerData(
                pkt.frameId, pkt.fragIndex, pkt.fragCount, payload, pkt.keyframe,
                sendTs, pkt.packetSeq - pkt.fragIndex, System.currentTimeMillis(),
            )
        }
        videoAssembler.offer(pkt.frameId, pkt.fragIndex, pkt.fragCount, payload, pkt.keyframe, pkt.config, pkt.marker, sendTs)
    }

    /** 10ms 定时线程调用：把到期的空洞 NACK 分发给上层（FeedbackSender 单发，由 tracker 退避） */
    private fun flushGapNacks() {
        dispatchGapNacks(gapNack.poll(System.currentTimeMillis()))
    }

    private fun dispatchGapNacks(requests: List<GapNackTracker.NackRequest>) {
        if (requests.isEmpty()) return
        val l = listener ?: return
        for (r in requests) l.onGapNackNeeded(r.frameId, r.fragCount, r.missingFrags)
    }

    private fun handleAudio(pkt: MediaPacket) {
        if (sessionTag == 0 || pkt.sessionTag != sessionTag) return
        if (pkt.payloadType != Protocol.PAYLOAD_OPUS) return
        audioPackets.incrementAndGet()
        val plain: ByteArray
        if (!pkt.encrypted) {
            plain = pkt.payload   // 明文直通（与视频同一策略，见 handleVideo）
        } else {
            try {
                plain = MediaCodec.decryptPayload(pkt, audioKey, audioSalt)
            } catch (e: Exception) {
                val n = audioDecryptFail.incrementAndGet()
                if (n <= MAX_LOGGED_FAILURES) {
                    Log.w(TAG, "lsc.audio: 音频解密失败 #$n seq=${pkt.packetSeq} frameId=${pkt.frameId} " +
                        "keyLen=${audioKey.size} saltLen=${audioSalt.size}")
                }
                return
            }
        }
        val seq64 = pkt.packetSeq.toLong() and 0xFFFFFFFFL
        if (!audioReplay.accept(seq64)) return
        // 音频包不组帧：单包即一帧（Opus 20ms 单包）；大静音包由解码器按包内帧数展开
        audioFrames.incrementAndGet()
        listener?.onAudioFrame(pkt.frameId, plain)
    }

    fun currentStats(): Stats {
        val recv = uniqueReceived.get()
        val expected = expectedPackets.get()
        return Stats(
            recvPackets = recv,
            // 累计丢失 = 应到 - 唯一收到（下限 0；重传补回的包在应到里本来就只有一份，天然计入“已恢复”）
            lostPackets = (expected - recv).coerceAtLeast(0),
            recoveredPackets = recoveredCount.get(),
            jitterMs = (jitterUs.get() / 1000).toInt().coerceIn(0, 0xFFFF),
            lastArrivalDeltaUs = 0,
        )
    }

    /** 通过 Listener 周期回调统计（由调用方定时触发） */
    fun emitStats() = listener?.onStats(currentStats())

    /** 当前到达延迟趋势估计（ms，正=排队延迟上升，负=排空），用于 STATS_FAST */
    fun currentTrendDelayMs(): Int = trendEstimator.currentTrendDelayMs()

    /** 当前已见最大视频帧号（STATS_FAST frameId 诊断用） */
    fun highestFrameId(): Int = highestVideoFrameId

    /** lsc.rx 诊断快照（播放页状态条按两次采样差算 rx= pkts/s） */
    fun rxSnapshot(): RxSnapshot = RxSnapshot(
        packets = rxPackets.get(),
        bytes = rxBytes.get(),
        decryptFail = decryptFailures.get(),
        frames = assembledFrames.get(),
        lastSeq = lastPacketSeq,
        sessionTag = sessionTag,
    )

    /** 每 2s 一行；格式固定，方便测试者 grep `lsc.rx: pkts=` */
    private fun logStats() {
        Log.i(TAG, "lsc.rx: pkts=${rxPackets.get()} bytes=${rxBytes.get()} " +
            "decryptFail=${decryptFailures.get()} frames=${assembledFrames.get()} " +
            "lastSeq=$lastPacketSeq sessionTag=${hex32(sessionTag)} " +
            "audioPkts=${audioPackets.get()} audioFrames=${audioFrames.get()} " +
            "audioFail=${audioDecryptFail.get()}")
    }

    private fun hex32(v: Int): String = String.format("%08x", v)

    private fun payloadTypeName(t: Int): String = when (t) {
        Protocol.PAYLOAD_H264 -> "H264"
        Protocol.PAYLOAD_H265 -> "H265"
        Protocol.PAYLOAD_OPUS -> "OPUS"
        else -> "UNKNOWN"
    }
}
