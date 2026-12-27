package com.lanscreen.tv.media

import android.content.Context
import android.media.AudioAttributes
import android.media.AudioFocusRequest
import android.media.AudioFormat
import android.media.AudioManager
import android.media.AudioTrack
import android.media.MediaCodec
import android.media.MediaCodecList
import android.media.MediaFormat
import android.util.Log
import com.lanscreen.tv.diagnostics.AppLog
import java.util.concurrent.atomic.AtomicLong

/**
 * Opus 音频播放（TV 端）：MediaCodec `audio/opus` 解码 → AudioTrack 流式播放。
 *
 * 策略「收到即播」：
 *  - AudioJitterBuffer 仅做相邻乱序重排（首帧立即放行，无固定延迟）；
 *  - AudioTrack MODE_STREAM，缓冲 ≈ 80ms 吸收网络抖动；write 阻塞形成节拍；
 *  - 解码器/AudioTrack 异常自动重建（连续 >3 次失败则停播并留日志，视频不受影响）。
 *
 * 线程模型：push() 由 UDP 接收线程调用（线程安全）；解码/写 AudioTrack 在独立工作线程。
 */
class AudioPlayer(context: Context) {

    companion object {
        private const val TAG = "AudioPlayer"
        const val MIME = "audio/opus"
        private const val SAMPLE_RATE = 48000
        private const val CHANNELS = 2
        private const val MAX_PACKET_BYTES = 1400
        /** AudioTrack 流缓冲深度：吸收抖动，同时尽量贴近视频管线延迟（收到即播） */
        private const val BUFFER_MS = 80L

        @Volatile private var opusProbe: Boolean? = null

        /** 本机是否存在软件/硬件 Opus 解码器（能力位 CAP_AUDIO_OPUS 依据） */
        fun probeOpusDecoder(): Boolean {
            opusProbe?.let { return it }
            val ok = try {
                MediaCodecList(MediaCodecList.REGULAR_CODECS).codecInfos.any { info ->
                    // android.jar 只公开 isEncoder()（isDecoder 为系统隐藏 API）
                    !info.isEncoder && info.supportedTypes.any { it.equals(MIME, ignoreCase = true) }
                }
            } catch (_: Throwable) {
                false
            }
            opusProbe = ok
            return ok
        }

        /**
         * 候选 Opus 解码器：厂商/硬件解码器优先，AOSP 软件兜底 OMX.google.opus.decoder 放最后。
         *
         * 真机（TCL Android 11 / MT5879）：OMX.google.opus.decoder 喂入 PC 静音期发出的
         * 3 字节 Opus DTX 包（F8 FF FE）后，原生 dequeueOutputBuffer 直接抛
         * IllegalStateException；AudioPlayer 连续重建 4 次失败后停播音频。同机
         * OMX.MS.OPUS.Decoder 解码同一包完全正常，而 createDecoderByType 默认选前者。
         */
        private fun opusDecoderNames(): List<String> = try {
            MediaCodecList(MediaCodecList.REGULAR_CODECS).codecInfos
                .filter { info ->
                    !info.isEncoder && info.supportedTypes.any { it.equals(MIME, ignoreCase = true) }
                }
                .map { it.name }
                .distinct()
                .sortedWith(compareBy({ it.contains("google", ignoreCase = true) }, { it }))
        } catch (_: Throwable) {
            emptyList()
        }
    }

    private val appContext = context.applicationContext
    private val queue = AudioJitterBuffer()
    private val lock = Object()

    @Volatile private var running = false
    private var thread: Thread? = null

    // 仅音频工作线程访问（stop 在 join 之后才做防御清理）
    private var decoder: MediaCodec? = null
    private var track: AudioTrack? = null
    private var sampleRate = SAMPLE_RATE
    private var channels = CHANNELS
    private var pcmEncoding = AudioFormat.ENCODING_PCM_16BIT

    private var audioManager: AudioManager? = null
    private var focusRequest: AudioFocusRequest? = null

