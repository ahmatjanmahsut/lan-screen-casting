package com.lanscreen.tv.media

import android.media.MediaCodec
import android.media.MediaCodecInfo
import android.media.MediaCodecList
import android.media.MediaFormat
import android.os.Handler
import android.os.HandlerThread
import android.os.SystemClock
import android.util.Log
import android.view.Surface
import com.lanscreen.tv.proto.Codec
import com.lanscreen.tv.proto.Protocol
import java.nio.ByteBuffer
import java.util.ArrayDeque
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicInteger
import java.util.concurrent.atomic.AtomicLong

/**
 * 视频解码器（A10）：
 * - MediaCodec **异步模式**（HandlerThread 回调）：输入 buffer 只能来自 onInputBufferAvailable，
 *   因此 submit() 只入队，由回调在拿到 input buffer 时真正 queueInputBuffer。
 * - setCallback 必须在 configure 之前调用（Android 文档要求）。
 * - csd-0 必须是 AVCC（4B 长度前缀）格式，不能直接塞 Annex-B 起始码。
 * - 硬解优先；错误最多重建 3 次，成功后计数归零。
 */
class VideoDecoder(private val surface: Surface) {

    companion object {
        private const val TAG = "VideoDecoder"

        /** 只探测硬解能力，不创建 HandlerThread（供 QualityActivity 使用）。 */
        fun probeHardwareDecoder(mime: String): Boolean {
            val list = MediaCodecList(MediaCodecList.REGULAR_CODECS)
            return list.codecInfos.any { info ->
                !info.isEncoder && info.supportedTypes.contains(mime) && isHardwareStatic(info)
            }
        }

        private fun isHardwareStatic(info: MediaCodecInfo): Boolean {
            if (android.os.Build.VERSION.SDK_INT >= 29) return info.isHardwareAccelerated
            // API 28 及以下：按组件名排除 AOSP 软解。AOSP 软解命名有两族：
            //   OMX.google.*（旧）、c2.android.*（Codec2，含 c2.android.hevc.decoder —— 名字里
            //   并不含 "sw"，旧实现漏掉了它，导致 Android 9 电视把软 HEVC 当硬解虚假通告）。
            //   （A2 复核修复：显式排除 c2.android.* 整族，而不是只匹配含 sw 的子集。）
            val name = info.name
            return isLikelyHardwareCodecName(name)
        }

        /**
         * 组件名 → 是否大概率硬件解码器（纯函数，JVM 单测覆盖）。
         * AOSP 软解两族前缀（OMX.google.、c2.android.）全排除 —— 前缀必须带 "."，
         * 否则会误伤 "c2.androidlike.*"/"OMX.googlevendor.*" 这类第三方命名。
         * 第三方硬件解码器（QCOM/Exynos/Intel/Amlogic/MStar 等）不在名单内。
         * （单测 DecoderMimeSelectionTest.prefixDoesNotOvermatch 已捕获前实现
         *  `startsWith("c2.android")` 少一个 "." 的误伤 —— 测试先于修复发现真 bug。）
         */
        internal fun isLikelyHardwareCodecName(name: String): Boolean {
            return !name.startsWith("OMX.google.") && !name.startsWith("c2.android.")
        }

        /** C1(b)：媒体包 payloadType（协议 0x005=H264/0x006=H265）→ 本端解码 mime（纯映射，单测覆盖） */
        fun mimeForPayload(payloadType: Int): String? = when (payloadType) {
            Protocol.PAYLOAD_H264 -> "video/avc"
            Protocol.PAYLOAD_H265 -> "video/hevc"
            else -> null   // 未知 payloadType：无法确定码流 mime，宿主必须另行处理
        }

        /** Annex-B（00 00 01 / 00 00 00 01）→ AVCC（每 NAL 前置 4B 大端长度） */
        fun annexBToAvcc(data: ByteArray): ByteArray {
            val out = java.io.ByteArrayOutputStream()
            var i = 0
            val starts = ArrayList<Int>()
            while (i + 3 < data.size) {
                if (data[i].toInt() == 0 && data[i + 1].toInt() == 0 &&
                    (data[i + 2].toInt() == 1 || (data[i + 2].toInt() == 0 && i + 3 < data.size && data[i + 3].toInt() == 1))) {
                    val scLen = if (data[i + 2].toInt() == 1) 3 else 4
                    starts.add(i + scLen)
                    i += scLen
                } else i++
            }
            for (s in starts.indices) {
                val begin = starts[s]
                val end = if (s + 1 < starts.size) {
                    // 下一段起始码之前（去掉 3/4 字节起始码）
                    var e = starts[s + 1]
                    e -= if (e >= 4 && data[e - 4].toInt() == 0 && data[e - 3].toInt() == 0 &&
                        data[e - 2].toInt() == 0 && data[e - 1].toInt() == 1) 4 else 3
                    e
                } else data.size
                if (end <= begin) continue
                val len = end - begin
                out.write((len ushr 24) and 0xFF); out.write((len ushr 16) and 0xFF)
                out.write((len ushr 8) and 0xFF); out.write(len and 0xFF)
                out.write(data, begin, len)
            }
            return out.toByteArray()
        }
    }

