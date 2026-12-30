package com.lanscreen.tv.media

import com.lanscreen.tv.proto.Crypto
import com.lanscreen.tv.proto.TestJson
import com.lanscreen.tv.proto.TestJson.arr
import com.lanscreen.tv.proto.TestJson.at
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File

/** V2 遥测纯逻辑测试：TimestampUnwrapper / ArrivalTrendEstimator / FastFeedbackCodec。 */
class TelemetryTest {

    private fun vectorsDir(): File {
        System.getProperty("lsc.vectors.dir")?.let { return File(it, "v2") }
        return File("../../shared-protocol/vectors/v2")
    }

    @Test
    fun timestampUnwrapperMatchesWrapVector() {
        val f = File(vectorsDir(), "timestamp_wrap.json")
        assertTrue("向量不存在: ${f.absolutePath}", f.exists())
        val root = TestJson.parse(f.readText(Charsets.UTF_8))
        val seq = root.at("seq_u32").arr().map { (it as TestJson.J.Num).v.toLong().toInt() }
        val expected = root.at("expected_u64").arr().map { (it as TestJson.J.Num).v.toLong() }
        val u = TimestampUnwrapper()
        for (i in seq.indices) {
            assertEquals("index $i (u32=${seq[i]})", expected[i], u.unwrap(seq[i]))
        }
        // 重置后从新基准开始
        u.reset()
        assertEquals(5L, u.unwrap(5))
    }

    @Test
    fun timestampUnwrapperFollowsUnsignedWrapRule() {
        val u = TimestampUnwrapper()
        // 0xFFFFFFF0 → 5：v<prev 且无符号差 > 0x80000000 → epoch+1
        assertEquals(4294967280L, u.unwrap(-16))
        assertEquals(4294967301L, u.unwrap(5))
        // 小幅回退（diff < 0x80000000）不推进 epoch
        assertEquals(4294967300L, u.unwrap(4))
        // 再次跨回绕（从 4 跳回 0xFFFFFFF0）：无符号差巨大 → 再 +1 epoch
        assertEquals(4294967280L + 0x100000000L, u.unwrap(-16))
    }

    @Test
    fun trendEstimatorRisesOnQueueingAndFallsAfterRecovery() {
        val est = ArrivalTrendEstimator()
        var send = 1_000_000L
        var arrival = 2_000_000L
        fun feed(count: Int, sendStep: Long, arrivalStep: Long) {
            repeat(count) {
                est.onPacket(send, arrival)
                send += sendStep
                arrival += arrivalStep
            }
        }
        // 正常 16ms 间隔（基线）
        feed(3, 16_000L, 16_000L)
        assertEquals(0, est.currentTrendDelayMs())
        // 到达间隔被拉长到 46ms（比发送间隔多 30ms）→ 排队延迟趋势上升
        feed(25, 16_000L, 46_000L)
        assertTrue("trend=${est.currentTrendDelayMs()} 应 >= 20ms", est.currentTrendDelayMs() >= 20)
        // 恢复正常 16ms 后趋势回落
        feed(25, 16_000L, 16_000L)
        assertEquals(0, est.currentTrendDelayMs())
        // 发送间隔过小（静止/重复）样本被过滤，不产生趋势
        feed(5, 500L, 500L)
        assertEquals(0, est.currentTrendDelayMs())
        est.reset()
        assertEquals(0, est.currentTrendDelayMs())
    }

    @Test
    fun fastFeedbackCodecLayoutMatchesSpec() {
        val b = FastFeedbackCodec.encode(
            lossPermille = 45, intervalLost = 12, intervalRecv = 255,
            jitterScaled = 23, trendDelayMs = -7, decodeMsAvg = 8, bufferFrames = 2,
        )
        assertEquals(18, b.size)
        val expected = Crypto.fromHex("2d000c000000ff0000001700f9ff08000200")
        assertArrayEquals(expected, b)
        val d = FastFeedbackCodec.decode(b)!!
        assertEquals(45, d.lossPermille)
        assertEquals(12, d.intervalLost)
        assertEquals(255, d.intervalRecv)
        assertEquals(23, d.jitterScaled)
        assertEquals(-7, d.trendDelayMs)
        assertEquals(8, d.decodeMsAvg)
        assertEquals(2, d.bufferFrames)
    }
}
