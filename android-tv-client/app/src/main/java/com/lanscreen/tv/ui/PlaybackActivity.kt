package com.lanscreen.tv.ui

import android.app.AlertDialog
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.util.Log
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.SurfaceHolder
import android.view.SurfaceView
import android.view.View
import android.view.WindowManager
import android.widget.Button
import android.widget.EditText
import android.widget.LinearLayout
import android.widget.TextView
import androidx.appcompat.app.AppCompatActivity
import com.lanscreen.tv.R
import com.lanscreen.tv.control.ControlClient
import com.lanscreen.tv.input.InputDispatcher
import com.lanscreen.tv.media.AudioPlayer
import com.lanscreen.tv.media.FeedbackSender
import com.lanscreen.tv.media.JitterBuffer
import com.lanscreen.tv.media.StreamReceiver
import com.lanscreen.tv.media.VideoDecoder
import com.lanscreen.tv.proto.Codec
import com.lanscreen.tv.proto.Crypto
import com.lanscreen.tv.proto.DeviceInfo
import com.lanscreen.tv.proto.Protocol
import com.lanscreen.tv.proto.StreamConfig
import com.lanscreen.tv.security.KeystoreAeadStore
import com.lanscreen.tv.security.ServerPinStore
import com.lanscreen.tv.session.SessionController
import com.lanscreen.tv.session.SessionState
import com.lanscreen.tv.settings.QualityPresets
import com.lanscreen.tv.settings.SettingsStore
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.cancel
import kotlinx.coroutines.launch
import java.util.concurrent.Executors

/**
 * P-A3 播放页（§7.1）：
 * C01(全屏 Surface)→C14 统计条→C15 OSD。
 * 画面不可聚焦；OK 切换 C14/C15；返回结束会话（§7.1 TV 焦点）。
 * 保留 configChanges（§5.6/G7 恰好 1 处）；C14 显隐 5s 自动隐藏、任意按键切换（§6.14）。
 */
class PlaybackActivity : AppCompatActivity() {

    companion object {
        private const val TAG = "PlaybackActivity"
        const val EXTRA_DEVICE_HOST = "host"
        const val EXTRA_DEVICE_PORT = "port"
        const val EXTRA_DEVICE_NAME = "name"
        const val EXTRA_DEVICE_ID = "id"
        const val EXTRA_DEVICE_FP = "fp"
        const val EXTRA_NEED_CONSENT = "consent"
        private const val STATS_INTERVAL_MS = 500L
        private const val STATS_AUTO_HIDE_MS = 5000L
        /** 顶部 lsc.rx 状态条刷新周期 */
        private const val RX_STATUS_INTERVAL_MS = 1000L
        /** KEYFRAME_REQ reason（protocol.md §7.2：1 启动/2 丢包/3 解码错误/4 配置变更/5 恢复） */
        private const val KEYFRAME_REASON_STARTUP = 1
        private const val KEYFRAME_REASON_DECODE_ERROR = 3
    }

    private val uiScope = CoroutineScope(SupervisorJob() + Dispatchers.Main)
    private val handler = Handler(Looper.getMainLooper())
    private val decodeExecutor = Executors.newSingleThreadExecutor { r ->
        Thread(r, "lsc-playback-decode").apply { isDaemon = true }
    }

    private lateinit var surfaceView: SurfaceView
    private lateinit var overlay: View
    private lateinit var overlayText: TextView
    private lateinit var btnRetry: Button
    private lateinit var statsBar: View
    private lateinit var statLatency: TextView
    private lateinit var statFps: TextView
    private lateinit var statBitrate: TextView
    private lateinit var rxStatus: TextView
    private lateinit var osdPrompt: View
    private lateinit var controlIndicator: TextView

    private lateinit var pinStore: ServerPinStore
    private lateinit var settings: SettingsStore
    private lateinit var session: SessionController
    private var receiver: StreamReceiver? = null
    private var feedback: FeedbackSender? = null
    private var decoder: VideoDecoder? = null
    @Volatile private var audioPlayer: AudioPlayer? = null
    /** 最近一次下发给服务端的 audio 请求值（onResume 检测设置页开关变化用） */
    private var lastRequestedAudio: Boolean? = null
    private val jitter = JitterBuffer()
    private lateinit var inputDispatcher: InputDispatcher

    // 会话参数缓存（surface 重建 / resume 后需要重新 configure）
    @Volatile private var lastCsd: ByteArray? = null
    @Volatile private var lastConfig: StreamConfig = StreamConfig()
    /** 最近一个配置帧声明的视频编码（C1(c) 数据面守卫判定源；AUTO 时不拦截） */
    @Volatile private var lastVideoCodec: Codec = Codec.AUTO

    /** H.265 能力只探测一次（避免每 500ms 在主线程枚举 MediaCodecList） */
    private val supportsHevc: Boolean by lazy { VideoDecoder.probeHardwareDecoder("video/hevc") }