    private val packets = AtomicLong(0)
    private val bytes = AtomicLong(0)
    private val decoded = AtomicLong(0)
    private val errors = AtomicLong(0)
    private val underruns = AtomicLong(0)
    @Volatile private var lastLogMs = 0L

    /** 启动播放线程；本机无 Opus 解码器时返回 false（视频不受影响）。 */
    fun start(): Boolean {
        if (running) return true
        if (!probeOpusDecoder()) {
            AppLog.event("audio", "本机无 audio/opus 解码器 → 音频不启用")
            return false
        }
        queue.clear()
        packets.set(0); bytes.set(0); decoded.set(0); errors.set(0); underruns.set(0)
        lastLogMs = 0L
        running = true
        requestFocus()
        thread = Thread({ workerLoop() }, "lsc-audio-playback").apply {
            isDaemon = true
            start()
        }
        AppLog.event("audio", "AudioPlayer 启动（Opus 48k/立体声）")
        return true
    }

    fun stop() {
        if (!running && thread == null) return
        running = false
        synchronized(lock) { lock.notifyAll() }
        try {
            thread?.join(1200)
        } catch (_: InterruptedException) {
        }
        thread = null
        releaseDecoder()
        releaseTrackOnly()
        abandonFocus()
        queue.clear()
        AppLog.event("audio",
            "AudioPlayer 停止 pkts=${packets.get()} bytes=${bytes.get()} decoded=${decoded.get()} " +
                "err=${errors.get()} underrun=${underruns.get()}")
    }

    /** UDP 音频接收线程调用（已解密、已去重的单个 Opus 包） */
    fun push(frameId: Int, data: ByteArray) {
        if (!running) return
        if (data.isEmpty() || data.size > MAX_PACKET_BYTES) return
        val now = System.currentTimeMillis()
        if (queue.push(frameId, data, now)) {
            packets.incrementAndGet()
            bytes.addAndGet(data.size.toLong())
            synchronized(lock) { lock.notifyAll() }
        }
    }

    fun isRunning(): Boolean = running

    // ================= 工作线程 =================

    private fun workerLoop() {
        var rebuildAttempts = 0
        val info = MediaCodec.BufferInfo()
        var pending: AudioJitterBuffer.Frame? = null
        try {
            while (running) {
                try {
                    var mc = decoder
                    if (mc == null) {
                        mc = openDecoder()
                        if (mc == null) {
                            rebuildAttempts++
                            if (rebuildAttempts > 3) {
                                AppLog.event("audio", "Opus 解码器连续打开失败 $rebuildAttempts 次，停止音频")
                                running = false
                                break
                            }
                            sleepQuiet(100)
                            continue
                        }
                    }

                    var didWork = false
                    if (pending == null) pending = queue.poll(System.currentTimeMillis())
                    val fr = pending
                    if (fr != null) {
                        val inIdx = mc.dequeueInputBuffer(0)
                        if (inIdx >= 0) {
                            val buf = mc.getInputBuffer(inIdx)
                            if (buf != null) {
                                buf.clear()
                                buf.put(fr.data)
                                mc.queueInputBuffer(inIdx, 0, fr.data.size, fr.frameId.toLong(), 0)
                                pending = null
                                didWork = true
                            }
                        }
                    }

                    val outIdx = mc.dequeueOutputBuffer(info, if (didWork) 5_000L else 0L)
                    when {
                        outIdx == MediaCodec.INFO_TRY_AGAIN_LATER -> {}
                        outIdx == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED -> {
                            setupTrack(mc.outputFormat)
                            didWork = true
                        }
                        outIdx >= 0 -> {
                            if (track == null) {
                                try { setupTrack(mc.outputFormat) } catch (_: Exception) {}
                            }
                            val buf = mc.getOutputBuffer(outIdx)
                            if (buf != null && info.size > 0) {
                                buf.position(info.offset)
                                buf.limit(info.offset + info.size)
                                if (writePcm(buf, info.size)) rebuildAttempts = 0
                            }
                            mc.releaseOutputBuffer(outIdx, false)
                            didWork = true
                        }
                    }

                    if (System.currentTimeMillis() - lastLogMs >= 2000L) {
                        lastLogMs = System.currentTimeMillis()
                        Log.i(TAG, "lsc.audio: pkts=${packets.get()} bytes=${bytes.get()} " +
                            "decoded=${decoded.get()} err=${errors.get()} underrun=${underruns.get()} " +
                            "queue=${queue.size()}")
                    }

                    if (!didWork) {
                        synchronized(lock) { lock.wait(5L) }
                    }
                } catch (e: InterruptedException) {
                    if (!running) break
                } catch (e: Exception) {
                    if (!running) break
                    errors.incrementAndGet()
                    rebuildAttempts++
                    Log.w(TAG, "音频播放异常: ${e.javaClass.simpleName}: ${e.message}", e)
                    AppLog.event("audio",
                        "音频播放异常（第 $rebuildAttempts 次）: ${e.javaClass.simpleName}: ${e.message}")
                    // 释放解码器/AudioTrack，下一轮自动重建（不拖累视频）
                    releaseDecoder()
                    releaseTrackOnly()
                    pending = null
                    queue.clear()
                    if (rebuildAttempts > 3) {
                        AppLog.event("audio", "音频播放连续异常 $rebuildAttempts 次，停止音频（视频不受影响）")
                        running = false
                        break
                    }
                    sleepQuiet(100)
                }
            }
        } finally {
            releaseDecoder()
            releaseTrackOnly()
            if (running) running = false
        }
    }

