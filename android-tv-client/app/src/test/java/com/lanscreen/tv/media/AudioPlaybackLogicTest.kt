package com.lanscreen.tv.media

import com.lanscreen.tv.proto.Protocol
import com.lanscreen.tv.proto.tvCaps
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 音频播放纯逻辑单测：AudioJitterBuffer（收到即播重排窗口）+ TV 能力位 CAP_AUDIO_OPUS。
 *
 * 不覆盖（notCovered）：AudioPlayer 的 MediaCodec/AudioTrack 真实解码播放（依赖 Android 运行时，
 * 需真机/模拟器验证）；Opus 解码器探测 probeOpusDecoder（依赖 MediaCodecList）。
 */
class AudioPlaybackLogicTest {

    @Test
    fun firstFrameReleasedImmediately() {
        val b = AudioJitterBuffer()
        assertTrue(b.push(10, byteArrayOf(1), 1000))
        val f = b.poll(1000)
        assertNotNull(f)
        assertEquals(10, f!!.frameId)
        assertEquals(0, b.size())
    }

    @Test
    fun reorderWithinWaitWindow() {
        val b = AudioJitterBuffer(maxWaitMs = 20)
        assertTrue(b.push(1, byteArrayOf(1), 0))
        assertEquals(1, b.poll(0)!!.frameId)

        assertTrue(b.push(3, byteArrayOf(3), 1000))
        assertNull("等待可能乱序的前驱 2（20ms 内）", b.poll(1005))
        assertTrue(b.push(2, byteArrayOf(2), 1010))
        assertEquals(2, b.poll(1010)!!.frameId)
        assertEquals(3, b.poll(1010)!!.frameId)
    }

    @Test
    fun duplicateAndLateFramesDropped() {
        val b = AudioJitterBuffer()
        b.push(5, byteArrayOf(1), 0)
        b.poll(0)
        assertFalse("重复帧拒绝", b.push(5, byteArrayOf(1), 1))
        assertFalse("迟到帧拒绝", b.push(4, byteArrayOf(1), 2))
        assertTrue("后续帧正常接受", b.push(6, byteArrayOf(1), 3))
    }

    @Test
    fun gapReleasedAfterWaitTimeout() {
        val b = AudioJitterBuffer(maxWaitMs = 20)
        b.push(1, byteArrayOf(1), 0)
        b.poll(0)
        b.push(3, byteArrayOf(3), 100)
        assertNull(b.poll(110))
        assertEquals(3, b.poll(121)!!.frameId)
    }

    @Test
    fun overflowDropsOldest() {
        val b = AudioJitterBuffer(maxFrames = 2)
        assertTrue(b.push(1, byteArrayOf(1), 0))
        assertTrue(b.push(2, byteArrayOf(2), 0))
        assertTrue(b.push(3, byteArrayOf(3), 0))  // 上限 2 → 丢 1
        assertEquals(2, b.poll(0)!!.frameId)
        assertEquals(3, b.poll(0)!!.frameId)
    }

    @Test
    fun clearResetsSequenceState() {
        val b = AudioJitterBuffer()
        b.push(100, byteArrayOf(1), 0)
        b.poll(0)
        assertFalse(b.push(100, byteArrayOf(1), 1))
        b.clear()
        assertTrue("clear 后同 frameId 可重新接受（新会话）", b.push(100, byteArrayOf(1), 2))
        assertEquals(100, b.poll(2)!!.frameId)
    }

    @Test
    fun tvCapsAdvertisesAudioOpusOnlyWhenDecoderAvailable() {
        val withAudio = tvCaps(
            h265 = false, h264 = true, gamepad = true, wideRes = false, lowLatency = true,
            mouse = true, audio = true,
        )
        assertTrue(withAudio and Protocol.CAP_AUDIO_OPUS != 0L)
        val withoutAudio = tvCaps(
            h265 = false, h264 = true, gamepad = true, wideRes = false, lowLatency = true,
            mouse = true,
        )
        assertEquals(0L, withoutAudio and Protocol.CAP_AUDIO_OPUS)
    }
}
