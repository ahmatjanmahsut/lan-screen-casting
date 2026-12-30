package com.lanscreen.tv.media

/**
 * STATS_FAST 18B 负载编解码（协议 V2 §3，全小端）：
 * [0..2) loss_permille u16
 * [2..6) interval_lost u32
 * [6..10) interval_recv u32
 * [10..12) arrival_jitter u16（单位 0.1ms）
 * [12..14) trend_delay_ms i16（有符号）
 * [14..16) decode_ms_avg u16
 * [16..18) buffer_frames u16
 * 纯 Kotlin、无 Android 依赖，可 JVM 单测。
 */
object FastFeedbackCodec {
    const val SIZE = 18

    data class StatsFast(
        val lossPermille: Int,
        val intervalLost: Int,
        val intervalRecv: Int,
        val jitterScaled: Int,
        val trendDelayMs: Int,
        val decodeMsAvg: Int,
        val bufferFrames: Int,
    )

    fun encode(
        lossPermille: Int,
        intervalLost: Int,
        intervalRecv: Int,
        jitterScaled: Int,
        trendDelayMs: Int,
        decodeMsAvg: Int,
        bufferFrames: Int,
    ): ByteArray {
        val out = ByteArray(SIZE)
        putU16(out, 0, lossPermille.coerceIn(0, 1000))
        putU32(out, 2, intervalLost.toLong() and 0xFFFFFFFFL)
        putU32(out, 6, intervalRecv.toLong() and 0xFFFFFFFFL)
        putU16(out, 10, jitterScaled.coerceIn(0, 0xFFFF))
        putI16(out, 12, trendDelayMs.coerceIn(-32768, 32767))
        putU16(out, 14, decodeMsAvg.coerceIn(0, 0xFFFF))
        putU16(out, 16, bufferFrames.coerceIn(0, 0xFFFF))
        return out
    }

    fun decode(bytes: ByteArray): StatsFast? {
        if (bytes.size != SIZE) return null
        return StatsFast(
            lossPermille = getU16(bytes, 0),
            intervalLost = getU32(bytes, 2).toInt(),
            intervalRecv = getU32(bytes, 6).toInt(),
            jitterScaled = getU16(bytes, 10),
            trendDelayMs = getI16(bytes, 12),
            decodeMsAvg = getU16(bytes, 14),
            bufferFrames = getU16(bytes, 16),
        )
    }

    private fun putU16(b: ByteArray, off: Int, v: Int) {
        b[off] = (v and 0xFF).toByte()
        b[off + 1] = ((v shr 8) and 0xFF).toByte()
    }

    private fun putI16(b: ByteArray, off: Int, v: Int) = putU16(b, off, v and 0xFFFF)

    private fun putU32(b: ByteArray, off: Int, v: Long) {
        b[off] = (v and 0xFF).toByte()
        b[off + 1] = ((v shr 8) and 0xFF).toByte()
        b[off + 2] = ((v shr 16) and 0xFF).toByte()
        b[off + 3] = ((v shr 24) and 0xFF).toByte()
    }

    private fun getU16(b: ByteArray, off: Int): Int =
        (b[off].toInt() and 0xFF) or ((b[off + 1].toInt() and 0xFF) shl 8)

    private fun getI16(b: ByteArray, off: Int): Int = getU16(b, off).toShort().toInt()

    private fun getU32(b: ByteArray, off: Int): Long =
        (b[off].toLong() and 0xFF) or
            ((b[off + 1].toLong() and 0xFF) shl 8) or
            ((b[off + 2].toLong() and 0xFF) shl 16) or
            ((b[off + 3].toLong() and 0xFF) shl 24)
}
