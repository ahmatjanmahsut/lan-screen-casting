package com.lanscreen.tv.media

import com.lanscreen.tv.proto.Protocol
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 关键帧缺片请求（黑屏根治）单元测试：
 * - KeyframeRequestGate：同一帧最多 2 次 / 间隔 100ms / TTL 后视为新事件 / reset 清空
 * - FrameAssembler：缺片关键帧超时回调 onKeyframeFrameTimeout（仅关键帧）
 */
class KeyframeRequestGateTest {

    private fun gate() = KeyframeRequestGate(
        maxAttempts = StreamReceiver.KEYFRAME_REQUEST_MAX_ATTEMPTS,
        retryIntervalMs = StreamReceiver.KEYFRAME_REQUEST_RETRY_MS,
        ttlMs = StreamReceiver.KEYFRAME_REQUEST_TTL_MS,
    )

    // ---- KeyframeRequestGate ----

    @Test
    fun firstAcquireGranted() {
        val g = gate()
        assertEquals(1, g.acquire(frameId = 0, nowMs = 1000))
    }

    @Test
    fun sameFrameMaxTwoAttempts() {
        val g = gate()
        assertEquals(1, g.acquire(frameId = 7, nowMs = 1000))
        // 间隔不足 100ms：拒绝
        assertEquals(0, g.acquire(frameId = 7, nowMs = 1050))
        // 满 100ms：第 2 次
        assertEquals(2, g.acquire(frameId = 7, nowMs = 1100))
        // 已用完 2 次配额：即使间隔足够也不再放行（TTL 之后的"新事件"行为由下个用例覆盖）
        assertEquals(0, g.acquire(frameId = 7, nowMs = 1300))
        assertEquals(0, g.acquire(frameId = 7, nowMs = 1500))
    }

    @Test
    fun differentFramesIndependentQuota() {
        val g = gate()
        assertEquals(1, g.acquire(frameId = 1, nowMs = 1000))
        assertEquals(1, g.acquire(frameId = 2, nowMs = 1000))
        assertEquals(2, g.acquire(frameId = 1, nowMs = 1100))
        assertEquals(2, g.acquire(frameId = 2, nowMs = 1100))
    }

    @Test
    fun entryExpiringPastTtlCountsAsNew() {
        val g = gate()
        assertEquals(1, g.acquire(frameId = 9, nowMs = 1000))
        assertEquals(2, g.acquire(frameId = 9, nowMs = 1100))
        assertEquals(0, g.acquire(frameId = 9, nowMs = 1200))
        // 距上次请求 > TTL(1000ms)：旧记录过期，视为新事件重新计数
        assertEquals(1, g.acquire(frameId = 9, nowMs = 3000))
    }

    @Test
    fun sweepExpiredRemovesStaleEntriesOnly() {
        val g = gate()
        assertEquals(1, g.acquire(frameId = 1, nowMs = 1000))
        assertEquals(1, g.acquire(frameId = 2, nowMs = 2500))
        g.sweepExpired(nowMs = 2100)   // frameId=1 上次 1000ms，已超 TTL
        assertEquals(1, g.acquire(frameId = 1, nowMs = 2100))   // 新事件
        assertEquals(0, g.acquire(frameId = 2, nowMs = 2550))   // 间隔不足，记录仍在
        assertEquals(2, g.acquire(frameId = 2, nowMs = 2600))
    }

    @Test
    fun resetClearsAllEntries() {
        val g = gate()
        assertEquals(1, g.acquire(frameId = 5, nowMs = 1000))
        assertEquals(2, g.acquire(frameId = 5, nowMs = 1100))
        g.reset()
        assertEquals(1, g.acquire(frameId = 5, nowMs = 1150))
    }

    // ---- FrameAssembler 关键帧缺片回调 ----

    private class RecordingCallback : FrameAssembler.Callback {
        val timeouts = mutableListOf<Int>()
        val keyframeTimeouts = mutableListOf<Int>()
        var keyframeFragCount = -1
        val completes = mutableListOf<Int>()

        override fun onFrameComplete(frameId: Int, data: ByteArray, keyframe: Boolean, config: Boolean, sendTsUs: Long) {
            completes.add(frameId)
        }
        override fun onFrameTimeout(frameId: Int, fragCount: Int, missingFrags: IntArray) {
            timeouts.add(frameId)
        }
        override fun onKeyframeFrameTimeout(frameId: Int, fragCount: Int, missingFrags: IntArray) {
            keyframeTimeouts.add(frameId)
            keyframeFragCount = fragCount
        }
        override fun onDuplicateFragment() {}
    }

    /** offer 一片（未带 MARKER 的普通视频分片） */
    private fun offerFragment(
        asm: FrameAssembler, frameId: Int, fragIndex: Int, fragCount: Int, keyframe: Boolean,
    ) {
        asm.offer(frameId, fragIndex, fragCount, ByteArray(8), keyframe, config = false, marker = false, sendTsUs = 0)
    }

