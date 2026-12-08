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
            val name = info.name
            return !(name.startsWith("OMX.google") || name.startsWith("c2.android.software") ||
                    name.startsWith("c2.android.") && name.contains("sw"))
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
     * codec 优先级：H265 → H264（supports* 为 false 时自动降级）。
     */
    @Synchronized
    fun configure(codecPref: Codec, width: Int, height: Int, csd0: ByteArray?, fps: Int = 60): Boolean {
        val mime = when {
            codecPref != Codec.H264 && supportsH265() -> "video/hevc"
            supportsH264() -> "video/avc"
            supportsH265() -> "video/hevc"
            else -> {
                Log.e(TAG, "无可用硬件解码器")
                listener?.onError(rebuildAttempts.get())
                return false
            }
        }
        val candidates = hardwareDecoders(mime)
        if (candidates.isEmpty()) return false

        lastWidth = width
        lastHeight = height
        lastCsd = csd0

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
                // lsc.rx：codec 名 / 宽高 / csd 长度，一眼确认"解码器是否真的配起来了"
                Log.i(TAG, "lsc.rx: 解码器就绪 codec=${info.name} mime=$mime ${width}x${height} " +
                    "csd0=${csd0?.size ?: 0}B fps=$fps")
                listener?.onReconfigured(currentCodec)
                return true
            } catch (e: Exception) {
                Log.w(TAG, "lsc.rx: configure 失败 ${info.name}", e)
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
            listener?.onError(attempt)
            return
        }
        try {
            val mime = currentMime ?: "video/avc"
            configure(if (mime == "video/hevc") Codec.H265 else Codec.H264, lastWidth, lastHeight, lastCsd)
        } catch (e: Exception) {
            listener?.onError(attempt)
        }
    }

    // 重建参数（configure 时更新）
    @Volatile private var lastWidth = 1920
    @Volatile private var lastHeight = 1080
    @Volatile private var lastCsd: ByteArray? = null

    fun lastDecodeMsAvg(): Int = decodeMsAvg.get()
    fun lastDecodeMsMax(): Int = decodeMsMax.get()
    fun frameCount(): Long = frameCount.get()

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
