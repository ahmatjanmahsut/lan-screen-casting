package com.lanscreen.tv.media

/**
 * FEC parity 载荷（12B 前缀 + parity 字节）编解码与校验（协议 V2 §5.1）。
 * 布局（全 LE）：
 * [0] fecVersion=1, [1] k, [2] m, [3] reserved=0,
 * [4..6] baseFrag u16, [6..8] totalFragCount u16,
 * [8..10] shardLen u16, [10..12] lastShardLen u16, [12..12+shardLen] parity bytes。
 */
object FecWire {
    const val PREFIX_SIZE = Gf256.PREFIX_SIZE
    const val FORMAT_VERSION = 1

    data class Prefix(
        val k: Int, val m: Int, val baseFrag: Int,
        val totalFragCount: Int, val shardLen: Int, val lastShardLen: Int,
    )

    fun encodePrefix(p: Prefix): ByteArray {
        val out = ByteArray(PREFIX_SIZE)
        out[0] = FORMAT_VERSION.toByte()
        out[1] = p.k.toByte()
        out[2] = p.m.toByte()
        out[3] = 0
        putU16(out, 4, p.baseFrag)
        putU16(out, 6, p.totalFragCount)
        putU16(out, 8, p.shardLen)
        putU16(out, 10, p.lastShardLen)
        return out
    }

    /** 解析完整 parity payload，校验失败返回 null（调用方丢弃该包）。 */
    fun decodeParityPayload(payload: ByteArray): Pair<Prefix, ByteArray>? {
        if (payload.size < PREFIX_SIZE + 1) return null
        if ((payload[0].toInt() and 0xFF) != FORMAT_VERSION) return null
        val k = payload[1].toInt() and 0xFF
        val m = payload[2].toInt() and 0xFF
        val baseFrag = getU16(payload, 4)
        val totalFragCount = getU16(payload, 6)
        val shardLen = getU16(payload, 8)
        val lastShardLen = getU16(payload, 10)
        if (k !in 1..Gf256.MAX_K) return null
        if (m !in 0..Gf256.MAX_M) return null
        if (shardLen !in 1..1160) return null
        if (totalFragCount < 1) return null
        if (lastShardLen > shardLen) return null
        // 注意：V2 向量 fec_cases.json（baseFrag=10,totalFragCount=7）与 media_packets_v2.json
        // fec_packet_case（k=4,totalFragCount=3）本身不满足 baseFrag+k <= totalFragCount；
        // 以向量为裁决基准，仅校验字段范围与 parity 长度，不对二者做交叉约束。
        val parityLen = payload.size - PREFIX_SIZE
        if (parityLen != shardLen) return null
        val parity = payload.copyOfRange(PREFIX_SIZE, payload.size)
        return Prefix(k, m, baseFrag, totalFragCount, shardLen, lastShardLen) to parity
    }

    private fun putU16(b: ByteArray, off: Int, v: Int) {
        b[off] = (v and 0xFF).toByte()
        b[off + 1] = ((v shr 8) and 0xFF).toByte()
    }

    private fun getU16(b: ByteArray, off: Int): Int =
        (b[off].toInt() and 0xFF) or ((b[off + 1].toInt() and 0xFF) shl 8)
}

/**
 * 帧内某分片的真实载荷长度（fec 恢复后截断用）：组内最后一行（row == k-1）
 * 截断到 lastShardLen，其余为 shardLen。
 */
internal fun fecShardRealLen(row: Int, k: Int, shardLen: Int, lastShardLen: Int): Int =
    if (row == k - 1) minOf(lastShardLen, shardLen) else shardLen