    interface Listener {
        fun onFirstFrame()
        fun onDecodeTime(ms: Int)
        fun onError(attempt: Int)
        fun onReconfigured(codec: Codec)

        /**
         * MediaCodec.CodecException（解码异常）。宿主据此请求关键帧；
         * errorCode 见 MediaCodec.CodecException.ERROR_*。
         */
        fun onCodecException(errorCode: Int, recoverable: Boolean) {}
    }

    var listener: Listener? = null

    private val handlerThread = HandlerThread("lsc-decoder").also { it.start() }
    private val handler = Handler(handlerThread.looper)

    @Volatile private var codec: MediaCodec? = null
    private var currentMime: String? = null
    private var currentCodec: Codec = Codec.AUTO
    private val running = AtomicBoolean(false)

    // 异步输入：可用 input buffer 索引 + 待提交帧
    private val inputLock = Any()
    private val availableInputs = ArrayDeque<Int>()
    private val pendingFrames = ArrayDeque<ByteArray>()

    // 统计
    private val decodeMsAvg = AtomicInteger(0)
    private val decodeMsMax = AtomicInteger(0)
    private val frameCount = AtomicLong(0)
    @Volatile private var firstFrameEmitted = false

    private val rebuildAttempts = AtomicInteger(0)

    /** 解码异常触发关键帧请求的节流（≥1s 才再次请求，避免错误风暴刷爆反馈通道） */
    private var lastKeyframeReqMs = 0L

    /**
     * C1(a)：宿主触发既有重建路径（与解码异常后的 rebuildOrDegrade 同一逻辑，
     * 含 3 次重建上限与 onError 降级回调）。configure 返回 false 时由宿主调用，
     * 不在宿主侧自行换 codec 重配。
     */
    fun requestRebuild() {
        handler.post { rebuildOrDegrade() }
    }

    private fun hardwareDecoders(mime: String): List<MediaCodecInfo> {
        val list = MediaCodecList(MediaCodecList.REGULAR_CODECS)
        return list.codecInfos.filter { info ->
            !info.isEncoder && info.supportedTypes.contains(mime) && isHardwareStatic(info)
        }
    }

    fun supportsH265(): Boolean = hardwareDecoders("video/hevc").isNotEmpty()
    fun supportsH264(): Boolean = hardwareDecoders("video/avc").isNotEmpty()

    /**
     * 配置解码器（首个 CONFIG/IDR 前调用）。
     *
     * C1(b)：mime 严格按码流实际编码（codecPref）选择，绝不做"流是 HEVC 却用 video/avc
     * 去试"的跨 mime 兜底 —— HEVC csd 配给 AVC 解码器必然 configure 失败/输出黑屏
     * （真机根因）。仅存在 codecPref==AUTO 的请求级降级：先 HEVC 后 AVC，均限硬件解码器。
     *
     * @return 解码就绪；失败（含硬解缺失）走 listener.onError，由宿主决定上报/降级
     */
    @Synchronized
    fun configure(codecPref: Codec, width: Int, height: Int, csd0: ByteArray?, fps: Int = 60): Boolean {
        val mime = when (codecPref) {
            Codec.H265 -> {
                if (!supportsH265()) {
                    Log.e(TAG, "TV 无硬解 HEVC（流为 H.265），拒绝用 AVC 试配 HEVC csd")
                    listener?.onError(rebuildAttempts.get())
                    return false
                }
                "video/hevc"
            }
            Codec.H264 -> {
                if (!supportsH264()) {
                    Log.e(TAG, "TV 无硬解 H.264（流为 H.264），拒绝继续配置")
                    listener?.onError(rebuildAttempts.get())
                    return false
                }
                "video/avc"
            }
            // AUTO：仅此处按能力顺序降级（仍是硬解优先，均不含软解候选）
            else -> when {
                supportsH265() -> "video/hevc"
                supportsH264() -> "video/avc"
                else -> {
                    Log.e(TAG, "无可用硬件解码器")
                    listener?.onError(rebuildAttempts.get())
                    return false
                }
            }
        }
        return configureWithMime(mime, codecPref, width, height, csd0, fps)
    }