    private fun openDecoder(): MediaCodec? {
        val candidates = opusDecoderNames()
        if (candidates.isEmpty()) {
            errors.incrementAndGet()
            Log.e(TAG, "创建 Opus 解码器失败: 未找到 audio/opus 解码器")
            AppLog.event("audio", "创建 Opus 解码器失败: 未找到 audio/opus 解码器")
            decoder = null
            return null
        }
        for (name in candidates) {
            var c: MediaCodec? = null
            try {
                c = MediaCodec.createByCodecName(name)
                val fmt = MediaFormat.createAudioFormat(MIME, SAMPLE_RATE, CHANNELS)
                c.configure(fmt, null, null, 0)
                c.start()
                decoder = c
                AppLog.event("audio", "Opus 解码器就绪 $name")
                return c
            } catch (e: Exception) {
                errors.incrementAndGet()
                Log.e(TAG, "创建 Opus 解码器失败 $name: ${e.javaClass.simpleName}: ${e.message}", e)
                AppLog.event("audio",
                    "创建 Opus 解码器失败 $name: ${e.javaClass.simpleName}: ${e.message}")
                try { c?.release() } catch (_: Exception) {}
            }
        }
        decoder = null
        return null
    }

    private fun setupTrack(fmt: MediaFormat) {
        val rate = if (fmt.containsKey(MediaFormat.KEY_SAMPLE_RATE))
            fmt.getInteger(MediaFormat.KEY_SAMPLE_RATE) else SAMPLE_RATE
        val ch = if (fmt.containsKey(MediaFormat.KEY_CHANNEL_COUNT))
            fmt.getInteger(MediaFormat.KEY_CHANNEL_COUNT) else CHANNELS
        val enc = if (fmt.containsKey(MediaFormat.KEY_PCM_ENCODING))
            fmt.getInteger(MediaFormat.KEY_PCM_ENCODING) else AudioFormat.ENCODING_PCM_16BIT
        if (track != null && rate == sampleRate && ch == channels && enc == pcmEncoding) return
        releaseTrackOnly()
        sampleRate = rate
        channels = ch
        pcmEncoding = enc
        val mask = if (ch == 1) AudioFormat.CHANNEL_OUT_MONO else AudioFormat.CHANNEL_OUT_STEREO
        val minBuf = AudioTrack.getMinBufferSize(rate, mask, enc)
        val wantBuf = (rate.toLong() * ch * bytesPerSample(enc) * BUFFER_MS / 1000L).toInt()
        val bufBytes = maxOf(if (minBuf > 0) minBuf else 0, wantBuf).coerceAtLeast(4096)
        try {
            val attrs = AudioAttributes.Builder()
                .setUsage(AudioAttributes.USAGE_MEDIA)
                .setContentType(AudioAttributes.CONTENT_TYPE_MOVIE)
                .build()
            val format = AudioFormat.Builder()
                .setEncoding(enc)
                .setSampleRate(rate)
                .setChannelMask(mask)
                .build()
            val t = AudioTrack.Builder()
                .setAudioAttributes(attrs)
                .setAudioFormat(format)
                .setBufferSizeInBytes(bufBytes)
                .setTransferMode(AudioTrack.MODE_STREAM)
                .build()
            t.play()
            track = t
            AppLog.event("audio", "AudioTrack 就绪 rate=$rate ch=$ch enc=$enc buf=${bufBytes}B (≈${BUFFER_MS}ms)")
        } catch (e: Exception) {
            errors.incrementAndGet()
            Log.e(TAG, "AudioTrack 创建失败: ${e.message}")
            AppLog.event("audio", "AudioTrack 创建失败: ${e.javaClass.simpleName}: ${e.message}")
        }
    }

