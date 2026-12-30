package com.lanscreen.tv.media

import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * FecDecoder 丢片组合与过期清理测试（纯 JVM，无 Android 依赖）。
 * 使用 k=4/m=3、shardLen=32、lastShardLen=21 编码组。
 */
class FecDecoderTest {

    private val k = 4
    private val m = 3
    private val baseFrag = 0
    private val totalFragCount = 4
    private val shardLen = 32
    private val lastShardLen = 21

    private fun makeData(): List<ByteArray> = listOf(
        ByteArray(shardLen) { (it * 7 + 1).toByte() },
        ByteArray(shardLen) { (it * 5 + 3).toByte() },
        ByteArray(shardLen) { (it * 3 + 9).toByte() },
        ByteArray(lastShardLen) { (it * 11 + 4).toByte() },
    )

    private fun prefix(k: Int = this.k, m: Int = this.m, baseFrag: Int = this.baseFrag): ByteArray =
        FecWire.encodePrefix(FecWire.Prefix(k, m, baseFrag, totalFragCount, shardLen, lastShardLen))

    private class Collect : FecDecoder.Listener {
        val map = LinkedHashMap<Int, ByteArray>()
        var markerOfLast = false
        var baseSeqSeen = -1
        override fun onRecoveredFragment(
            frameId: Int, fragIndex: Int, fragCount: Int, data: ByteArray,
            keyframe: Boolean, marker: Boolean, sendTsUs: Long, baseSeq: Int,
        ) {
            map[fragIndex] = data
            if (marker) markerOfLast = true
            baseSeqSeen = baseSeq
        }
    }

    private fun feedData(dec: FecDecoder, row: Int, data: List<ByteArray>, frameId: Int = 1,
                         baseFrag: Int = this.baseFrag, nowMs: Long = 1000L) {
        dec.offerData(
            frameId = frameId, fragIndex = baseFrag + row, fragCount = totalFragCount,
            payload = data[row], keyframe = true, sendTsUs = 1000L,
            baseSeq = 500, nowMs = nowMs,
        )
    }

    private fun feedParity(dec: FecDecoder, p: Int, parity: List<ByteArray>, frameId: Int = 1,
                           baseFrag: Int = this.baseFrag, nowMs: Long = 1000L) {
        dec.offerParity(
            frameId = frameId, parityIndex = p,
            payload = prefix(baseFrag = baseFrag) + parity[p],
            packetSeq = 500 + baseFrag, nowMs = nowMs,
            keyframe = true, sendTsUs = 1000L,
        )
    }

    @Test
    fun recoverSingleMissingDataFragmentFromOneParity() {
        val data = makeData()
        val parity = Gf256.fecEncode(data, shardLen, 1)!!
        val col = Collect()
        val dec = FecDecoder(col)
        // 丢 row 3（最后一片，lastShardLen=21），收到 row 0,1,2 + parity0
        for (row in 0..2) feedData(dec, row, data)
        assertEquals(0, col.map.size)
        feedParity(dec, 0, parity)
        assertEquals(setOf(baseFrag + 3), col.map.keys)
        assertArrayEquals(data[3], col.map[baseFrag + 3])
        assertEquals(21, col.map[baseFrag + 3]!!.size)
        assertTrue("最后一片应带 marker", col.markerOfLast)
        // 重复 parity 不应再次回调
        feedParity(dec, 0, parity)
        assertEquals(1, col.map.size)
    }

    @Test
    fun recoverMultipleMissingFragmentsFromTwoParity() {
        val data = makeData()
        val parity = Gf256.fecEncode(data, shardLen, 2)!!
        val col = Collect()
        val dec = FecDecoder(col)
        // 丢 row 2,3；收到 data0,data1 + parity0,parity1
        feedData(dec, 0, data)
        feedData(dec, 1, data)
        feedParity(dec, 0, parity)
        assertTrue("行列数不足 k 时不应恢复", col.map.isEmpty())
        feedParity(dec, 1, parity)
        assertEquals(setOf(baseFrag + 2, baseFrag + 3), col.map.keys)
        assertArrayEquals(data[2], col.map[baseFrag + 2])
        assertArrayEquals(data[3], col.map[baseFrag + 3])
        assertEquals(32, col.map[baseFrag + 2]!!.size)
        assertEquals(21, col.map[baseFrag + 3]!!.size)
        assertEquals(500, col.baseSeqSeen)
    }

