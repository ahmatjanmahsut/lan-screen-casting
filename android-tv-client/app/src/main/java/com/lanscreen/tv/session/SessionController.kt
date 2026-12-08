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
    }

    private val appContext = context.applicationContext
    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.IO)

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
        scope.launch {
            try {
                _state.value = SessionState.CONNECTING
                if (token.isNotEmpty()) {
                    // 有 resume token：新 TCP 上直接 RESUME_REQ（明文），成功后派生新会话密钥
                    val nonceC3 = ByteArray(16).also { java.security.SecureRandom().nextBytes(it) }
                    resumeNonceC3 = nonceC3
                    Log.i(TAG, "尝试 RESUME")
                    val started = c.startResume(dev, token, nonceC3)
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
                        _state.value = SessionState.TRUST_PROMPT
                        _stateText.value = ev.fingerprint
                    }
                    is ControlEvent.PairingCode -> {
                        _pairingPolicy.value = ev.policy
                        _state.value = SessionState.PAIRING
                        _stateText.value = ev.digits
                    }
                    is ControlEvent.PairResult -> {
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
                        reconnect.reset()
                        resumeToken = if (ev.resumeToken.isNotEmpty()) ev.resumeToken else ByteArray(0)
                        _state.value = SessionState.STREAMING
                        _stateText.value = "已连接"
                        onSessionReady?.invoke(ev.sessionTag, ev.feedbackPort)
                    }
                    is ControlEvent.StreamConfigAck -> {
                        negotiatedCodec = com.lanscreen.tv.proto.Codec.from(ev.codec)
                        _stateText.value = "画质已生效 ${ev.width}x${ev.height}@${ev.fps}"
                    }
                    is ControlEvent.StreamStart -> {
                        _stateText.value = "等待视频流…"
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
                                Log.w(TAG, "认证/配对失败，清除本地凭据后重新配对: ${ev.text}")
                                try { pinStore.forgetPc() } catch (_: Exception) {}
                                resumeToken = ByteArray(0)
                                _state.value = SessionState.RECONNECTING
                                startClient()
                            }
                            else -> {
                                _state.value = SessionState.RECONNECTING
                                scheduleReconnect()
                            }
                        }
                    }
                    is ControlEvent.Disconnected -> {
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

    /** 统计上报（STATS_REPORT，500ms 周期）；仅在已认证后发送，避免密钥未就绪抛异常 */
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
        closeAll()
        eventsJob?.cancel(); eventsJob = null
        reconnectJob?.cancel(); reconnectJob = null
        scope.cancel()
    }

    private fun closeAll() {
        _state.value = SessionState.CLOSED
        reconnectJob?.cancel(); reconnectJob = null
        resumeToken = ByteArray(0)
        client?.close()
        client = null
        reconnect.reset()
        onClosed?.invoke()
    }
}