    /**
     * 按**已确定**的 mime 配置（mime→候选→逐个尝试）。
     * last* 重建记忆只在**某个候选成功**后提交 —— 失败轮次绝不污染重建记忆
     * （复核修复：否则"硬解 HEVC 存在但首个候选 configure 抛异常"时 currentMime 仍为 null，
     * rebuildOrDegrade 会拿本轮 HEVC csd 去配 video/avc，跨 mime 黑屏根因之二）。
     */
    private fun configureWithMime(mime: String, codecPref: Codec, width: Int, height: Int, csd0: ByteArray?, fps: Int): Boolean {
        val candidates = hardwareDecoders(mime)
        if (candidates.isEmpty()) return false

        for (info in candidates) {
            try {
                releaseCodecLocked()
                val fmt = MediaFormat.createVideoFormat(mime, width, height).apply {
                    setInteger(MediaFormat.KEY_MAX_INPUT_SIZE, 2 * 1024 * 1024)
                    if (csd0 != null && csd0.isNotEmpty()) {
                        applyCodecSpecificData(this, mime, csd0)
                    }
                    if (android.os.Build.VERSION.SDK_INT >= 30) {
                        setInteger(MediaFormat.KEY_LOW_LATENCY, 1)
                    } else {
                        try { setInteger("latency", 0) } catch (_: Exception) {}
                    }
                }
                val c = MediaCodec.createByCodecName(info.name)
                // ★ setCallback 必须先于 configure
                c.setCallback(callback, handler)
                c.configure(fmt, surface, null, 0)
                c.start()
                synchronized(inputLock) {
                    availableInputs.clear()
                    pendingFrames.clear()
                }
                codec = c
                currentMime = mime
                currentCodec = if (mime == "video/hevc") Codec.H265 else Codec.H264
                running.set(true)
                firstFrameEmitted = false
                rebuildAttempts.set(0)   // 成功后计数归零，避免长会话累计误判
                // 成功才提交重建记忆（失败轮次不覆盖旧记忆，rebuildOrDegrade 才不会跨 mime）
                lastWidth = width
                lastHeight = height
                lastCsd = csd0
                lastFps = fps
                lastMime = mime
                // lsc.rx：codec 名 / 宽高 / csd 长度，一眼确认"解码器是否真的配起来了"
                Log.i(TAG, "lsc.rx: 解码器就绪 codec=${info.name} mime=$mime ${width}x${height} " +
                    "csd0=${csd0?.size ?: 0}B fps=$fps")
                com.lanscreen.tv.diagnostics.AppLog.event("decoder",
                    "解码器就绪 codec=${info.name} mime=$mime ${width}x${height} csd0=${csd0?.size ?: 0}B fps=$fps")
                listener?.onReconfigured(currentCodec)
                return true
            } catch (e: Exception) {
                Log.w(TAG, "lsc.rx: configure 失败 ${info.name}", e)
                com.lanscreen.tv.diagnostics.AppLog.event("decoder",
                    "configure 失败 ${info.name}: ${e.javaClass.simpleName}: ${e.message}")
            }
        }
        return false
    }

    /** csd-0/csd-1 需要 AVCC 长度前缀；H.264 拆 SPS/PPS，HEVC 合并为 csd-0。 */
    private fun applyCodecSpecificData(fmt: MediaFormat, mime: String, annexB: ByteArray) {
        val avcc = annexBToAvcc(annexB)
        if (mime == "video/avc") {
            val nals = splitAvcc(avcc)
            if (nals.isNotEmpty()) {
                fmt.setByteBuffer("csd-0", ByteBuffer.wrap(nals[0]))
                if (nals.size > 1) fmt.setByteBuffer("csd-1", ByteBuffer.wrap(nals[1]))
            } else {
                fmt.setByteBuffer("csd-0", ByteBuffer.wrap(avcc))
            }
        } else {
            fmt.setByteBuffer("csd-0", ByteBuffer.wrap(avcc))
        }
    }