    @Test
    fun keyframeTimeoutFiresKeyframeCallbackWithFragCount() {
        val cb = RecordingCallback()
        val asm = FrameAssembler(8, cb)
        offerFragment(asm, frameId = 0, fragIndex = 0, fragCount = 3, keyframe = true)
        // 只到 1/3 片：等超时（基准 60ms）后 checkTimeouts
        Thread.sleep(90)
        asm.checkTimeouts()
        assertEquals(listOf(0), cb.timeouts)
        assertEquals(listOf(0), cb.keyframeTimeouts)
        assertEquals(3, cb.keyframeFragCount)
    }

    @Test
    fun nonKeyframeTimeoutDoesNotFireKeyframeCallback() {
        val cb = RecordingCallback()
        val asm = FrameAssembler(8, cb)
        offerFragment(asm, frameId = 1, fragIndex = 0, fragCount = 3, keyframe = false)
        Thread.sleep(90)
        asm.checkTimeouts()
        assertEquals(listOf(1), cb.timeouts)
        assertTrue(cb.keyframeTimeouts.isEmpty())
    }

    @Test
    fun completeKeyframeDoesNotFireTimeout() {
        val cb = RecordingCallback()
        val asm = FrameAssembler(8, cb)
        for (i in 0 until 3) offerFragment(asm, frameId = 2, fragIndex = i, fragCount = 3, keyframe = true)
        Thread.sleep(90)
        asm.checkTimeouts()
        assertEquals(listOf(2), cb.completes)
        assertTrue(cb.timeouts.isEmpty())
        assertTrue(cb.keyframeTimeouts.isEmpty())
    }

    @Test
    fun windowEvictionOfOldKeyframeFiresKeyframeCallback() {
        val cb = RecordingCallback()
        val asm = FrameAssembler(8, cb)
        // 64 个**未完成**关键帧占满窗口（完整帧会立即从 pending 移除，占不住窗口）；
        // 第 65 个未完成帧把最老的 frameId=0 挤出去（缺片丢帧策略）
        for (f in 0 until 64) offerFragment(asm, frameId = f, fragIndex = 0, fragCount = 4, keyframe = true)
        offerFragment(asm, frameId = 64, fragIndex = 0, fragCount = 4, keyframe = false)
        assertEquals(listOf(0), cb.timeouts)
        assertEquals(listOf(0), cb.keyframeTimeouts)
    }

    // ---- 端到端：StreamReceiver 缺片 → onKeyframeMissing（限流在 receiver 内）----

    @Test
    fun streamReceiverRequestsIdrOnKeyframeFrameTimeout() {
        val r = StreamReceiver(preferredVideoPort = Protocol.PORT_VIDEO)
        val missing = mutableListOf<Int>()
        r.listener = object : StreamReceiver.Listener {
            override fun onVideoFrame(frameId: Int, data: ByteArray, keyframe: Boolean, sendTsUs: Long) {}
            override fun onVideoConfig(configData: ByteArray, payloadType: Int) {}
            override fun onAudioFrame(frameId: Int, data: ByteArray) {}
            override fun onVideoFrameLost(frameId: Int, fragCount: Int, missingFrags: IntArray) {}
            override fun onKeyframeMissing(frameId: Int, missingCount: Int) { missing.add(frameId) }
            override fun onStats(stats: StreamReceiver.Stats) {}
        }
        val frags = IntArray(100) { it }
        r.onKeyframeMissingTimeoutForTest(frameId = 42, missingFrags = frags, nowMs = 1000)  // 第 1 次
        r.onKeyframeMissingTimeoutForTest(frameId = 42, missingFrags = frags, nowMs = 1050)  // <100ms：拒绝
        r.onKeyframeMissingTimeoutForTest(frameId = 42, missingFrags = frags, nowMs = 1100)  // 第 2 次
        r.onKeyframeMissingTimeoutForTest(frameId = 42, missingFrags = frags, nowMs = 1300)  // 配额用尽
        assertEquals(listOf(42, 42), missing)
        // applySession 是新 epoch：节流记录清空，同帧可再次请求
        r.applySession(0x12345678, testSessionKeys())
        r.onKeyframeMissingTimeoutForTest(frameId = 42, missingFrags = frags, nowMs = 1400)
        assertEquals(listOf(42, 42, 42), missing)
        r.stop()
    }

    private fun testSessionKeys() = com.lanscreen.tv.proto.SessionKeys(
        ctrlKeyC2S = ByteArray(32), ctrlKeyS2C = ByteArray(32),
        videoKey = ByteArray(32), audioKey = ByteArray(32),
        ctrlSaltC2S = ByteArray(4), ctrlSaltS2C = ByteArray(4),
        videoSalt = ByteArray(4), audioSalt = ByteArray(4),
    )
}
