package com.lanscreen.tv.ui

import android.app.AlertDialog
import android.content.Intent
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
class PlaybackActivity : AppCompatActivity(), com.lanscreen.tv.ui.ExitDialog.Listener {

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
    /**
     * 解码执行器必须可替换：onNewIntent 切换目标 PC 时旧执行器 shutdown 后要重建
     * （shutdown 后拒绝新任务，复用会导致新会话的帧全部被拒）。
     */
    private var decodeExecutor = Executors.newSingleThreadExecutor { r ->
        Thread(r, "lsc-playback-decode").apply { isDaemon = true }
    }

    private lateinit var surfaceView: SurfaceView
    private lateinit var overlay: View
    private lateinit var overlayText: TextView
    private lateinit var btnRetry: Button
    /** v3：连接/等待时的旋转指示（busy 态才显示） */
    private var overlaySpinner: View? = null
    private lateinit var statsBar: View
    private lateinit var statLatency: TextView
    private lateinit var statFps: TextView
    private lateinit var statBitrate: TextView
    private lateinit var rxStatus: TextView
    private lateinit var osdPrompt: View

    private lateinit var pinStore: ServerPinStore
    private lateinit var settings: SettingsStore
    /**
     * 当前会话控制器。可空（onNewIntent teardown 到重建之间为 null；onCreate 前为 null）。
     * 所有访问点已判空/判代际 —— 旧 SessionController 的 IO 回调不再可能把旧 tag/旧参数
     * 写进新一轮的 receiver/feedback/session（复核修复：原来 lateinit 不可空，重定向并发
     * 时旧回调会读到新 session 字段造成跨会话串写）。
     */
    @Volatile private var session: SessionController? = null
    private var receiver: StreamReceiver? = null
    private var feedback: FeedbackSender? = null
    @Volatile private var decoder: VideoDecoder? = null
    @Volatile private var audioPlayer: AudioPlayer? = null
    /** 最近一次下发给服务端的 audio 请求值（onResume 检测设置页开关变化用） */
    private var lastRequestedAudio: Boolean? = null
    /** 每会话独立抖动缓冲：旧会话残留帧不会串进新会话 */
    private var jitter = JitterBuffer()

    /** 当前投送目标（onNewIntent 判重：PC 250ms 补发同一 tv-cast 不重建会话） */
    private var targetHost: String = ""
    private var targetPort: Int = 0
    private var targetId: String = ""

    /** OSD 5s 自动隐藏（可取消） */
    private val osdAutoHide = Runnable {
        if (::osdPrompt.isInitialized && osdPrompt.visibility == View.VISIBLE) hideOsd()
    }

    /**
     * 会话代际：每次建立/销毁会话管线时递增。旧 controller 的回调闭包捕获自己启动时
     * 的代际值，执行前比对 —— 不一致即本会话已被重定向作废，直接退出（防旧 onSessionReady
     * 把旧 tag/旧反馈端口 applySession 到新 receiver）。
     */
    @Volatile private var sessionGeneration: Int = 0

    /** 当前会话的 observeSession() collector Job 列表（teardown 时逐个 cancel，防泄漏） */
    private val observeJobs = mutableListOf<kotlinx.coroutines.Job>()

    // 副屏模式（用户已拍板）：TV 只显示画面+音频，遥控器/鼠标/手柄事件一律不回传 PC。
    // InputDispatcher 类保留（既有测试引用），播放页不再构造/绑定/进入控制模式。

    // 会话参数缓存（surface 重建 / resume 后需要重新 configure）
    @Volatile private var lastCsd: ByteArray? = null
    @Volatile private var lastConfig: StreamConfig = StreamConfig()
    /** 最近一个配置帧声明的视频编码（C1(c) 数据面守卫判定源；AUTO 时不拦截） */
    @Volatile private var lastVideoCodec: Codec = Codec.AUTO
    /** 最近缓存 csd 对应的编码（V2 热切换时判断旧 csd 是否可复用） */
    @Volatile private var lastCsdCodec: Codec = Codec.AUTO
    /** V2 服务端下发的当前流参数（StreamParamsUpdate）；0 表示尚未下发 */
    @Volatile private var ackedWidth: Int = 0
    @Volatile private var ackedHeight: Int = 0
    @Volatile private var ackedFps: Int = 0
    @Volatile private var ackedBitrate: Int = 0

    /** H.265 能力只探测一次（避免每 500ms 在主线程枚举 MediaCodecList） */
    private val supportsHevc: Boolean by lazy { VideoDecoder.probeHardwareDecoder("video/hevc") }

    /** 4K 硬解能力只探测一次（默认画质档选择用）。
     *  注意：不以 Display 模式闸门——TV UI 帧缓冲常 1080p，视频 overlay 平面仍可输出 4K。 */
    private val uhd60Cap: Boolean by lazy {
        com.lanscreen.tv.media.DisplayCaps.hardwareSupports(3840, 2160, 60)
    }
    private val uhd30Cap: Boolean by lazy {
        com.lanscreen.tv.media.DisplayCaps.hardwareSupports(3840, 2160, 30)
    }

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
    /** 当前 PIN 输入对话框（onNewIntent 切换目标 PC 时必须关闭，避免弹给错误的 PC） */
    private var pinDialog: AlertDialog? = null