    private fun splitAvcc(avcc: ByteArray): List<ByteArray> {
        val out = ArrayList<ByteArray>()
        var i = 0
        while (i + 4 <= avcc.size) {
            val len = ((avcc[i].toInt() and 0xFF) shl 24) or ((avcc[i + 1].toInt() and 0xFF) shl 16) or
                    ((avcc[i + 2].toInt() and 0xFF) shl 8) or (avcc[i + 3].toInt() and 0xFF)
            if (len <= 0 || i + 4 + len > avcc.size) break
            out.add(avcc.copyOfRange(i, i + 4 + len))
            i += 4 + len
        }
        return out
    }

    /** 提交 Annex-B 裸流帧：仅入队，由 onInputBufferAvailable 异步消费（不阻塞调用线程）。 */
    fun submit(frameData: ByteArray): Boolean {
        if (codec == null || !running.get()) return false
        synchronized(inputLock) {
            if (pendingFrames.size > 16) pendingFrames.removeFirst()   // 解码跟不上时丢旧帧
            pendingFrames.addLast(frameData)
        }
        handler.post { drainInputs() }
        return true
    }

    private fun drainInputs() {
        val c = codec ?: return
        while (true) {
            val idx: Int
            val frame: ByteArray
            synchronized(inputLock) {
                if (availableInputs.isEmpty() || pendingFrames.isEmpty()) return
                idx = availableInputs.removeFirst()
                frame = pendingFrames.removeFirst()
            }
            try {
                val buf = c.getInputBuffer(idx)
                if (buf == null || buf.capacity() < frame.size) {
                    c.queueInputBuffer(idx, 0, 0, 0, MediaCodec.BUFFER_FLAG_DECODE_ONLY)
                    continue
                }
                buf.clear()
                buf.put(frame)
                c.queueInputBuffer(idx, 0, frame.size, SystemClock.elapsedRealtimeNanos() / 1000, 0)
            } catch (e: Exception) {
                Log.w(TAG, "lsc.rx: queueInput 异常", e)
            }
        }
    }

    /** 异步回调 */
    private val callback = object : MediaCodec.Callback() {
        override fun onInputBufferAvailable(mc: MediaCodec, index: Int) {
            synchronized(inputLock) { availableInputs.addLast(index) }
            drainInputs()
        }

        override fun onOutputBufferAvailable(mc: MediaCodec, index: Int, info: MediaCodec.BufferInfo) {
            try {
                val nowUs = SystemClock.elapsedRealtimeNanos() / 1000
                mc.releaseOutputBuffer(index, true)
                frameCount.incrementAndGet()
                if (!firstFrameEmitted) {
                    firstFrameEmitted = true
                    // lsc.rx：首个 output buffer —— 证明解码器确实出帧（画面是否可见另说）
                    Log.i(TAG, "lsc.rx: 首帧解码输出 size=${info.size} " +
                        "flags=0x${Integer.toHexString(info.flags)} ptsUs=${info.presentationTimeUs} " +
                        "codec=${currentMime ?: "-"}")
                    com.lanscreen.tv.diagnostics.AppLog.event("decoder",
                        "★首帧解码输出 size=${info.size} ptsUs=${info.presentationTimeUs} codec=${currentMime ?: "-"}")
                    listener?.onFirstFrame()
                }
                // 真实解码耗时：从输入 PTS（单调时钟 us）到输出时刻
                val ptUs = info.presentationTimeUs
                if (ptUs > 0 && nowUs > ptUs) {
                    val ms = ((nowUs - ptUs) / 1000).toInt()
                    val avg = decodeMsAvg.get()
                    decodeMsAvg.set(if (avg == 0) ms else (avg * 7 + ms) / 8)
                    if (ms > decodeMsMax.get()) decodeMsMax.set(ms)
                    listener?.onDecodeTime(ms)
                }
            } catch (e: Exception) {
                Log.w(TAG, "lsc.rx: output 异常", e)
            }
        }

        override fun onOutputFormatChanged(mc: MediaCodec, format: MediaFormat) {
            Log.i(TAG, "lsc.rx: 输出格式变化 $format")
        }

        override fun onError(mc: MediaCodec, e: MediaCodec.CodecException) {
            val code = e.errorCode
            val recoverable = e.isRecoverable
            // lsc.rx：errorCode + recoverable —— 区分"解码器坏了"与"参数/码流不兼容"
            Log.e(TAG, "lsc.rx: 解码异常 errorCode=$code(${codecErrorName(code)}) " +
                "recoverable=$recoverable transient=${e.isTransient} " +
                "diagnostic=${e.diagnosticInfo}")
            com.lanscreen.tv.diagnostics.AppLog.event("decoder",
                "解码异常 errorCode=$code(${codecErrorName(code)}) recoverable=$recoverable " +
                    "transient=${e.isTransient} diag=${e.diagnosticInfo}")
            // 通知宿主触发一次关键帧请求（codec 重建后需要新的 IDR 才能出画面）
            val nowMs = SystemClock.elapsedRealtime()
            if (nowMs - lastKeyframeReqMs >= 1000L) {
                lastKeyframeReqMs = nowMs
                listener?.onCodecException(code, recoverable)
            }
            handler.post { rebuildOrDegrade() }
        }
    }

