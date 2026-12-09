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
    private val jitter = JitterBuffer()
    private lateinit var inputDispatcher: InputDispatcher

    // 会话参数缓存（surface 重建 / resume 后需要重新 configure）
    @Volatile private var lastCsd: ByteArray? = null
    @Volatile private var lastConfig: StreamConfig = StreamConfig()

    /** H.265 能力只探测一次（避免每 500ms 在主线程枚举 MediaCodecList） */
    private val supportsHevc: Boolean by lazy { VideoDecoder.probeHardwareDecoder("video/hevc") }

    // 统计
    private var rttMs = 0
    private var lastFrameCount = 0L
    private var lastFpsSampleMs = 0L
    private var currentFps = 0
    private var statsStarted = false
    private var statsVisible = false
    private var awaitingTrust = false
    private var pinDialogShown = false
    private var osdShownThisSession = false

    // 顶部 lsc.rx 状态条采样（独立于 C14 统计条，避免互相踩采样窗口）
    private var rxLastPackets = 0L
    private var rxLastFrames = 0L
    private var rxLastSampleMs = 0L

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
            showOverlay(getString(R.string.playback_media_bind_fail), false)
            boundPort = Protocol.PORT_VIDEO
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
                Log.i("PlaybackActivity", "lsc.rx: 配置帧 payloadType=$payloadType → 解码 codec=$effective")
            } catch (_: Exception) {}
            decodeExecutor.execute {
                val d = decoder ?: return@execute
                val cfg = lastConfig
                if (!d.configure(cfg.codec, cfg.width, cfg.height, configData, cfg.fps)) {
                    d.configure(Codec.H264, cfg.width.coerceAtMost(1920), cfg.height.coerceAtMost(1080), configData, cfg.fps)
                }
            }
        }

        override fun onAudioFrame(frameId: Int, data: ByteArray) {
            // 音频 Phase 2：暂不播放（设置项 audioEnabled 决定是否请求）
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
        // surface 重建后按缓存的 csd 重新配置
        val csd = lastCsd
        val d = decoder
        if (csd != null && d != null) {
            val cfg = lastConfig
            d.configure(cfg.codec, cfg.width, cfg.height, csd, cfg.fps)
        }
    }

    private fun releaseDecoder() {
        val d = decoder ?: return
        decoder = null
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
        // 设置项"音频"生效
        return cfg.copy(audio = settings.audioEnabled())
    }

    // ================= 会话事件 =================

    private fun observeSession() {
        uiScope.launch {
            session.state.collect { state ->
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
        // AUTH_OK 后启动媒体接收（session tag + 反馈端口 + 密钥）
        session.onSessionReady = { tag, feedbackPort ->
            val r = receiver
            val keys = session.sessionKeys()
            if (r != null && keys != null) {
                r.applySession(tag, keys)
                feedback?.setSession(tag, keys.ctrlKeyC2S)
                feedback?.retarget(session.currentHost(), feedbackPort)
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
                // 断线恢复/新会话：PC 可能不重发 csd，使用缓存重新配置
                val csd = lastCsd
                val d = decoder
                if (csd != null && d != null) {
                    val cfg = lastConfig
                    d.configure(cfg.codec, cfg.width, cfg.height, csd, cfg.fps)
                }
                // 发初始画质
                session.setQuality(currentConfig())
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
        handler.removeCallbacks(statsHandler)
        handler.removeCallbacks(statsAutoHide)
        handler.removeCallbacks(rxTicker)
        session.unregisterNetworkCallback()
        session.disconnect()
        session.close()
        inputDispatcher.releaseControl()
        receiver?.stop()
        feedback?.stop()
        releaseDecoder()
        decodeExecutor.shutdown()   // 让已排队的 release() 执行完，不中断解码器释放
        uiScope.cancel()
        super.onDestroy()
    }
}