    @Test
    fun missingMoreThanParityCannotRecover() {
        val data = makeData()
        val parity = Gf256.fecEncode(data, shardLen, 1)!!
        val col = Collect()
        val dec = FecDecoder(col)
        // 丢 row 2,3（缺 2 > m=1）：data0,data1 + parity0 共 3 行 < k=4 → 不可恢复
        feedData(dec, 0, data)
        feedData(dec, 1, data)
        feedParity(dec, 0, parity)
        assertTrue(col.map.isEmpty())
    }

    @Test
    fun parityBeforeDataStillRecovers() {
        val data = makeData()
        val parity = Gf256.fecEncode(data, shardLen, 2)!!
        val col = Collect()
        val dec = FecDecoder(col)
        // parity 先到（建立组），数据后到
        feedParity(dec, 0, parity)
        feedParity(dec, 1, parity)
        feedData(dec, 0, data)
        feedData(dec, 1, data)
        assertEquals(setOf(baseFrag + 2, baseFrag + 3), col.map.keys)
        assertArrayEquals(data[2], col.map[baseFrag + 2])
        assertArrayEquals(data[3], col.map[baseFrag + 3])
    }

    @Test
    fun allDataReceivedNoRecoveryCallback() {
        val data = makeData()
        val parity = Gf256.fecEncode(data, shardLen, 3)!!
        val col = Collect()
        val dec = FecDecoder(col)
        for (row in 0..3) feedData(dec, row, data)
        for (p in 0..2) feedParity(dec, p, parity)
        assertTrue("数据已齐不应触发恢复", col.map.isEmpty())
        assertEquals(0, dec.pendingFragCount())
    }

    @Test
    fun groupExpiresAfter500ms() {
        val data = makeData()
        val parity = Gf256.fecEncode(data, shardLen, 3)!!
        val col = Collect()
        val dec = FecDecoder(col)
        // t=1000：2 数据 + 1 parity（3 行 < 4，暂未恢复）
        feedData(dec, 0, data, nowMs = 1000L)
        feedData(dec, 1, data, nowMs = 1000L)
        feedParity(dec, 0, parity, nowMs = 1000L)
        assertEquals(1, dec.groupCount())
        assertTrue(col.map.isEmpty())
        // t=2000：组创建超过 500ms 被清理；后续 parity 重新建组（只剩新 parity）无法恢复
        feedParity(dec, 1, parity, nowMs = 2000L)
        assertTrue("过期组不应恢复旧分片", col.map.isEmpty())
    }

    @Test
    fun groupExpiresWhenFrameIdFarBehind() {
        val data = makeData()
        val parity = Gf256.fecEncode(data, shardLen, 3)!!
        val col = Collect()
        val dec = FecDecoder(col)
        // 帧 10 半组
        feedData(dec, 0, data, frameId = 10, nowMs = 1000L)
        feedData(dec, 1, data, frameId = 10, nowMs = 1000L)
        feedParity(dec, 0, parity, frameId = 10, nowMs = 1000L)
        assertEquals(1, dec.groupCount())
        // 帧 100（> 10+64）到达 → 清理旧组
        dec.offerData(
            frameId = 100, fragIndex = 0, fragCount = 1, payload = ByteArray(16),
            keyframe = true, sendTsUs = 2000L, baseSeq = 900, nowMs = 1100L,
        )
        assertEquals(0, dec.groupCount())
        // 旧帧 parity 迟到（新组只有 1 个 parity）也不应恢复
        feedParity(dec, 1, parity, frameId = 10, nowMs = 1100L)
        assertTrue(col.map.isEmpty())
    }

    @Test
    fun invalidParityPayloadIgnored() {
        val col = Collect()
        val dec = FecDecoder(col)
        // 长度不足 / 版本错误 / parity 长度与 shardLen 不一致 / m=0 均丢弃
        dec.offerParity(1, 0, ByteArray(4), nowMs = 1000L)
        val badVer = prefix().also { it[0] = 2 }
        dec.offerParity(1, 0, badVer + ByteArray(shardLen), nowMs = 1000L)
        dec.offerParity(1, 0, prefix() + ByteArray(shardLen + 1), nowMs = 1000L)
        val m0 = FecWire.encodePrefix(FecWire.Prefix(4, 0, 0, 4, shardLen, 21))
        dec.offerParity(1, 0, m0 + ByteArray(shardLen), nowMs = 1000L)
        assertEquals(0, dec.groupCount())
    }
}
