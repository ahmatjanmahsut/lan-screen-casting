package com.lanscreen.tv.session

import android.content.Context
import android.net.ConnectivityManager
import android.net.Network
import android.net.NetworkCapabilities
import android.util.Log
import com.lanscreen.tv.control.ControlClient
import com.lanscreen.tv.control.ControlEvent
import com.lanscreen.tv.proto.DeviceInfo
import com.lanscreen.tv.proto.Protocol
import com.lanscreen.tv.proto.ProtocolException
import com.lanscreen.tv.proto.StreamConfig
import com.lanscreen.tv.security.ServerPinStore
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.cancel
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import java.security.SecureRandom

/**
 * 会话控制器（A07）：客户端状态机 + 退避重连 + resume。
 *
 * 流程：connect(device) → CONNECTING → HANDSHAKE（ControlClient.start）
 *   → TRUST_PROMPT（首次）/ PAIRING（配对码）/ AUTH → STREAMING
 * 断线 → RECONNECTING（退避 0.5/1/2/4/8/10s ±20%）→ 有 resume token 先 RESUME_REQ，
 * 失败（0x100B）回退完整握手。
 */
class SessionController(
    context: Context,
    private val pinStore: ServerPinStore,
    videoPort: Int = Protocol.PORT_VIDEO,
) {
    companion object {
        private const val TAG = "SessionController"
        /** DISCONNECT reason：1=用户正常断开，2=超时/网络错误（规范 tags.md 0x0032） */
        const val DISCONNECT_REASON_USER = 1

        /**
         * B1-TV：PC 端检测到双端 PSK 不一致时回 ERROR 0x1005，
         * error_text 固定携带该标记（见 windows-client ControlServer.cpp:208）。
         * TV 收到即清除本端凭据并走全新配对（一次连接内完成重配）。
         */
        const val PSK_MISMATCH_MARKER = "psk_mismatch_please_repair"

        /**
         * B1-TV 自愈判定的**纯文本半边**（复核修复：拆码/文本两个函数）——
         * error_text 带 psk_mismatch 标记即视为 PC 端明确报告双端 PSK 不一致，
         * 不限定错误码（防御 PC 端改用其它错误码携带同一标记）。
         * 在 `when(ev.code)` 的任何分支都可安全调用（不再有恒 false 死分支）。
         */
        fun textIndicatesPskMismatch(text: String): Boolean = text.contains(PSK_MISMATCH_MARKER)

        /** 完整判定（0x1005 AUTH_FAILED 且带标记）；供单测与"是否 pskMismatch 语义"确认 */
        fun isPskMismatchAuthFailed(code: Int, text: String): Boolean =
            code == Protocol.ERR_AUTH_FAILED && textIndicatesPskMismatch(text)
    }

    private val appContext = context.applicationContext
    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.IO)

    /**
     * B3：forgetPc() 时的"断开存活会话"接线 —— 注册到 ServerPinStore 的进程级槽位。
     * 清除配对（设置页/设备页/自愈）会触发这里：先清内存 resumeToken（旧 token 已无对应
     * PSK，继续 RESUME 必失败），再发 DISCONNECT 并断开当前连接、取消重连计划。
     * 状态置回 RECONNECTING（复核修复：否则播放页仍存活时 UI 停在 STREAMING"已连接"假象，
     * 统计定时器继续跑而 socket 已断）。退避计数一并清零，使后续重建立即进行。
     * 注意：调用方可能是本控制器自身（自愈路径先 forgetPc），所有操作都必须可重入。
     */
    private val sessionDisconnector = object : ServerPinStore.SessionDisconnector {
        override fun onPairingCredentialsCleared() {
            Log.w(TAG, "配对凭据已清除 → 断开存活会话并清 resume token")
            resumeToken = ByteArray(0)
            try { client?.sendDisconnect() } catch (_: Exception) {}
            client?.close()
            client = null
            reconnectJob?.cancel()
            reconnectJob = null
            reconnect.reset()
            _reconnectIn.value = 0
            _state.value = SessionState.RECONNECTING
        }
    }

    init {
        // B3：经本次构造传入的 pinStore 实例注册（register/unregister 是 ServerPinStore
        // 实例方法；槽位本身是伴生对象持有的进程级单槽）
        pinStore.registerActiveSession(sessionDisconnector)
    }

    /** 视频接收端口：媒体 socket 实际绑定后再更新（可能因端口冲突回退） */
    @Volatile var videoPort: Int = videoPort

    /**
     * 服务端 STREAM_CONFIG_ACK 实际生效的编码格式。
     * 客户端请求里可能偏好 H.265，但服务端可能协商为 H.264；解码器必须按此值配置，
     * 否则会用错解码器（真机复现：请求 H.265、服务端发 H.264 → HEVC 解码器报错 → 黑屏）。
     */
    @Volatile var negotiatedCodec: com.lanscreen.tv.proto.Codec = com.lanscreen.tv.proto.Codec.AUTO

    private val _state = MutableStateFlow(SessionState.IDLE)
    val state: StateFlow<SessionState> get() = _state

    private val _stateText = MutableStateFlow("")
    val stateText: StateFlow<String> get() = _stateText

    private val _reconnectIn = MutableStateFlow(0L)   // 剩余重连等待 ms
    val reconnectIn: StateFlow<Long> get() = _reconnectIn

    private val _lastError = MutableStateFlow<Pair<Int, String>?>(null)
    val lastError: StateFlow<Pair<Int, String>?> get() = _lastError

    /** 当前配对策略（1=SAS/2=PIN），UI 据此决定是否弹 PIN 输入 */
    private val _pairingPolicy = MutableStateFlow(0)
    val pairingPolicy: StateFlow<Int> get() = _pairingPolicy

    /** 最近一次 PONG 计算的 RTT（ms），供 STATS_REPORT 使用 */
    private val _rttMs = MutableStateFlow(0)
    val rttMs: StateFlow<Int> get() = _rttMs

    /** 服务端确认的实际音频状态（STREAM_CONFIG_ACK.audio）；驱动 TV 端 AudioPlayer 启停 */
    private val _audioActive = MutableStateFlow(false)
    val audioActive: StateFlow<Boolean> get() = _audioActive

    /** V2 流参数（STREAM_CONFIG_ACK / STREAM_START 携带 width/height 时更新；驱动解码器热切换） */
    private val _streamParams = MutableStateFlow(StreamParams())
    val streamParams: StateFlow<StreamParams> get() = _streamParams

    /** STATS_REPORT 上报周期 ms（默认 500；收到 0x0076 在 [50,2000] 时更新） */
    @Volatile var statsIntervalMs: Int = 500

    /** 最近解码耗时均值（PlaybackActivity onDecodeTime 回写，供 STATS_FAST decode_ms_avg） */
    @Volatile var lastDecodeMsAvg: Int = 0

    /** STATS_FAST 数据源（PlaybackActivity 注入：读 receiver.currentStats/trend/深度） */
    @Volatile var statsFastSource: (() -> StatsFastSource?)? = null

    /** STATS_FAST 发送端（PlaybackActivity 注入：调 feedbackSender.sendStatsFast） */
    @Volatile var statsFastSink: ((lossPermille: Int, intervalLost: Int, intervalRecv: Int, jitterMs: Int,
        trendDelayMs: Int, decodeMsAvg: Int, bufferFrames: Int, highestFrameId: Int) -> Unit)? = null

    /** 会话协商版本（HELLO_ACK/RESUME 后 1 或 2） */
    @Volatile private var sessionProtoVersion: Int = Protocol.PROTO_V1
    @Volatile private var currentSessionTag: Int = 0
    private var statsFastJob: Job? = null

    fun sessionProtoVersion(): Int = sessionProtoVersion
    fun currentSessionTag(): Int = currentSessionTag

    @Volatile private var client: ControlClient? = null
    private var device: DeviceInfo? = null
    private val reconnect = ReconnectPolicy()
    private var reconnectJob: Job? = null
    private var eventsJob: Job? = null
    private var netCallback: ConnectivityManager.NetworkCallback? = null

    /** resume token（AUTH_OK 后保存，断线重连用） */
    @Volatile private var resumeToken: ByteArray = ByteArray(0)
    @Volatile private var resumeNonceC3: ByteArray = ByteArray(0)
    @Volatile private var currentConfig: StreamConfig = StreamConfig()

    /** 外部可注入的回调：拿到视频流端口/会话 tag 后启动媒体接收 */
    var onSessionReady: ((sessionTag: Int, feedbackPort: Int) -> Unit)? = null
    var onClosed: (() -> Unit)? = null

    // 所有属性（尤其 _state/_streamParams/statsFastJob）初始化完成后再启动状态订阅，
    // 避免 init 文本顺序早于 _state 赋值导致 IO 线程读到未初始化字段。
    init {
        // V2 STATS_FAST 循环：仅 STREAMING 且会话版本 >= 2 时运行，否则停止
        scope.launch {
            _state.collect { st -> syncStatsFastLoop(st) }
        }
    }

    // ---- 网络监听：网络恢复立即重试 ----
    fun registerNetworkCallback() {
        val cm = appContext.getSystemService(Context.CONNECTIVITY_SERVICE) as ConnectivityManager
        val cb = object : ConnectivityManager.NetworkCallback() {
            override fun onAvailable(network: Network) {
                Log.i(TAG, "网络恢复，立即重试")
                reconnectNow()
            }
        }
        netCallback = cb
        try {
            cm.registerDefaultNetworkCallback(cb)
        } catch (e: Exception) {
            Log.w(TAG, "网络回调注册失败", e)
        }
    }

    fun unregisterNetworkCallback() {
        netCallback?.let {
            try {
                (appContext.getSystemService(Context.CONNECTIVITY_SERVICE) as ConnectivityManager)
                    .unregisterNetworkCallback(it)
            } catch (_: Exception) {}
        }
        netCallback = null
    }

    // ================= 连接入口 =================

    fun connect(deviceId: DeviceInfo) {
        this.device = deviceId
        com.lanscreen.tv.diagnostics.AppLog.event("session",
            "connect(${deviceId.name}) host=${deviceId.host}:${deviceId.controlPort} id=${deviceId.id}")
        _lastError.value = null
        _state.value = SessionState.CONNECTING
        _stateText.value = "正在连接 ${deviceId.name}…"
        startClient()
    }

    /** 发现层预置指纹（交叉校验用，不能替代 TOFU 人工确认） */
    @Volatile private var expectedFingerprint: ByteArray? = null

    fun setExpectedFingerprint(fp: ByteArray?) { expectedFingerprint = fp }

    private fun startClient() {
        val dev = device ?: return
        client?.close()
        val c = ControlClient(pinStore, videoPort)
        c.expectedFingerprint = expectedFingerprint
        client = c
        observeEvents(c)
        val token = resumeToken
        com.lanscreen.tv.diagnostics.AppLog.event("session",
            "startClient videoPort=$videoPort resume=${if (token.isNotEmpty()) "yes(${token.size}B)" else "no"}")
        scope.launch {
            try {
                _state.value = SessionState.CONNECTING
                if (token.isNotEmpty()) {
                    // 有 resume token：新 TCP 上直接 RESUME_REQ（明文），成功后派生新会话密钥
                    val nonceC3 = ByteArray(16).also { java.security.SecureRandom().nextBytes(it) }
                    resumeNonceC3 = nonceC3
                    Log.i(TAG, "尝试 RESUME proto=$sessionProtoVersion")
                    val started = c.startResume(dev, token, nonceC3, videoPort, sessionProtoVersion)
                    if (!started) {
                        resumeToken = ByteArray(0)
                        startClient()
                    }
                } else {
                    c.start(dev, videoPort)
                }
                // start() 内部 receiveLoop 运行在 scope；连接成功后 Handshake 由事件驱动
            } catch (e: ProtocolException) {
                _lastError.value = Protocol.ERR_MALFORMED to (e.message ?: "协议错误")
                _state.value = SessionState.RECONNECTING
                scheduleReconnect()
            } catch (e: Exception) {
                Log.w(TAG, "连接失败", e)
                com.lanscreen.tv.diagnostics.AppLog.event("session",
                    "连接失败: ${e.javaClass.simpleName}: ${e.message}")
                _lastError.value = Protocol.ERR_NETWORK to (e.message ?: "网络错误")
                _state.value = SessionState.RECONNECTING
                scheduleReconnect()
            }
        }
    }

    private fun observeEvents(c: ControlClient) {
        // 取消上一次收集协程，避免每次重连都留下永不结束的 collect
        eventsJob?.cancel()
        eventsJob = scope.launch {
            c.events.collect { ev ->
                when (ev) {
                    is ControlEvent.TrustPrompt -> {
                        com.lanscreen.tv.diagnostics.AppLog.event("session", "状态→TRUST_PROMPT")
                        _state.value = SessionState.TRUST_PROMPT
                        _stateText.value = ev.fingerprint
                    }
                    is ControlEvent.PairingCode -> {
                        com.lanscreen.tv.diagnostics.AppLog.event("session", "状态→PAIRING policy=${ev.policy}")
                        _pairingPolicy.value = ev.policy
                        _state.value = SessionState.PAIRING
                        _stateText.value = ev.digits
                    }
                    is ControlEvent.PairResult -> {
                        com.lanscreen.tv.diagnostics.AppLog.event("session", "状态→AUTH（配对成功）")
                        _state.value = SessionState.AUTH
                        _stateText.value = "配对成功，正在认证…"
                    }
                    is ControlEvent.Pong -> {
                        _rttMs.value = ev.rttMs
                    }
                    is ControlEvent.Heartbeat -> {                        when (ev.level) {
                            0 -> if (_state.value == SessionState.DEGRADED) _state.value = SessionState.STREAMING
                            1 -> {
                                if (_state.value == SessionState.STREAMING) _state.value = SessionState.DEGRADED
                                _stateText.value = "网络劣化（6s 无心跳）"
                            }
                            else -> {
                                _state.value = SessionState.DEGRADED
                                _stateText.value = "会话挂起（10s 无心跳）"
                            }
                        }
                    }
                    is ControlEvent.AuthOk -> {
                        com.lanscreen.tv.diagnostics.AppLog.event("session",
                            "状态→STREAMING sessionTag=${ev.sessionTag} feedbackPort=${ev.feedbackPort} resumeToken=${ev.resumeToken.size}B proto=${c.protoVersion()}")
                        reconnect.reset()
                        resumeToken = if (ev.resumeToken.isNotEmpty()) ev.resumeToken else ByteArray(0)
                        currentSessionTag = ev.sessionTag
                        sessionProtoVersion = c.protoVersion()
                        _state.value = SessionState.STREAMING
                        _stateText.value = "已连接"
                        // 新会话尚未下发配置：音频等待 STREAM_CONFIG_ACK 的实际值
                        _audioActive.value = false
                        onSessionReady?.invoke(ev.sessionTag, ev.feedbackPort)
                    }
                    is ControlEvent.StreamConfigAck -> {
                        negotiatedCodec = com.lanscreen.tv.proto.Codec.from(ev.codec)
                        com.lanscreen.tv.diagnostics.AppLog.event("session",
                            "STREAM_CONFIG_ACK codec=${negotiatedCodec} ${ev.width}x${ev.height}@${ev.fps} audio=${ev.audio}")
                        _stateText.value = "画质已生效 ${ev.width}x${ev.height}@${ev.fps}"
                        _audioActive.value = ev.audio
                    }
                    is ControlEvent.StreamStart -> {
                        com.lanscreen.tv.diagnostics.AppLog.event("session", "STREAM_START（等待视频流）")
                        _stateText.value = "等待视频流…"
                    }
                    is ControlEvent.StreamParamsUpdate -> {
                        // 仅 V2 会话处理（V1 无 0x0079/0x0076，保持既有 STREAM_CONFIG_ACK 路径，不触发解码器重建）
                        if (sessionProtoVersion >= Protocol.PROTO_V2 &&
                            (ev.sessionTag == 0 || currentSessionTag == 0 || ev.sessionTag == currentSessionTag)) {
                            val codec = if (ev.codec != 0) com.lanscreen.tv.proto.Codec.from(ev.codec) else negotiatedCodec
                            if (ev.codec != 0) negotiatedCodec = codec
                            _audioActive.value = ev.audio
                            if (ev.statsIntervalMs in 50..2000) statsIntervalMs = ev.statsIntervalMs
                            val prev = _streamParams.value
                            val next = StreamParams(
                                width = if (ev.width > 0) ev.width else prev.width,
                                height = if (ev.height > 0) ev.height else prev.height,
                                fps = if (ev.fps > 0) ev.fps else prev.fps,
                                bitrateKbps = if (ev.bitrateKbps > 0) ev.bitrateKbps else prev.bitrateKbps,
                                codec = if (ev.codec != 0) codec else prev.codec,
                                qosAction = ev.qosAction,
                                sessionTag = ev.sessionTag,
                            )
                            _streamParams.value = next
                            _stateText.value = when {
                                ev.qosAction > 0 -> "画质已自适应 ${next.width}x${next.height}@${next.fps}"
                                else -> "画质已生效 ${next.width}x${next.height}@${next.fps}"
                            }
                            com.lanscreen.tv.diagnostics.AppLog.event("session",
                                "StreamParamsUpdate codec=${next.codec} ${next.width}x${next.height}@${next.fps} " +
                                    "bitrate=${next.bitrateKbps} qos=${ev.qosAction} statsInterval=${statsIntervalMs}")
                        }
                    }
                    is ControlEvent.LayoutUpdate -> {
                        _stateText.value = when (ev.sourceState) {
                            2 -> "窗口已最小化，画面暂停"
                            3 -> "源已失效，已回退主屏镜像"
                            4 -> "源已丢失"
                            else -> ""
                        }
                    }
                    is ControlEvent.Error -> {
                        com.lanscreen.tv.diagnostics.AppLog.event("session",
                            "ERROR code=0x${Integer.toHexString(ev.code)} text=${ev.text}")
                        _lastError.value = ev.code to ev.text
                        when (ev.code) {
                            Protocol.ERR_IDENTITY_MISMATCH -> {
                                // 指纹不匹配：硬阻断，不重试
                                _state.value = SessionState.CLOSED
                                c.close()
                                onClosed?.invoke()
                            }
                            Protocol.ERR_RESUME_EXPIRED -> {
                                // resume 失效 → 回退完整握手
                                resumeToken = ByteArray(0)
                                startClient()
                            }
                            Protocol.ERR_AUTH_FAILED, Protocol.ERR_PAIRING_TIMEOUT -> {
                                // 自愈：双方凭据不一致（重装/清数据/残留 resume）。
                                // 清掉本地 PSK 后走完整配对，避免"以为已配对"死循环。
                                // pskMismatch=文本带标记（PC 端明确报告双端 PSK 不一致）。
                                authFailSelfHeal(c, ev.text, textIndicatesPskMismatch(ev.text))
                            }
                            else -> {
                                // B1-TV 防御兜底（复核修复：改为"仅看文本"，不再恒 false）——
                                // PC 端若改用其它错误码携带 psk_mismatch 标记，同样触发自愈。
                                if (textIndicatesPskMismatch(ev.text)) {
                                    authFailSelfHeal(c, ev.text, pskMismatch = true)
                                } else {
                                    _state.value = SessionState.RECONNECTING
                                    scheduleReconnect()
                                }
                            }
                        }
                    }
                    is ControlEvent.Disconnected -> {
                        com.lanscreen.tv.diagnostics.AppLog.event("session",
                            "Disconnected → RECONNECTING（当前状态=${_state.value}）")
                        if (_state.value != SessionState.CLOSED) {
                            _state.value = SessionState.RECONNECTING
                            scheduleReconnect()
                        }
                    }
                    else -> Unit
                }
            }
        }
    }

    // ================= 重连 =================

    /**
     * B1-TV 认证/配对失败自愈（原 245-253 分支提取复用，不新增状态机）：
     * forgetPc() 清全部配对凭据 → 清内存 resumeToken → RECONNECTING + startClient() 全新握手。
     * pskMismatch=true 表示 PC 端明确报告双端 PSK 不一致（psk_mismatch_please_repair）：
     * PC 已同步清掉本端旧配对（ControlServer.cpp），此时必须 reconnect.reset() 让全新配对
     * 立刻进行（0.5s 退避起步），不沿用对"网络抖动"的退避计数。
     */
    private fun authFailSelfHeal(client: ControlClient, text: String, pskMismatch: Boolean) {
        Log.w(TAG, "认证/配对失败，清除本地凭据后重新配对${if (pskMismatch) "（PC 报告 psk_mismatch）" else ""}: $text")
        com.lanscreen.tv.diagnostics.AppLog.event("session",
            "自愈：认证/配对失败 pskMismatch=$pskMismatch text=$text")
        try { pinStore.forgetPc() } catch (_: Exception) {}
        resumeToken = ByteArray(0)
        _state.value = SessionState.RECONNECTING
        if (pskMismatch) reconnect.reset()
        client.close()   // 该连接的 epoch/transcript 已不可用，全新连接重新握手
        startClient()
    }

    private fun scheduleReconnect() {
        if (reconnectJob?.isActive == true) return
        reconnectJob = scope.launch {
            while (isActive && _state.value == SessionState.RECONNECTING) {
                val wait = reconnect.nextDelayMs()
                Log.i(TAG, "第 ${reconnect.attempts} 次重连，等待 ${wait}ms")
                var waited = 0L
                while (waited < wait && _state.value == SessionState.RECONNECTING) {
                    val step = kotlin.math.min(200L, wait - waited)
                    delay(step)
                    waited += step
                    _reconnectIn.value = wait - waited
                }
                if (_state.value != SessionState.RECONNECTING) break
                _reconnectIn.value = 0
                if (resumeToken.isNotEmpty()) {
                    // 尝试 resume（在 startClient 前先发 RESUME_REQ —— 新连接里发）
                    Log.i(TAG, "使用 resume token 重连")
                }
                startClient()
                return@launch
            }
        }
    }

    /** 用户点击"立即重试" */
    fun reconnectNow() {
        if (_state.value == SessionState.RECONNECTING) {
            reconnectJob?.cancel()
            _reconnectIn.value = 0
            _state.value = SessionState.CONNECTING
            startClient()
        }
    }

    /** 首次 TOFU：确认信任该 PC 指纹 */
    fun confirmTrust() {
        client?.confirmTrust()
    }

    /** PIN 模式：提交用户输入的 6 位码 */
    fun submitPin(pin: String) {
        client?.submitPin(pin)
    }

    // ================= 配置 =================

    /** 画质变更（STREAMING 状态下发 STREAM_CONFIG） */
    fun setQuality(config: StreamConfig) {
        currentConfig = config
        // sendStreamConfig 内部是阻塞 socket 写，必须在 IO 线程（调用方在 UI 线程）
        scope.launch {
            try { client?.sendStreamConfig(config) } catch (e: Exception) { Log.w(TAG, "发送 STREAM_CONFIG 失败", e) }
        }
    }

    /** 关键帧请求 TCP 回退（UDP 反馈 100ms 无响应时调用） */
    fun requestKeyframeTcp(reason: Int) {
        scope.launch {
            try { client?.sendKeyframeReq(reason) } catch (e: Exception) { Log.w(TAG, "TCP 关键帧请求失败", e) }
        }
    }

    /**
     * TV→PC ERROR 上报（C1(c)：如 0x1008 UNSUPPORTED_CODEC）。
     * 调用方可能在 UDP 接收线程 —— socket 写必须经 IO 调度（与其他上行一致），避免并发写坏帧。
     */
    fun sendErrorToServer(code: Int, text: String) {
        scope.launch {
            try { client?.sendError(code, text) } catch (e: Exception) { Log.w(TAG, "ERROR 上报失败", e) }
        }
    }

    /** 统计上报（STATS_REPORT，周期由 statsIntervalMs 决定）；仅在已认证后发送，避免密钥未就绪抛异常 */
    fun reportStats(intervalMs: Int, recv: Long, lost: Long, recovered: Long,
                    decodeAvg: Int, decodeMax: Int, fps: Int, jitterMs: Int, rttMs: Int, bufferMs: Int) {
        val st = _state.value
        if (st != SessionState.STREAMING && st != SessionState.DEGRADED) return
        // 真机实测：UI 定时器在主线程调用本方法，sendStatsReport 的阻塞 socket 写会抛
        // NetworkOnMainThreadException（每 500ms 刷一条警告）。必须切到 IO 线程。
        scope.launch {
            try {
                client?.sendStatsReport(intervalMs, recv, lost, recovered, decodeAvg, decodeMax, fps, jitterMs, rttMs, bufferMs)
            } catch (e: Exception) {
                Log.w(TAG, "STATS_REPORT 发送失败", e)
            }
        }
    }

    /** 更新 STATS_FAST 150ms 快反馈循环的启停（仅 STREAMING 且会话版本 >= 2） */
    private fun syncStatsFastLoop(st: SessionState) {
        if (st == SessionState.STREAMING && sessionProtoVersion >= Protocol.PROTO_V2) {
            if (statsFastJob?.isActive == true) return
            statsFastJob = scope.launch {
                val self = kotlin.coroutines.coroutineContext[Job]
                var prevRecv = -1L
                var prevLost = -1L
                while (isActive && _state.value == SessionState.STREAMING &&
                    sessionProtoVersion >= Protocol.PROTO_V2) {
                    delay(150)
                    val src = statsFastSource?.invoke() ?: continue
                    if (prevRecv < 0) {
                        prevRecv = src.recvPackets
                        prevLost = src.lostPackets
                        continue
                    }
                    val recvDelta = (src.recvPackets - prevRecv).coerceAtLeast(0)
                    val lostDelta = (src.lostPackets - prevLost).coerceAtLeast(0)
                    prevRecv = src.recvPackets
                    prevLost = src.lostPackets
                    val total = recvDelta + lostDelta
                    val lossPermille = if (total > 0) {
                        ((lostDelta * 1000L) / total).toInt().coerceIn(0, 1000)
                    } else 0
                    statsFastSink?.invoke(
                        lossPermille,
                        lostDelta.coerceAtMost(Int.MAX_VALUE.toLong()).toInt(),
                        recvDelta.coerceAtMost(Int.MAX_VALUE.toLong()).toInt(),
                        src.jitterMs,
                        src.trendDelayMs,
                        lastDecodeMsAvg,
                        src.bufferFrames,
                        src.highestFrameId,
                    )
                }
                if (statsFastJob === self) statsFastJob = null
            }
        } else {
            statsFastJob?.cancel()
            statsFastJob = null
        }
    }

    /** 当前主机地址（反馈通道 retarget 用） */
    fun currentHost(): String = device?.host ?: ""

    /** 输入分发器绑定用（仅返回当前 ControlClient） */
    fun controlClient(): ControlClient? = client

    /** 媒体 socket 实际绑定端口（端口冲突回退后） */
    fun updateVideoPort(port: Int) {
        if (port > 0) videoPort = port
    }

    /** 会话密钥（AUTH_OK 后可取；未就绪返回 null） */
    fun sessionKeys(): com.lanscreen.tv.proto.SessionKeys? = client?.sessionKeys()

    // ================= 退出 =================

    /** 用户主动断开 */
    fun disconnect() {
        client?.sendDisconnect(DISCONNECT_REASON_USER, "TV 主动断开")
        closeAll()
    }

    /** 页面销毁：释放协程作用域（避免 Activity 重建时泄漏） */
    fun close() {
        // B3：注销进程级活跃会话槽 —— 本控制器已销毁，forgetPc() 不应再经它断开（否则
        // 会对一个已 close() 的实例重复调用，且 WeakReference 反而是善后问题的来源）
        pinStore.unregisterActiveSession(sessionDisconnector)
        closeAll()
        eventsJob?.cancel(); eventsJob = null
        reconnectJob?.cancel(); reconnectJob = null
        scope.cancel()
    }

    private fun closeAll() {
        _state.value = SessionState.CLOSED
        _audioActive.value = false
        reconnectJob?.cancel(); reconnectJob = null
        resumeToken = ByteArray(0)
        client?.close()
        client = null
        reconnect.reset()
        onClosed?.invoke()
    }
}

/** V2 流参数（STREAM_CONFIG_ACK / STREAM_START 下发） */
data class StreamParams(
    val width: Int = 0,
    val height: Int = 0,
    val fps: Int = 0,
    val bitrateKbps: Int = 0,
    val codec: com.lanscreen.tv.proto.Codec = com.lanscreen.tv.proto.Codec.AUTO,
    val qosAction: Int = 0,
    val sessionTag: Int = 0,
)

/** STATS_FAST 数据源快照（PlaybackActivity 从 StreamReceiver 采集） */
data class StatsFastSource(
    val recvPackets: Long,
    val lostPackets: Long,
    val jitterMs: Int,
    val trendDelayMs: Int,
    val bufferFrames: Int,
    val highestFrameId: Int,
)