    // 顶部 lsc.rx 状态条采样（独立于 C14 统计条，避免互相踩采样窗口）
    private var rxLastPackets = 0L
    private var rxLastFrames = 0L
    private var rxLastSampleMs = 0L
    /** rx/fps 快照落日志的节流（黑屏排查：区分"没收到流"与"收到流但没解出帧"） */
    private var lastRxLogMs = 0L

    private val statsHandler = object : Runnable {
        override fun run() {
            updateStats()
            // V2：上报周期可由服务端 0x0076 动态协商（默认 500ms，范围 [50,2000]）
            val period = (session?.statsIntervalMs ?: 500).coerceIn(50, 2000).toLong()
            handler.postDelayed(this, period)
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
        // Daylight v3：TV 强制浅色由 LanApp（Application）统一处理（G14 收敛 1 处）
        setContentView(FormResolver.layoutId(this, "page_playback"))
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)

        // v3 操作逻辑：返回键语义分两种 ——
        // 从设备列表进入（非任务根）：断开会话返回列表；
        // PC 投送直接拉起（任务根）：返回 = 退出应用，先弹退出确认。
        // 手势返回（手机）走 dispatcher，遥控器 KEYCODE_BACK 走 onKeyDown，同一实现。
        onBackPressedDispatcher.addCallback(this, object : androidx.activity.OnBackPressedCallback(true) {
            override fun handleOnBackPressed() {
                handleBackNavigation()
            }
        })

        // 副屏接收常驻监听（PC 主动投送）：播放页期间保持监听（幂等；FGS 失败自动兜底）
        com.lanscreen.tv.receiver.CastReceiverLauncher.ensureStarted(applicationContext)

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
        overlaySpinner = findViewById(R.id.overlay_spinner)
        overlaySpinner?.let { com.lanscreen.tv.ui.Motion.spin(it) }
        statsBar = findViewById(R.id.stats_bar)
        statLatency = findViewById(R.id.stat_latency)
        statFps = findViewById(R.id.stat_fps)
        statBitrate = findViewById(R.id.stat_bitrate)
        rxStatus = findViewById(R.id.rx_status)
        osdPrompt = findViewById(R.id.osd_prompt)

        val store = KeystoreAeadStore.getInstance(applicationContext)
        pinStore = ServerPinStore(store)
        settings = SettingsStore(this)

        // 会话与媒体管线（onCreate / onNewIntent 共用同一入口；onCreate 时 intent 即当前目标）
        startSessionWithCurrentIntent()

        surfaceView.holder.addCallback(object : SurfaceHolder.Callback {
            override fun surfaceCreated(holder: SurfaceHolder) {
                ensureDecoder()
            }
            override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) {}
            override fun surfaceDestroyed(holder: SurfaceHolder) {
                releaseDecoder()
            }
        })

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
        handler.removeCallbacks(osdAutoHide)
        handler.postDelayed(osdAutoHide, 5000)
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
     * 副屏模式：输入分发器已移除 —— 播放页不再构造 InputDispatcher、不 bind(ControlClient)、
     * 不 enterControl()，任何按键都不产生 INPUT_EVENT 上行。
     */

    // ================= 媒体管线 =================

    private fun mediaListener(): StreamReceiver.Listener {
        val gen = sessionGeneration
        val myJitter = jitter
        return object : StreamReceiver.Listener {
        override fun onVideoFrame(frameId: Int, data: ByteArray, keyframe: Boolean, sendTsUs: Long) {
            if (gen != sessionGeneration) return   // 旧会话回调：禁止写新会话状态/注入新执行器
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
                    if (gen != sessionGeneration) return@execute
                    val d = decoder ?: return@execute
                    if (!d.isConfigured() &&
                        d.configure(cfg.codec, cfg.width, cfg.height, null, cfg.fps)) {
                        lastCsd = ByteArray(0)   // 标记已兜底配置（空 csd），避免每帧重复
                        drainJitter(myJitter)
                    }
                }
            }
            // UDP 接收线程不做解码/阻塞；交给单线程执行器（submit 本身只入队，不阻塞）
            decodeExecutor.execute {
                if (gen != sessionGeneration) return@execute
                myJitter.push(JitterBuffer.VideoFrame(frameId, data, keyframe, sendTsUs, System.nanoTime() / 1000))
                drainJitter(myJitter)
            }
        }