    private fun writePcm(buf: java.nio.ByteBuffer, size: Int): Boolean {
        val t = track ?: return false
        return try {
            val pcm = ByteArray(size)
            buf.get(pcm)
            val written = t.write(pcm, 0, pcm.size, AudioTrack.WRITE_BLOCKING)
            if (written >= 0) {
                decoded.incrementAndGet()
                true
            } else {
                underruns.incrementAndGet()
                Log.w(TAG, "lsc.audio: AudioTrack.write 返回 $written")
                false
            }
        } catch (e: Exception) {
            errors.incrementAndGet()
            Log.w(TAG, "lsc.audio: AudioTrack 写入异常 ${e.javaClass.simpleName}: ${e.message}")
            false
        }
    }

    private fun bytesPerSample(encoding: Int): Int = when (encoding) {
        AudioFormat.ENCODING_PCM_FLOAT -> 4
        AudioFormat.ENCODING_PCM_8BIT -> 1
        else -> 2
    }

    private fun releaseDecoder() {
        val d = decoder ?: return
        decoder = null
        try {
            d.stop()
        } catch (_: Exception) {
        }
        try {
            d.release()
        } catch (_: Exception) {
        }
    }

    private fun releaseTrackOnly() {
        val t = track ?: return
        track = null
        try {
            t.pause()
            t.flush()
        } catch (_: Exception) {
        }
        try {
            t.release()
        } catch (_: Exception) {
        }
    }

    private fun sleepQuiet(ms: Long) {
        try {
            Thread.sleep(ms)
        } catch (_: InterruptedException) {
        }
    }

    // ---- 音频焦点（TV 作为媒体输出；失焦不强行停播，音量仍由系统遥控器控制）----

    private fun requestFocus() {
        val am = appContext.getSystemService(Context.AUDIO_SERVICE) as? AudioManager ?: return
        audioManager = am
        try {
            val attrs = AudioAttributes.Builder()
                .setUsage(AudioAttributes.USAGE_MEDIA)
                .setContentType(AudioAttributes.CONTENT_TYPE_MOVIE)
                .build()
            val req = AudioFocusRequest.Builder(AudioManager.AUDIOFOCUS_GAIN)
                .setAudioAttributes(attrs)
                .setOnAudioFocusChangeListener { change ->
                    Log.i(TAG, "lsc.audio: 音频焦点变化=$change")
                }
                .build()
            am.requestAudioFocus(req)
            focusRequest = req
        } catch (e: Exception) {
            Log.w(TAG, "请求音频焦点失败: ${e.message}")
        }
    }

    private fun abandonFocus() {
        try {
            val am = audioManager
            val req = focusRequest
            if (am != null && req != null) am.abandonAudioFocusRequest(req)
        } catch (_: Exception) {
        }
        focusRequest = null
        audioManager = null
    }
}
