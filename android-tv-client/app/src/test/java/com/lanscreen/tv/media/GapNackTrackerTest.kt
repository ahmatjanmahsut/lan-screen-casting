package com.lanscreen.tv.media

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 包级空洞 NACK（GapNackTracker）单元测试。
 *
 * 场景建模：发送端按分片顺序单调分配 packetSeq，一帧的分片在序号上连续。
 * 帧 F 占 seq 10..12（fragCount=3），帧 F+1 占 13..15，依此类推。
 */
class GapNackTrackerTest {

    private fun tracker() = GapNackTracker(
        maxWindow = 512, firstDelayMs = 5, maxRetries = 4,
    )

    /** 把一批 (seq, frameId, fragIndex, fragCount) 依次喂进去，返回期间产生的全部 NACK */
    private fun feed(
        t: GapNackTracker, packets: List<IntArray>, startMs: Long = 1000, pollEveryMs: Long = 10,
    ): List<GapNackTracker.NackRequest> {
        val out = ArrayList<GapNackTracker.NackRequest>()
        var now = startMs
        for (p in packets) {
            out += t.onPacket(p[0], p[1], p[2], p[3], now)
            now += pollEveryMs
            out += t.poll(now)
        }
        return out
    }

    private fun pkt(seq: Int, frameId: Int, fragIndex: Int, fragCount: Int) =
        intArrayOf(seq, frameId, fragIndex, fragCount)

    @Test
    fun sequentialPacketsProduceNoNack() {
        val t = tracker()
        val frames = (0 until 10).flatMap { f ->
            (0 until 3).map { i -> pkt(10 + f * 3 + i, f, i, 3) }
        }
        val nacks = feed(t, frames)
        assertTrue("连续包不应产生 NACK: $nacks", nacks.isEmpty())
        assertEquals(0, t.pendingHoles())
    }

    @Test
    fun singleHoleInFrameIsNackedAfterFirstDelay() {
        val t = tracker()
        // 帧 0：seq 10,11,12 —— 丢 11
        val nacks = feed(t, listOf(pkt(10, 0, 0, 3), pkt(12, 0, 2, 3)), pollEveryMs = 10)
        assertEquals(1, nacks.size)
        assertEquals(0, nacks[0].frameId)
        assertEquals(3, nacks[0].fragCount)
        assertTrue(nacks[0].missingFrags.contentEquals(intArrayOf(1)))
    }

    @Test
    fun holeBeforeFirstDelayIsNotSentImmediately() {
        val t = tracker()
        t.onPacket(10, 0, 0, 3, nowMs = 1000)
        // 缺口刚发现（now=1000），首轮要等到 +5ms
        val immediate = t.onPacket(12, 0, 2, 3, nowMs = 1000)
        assertTrue(immediate.isEmpty())
        assertEquals(1, t.pendingHoles())
        assertEquals(1, t.poll(1005).size)
    }

    @Test
    fun holeAcrossFrameBoundarySplitsPerFrame() {
        val t = tracker()
        // 帧 0：10..12，帧 1：13..15；丢 11,12,13，收到 10 后直接收 14
        val nacks = feed(t, listOf(pkt(10, 0, 0, 3), pkt(14, 1, 1, 3)), pollEveryMs = 10)
        assertEquals(2, nacks.size)
        val f0 = nacks.first { it.frameId == 0 }
        val f1 = nacks.first { it.frameId == 1 }
        assertTrue("帧0 应缺 1,2：${f0.missingFrags.toList()}", f0.missingFrags.contentEquals(intArrayOf(1, 2)))
        assertTrue("帧1 应缺 0：${f1.missingFrags.toList()}", f1.missingFrags.contentEquals(intArrayOf(0)))
    }

    @Test
    fun retransmitCancelsPendingHole() {
        val t = tracker()
        t.onPacket(10, 0, 0, 3, nowMs = 1000)
        t.onPacket(12, 0, 2, 3, nowMs = 1000)   // 发现缺 11
        assertEquals(1, t.pendingHoles())
        t.onPacket(11, 0, 1, 3, nowMs = 1003)   // 重传到了
        assertEquals(0, t.pendingHoles())
        assertTrue(t.poll(1010).isEmpty())
    }

    @Test
    fun retryBackoffThenGiveUp() {
        val t = tracker()
        // 动态 TTL 上限 120ms：用 rtt=30/帧间隔=30 触发上限，覆盖完整 4 次退避 15/30/60/100
        t.updateTiming(30, 30)
        assertEquals(120L, t.effectiveTtlMs())
        t.onPacket(10, 0, 0, 3, nowMs = 1000)
        t.onPacket(12, 0, 2, 3, nowMs = 1000)

        val sent = ArrayList<Long>()
        // 5 / 20 / 50 / 110ms 各一次（5ms 首延迟 + 15/30/60 退避），共 4 次后放弃
        for (at in longArrayOf(1005, 1020, 1050, 1110, 1250)) {
            if (t.poll(at).isNotEmpty()) sent.add(at)
        }
        assertEquals(listOf(1005L, 1020L, 1050L, 1110L), sent)
        assertEquals(0, t.pendingHoles())
    }