    // 统计
    private var rttMs = 0
    private var lastFrameCount = 0L
    private var lastFpsSampleMs = 0L
    private var currentFps = 0
    private var statsStarted = false
    private var statsVisible = false
    /** 本次播放是否已出过首帧（决定 STREAMING 时 overlay 是否还显示"等待画面"） */
    @Volatile private var firstFrameShown = false
    private var awaitingTrust = false
    private var pinDialogShown = false
    private var osdShownThisSession = false

    // 顶部 lsc.rx 状态条采样（独立于 C14 统计条，避免互相踩采样窗口）
    private var rxLastPackets = 0L
    private var rxLastFrames = 0L
    private var rxLastSampleMs = 0L
    /** rx/fps 快照落日志的节流（黑屏排查：区分"没收到流"与"收到流但没解出帧"） */
    private var lastRxLogMs = 0L

    private val statsHandler = object : Runnable {
        override fun run() {
            updateStats()
            handler.postDelayed(this, STATS_INTERVAL_MS)
        }
    }

    /** 每秒刷新顶部状态条；没有数据时显示 0（黑屏时这是最直接的证据） */
    private val rxTicker = object : Runnable {
        override fun run() {
            updateRxStatus()
            handler.postDelayed(this, RX_STATUS_INTERVAL_MS)
        }
    }

    private val statsAutoHide = Runnable {
        if (statsVisible) setStatsVisible(false)
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        // TV 强制深色由 LanApp（Application）统一处理（G14 收敛 1 处）
        setContentView(FormResolver.layoutId(this, "page_playback"))
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)

        // 调试日志上报端点 = 当前连接的 PC（日志传给这台电脑的接收服务器）
        val deviceHost = intent.getStringExtra(EXTRA_DEVICE_HOST) ?: ""
        com.lanscreen.tv.diagnostics.AppLog.setUploadHost(deviceHost)
        com.lanscreen.tv.diagnostics.AppLog.event("ui",
            "PlaybackActivity onCreate host=$deviceHost id=${intent.getStringExtra(EXTRA_DEVICE_ID)} " +
                "consent=${intent.getBooleanExtra(EXTRA_NEED_CONSENT, false)}")

        surfaceView = findViewById(R.id.video_surface)
        overlay = findViewById(R.id.overlay)
        overlayText = findViewById(R.id.overlay_text)
        btnRetry = findViewById(R.id.btn_retry)
        statsBar = findViewById(R.id.stats_bar)
        statLatency = findViewById(R.id.stat_latency)
        statFps = findViewById(R.id.stat_fps)
        statBitrate = findViewById(R.id.stat_bitrate)
        rxStatus = findViewById(R.id.rx_status)
        osdPrompt = findViewById(R.id.osd_prompt)
        controlIndicator = findViewById(R.id.control_indicator)

        val store = KeystoreAeadStore.getInstance(applicationContext)
        pinStore = ServerPinStore(store)
        settings = SettingsStore(this)
        val device = DeviceInfo(
            id = intent.getStringExtra(EXTRA_DEVICE_ID) ?: "",
            name = intent.getStringExtra(EXTRA_DEVICE_NAME) ?: "PC",
            host = intent.getStringExtra(EXTRA_DEVICE_HOST) ?: "",
            controlPort = intent.getIntExtra(EXTRA_DEVICE_PORT, Protocol.PORT_CONTROL),
            trusted = true,
            needConsent = intent.getBooleanExtra(EXTRA_NEED_CONSENT, false),
        )
        session = SessionController(applicationContext, pinStore)
        intent.getStringExtra(EXTRA_DEVICE_FP)?.let { hex ->
            try { session.setExpectedFingerprint(Crypto.fromHex(hex)) } catch (_: Exception) {}
        }

        // ★ 先启动媒体接收并取得实际端口，再连接：HELLO 通告的 media_port 必须与真实绑定一致。
        val r = StreamReceiver(Protocol.PORT_VIDEO, Protocol.PORT_AUDIO)
        var boundPort = r.start()
        if (boundPort < 0) {
            com.lanscreen.tv.diagnostics.AppLog.event("media", "媒体端口绑定失败（回退 $Protocol.PORT_VIDEO）")
            showOverlay(getString(R.string.playback_media_bind_fail), false)
            boundPort = Protocol.PORT_VIDEO
        } else {
            com.lanscreen.tv.diagnostics.AppLog.event("media", "媒体接收端口绑定 OK videoPort=$boundPort")
        }
        receiver = r
        session.updateVideoPort(boundPort)

        val fb = FeedbackSender("", Protocol.PORT_FEEDBACK)
        fb.onTcpKeyframeFallback = { reason -> session.requestKeyframeTcp(reason) }
        fb.start()
        feedback = fb
        r.listener = mediaListener()

        // 顶部 lsc.rx 状态条：立即显示 0，之后每秒刷新
        handler.post(rxTicker)

        inputDispatcher = InputDispatcher()