        override fun onVideoConfig(configData: ByteArray, payloadType: Int) {
            if (gen != sessionGeneration) return
            lastCsd = configData
            // 配置包自带的 payloadType 是唯一权威来源（无时序竞态）：
            // 客户端设置里的"优先 H.265"只是请求，服务端可能实际发 H.264。
            val fromPacket = when (payloadType) {
                Protocol.PAYLOAD_H264 -> Codec.H264
                Protocol.PAYLOAD_H265 -> Codec.H265
                else -> Codec.AUTO
            }
            lastCsdCodec = fromPacket
            try {
                val requested = currentConfig()
                val effective = when {
                    fromPacket != Codec.AUTO -> fromPacket
                    session?.negotiatedCodec != Codec.AUTO -> session?.negotiatedCodec ?: Codec.AUTO
                    else -> requested.codec
                }
                // V2：若服务端已下发流参数（降档/自适应后的宽高/fps/码率），CONFIG 不得把其覆盖回本地预设
                lastConfig = requested.copy(
                    codec = effective,
                    width = if (ackedWidth > 0) ackedWidth else requested.width,
                    height = if (ackedHeight > 0) ackedHeight else requested.height,
                    fps = if (ackedFps > 0) ackedFps else requested.fps,
                    bitrateKbps = if (ackedBitrate > 0) ackedBitrate else requested.bitrateKbps,
                )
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
                session?.sendErrorToServer(Protocol.ERR_UNSUPPORTED_CODEC, "TV 无硬解 HEVC，无法解码 H.265 流")
                handler.post {
                    showOverlay(getString(R.string.playback_unsupported_codec), showRetry = false)
                }
                // 本端同步要一个新 IDR：换编码后的首个关键帧（reason=3 解码错误）
                feedback?.requestKeyframe(KEYFRAME_REASON_DECODE_ERROR)
                return
            }

            decodeExecutor.execute {
                if (gen != sessionGeneration) return@execute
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
            if (gen != sessionGeneration) return
            // 收到即播：已解密/去重的 Opus 包交给 AudioPlayer（由 STREAM_CONFIG_ACK.audio 启停）
            audioPlayer?.push(frameId, data)
        }

        override fun onVideoFrameLost(frameId: Int, fragCount: Int, missingFrags: IntArray) {
            if (gen != sessionGeneration) return
            // UDP NACK 优先；超长帧自动转 KEYFRAME_REQ；UDP 连发 3 次仍无 IDR 由 FeedbackSender 回调 TCP 回退
            feedback?.sendNack(frameId, fragCount, missingFrags)
        }

        override fun onGapNackNeeded(frameId: Int, fragCount: Int, missingFrags: IntArray) {
            if (gen != sessionGeneration) return
            // 包级空洞（收到包即发现缺口）：单发 + tracker 退避，赶在帧超时前补齐
            feedback?.sendGapNack(frameId, fragCount, missingFrags)
        }

        override fun onKeyframeMissing(frameId: Int, missingCount: Int) {
            if (gen != sessionGeneration) return
            // 关键帧缺片（黑屏根治）：StreamReceiver 已按帧限流（同帧 2 次/100ms），这里立即发 KEYFRAME_REQ
            feedback?.requestKeyframe(StreamReceiver.KEYFRAME_REASON_PACKET_LOSS)
        }

        override fun onStats(stats: StreamReceiver.Stats) {}
        }
    }

    private fun ensureDecoder() {
        val surface = surfaceView.holder.surface ?: return
        if (!surface.isValid) return
        val existing = decoder
        if (existing == null) {
            decoder = VideoDecoder(surface).also { d ->
                d.listener = makeDecoderListener()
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

    /** 解码器回调（ensureDecoder 与 V2 参数热切换重建共用） */
    private fun makeDecoderListener(): VideoDecoder.Listener = object : VideoDecoder.Listener {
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
            // 供 SessionController 的 STATS_FAST decode_ms_avg 使用
            session?.lastDecodeMsAvg = decoder?.lastDecodeMsAvg() ?: ms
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

    private fun releaseDecoder() {
        val d = decoder ?: return
        decoder = null
        firstFrameShown = false   // 新会话重新等待首帧
        decodeExecutor.execute { d.release() }
        jitter.clear()
    }

    /**
     * V2 StreamParamsUpdate 解码器热切换：仅在宽/高/codec 变化时重建（fps 变化不重建）。
     * 沿用 decodeExecutor 线程执行释放与重建，避免阻塞主线程；等待新 CONFIG/关键帧配置新解码器。
     */
    private fun applyStreamParams(params: com.lanscreen.tv.session.StreamParams) {
        if (params.width <= 0 || params.height <= 0) return
        val old = lastConfig
        val newCodec = when {
            params.codec != Codec.AUTO -> params.codec
            lastVideoCodec != Codec.AUTO -> lastVideoCodec
            else -> old.codec
        }
        val newW = params.width
        val newH = params.height
        val newFps = if (params.fps > 0) params.fps else old.fps
        val newBitrate = if (params.bitrateKbps > 0) params.bitrateKbps else old.bitrateKbps
        ackedWidth = newW
        ackedHeight = newH
        ackedFps = newFps
        ackedBitrate = newBitrate
        val changed = newW != old.width || newH != old.height ||
            (newCodec != Codec.AUTO && newCodec != old.codec)
        lastConfig = old.copy(
            width = newW, height = newH, fps = newFps, bitrateKbps = newBitrate,
            codec = if (newCodec != Codec.AUTO) newCodec else old.codec,
        )
        if (newCodec != Codec.AUTO) lastVideoCodec = newCodec
        if (!changed) return
        // 尚未建解码器或尚未收到 CONFIG：新 CONFIG/ensureDecoder 会直接用新参数，无需重建
        if (decoder == null || lastCsd == null) return
        com.lanscreen.tv.diagnostics.AppLog.event("decoder",
            "StreamParamsUpdate 变化 → 解码器热切换 ${newW}x${newH}@${newFps} codec=$newCodec qos=${params.qosAction}")
        scheduleDecoderRebuild(newW, newH, newCodec, newFps)
    }

    private fun scheduleDecoderRebuild(width: Int, height: Int, codec: Codec, fps: Int) {
        val gen = sessionGeneration
        val surface = surfaceView.holder.surface
        if (surface == null || !surface.isValid) return
        decodeExecutor.execute {
            if (gen != sessionGeneration) return@execute
            val old = decoder
            decoder = null
            old?.release()
            jitter.clear()
            val d = VideoDecoder(surface)
            d.listener = makeDecoderListener()
            decoder = d
            // 仅当缓存 csd 属于同一编码时复用；编码变化时旧 csd 不可用 → 等新 CONFIG/关键帧带内参数
            val csd = lastCsd.takeIf { lastCsdCodec == codec || lastCsdCodec == Codec.AUTO }
            if (csd != null) {
                if (!d.configure(codec, width, height, csd, fps)) d.requestRebuild()
            }
            // csd 不匹配/为空时：等待新 CONFIG（onVideoConfig）或首个关键帧无 csd 兜底配置
        }
    }

    /** 从抖动缓冲出帧 → 解码（显式传入目标缓冲，旧会话回调不会读到新会话缓冲） */
    private fun drainJitter(target: JitterBuffer = jitter) {
        val d = decoder ?: return
        while (true) {
            val frame = target.poll() ?: break
            if (!d.submit(frame.data)) break
        }
    }

    private fun currentConfig(): StreamConfig {
        val presetId = settings.qualityPresetId()
        // auto（默认）：按本机屏幕+硬解能力解析最高档（4K 屏+硬解 4K60 → 原画 4K60）
        val preset = if (presetId == QualityPresets.AUTO.id) {
            QualityPresets.defaultPreset(supportsHevc, uhd60 = uhd60Cap, uhd30 = uhd30Cap)
        } else {
            QualityPresets.ALL.firstOrNull { it.id == presetId }
                ?: QualityPresets.defaultPreset(supportsHevc, uhd60 = uhd60Cap, uhd30 = uhd30Cap)
        }
        var cfg = preset.config
        // 设置项"解码优先级"生效：非自动时覆盖预设 codec
        val pref = settings.codecPref()
        if (pref != Codec.AUTO) cfg = cfg.copy(codec = pref)
        // 副屏模式强制音频（用户拍板）：不再读 settings.audioEnabled()，只要本端音频
        // socket 绑定成功（audioAvailable）就请求 audio=true；服务端能力/ACK 逻辑不变。
        // 端口冲突回落 audio=false 由 ACK 回填，TV 端按 ACK 实际值启停播放器。
        val audioRequested = (receiver?.audioAvailable == true)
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
        val negotiated = session?.negotiatedCodec ?: Codec.AUTO
        val effective = when {
            lastVideoCodec != Codec.AUTO -> lastVideoCodec
            negotiated != Codec.AUTO -> negotiated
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

    /**
     * 订阅当前会话的状态流（onCreate / onNewIntent 各调一次）。
     * 复核修复要点：
     * - 4 个 collector Job 全部记录进 observeJobs，teardownSessionForRetarget 时逐个
     *   cancel（否则每次重定向泄漏 4 个永不结束的协程及旧 StateFlow）；
     * - collector 与 onSessionReady 闭包把 session/receiver/feedback 捕获为局部 final
     *   引用，并按启动时的代际值做身份校验 —— 旧 controller 的 IO 回调（可能在重定向
     *   并发后才触发）不可能把旧 tag/旧反馈端口 applySession 到新 receiver、或向新
     *   feedback setSession/retarget。
     */
    private fun observeSession() {
        val s = session ?: return
        val r = receiver
        val fb = feedback
        val gen = sessionGeneration   // 本次会话的代际快照（闭包内比对用）
        observeJobs.clear()

        observeJobs += uiScope.launch {
            s.state.collect { state ->
                if (gen != sessionGeneration) return@collect   // 会话已重定向：旧流静默停止
                com.lanscreen.tv.diagnostics.AppLog.event("ui", "会话状态=${state}")
                when (state) {
                    SessionState.CONNECTING -> showOverlay(
                        getString(R.string.playback_connecting, intent.getStringExtra(EXTRA_DEVICE_NAME) ?: ""), false, busy = true)
                    SessionState.TRUST_PROMPT -> {
                        // C13 FP-FULL（§6.13）
                        showOverlay(
                            getString(R.string.pairing_trust_prompt) + "\n" +
                                FingerprintCompat.full(s.stateText.value),
                            false)
                        awaitingTrust = true
                        btnRetry.text = getString(R.string.pairing_trust_confirm)
                        btnRetry.visibility = View.VISIBLE
                    }
                    SessionState.PAIRING -> {
                        // C12（§6.12）：3+3 展示
                        showOverlay(
                            getString(R.string.pairing_code_hint) + "\n" +
                                FingerprintFormat.pairingCodeDisplay(s.stateText.value),
                            false)
                        maybePromptPin(s)
                    }
                    SessionState.AUTH -> showOverlay(getString(R.string.playback_wait_first_frame), false, busy = true)
                    SessionState.STREAMING -> {
                        // 出帧后由 onFirstFrame 隐藏
                        jitter.onDegraded(false)
                        awaitingTrust = false
                        // 配对/认证已完成但首帧还没出：必须把 overlay 从"请比对 6 位码"
                        // 换成"等待画面"，否则用户会误以为配对卡住（真机复现）。
                        if (!firstFrameShown) {
                            showOverlay(getString(R.string.playback_wait_first_frame), false, busy = true)
                        }
                    }
                    SessionState.DEGRADED -> {
                        jitter.onDegraded(true)
                    }
                    SessionState.RECONNECTING -> showOverlay(
                        getString(R.string.playback_reconnecting, (s.reconnectIn.value / 1000).toInt()), true, busy = true)
                    SessionState.CLOSED -> showOverlay(getString(R.string.playback_disconnected), false)
                    else -> {}
                }
            }
        }
        observeJobs += uiScope.launch {
            s.reconnectIn.collect { ms ->
                if (gen != sessionGeneration) return@collect
                if (s.state.value == SessionState.RECONNECTING) {
                    overlayText.text = getString(R.string.playback_reconnecting, (ms / 1000).toInt() + 1)
                }
            }
        }
        observeJobs += uiScope.launch {
            s.pairingPolicy.collect { policy ->
                if (gen != sessionGeneration) return@collect
                if (policy == Protocol.POLICY_PIN) maybePromptPin(s)
            }
        }
        // 服务端确认的实际音频状态（STREAM_CONFIG_ACK.audio）→ 启停 AudioPlayer
        observeJobs += uiScope.launch {
            s.audioActive.collect { active ->
                if (gen != sessionGeneration) return@collect
                applyAudioActive(active)
            }
        }
        // V2 流参数变化（STREAM_CONFIG_ACK / STREAM_START）：STREAMING 下按宽高/codec 热切换解码器
        observeJobs += uiScope.launch {
            s.streamParams.collect { params ->
                if (gen != sessionGeneration) return@collect
                if (s.sessionProtoVersion() < Protocol.PROTO_V2) return@collect
                if (params.width <= 0 || params.height <= 0) return@collect
                if (s.state.value != SessionState.STREAMING) return@collect
                applyStreamParams(params)
            }
        }
        // AUTH_OK 后启动媒体接收（session tag + 反馈端口 + 密钥）。
        // 回调在 SessionController 的 IO 线程执行：必须捕获局部引用 + 代际校验，
        // 否则重定向并发时旧回调会把旧 tag/旧反馈参数写进新一轮 receiver/feedback。
        s.onSessionReady = sessionReady@{ tag, feedbackPort ->
            if (gen != sessionGeneration) {
                com.lanscreen.tv.diagnostics.AppLog.event("media",
                    "onSessionReady 忽略：会话已重定向（gen=$gen 当前=$sessionGeneration）")
                return@sessionReady
            }
            val keys = s.sessionKeys()
            com.lanscreen.tv.diagnostics.AppLog.event("media",
                "onSessionReady tag=$tag feedbackPort=$feedbackPort keys=${if (keys != null) "OK" else "null"}")
            if (r != null && keys != null) {
                val pv = s.sessionProtoVersion()
                r.applySession(tag, keys, pv)
                fb?.setSession(tag, keys.ctrlKeyC2S, pv)
                fb?.retarget(s.currentHost(), feedbackPort)
                // 新会话：清关键帧请求限流窗口（否则首帧 IDR 请求会被上一会话的 1s 窗口挡掉）
                fb?.resetKeyframeThrottle()
                // 注入会话后立即主动请求一次 IDR（黑屏根治）：
                // 首帧可能在 socket/密钥就绪前发出，缺片或漏收后只能等下一个 GOP；
                // 等 KEYFRAME_REQ 立即发，100ms/200ms 无 IDR 自动回退 TCP（覆盖该竞态）。
                requestInitialKeyframe()
                // 副屏模式：不再绑定输入回传（原 inputDispatcher.bind/enterControl 已移除；
                // TV 端按键只驱动本地 UI，无任何 INPUT_EVENT 上行）
                handler.post {
                    if (gen != sessionGeneration) return@post   // 重定向后不再启动新统计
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
                s.setQuality(cfgNow)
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
        // 复核修复：绑定失败（如临时端口占用）后停在原页时也能自动重试 ——
        // onResume 每次回前台都会触发（onCreate 只进一次）
        com.lanscreen.tv.receiver.CastReceiverLauncher.ensureStarted(applicationContext)
        val s = session ?: return
        // 设置页切换音频开关后返回：重发 STREAM_CONFIG，由服务端按实际能力 ACK audio 再启停播放器
        val st = s.state.value
        if (st == SessionState.STREAMING || st == SessionState.DEGRADED) {
            val cfg = currentConfig()
            if (cfg.audio != lastRequestedAudio) {
                lastRequestedAudio = cfg.audio
                com.lanscreen.tv.diagnostics.AppLog.event(
                    "audio", "播放页恢复：音频开关变化 → 重发 STREAM_CONFIG audio=${cfg.audio}")
                s.setQuality(cfg)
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

    /**
     * PIN 输入对话框。捕获传入的会话引用（而非读 Activity 字段）：teardown 重定向后
     * 旧 collector 触发的延迟弹窗绝不会提交 PIN 给新 session。
     */
    private fun maybePromptPin(session: SessionController) {
        if (pinDialogShown || session.state.value != SessionState.PAIRING) return
        if (session.pairingPolicy.value != Protocol.POLICY_PIN) return
        pinDialogShown = true
        val input = EditText(this).apply {
            hint = getString(R.string.pairing_pin_hint)
            inputType = android.text.InputType.TYPE_CLASS_NUMBER
            filters = arrayOf(android.text.InputFilter.LengthFilter(6))
        }
        val box = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL; setPadding(48, 24, 48, 0); addView(input) }
        pinDialog = AlertDialog.Builder(this)
            .setTitle(getString(R.string.pairing_pin_title))
            .setView(box)
            .setPositiveButton(getString(R.string.action_ok)) { _, _ ->
                session.submitPin(input.text.toString())   // 局部捕获：只提交给发起弹窗的那个会话
            }
            .setNegativeButton(getString(R.string.action_cancel)) { _, _ -> finish() }
            .setCancelable(false)
            .show()
    }

    private fun showOverlay(text: String, showRetry: Boolean, busy: Boolean = false) {
        com.lanscreen.tv.diagnostics.AppLog.event("ui",
            "overlay: \"$text\" retry=$showRetry（用户当前看到的画面提示）")
        overlayText.text = text
        overlaySpinner?.visibility = if (busy) View.VISIBLE else View.GONE
        if (!awaitingTrust) {
            btnRetry.text = getString(R.string.playback_retry_now)
            btnRetry.visibility = if (showRetry) View.VISIBLE else View.GONE
        }
        overlay.visibility = View.VISIBLE
        if (!showRetry) setStatsVisible(false)
    }

    /** v3：返回导航统一实现（遥控器 / 手势共用） */
    private fun handleBackNavigation() {
        if (isTaskRoot) {
            if (supportFragmentManager.findFragmentByTag("exit_confirm") != null) return
            com.lanscreen.tv.ui.ExitDialog.newInstance(
                getString(R.string.exit_cast_title),
                getString(R.string.exit_cast_body),
            ).show(supportFragmentManager, "exit_confirm")
        } else {
            session?.disconnect()
            finish()
        }
    }

    /** v3：退出确认回调（任务根播放页）：断开当前投送并退出 */
    override fun onExitConfirmed() {
        session?.disconnect()
        finish()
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
                        "解码器=${decoder?.isConfigured() ?: false} csd=${lastCsd != null} 状态=${session?.state?.value}")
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
        val s = session ?: return
        if (s.state.value != SessionState.STREAMING && s.state.value != SessionState.DEGRADED) return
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

        rttMs = s.rttMs.value
        val decodeAvg = d.lastDecodeMsAvg()
        val bufferMs = (jitter.depth() * (1000.0 / cfg.fps.coerceAtLeast(1))).toInt()

        // C14 三项（§6.14）：延迟 / 帧率 / 码率
        statLatency.text = getString(R.string.stats_latency, rttMs)
        statFps.text = getString(R.string.stats_fps, currentFps)
        statBitrate.text = getString(R.string.stats_bitrate, "%.1f".format(cfg.bitrateKbps / 1000.0))

        s.reportStats(
            intervalMs = s.statsIntervalMs.coerceIn(50, 2000),
            recv = stats.recvPackets, lost = stats.lostPackets, recovered = stats.recoveredPackets,
            decodeAvg = decodeAvg, decodeMax = d.lastDecodeMsMax(),
            fps = currentFps, jitterMs = stats.jitterMs, rttMs = rttMs, bufferMs = bufferMs,
        )
    }

    // ================= 投送目标切换（singleTop onNewIntent） =================

    /**
     * singleTop 复用（副屏投送必需）：播放页已在栈顶时，新一轮 tv-cast 会以
     * onNewIntent 送达（不会走 onCreate）。此时必须换目标重连，否则 TV 已回 ok:true
     * ACK 但画面仍停在旧 PC —— PC 端会误以为投送成功。
     *
     * 语义：携带了目标参数（host 非空）→ 销毁旧会话并用新参数重建（切换目标 PC）；
     * 无参数（MainActivity 导航）→ 忽略。
     */
    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        val host = intent.getStringExtra(EXTRA_DEVICE_HOST)
        if (host.isNullOrBlank()) {
            // 不 setIntent：无目标 intent（导航进入）不能覆盖正在进行的会话参数
            com.lanscreen.tv.diagnostics.AppLog.event("ui", "onNewIntent：无目标参数（导航进入），忽略")
            return
        }
        val port = intent.getIntExtra(EXTRA_DEVICE_PORT, 0)
        val id = intent.getStringExtra(EXTRA_DEVICE_ID) ?: ""
        // PC 对同一 tv-cast 会在 250ms 后补发一次（防 ACK 丢包）：同一目标重复到达时
        // 不能拆掉刚建好的会话，直接忽略。
        if (host == targetHost && (port == 0 || port == targetPort) &&
            (id.isEmpty() || id == targetId)) {
            com.lanscreen.tv.diagnostics.AppLog.event("ui",
                "onNewIntent：同一目标重复 tv-cast（$host），忽略")
            return
        }
        setIntent(intent)
        val oldHost = session?.currentHost() ?: ""
        com.lanscreen.tv.diagnostics.AppLog.event("ui",
            "onNewIntent：切换投送目标 ${if (oldHost.isBlank()) "(未连接)" else oldHost} → $host " +
                "port=$port id=$id")
        // 销毁旧会话与媒体管线 → 用新 Intent 参数重建（等价于"断开后立即重新投送"）
        teardownSessionForRetarget()
        startSessionWithCurrentIntent()
    }

    /**
     * onNewIntent 重定向用的旧会话/管线销毁（与 onDestroy 对应但不停 Activity）：
     * 取消旧 collector、关 PIN 对话框、停回调、断会话、停音频/媒体/反馈、
     * 释放解码器与执行器、重置 UI 状态。
     * 全部可重入（会话可能已断开/解码器可能为 null）。
     */
    private fun teardownSessionForRetarget() {
        try { pinDialog?.dismiss() } catch (_: Throwable) {}
        pinDialog = null
        handler.removeCallbacks(statsHandler)
        handler.removeCallbacks(statsAutoHide)
        handler.removeCallbacks(rxTicker)
        handler.removeCallbacks(osdAutoHide)
        // 复核修复：取消旧会话的 observeSession collector（否则每次重定向泄漏
        // 4 个永不结束的协程，且旧 collector 闭包仍持有旧 controller/View 引用）
        for (job in observeJobs) { try { job.cancel() } catch (_: Throwable) {} }
        observeJobs.clear()
        // 代际递增：旧 controller 的 IO 线程 onSessionReady 回调比对后自行退出
        sessionGeneration++
        // 先清引用再断开：断开过程中旧回调读到的 session 已是 null/新值且代际不符
        val old = session
        session = null
        old?.unregisterNetworkCallback()
        old?.disconnect()
        old?.close()
        audioPlayer?.stop()
        audioPlayer = null
        receiver?.stop()
        receiver = null
        feedback?.stop()
        feedback = null
        releaseDecoder()
        decodeExecutor.shutdown()
        // 旧执行器已 shutdown（拒绝新任务）→ 为新会话重建
        decodeExecutor = Executors.newSingleThreadExecutor { r ->
            Thread(r, "lsc-playback-decode").apply { isDaemon = true }
        }
        // 重置会话/UI 状态（与字段初始化值一致；osdShownThisSession 保留，避免重复弹 OSD）
        lastCsd = null
        lastConfig = StreamConfig()
        lastVideoCodec = Codec.AUTO
        lastCsdCodec = Codec.AUTO
        ackedWidth = 0
        ackedHeight = 0
        ackedFps = 0
        ackedBitrate = 0
        lastRequestedAudio = null
        rttMs = 0
        lastFrameCount = 0L
        lastFpsSampleMs = 0L
        currentFps = 0
        statsStarted = false
        firstFrameShown = false
        awaitingTrust = false
        pinDialogShown = false
        rxLastPackets = 0L
        rxLastFrames = 0L
        rxLastSampleMs = 0L
        lastRxLogMs = 0L
        overlay.visibility = View.VISIBLE
        overlaySpinner?.visibility = View.GONE
        btnRetry.visibility = View.GONE
        // 复核修复：隐藏统计条并取消其淡出动画、清空文案 —— 否则旧会话的统计数字会
        // 残留在新会话的连接/配对界面上且不再刷新
        statsBar.animate().cancel()
        statsBar.clearAnimation()
        statsBar.visibility = View.GONE
        statLatency.text = ""
        statFps.text = ""
        statBitrate.text = ""
        statsVisible = false
    }

    /**
     * 用当前 Intent 的目标参数建立会话与媒体管线（onCreate 与 onNewIntent 共用主体）：
     * StreamReceiver/FeedbackSender/SessionController 构造、observeSession、connect。
     */
    private fun startSessionWithCurrentIntent() {
        // 调试日志上报端点 = 新目标 PC（日志传给这台电脑的接收服务器）
        val deviceHost = intent.getStringExtra(EXTRA_DEVICE_HOST) ?: ""
        com.lanscreen.tv.diagnostics.AppLog.setUploadHost(deviceHost)
        if (deviceHost.isBlank()) {
            // 无目标参数（例如从导航误入播放页）：不建立会话，避免 connect("",47821)
            // 触发无限重连循环；只显示断开提示。
            Log.w(TAG, "startSessionWithCurrentIntent：无目标 host，跳过会话建立")
            com.lanscreen.tv.diagnostics.AppLog.event("ui", "无目标 host：跳过会话建立")
            showOverlay(getString(R.string.playback_disconnected), false)
            return
        }
        targetHost = deviceHost
        targetPort = intent.getIntExtra(EXTRA_DEVICE_PORT, Protocol.PORT_CONTROL)
        targetId = intent.getStringExtra(EXTRA_DEVICE_ID) ?: ""
        jitter = JitterBuffer()   // 新会话独立抖动缓冲
        val device = DeviceInfo(
            id = targetId,
            name = intent.getStringExtra(EXTRA_DEVICE_NAME) ?: "PC",
            host = deviceHost,
            controlPort = targetPort,
            trusted = true,
            needConsent = intent.getBooleanExtra(EXTRA_NEED_CONSENT, false),
        )
        val s = SessionController(applicationContext, pinStore)
        session = s
        sessionGeneration++
        intent.getStringExtra(EXTRA_DEVICE_FP)?.let { hex ->
            try { s.setExpectedFingerprint(Crypto.fromHex(hex)) } catch (_: Exception) {}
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
        s.updateVideoPort(boundPort)

        val fb = FeedbackSender("", Protocol.PORT_FEEDBACK)
        fb.onTcpKeyframeFallback = { reason -> s.requestKeyframeTcp(reason) }
        fb.start()
        feedback = fb
        r.listener = mediaListener()

        // V2 STATS_FAST：SessionController 150ms 循环采集 receiver 统计/trend/缓冲深度 → feedbackSender 单发
        s.statsFastSource = {
            val rr = receiver
            if (rr == null) null else {
                val st = rr.currentStats()
                com.lanscreen.tv.session.StatsFastSource(
                    recvPackets = st.recvPackets,
                    lostPackets = st.lostPackets,
                    jitterMs = st.jitterMs,
                    trendDelayMs = rr.currentTrendDelayMs(),
                    bufferFrames = jitter.size(),
                    highestFrameId = rr.highestFrameId(),
                )
            }
        }
        s.statsFastSink = { loss, lost, recv, jitterMs, trend, decodeMs, bufferFrames, frameId ->
            feedback?.sendStatsFast(loss, lost, recv, jitterMs, trend, decodeMs, bufferFrames, frameId)
        }

        // 顶部 lsc.rx 状态条：立即显示 0，之后每秒刷新
        handler.post(rxTicker)

        btnRetry.setOnClickListener {
            // 捕获本代际会话引用：teardown 后点击旧回调不会操作新 session
            if (awaitingTrust) {
                awaitingTrust = false
                btnRetry.visibility = View.GONE
                s.confirmTrust()
            } else {
                s.reconnectNow()
            }
        }

        observeSession()
        s.registerNetworkCallback()
        s.connect(device)

        // 切换目标时 OSD 只在本 Activity 生命周期首次显示（osdShownThisSession 不重置）；
        // 首次 onCreate 的 OSD 由 onCreate 末尾的 showOsdOnce() 触发。
    }

    // ================= 遥控器（仅本地 UI，不回传 PC） =================

    /**
     * 副屏模式按键语义（用户拍板：关闭输入回传）：
     * - BACK：断开会话并退出播放页；
     * - OK/ENTER：切换统计条显隐；
     * - MENU：切换本地统计（settings.showStats）；MENU 自身不消费，让系统菜单行为保留。
     * 任何按键都不产生 INPUT_EVENT 上行（原 InputDispatcher 链路已移除）。
     */
    override fun onKeyDown(keyCode: Int, event: KeyEvent?): Boolean {
        event ?: return super.onKeyDown(keyCode, event)
        // C15：任意按键隐藏 OSD（§6.15）
        if (osdPrompt.visibility == View.VISIBLE) hideOsd()
        when (keyCode) {
            KeyEvent.KEYCODE_BACK -> {
                handleBackNavigation()
                return true
            }
            KeyEvent.KEYCODE_DPAD_CENTER, KeyEvent.KEYCODE_ENTER -> {
                // OK 切换 C14/C15 显隐（§7.1 TV 焦点：画面不可聚焦）
                setStatsVisible(!statsVisible)
                return true
            }
            KeyEvent.KEYCODE_MENU -> {
                // 本地统计开关（不再进入"鼠标控制模式"——该模式本质是向 PC 回传鼠标事件）
                val next = !settings.showStats()
                settings.setShowStats(next)
                if (next && firstFrameShown) setStatsVisible(true) else if (!next) setStatsVisible(false)
                com.lanscreen.tv.diagnostics.AppLog.event("ui", "MENU 切换本地统计 showStats=$next")
                return true
            }
        }
        // 其余按键不消费也不回传（副屏只显示）
        return super.onKeyDown(keyCode, event)
    }

    override fun onKeyUp(keyCode: Int, event: KeyEvent?): Boolean =
        super.onKeyUp(keyCode, event)

    /**
     * 手柄/摇杆：副屏模式不回传任何运动事件（原 onGenericMotion → INPUT_EVENT 已移除）。
     * 直接走系统默认处理。
     */
    override fun onGenericMotionEvent(event: MotionEvent?): Boolean =
        super.onGenericMotionEvent(event)

    override fun onDestroy() {
        com.lanscreen.tv.diagnostics.AppLog.event("ui", "PlaybackActivity onDestroy")
        try { pinDialog?.dismiss() } catch (_: Throwable) {}
        pinDialog = null
        handler.removeCallbacks(statsHandler)
        handler.removeCallbacks(statsAutoHide)
        handler.removeCallbacks(rxTicker)
        handler.removeCallbacks(osdAutoHide)
        if (::osdPrompt.isInitialized) osdPrompt.animate().cancel()
        for (job in observeJobs) { try { job.cancel() } catch (_: Throwable) {} }
        observeJobs.clear()
        sessionGeneration++
        session?.unregisterNetworkCallback()
        session?.disconnect()
        session?.close()
        session = null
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