    private fun codecErrorName(code: Int): String = when (code) {
        MediaCodec.CodecException.ERROR_INSUFFICIENT_RESOURCE -> "INSUFFICIENT_RESOURCE"
        MediaCodec.CodecException.ERROR_RECLAIMED -> "RECLAIMED"
        else -> "UNKNOWN"
    }

    /** 错误处理：最多重建 3 次，之后降级（调用方通过 onError 决定） */
    @Synchronized
    private fun rebuildOrDegrade() {
        val attempt = rebuildAttempts.incrementAndGet()
        if (attempt > 3) {
            running.set(false)
            com.lanscreen.tv.diagnostics.AppLog.event("decoder",
                "重建失败上限（第 $attempt 次）→ onError 放弃重建")
            listener?.onError(attempt)
            return
        }
        com.lanscreen.tv.diagnostics.AppLog.event("decoder",
            "rebuildOrDegrade 第 $attempt 次 mime=${lastMime ?: "video/avc(默认)"} ${lastWidth}x${lastHeight}")
        try {
            // 复核修复（跨 mime 黑屏之二）：重建永远按 **last* 记忆的 mime**（上一轮成功配置
            // 的编码），绝不拿 currentMime（可能为 null）或当前轮失败的参数跨 mime 配 csd。
            // lastCsd 为空时按无 csd（等流内 IDR 自带参数集）重配，但 mime 必与记忆一致。
            val mime = lastMime ?: "video/avc"
            val pref = if (mime == "video/hevc") Codec.H265 else Codec.H264
            configureWithMime(mime, pref, lastWidth, lastHeight, lastCsd, lastFps)
        } catch (e: Exception) {
            listener?.onError(attempt)
        }
    }

    // 重建参数（configure 时更新）：last* 记忆的语义是"**上一轮成功配置**所用的参数"，
    // 由 configureWithMime 在候选成功后提交（复核修复：失败轮次不得污染重建记忆）。
    @Volatile private var lastWidth = 1920
    @Volatile private var lastHeight = 1080
    @Volatile private var lastCsd: ByteArray? = null
    @Volatile private var lastFps: Int = 60
    @Volatile private var lastMime: String? = null

    fun lastDecodeMsAvg(): Int = decodeMsAvg.get()
    fun lastDecodeMsMax(): Int = decodeMsMax.get()
    fun frameCount(): Long = frameCount.get()

    /** 解码器是否已成功 configure（黑屏排查：区分"没配置"与"配置了没出帧"） */
    fun isConfigured(): Boolean = running.get()

    /**
     * 当前解码器是否已按**完全相同**的参数（mime/尺寸/csd）配置。
     *
     * 用途：PC 现在会在每个 IDR 前补发 CONFIG（防首包丢失），若每收到一个 CONFIG 都
     * configure()，解码器会被每秒重建 1~2 次，画面永远起不来。csd 不变时跳过重建。
     * csd 为 null/空 表示"无 csd 兜底配置"，与已应用的空 csd 等价。
     */
    @Synchronized
    fun isConfiguredFor(codecPref: Codec, width: Int, height: Int, csd0: ByteArray?): Boolean {
        if (codec == null || !running.get()) return false
        val mime = when (codecPref) {
            Codec.H265 -> "video/hevc"
            Codec.H264 -> "video/avc"
            else -> return false
        }
        if (currentMime != mime || lastWidth != width || lastHeight != height) return false
        val applied = lastCsd
        return if (csd0 == null || csd0.isEmpty()) {
            applied == null || applied.isEmpty()
        } else {
            applied != null && applied.contentEquals(csd0)
        }
    }

    @Synchronized
    private fun releaseCodecLocked() {
        try { codec?.stop() } catch (_: Exception) {}
        try { codec?.release() } catch (_: Exception) {}
        codec = null
        synchronized(inputLock) { availableInputs.clear(); pendingFrames.clear() }
    }

    @Synchronized
    fun release() {
        running.set(false)
        releaseCodecLocked()
        handlerThread.quitSafely()
    }
}