        surfaceView.holder.addCallback(object : SurfaceHolder.Callback {
            override fun surfaceCreated(holder: SurfaceHolder) {
                ensureDecoder()
            }
            override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) {}
            override fun surfaceDestroyed(holder: SurfaceHolder) {
                releaseDecoder()
            }
        })

        btnRetry.setOnClickListener {
            if (awaitingTrust) {
                awaitingTrust = false
                btnRetry.visibility = View.GONE
                session.confirmTrust()
            } else {
                session.reconnectNow()
            }
        }

        observeSession()
        session.registerNetworkCallback()
        session.connect(device)

        // C15 OSD：首次进入显示 5s（§6.15）
        showOsdOnce()
    }

    /** C15 OSD：首次显示 5s，任意按键/触摸隐藏，同一会话不重复（§6.15） */
    private fun showOsdOnce() {
        if (osdShownThisSession) return
        osdShownThisSession = true
        osdPrompt.visibility = View.VISIBLE
        osdPrompt.alpha = 0f
        osdPrompt.animate().alpha(1f).setDuration(250).start() // motion_standard（§1.4）
        handler.postDelayed({
            if (osdPrompt.visibility == View.VISIBLE) hideOsd()
        }, 5000)
    }

    private fun hideOsd() {
        osdPrompt.animate().alpha(0f).setDuration(250)
            .withEndAction { osdPrompt.visibility = View.GONE }.start()
    }

    /** C14 统计条显隐：250ms 淡入（§6.14/§1.4） */
    private fun setStatsVisible(show: Boolean) {
        statsVisible = show
        if (show) {
            statsBar.visibility = View.VISIBLE
            statsBar.alpha = 0f
            statsBar.animate().alpha(1f).setDuration(250).start()
            handler.removeCallbacks(statsAutoHide)
            handler.postDelayed(statsAutoHide, STATS_AUTO_HIDE_MS)
        } else {
            statsBar.animate().alpha(0f).setDuration(250)
                .withEndAction { statsBar.visibility = View.GONE }.start()
            handler.removeCallbacks(statsAutoHide)
        }
    }

    /**
     * 输入分发器在首次会话建立后 bind(ControlClient)；在此之前事件静默丢弃。
     */

    // ================= 媒体管线 =================

    private fun mediaListener() = object : StreamReceiver.Listener {
        override fun onVideoFrame(frameId: Int, data: ByteArray, keyframe: Boolean, sendTsUs: Long) {
            // C1(c) 复核修复：数据面守卫 —— H.265 流 + 本机无硬解 HEVC 时，HEVC 帧一律不进
            // 解码链路（否则上一会话遗留的 AVC 解码器仍会被灌入 HEVC NAL，触发异常/重建风暴）。
            // lastVideoCodec 只由配置帧（权威来源）更新，见 onVideoConfig。
            if (lastVideoCodec == Codec.H265 && !supportsHevc) return
            // 黑屏根治（无 CONFIG 帧）：会话首个 CONFIG 若在 UDP 风暴中丢失且 PC 不再重发
            // （硬件编码器后续 IDR 不带带内参数集），解码器将永远无人配置 → 所有帧被丢弃。
            // 兜底：首个组装成功的关键帧到达时仍无 csd，就用"无 csd"配置解码器，靠
            // 带内 VPS/SPS/PPS 解码（MediaCodec 标准行为）；后续 CONFIG 到达时照常重配。
            // codec 来源优先级：配置包 payloadType（onVideoConfig 里写入 lastVideoCodec）
            // → 控制通道协商结果 → 设置项；全 AUTO 时用默认预设的 codec。
            if (keyframe && lastCsd == null) {
                val cfg = effectiveConfigForBootstrap()
                com.lanscreen.tv.diagnostics.AppLog.event("decoder",
                    "关键帧到达但无 CONFIG → 无 csd 配置解码器 codec=${cfg.codec}（带内参数集解码兜底）")
                decodeExecutor.execute {
                    val d = decoder ?: return@execute
                    if (!d.isConfigured() &&
                        d.configure(cfg.codec, cfg.width, cfg.height, null, cfg.fps)) {
                        lastCsd = ByteArray(0)   // 标记已兜底配置（空 csd），避免每帧重复
                        drainJitter()
                    }
                }
            }
            // UDP 接收线程不做解码/阻塞；交给单线程执行器（submit 本身只入队，不阻塞）
            decodeExecutor.execute {
                jitter.push(JitterBuffer.VideoFrame(frameId, data, keyframe, sendTsUs, System.nanoTime() / 1000))
                drainJitter()
            }
        }

        override fun onVideoConfig(configData: ByteArray, payloadType: Int) {
            lastCsd = configData
            // 配置包自带的 payloadType 是唯一权威来源（无时序竞态）：
            // 客户端设置里的"优先 H.265"只是请求，服务端可能实际发 H.264。
            val fromPacket = when (payloadType) {
                Protocol.PAYLOAD_H264 -> Codec.H264
                Protocol.PAYLOAD_H265 -> Codec.H265
                else -> Codec.AUTO
            }
            try {
                val requested = currentConfig()
                val effective = when {
                    fromPacket != Codec.AUTO -> fromPacket
                    session.negotiatedCodec != Codec.AUTO -> session.negotiatedCodec
                    else -> requested.codec
                }
                lastConfig = requested.copy(codec = effective)
                lastVideoCodec = effective   // C1(c)：数据面守卫的判定源（onVideoFrame）
                Log.i("PlaybackActivity", "lsc.rx: 配置帧 payloadType=$payloadType → 解码 codec=$effective")
            } catch (_: Exception) {}

            // C1(c)：流 payloadType=H265 但本机无硬解 HEVC → 上报 ERROR 0x1008 UNSUPPORTED_CODEC
            // 让 PC 尽快感知（感知到与否由 PC 端实现决定，TV 端职责是把错误送出去），
            // 同时 UI 明示、本端丢 HEVC 数据（onVideoFrame 守卫）并请求新 IDR（reason=3 解码错误，
            // 协议已定义）。绝不再拿 AVC 解码器去试 HEVC csd/数据（黑屏根因）。
            if (payloadType == Protocol.PAYLOAD_H265 && !supportsHevc) {
                Log.e(TAG, "lsc.rx: H.265 流但 TV 无硬解 HEVC → 上报 0x1008 UNSUPPORTED_CODEC")
                com.lanscreen.tv.diagnostics.AppLog.event("decoder",
                    "H.265 流但 TV 无硬解 HEVC → 上报 0x1008 并显示不支持提示")
                // 经 SessionController 的 IO 调度发送（socket 写不能在 UDP 接收线程直连）
                session.sendErrorToServer(Protocol.ERR_UNSUPPORTED_CODEC, "TV 无硬解 HEVC，无法解码 H.265 流")
                handler.post {
                    showOverlay(getString(R.string.playback_unsupported_codec), showRetry = false)
                }
                // 本端同步要一个新 IDR：换编码后的首个关键帧（reason=3 解码错误）
                feedback?.requestKeyframe(KEYFRAME_REASON_DECODE_ERROR)
                return
            }

            decodeExecutor.execute {
                val d = decoder ?: return@execute
                val cfg = lastConfig
                // PC 现在会在每个 IDR 前补发 CONFIG（防首包丢失）。参数没变时绝不能
                // configure()：那会把解码器每秒重建 1~2 次，画面永远起不来。
                if (d.isConfiguredFor(cfg.codec, cfg.width, cfg.height, configData)) {
                    Log.i(TAG, "lsc.rx: CONFIG 未变化 → 跳过解码器重建")
                    return@execute
                }
                if (!d.configure(cfg.codec, cfg.width, cfg.height, configData, cfg.fps)) {
                    // C1(a) 复核修复（恢复计划语义）：仅 H.264 流保留"降到 ≤1080p 重配"的兜底
                    // （部分 4K H.264 电视只能硬解 1080p）；csd 是 AVC 的，换 mime 才安全。
                    // H.265 流失败绝不换 codec —— HEVC csd 配 AVC 解码器必然二次失败（黑屏根因），
                    // 改走既有重建/降级路径（rebuildOrDegrade，按 last* 记忆的同 mime 重试 3 次），
                    // 并请求新关键帧（reason=3 解码错误；100ms/200ms 无 IDR 自动回退 TCP）。
                    if (cfg.codec == Codec.H264) {
                        Log.w(TAG, "lsc.rx: H.264 配置失败 → 降分辨率 ≤1080p 重配")
                        d.configure(Codec.H264, cfg.width.coerceAtMost(1920), cfg.height.coerceAtMost(1080),
                            configData, cfg.fps)
                    } else {
                        Log.w(TAG, "lsc.rx: 解码器配置失败 codec=${cfg.codec}，走重建/降级 + 关键帧请求")
                        d.requestRebuild()
                        feedback?.requestKeyframe(KEYFRAME_REASON_DECODE_ERROR)
                    }
                }
            }
        }

        override fun onAudioFrame(frameId: Int, data: ByteArray) {
            // 收到即播：已解密/去重的 Opus 包交给 AudioPlayer（由 STREAM_CONFIG_ACK.audio 启停）
            audioPlayer?.push(frameId, data)
        }

        override fun onVideoFrameLost(frameId: Int, fragCount: Int, missingFrags: IntArray) {
            // UDP NACK 优先；超长帧自动转 KEYFRAME_REQ；UDP 连发 3 次仍无 IDR 由 FeedbackSender 回调 TCP 回退
            feedback?.sendNack(frameId, fragCount, missingFrags)
        }

        override fun onGapNackNeeded(frameId: Int, fragCount: Int, missingFrags: IntArray) {
            // 包级空洞（收到包即发现缺口）：单发 + tracker 退避，赶在帧超时前补齐
            feedback?.sendGapNack(frameId, fragCount, missingFrags)
        }

        override fun onKeyframeMissing(frameId: Int, missingCount: Int) {
            // 关键帧缺片（黑屏根治）：StreamReceiver 已按帧限流（同帧 2 次/100ms），这里立即发 KEYFRAME_REQ
            feedback?.requestKeyframe(StreamReceiver.KEYFRAME_REASON_PACKET_LOSS)
        }

        override fun onStats(stats: StreamReceiver.Stats) {}
    }

    private fun ensureDecoder() {
        val surface = surfaceView.holder.surface ?: return
        if (!surface.isValid) return
        val existing = decoder
        if (existing == null) {
            decoder = VideoDecoder(surface).also { d ->
                d.listener = object : VideoDecoder.Listener {
                    override fun onFirstFrame() {
                        com.lanscreen.tv.diagnostics.AppLog.event("decoder", "★onFirstFrame 回调 → 隐藏 overlay 露出画面")
                        firstFrameShown = true
                        handler.post {
                            overlay.visibility = View.GONE
                            if (settings.showStats()) setStatsVisible(true)
                        }
                    }
                    override fun onDecodeTime(ms: Int) {
                        jitter.onDecodeTime(ms, firstFrameLate = false)
                    }
                    override fun onError(attempt: Int) {
                        handler.post { showOverlay(getString(R.string.playback_decoder_fail), showRetry = false) }
                    }
                    override fun onCodecException(errorCode: Int, recoverable: Boolean) {
                        // 解码异常（含重建）：立即请求一个 IDR；UDP 反馈 100ms 无响应会自动回退 TCP
                        feedback?.requestKeyframe(KEYFRAME_REASON_DECODE_ERROR)
                    }
                    override fun onReconfigured(codec: Codec) {}
                }
            }
        }
        // surface 重建后按缓存的 csd 重新配置（参数未变则跳过，避免无谓重建）
        val csd = lastCsd
        val d = decoder
        if (csd != null && d != null) {
            val cfg = lastConfig
            if (!d.isConfiguredFor(cfg.codec, cfg.width, cfg.height, csd)) {
                d.configure(cfg.codec, cfg.width, cfg.height, csd, cfg.fps)
            }
        }
        // 补建场景：decoder 就绪前排空 jitter 里已堆积的帧（此前 drainJitter 因 decoder 为 null 直接丢弃）
        if (existing == null) drainJitter()
    }

    private fun releaseDecoder() {
        val d = decoder ?: return
        decoder = null
        firstFrameShown = false   // 新会话重新等待首帧
        decodeExecutor.execute { d.release() }
        jitter.clear()
    }

    /** 从抖动缓冲出帧 → 解码 */
    private fun drainJitter() {
        val d = decoder ?: return
        while (true) {
            val frame = jitter.poll() ?: break
            if (!d.submit(frame.data)) break
        }
    }

    private fun currentConfig(): StreamConfig {
        val presetId = settings.qualityPresetId()
        val preset = QualityPresets.ALL.firstOrNull { it.id == presetId }
            ?: QualityPresets.defaultPreset(supportsHevc)
        var cfg = preset.config
        // 设置项"解码优先级"生效：非自动时覆盖预设 codec
        val pref = settings.codecPref()
        if (pref != Codec.AUTO) cfg = cfg.copy(codec = pref)
        // 设置项"音频"生效：仅在本端音频 socket 绑定成功时请求（端口冲突则回落 0，由 ACK 回填）
        val audioRequested = settings.audioEnabled() && (receiver?.audioAvailable == true)
        return cfg.copy(audio = audioRequested)
    }

    /**
     * 无 CONFIG 兜底启动解码器时的 codec 决策（与 onVideoConfig 的权威链一致）：
     * 配置包 payloadType > 控制通道协商 > 用户设置/预设。全 AUTO 时按硬解能力选
     * （HEVC 有硬解优先 HEVC，否则 H.264），保证 codec 与码流实际编码一致——
     * 否则会拿 AVC 解码器去解 HEVC 带内参数集（跨 mime 黑屏根因）。
     */
    private fun effectiveConfigForBootstrap(): StreamConfig {
        val base = lastConfig
        val effective = when {
            lastVideoCodec != Codec.AUTO -> lastVideoCodec
            session.negotiatedCodec != Codec.AUTO -> session.negotiatedCodec
            else -> {
                val pref = settings.codecPref()
                when {
                    pref != Codec.AUTO -> pref
                    supportsHevc -> Codec.H265
                    else -> Codec.H264
                }
            }
        }
        return base.copy(codec = effective)
    }

    // ================= 会话事件 =================

    private fun observeSession() {
        uiScope.launch {
            session.state.collect { state ->
                com.lanscreen.tv.diagnostics.AppLog.event("ui", "会话状态=${state}")
                when (state) {
                    SessionState.CONNECTING -> showOverlay(
                        getString(R.string.playback_connecting, intent.getStringExtra(EXTRA_DEVICE_NAME) ?: ""), false)
                    SessionState.TRUST_PROMPT -> {
                        // C13 FP-FULL（§6.13）
                        showOverlay(
                            getString(R.string.pairing_trust_prompt) + "\n" +
                                FingerprintCompat.full(session.stateText.value),
                            false)
                        awaitingTrust = true
                        btnRetry.text = getString(R.string.pairing_trust_confirm)
                        btnRetry.visibility = View.VISIBLE
                    }
                    SessionState.PAIRING -> {
                        // C12（§6.12）：3+3 展示
                        showOverlay(
                            getString(R.string.pairing_code_hint) + "\n" +
                                FingerprintFormat.pairingCodeDisplay(session.stateText.value),
                            false)
                        maybePromptPin()
                    }
                    SessionState.AUTH -> showOverlay(getString(R.string.playback_wait_first_frame), false)
                    SessionState.STREAMING -> {
                        // 出帧后由 onFirstFrame 隐藏
                        jitter.onDegraded(false)
                        awaitingTrust = false
                        // 配对/认证已完成但首帧还没出：必须把 overlay 从"请比对 6 位码"
                        // 换成"等待画面"，否则用户会误以为配对卡住（真机复现）。
                        if (!firstFrameShown) {
                            showOverlay(getString(R.string.playback_wait_first_frame), false)
                        }
                    }
                    SessionState.DEGRADED -> {
                        jitter.onDegraded(true)
                    }
                    SessionState.RECONNECTING -> showOverlay(
                        getString(R.string.playback_reconnecting, (session.reconnectIn.value / 1000).toInt()), true)
                    SessionState.CLOSED -> showOverlay(getString(R.string.playback_disconnected), false)
                    else -> {}
                }
            }
        }
        uiScope.launch {
            session.reconnectIn.collect { ms ->
                if (session.state.value == SessionState.RECONNECTING) {
                    overlayText.text = getString(R.string.playback_reconnecting, (ms / 1000).toInt() + 1)
                }
            }
        }
        uiScope.launch {
            session.pairingPolicy.collect { policy ->
                if (policy == Protocol.POLICY_PIN) maybePromptPin()
            }
        }
        // 服务端确认的实际音频状态（STREAM_CONFIG_ACK.audio）→ 启停 AudioPlayer
        uiScope.launch {
            session.audioActive.collect { active -> applyAudioActive(active) }
        }
        // AUTH_OK 后启动媒体接收（session tag + 反馈端口 + 密钥）
        session.onSessionReady = { tag, feedbackPort ->
            val r = receiver
            val keys = session.sessionKeys()
            com.lanscreen.tv.diagnostics.AppLog.event("media",
                "onSessionReady tag=$tag feedbackPort=$feedbackPort keys=${if (keys != null) "OK" else "null"}")
            if (r != null && keys != null) {
                r.applySession(tag, keys)
                feedback?.setSession(tag, keys.ctrlKeyC2S)
                feedback?.retarget(session.currentHost(), feedbackPort)
                // 新会话：清关键帧请求限流窗口（否则首帧 IDR 请求会被上一会话的 1s 窗口挡掉）
                feedback?.resetKeyframeThrottle()
                // 注入会话后立即主动请求一次 IDR（黑屏根治）：
                // 首帧可能在 socket/密钥就绪前发出，缺片或漏收后只能等下一个 GOP；
                // 等 KEYFRAME_REQ 立即发，100ms/200ms 无 IDR 自动回退 TCP（覆盖该竞态）。
                requestInitialKeyframe()
                // 绑定输入并进入控制模式（此前从未调用 bind/enterControl → 输入链路实际不存在）
                session.controlClient()?.let { c ->
                    handler.post {
                        inputDispatcher = InputDispatcher(c)
                        inputDispatcher.enterControl()
                    }
                }
                handler.post {
                    statsStarted = true
                    lastFrameCount = decoder?.frameCount() ?: 0L
                    lastFpsSampleMs = System.currentTimeMillis()
                    handler.removeCallbacks(statsHandler)
                    handler.post(statsHandler)
                }
                // 断线恢复/新会话：PC 可能不重发 csd，使用缓存重新配置。
                // 注意 decoder 可能为 null：surfaceCreated 只在 SurfaceView 首次创建时回调，
                // 之后每次会话结束 releaseDecoder() 把它置空，新会话必须在这里补建
                // （真机复现：TV 进程常驻、activity 复用，第二次会话起 decoder 无人创建，
                //  RX 持续收流但 FPS 恒 0，卡"等待视频流"）。
                ensureDecoder()
                val csd = lastCsd
                val d = decoder
                if (csd != null && d != null) {
                    val cfg = lastConfig
                    // ensureDecoder() 刚按同样参数配过：参数没变就跳过，避免同一会话内二次重建
                    if (!d.isConfiguredFor(cfg.codec, cfg.width, cfg.height, csd)) {
                        d.configure(cfg.codec, cfg.width, cfg.height, csd, cfg.fps)
                    }
                }
                // 发初始画质
                val cfgNow = currentConfig()
                lastRequestedAudio = cfgNow.audio
                session.setQuality(cfgNow)
            }
        }
    }

    /** 按服务端 ACK 的实际音频值启停播放器（主线程调用） */
    private fun applyAudioActive(active: Boolean) {
        if (active) {
            if (audioPlayer == null) {
                val p = AudioPlayer(applicationContext)
                if (p.start()) {
                    audioPlayer = p
                } else {
                    com.lanscreen.tv.diagnostics.AppLog.event("audio", "AudioPlayer 启动失败（无 opus 解码器）")
                }
            }
        } else {
            audioPlayer?.let { it.stop() }
            audioPlayer = null
        }
    }

    override fun onResume() {
        super.onResume()
        // 设置页切换音频开关后返回：重发 STREAM_CONFIG，由服务端按实际能力 ACK audio 再启停播放器
        val st = session.state.value
        if (st == SessionState.STREAMING || st == SessionState.DEGRADED) {
            val cfg = currentConfig()
            if (cfg.audio != lastRequestedAudio) {
                lastRequestedAudio = cfg.audio
                com.lanscreen.tv.diagnostics.AppLog.event(
                    "audio", "播放页恢复：音频开关变化 → 重发 STREAM_CONFIG audio=${cfg.audio}")
                session.setQuality(cfg)
            }
        }
    }

    /**
     * 播放开始时的主动关键帧请求（黑屏根治）：
     * 进入播放页并注入会话后立即发 KEYFRAME_REQ（reason=1 启动），不等解码器报错——
     * 覆盖"首帧在 socket/密钥就绪前发出"的竞态：即使 PC 首个 IDR 已丢，服务端也会立即补发一个。
     * 非流式会话（尚未认证/已断开）下 feedback 未注入 sessionTag，服务端校验后直接丢弃，无副作用。
     */
    private fun requestInitialKeyframe() {
        Log.i(TAG, "lsc.rx: 播放开始，主动请求 IDR")
        feedback?.requestKeyframe(KEYFRAME_REASON_STARTUP)
    }

    private fun maybePromptPin() {
        if (pinDialogShown || session.state.value != SessionState.PAIRING) return
        if (session.pairingPolicy.value != Protocol.POLICY_PIN) return
        pinDialogShown = true
        val input = EditText(this).apply {
            hint = getString(R.string.pairing_pin_hint)
            inputType = android.text.InputType.TYPE_CLASS_NUMBER
            filters = arrayOf(android.text.InputFilter.LengthFilter(6))
        }
        val box = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL; setPadding(48, 24, 48, 0); addView(input) }
        AlertDialog.Builder(this)
            .setTitle(getString(R.string.pairing_pin_title))
            .setView(box)
            .setPositiveButton(getString(R.string.action_ok)) { _, _ -> session.submitPin(input.text.toString()) }
            .setNegativeButton(getString(R.string.action_cancel)) { _, _ -> finish() }
            .setCancelable(false)
            .show()
    }

    private fun showOverlay(text: String, showRetry: Boolean) {
        com.lanscreen.tv.diagnostics.AppLog.event("ui",
            "overlay: \"$text\" retry=$showRetry（用户当前看到的画面提示）")
        overlayText.text = text
        if (!awaitingTrust) {
            btnRetry.text = getString(R.string.playback_retry_now)
            btnRetry.visibility = if (showRetry) View.VISIBLE else View.GONE
        }
        overlay.visibility = View.VISIBLE
        if (!showRetry) setStatsVisible(false)
    }

    // ================= 统计 =================

    /**
     * 顶部状态条：rx=UDP 包/秒，fps=解码输出帧/秒。
     * 只读计数快照，不依赖会话状态；无数据/无解码器时显示 0。
     */
    private fun updateRxStatus() {
        val now = System.currentTimeMillis()
        val packets = receiver?.rxSnapshot()?.packets ?: 0L
        val frames = decoder?.frameCount() ?: 0L
        var pps = 0
        var fps = 0
        if (rxLastSampleMs > 0 && now > rxLastSampleMs) {
            val dt = now - rxLastSampleMs
            pps = ((packets - rxLastPackets).coerceAtLeast(0) * 1000L / dt).toInt()
            fps = ((frames - rxLastFrames).coerceAtLeast(0) * 1000L / dt).toInt()
            // 黑屏排查核心数据：每 5 秒打一条 rx/fps 快照（pps>0 fps=0 = 收到包但没解出帧；
            // pps=0 = 根本没收到媒体流）。日志量可控（12 条/分钟），上传压力可忽略。
            if (now - lastRxLogMs >= 5000L) {
                lastRxLogMs = now
                com.lanscreen.tv.diagnostics.AppLog.event("stats",
                    "rx快照 pps=$pps fps=$fps 累计包=$packets 累计帧=$frames " +
                        "解码器=${decoder?.isConfigured() ?: false} csd=${lastCsd != null} 状态=${session.state.value}")
            }
        }
        rxLastPackets = packets
        rxLastFrames = frames
        rxLastSampleMs = now
        rxStatus.text = getString(R.string.playback_rx_status, pps, fps)
    }

    private fun updateStats() {
        val r = receiver ?: return
        val d = decoder ?: return
        if (session.state.value != SessionState.STREAMING && session.state.value != SessionState.DEGRADED) return
        val stats = r.currentStats()
        val cfg = currentConfig()

        // fps：用两次采样间的解码帧数差计算，而不是累计帧数取模
        val now = System.currentTimeMillis()
        val fc = d.frameCount()
        if (lastFpsSampleMs > 0 && now > lastFpsSampleMs) {
            val delta = (fc - lastFrameCount).coerceAtLeast(0)
            currentFps = (delta * 1000L / (now - lastFpsSampleMs)).toInt().coerceIn(0, 999)
        }
        lastFrameCount = fc
        lastFpsSampleMs = now

        rttMs = session.rttMs.value
        val decodeAvg = d.lastDecodeMsAvg()
        val bufferMs = (jitter.depth() * (1000.0 / cfg.fps.coerceAtLeast(1))).toInt()

        // C14 三项（§6.14）：延迟 / 帧率 / 码率
        statLatency.text = getString(R.string.stats_latency, rttMs)
        statFps.text = getString(R.string.stats_fps, currentFps)
        statBitrate.text = getString(R.string.stats_bitrate, "%.1f".format(cfg.bitrateKbps / 1000.0))

        session.reportStats(
            intervalMs = STATS_INTERVAL_MS.toInt(),
            recv = stats.recvPackets, lost = stats.lostPackets, recovered = stats.recoveredPackets,
            decodeAvg = decodeAvg, decodeMax = d.lastDecodeMsMax(),
            fps = currentFps, jitterMs = stats.jitterMs, rttMs = rttMs, bufferMs = bufferMs,
        )
    }

    // ================= 遥控器 / 鼠标 =================

    override fun onKeyDown(keyCode: Int, event: KeyEvent?): Boolean {
        event ?: return super.onKeyDown(keyCode, event)
        // C15：任意按键隐藏 OSD（§6.15）
        if (osdPrompt.visibility == View.VISIBLE) hideOsd()
        when (keyCode) {
            KeyEvent.KEYCODE_BACK -> {
                session.disconnect()
                finish()
                return true
            }
            KeyEvent.KEYCODE_DPAD_CENTER, KeyEvent.KEYCODE_ENTER -> {
                // OK 切换 C14/C15 显隐（§7.1 TV 焦点：画面不可聚焦）
                setStatsVisible(!statsVisible)
                return true
            }
            KeyEvent.KEYCODE_MENU -> {
                val next = !inputDispatcher.mouseModeActive
                inputDispatcher.setMouseMode(next)
                controlIndicator.visibility = if (next) View.VISIBLE else View.GONE
                return true
            }
        }
        return if (inputDispatcher.onKey(event, isDown = true)) true else super.onKeyDown(keyCode, event)
    }

    override fun onKeyUp(keyCode: Int, event: KeyEvent?): Boolean {
        event ?: return super.onKeyUp(keyCode, event)
        return if (inputDispatcher.onKey(event, isDown = false)) true else super.onKeyUp(keyCode, event)
    }

    override fun onGenericMotionEvent(event: MotionEvent?): Boolean {
        event ?: return super.onGenericMotionEvent(event)
        if (event.source and android.view.InputDevice.SOURCE_JOYSTICK != 0) {
            val x = event.getAxisValue(MotionEvent.AXIS_X).coerceIn(-1f, 1f)
            val y = event.getAxisValue(MotionEvent.AXIS_Y).coerceIn(-1f, 1f)
            if (x != 0f || y != 0f) {
                inputDispatcher.onGenericMotion(x, y)
                return true
            }
        }
        return super.onGenericMotionEvent(event)
    }

    override fun onDestroy() {
        com.lanscreen.tv.diagnostics.AppLog.event("ui", "PlaybackActivity onDestroy")
        handler.removeCallbacks(statsHandler)
        handler.removeCallbacks(statsAutoHide)
        handler.removeCallbacks(rxTicker)
        session.unregisterNetworkCallback()
        session.disconnect()
        session.close()
        inputDispatcher.releaseControl()
        audioPlayer?.stop()
        audioPlayer = null
        receiver?.stop()
        feedback?.stop()
        releaseDecoder()
        decodeExecutor.shutdown()   // 让已排队的 release() 执行完，不中断解码器释放
        uiScope.cancel()
        super.onDestroy()
    }
}