    @Test
    fun cancelHoleRemovesOnlyThatHole() {
        val t = tracker()
        // 帧 0：seq 10..14，丢 11 和 13
        t.onPacket(10, 0, 0, 5, nowMs = 1000)
        t.onPacket(12, 0, 2, 5, nowMs = 1000)
        t.onPacket(14, 0, 4, 5, nowMs = 1000)
        assertEquals(2, t.pendingHoles())
        t.cancelHole(11)   // 例如 FEC 恢复出第 1 片
        assertEquals(1, t.pendingHoles())
        val nacks = t.poll(1005)
        assertEquals(1, nacks.size)
        assertTrue(nacks[0].missingFrags.contentEquals(intArrayOf(3)))
        t.cancelHole(999) // 不存在的 seq 无副作用
        assertEquals(1, t.pendingHoles())
    }

    @Test
    fun dynamicTtlFromRttAndFrameIntervalExpiresHole() {
        val t = tracker()
        // rtt=5, frameInterval=10 → ttl = 10 + 30 = 40ms < 旧固定 400ms
        t.updateTiming(5, 10)
        assertEquals(40L, t.effectiveTtlMs())
        t.onPacket(10, 0, 0, 3, nowMs = 1000)
        t.onPacket(12, 0, 2, 3, nowMs = 1000)   // 发现缺 11，expire=1040
        // 首个 NACK 在 1005 发出
        assertEquals(1, t.poll(1005).size)
        // 超过 expire 后空洞被清理，不再为死帧重传
        assertTrue(t.poll(1041).isEmpty())
        assertEquals(0, t.pendingHoles())
        // 增大 rtt 后 TTL 夹在 120ms
        t.updateTiming(100, 100)
        assertEquals(120L, t.effectiveTtlMs())
        val t2 = tracker()
        t2.updateTiming(100, 100)
        t2.onPacket(10, 0, 0, 3, nowMs = 2000)
        t2.onPacket(12, 0, 2, 3, nowMs = 2000)   // expire=2120
        assertEquals(1, t2.poll(2005).size)
        assertEquals(1, t2.pendingHoles())
        // 2119ms 仍在 TTL 内（可重发）；超过 120ms 后清理
        assertEquals(1, t2.poll(2119).size)
        assertTrue(t2.poll(2121).isEmpty())
        assertEquals(0, t2.pendingHoles())
    }

    @Test
    fun largeSeqJumpIsResyncNotNackStorm() {
        val t = tracker()
        t.onPacket(10, 0, 0, 3, nowMs = 1000)
        val res = t.onPacket(10 + 600, 200, 0, 3, nowMs = 1010)   // 跳变 599 > maxWindow
        assertTrue("断流跳变不应生成 NACK: $res", res.isEmpty())
        assertTrue(t.lastResync)
        assertEquals(0, t.pendingHoles())
    }

    @Test
    fun olderSeqDoesNotMoveCursorOrCreateHoles() {
        val t = tracker()
        t.onPacket(20, 0, 0, 3, nowMs = 1000)
        t.onPacket(19, 0, 2, 3, nowMs = 1001)   // 乱序旧包
        assertEquals(0, t.pendingHoles())
        // 游标仍停在 20：下一个 21 连续，无 NACK
        assertTrue(t.onPacket(21, 1, 0, 3, nowMs = 1010).isEmpty())
    }

    @Test
    fun resetClearsHolesAndCursor() {
        val t = tracker()
        t.onPacket(10, 0, 0, 3, nowMs = 1000)
        t.onPacket(12, 0, 2, 3, nowMs = 1000)
        assertEquals(1, t.pendingHoles())
        t.reset()
        assertEquals(0, t.pendingHoles())
        // reset 后第一个包重新建立基线，不按旧序号推断
        assertTrue(t.onPacket(100, 5, 0, 3, nowMs = 1100).isEmpty())
    }

    @Test
    fun multipleHolesInSameFrameAreAllRequested() {
        val t = tracker()
        // 帧 0：10..14（5 片），丢 11 和 13（中间收到 12、14 → 两个独立空洞）
        val nacks = feed(t, listOf(pkt(10, 0, 0, 5), pkt(12, 0, 2, 5), pkt(14, 0, 4, 5)), pollEveryMs = 10)
        val missing = nacks.filter { it.frameId == 0 }.flatMap { it.missingFrags.toList() }.toSortedSet()
        assertEquals(setOf(1, 3), missing)
        assertTrue("同一帧的 NACK 只应针对该帧", nacks.all { it.frameId == 0 && it.fragCount == 5 })
    }
}
