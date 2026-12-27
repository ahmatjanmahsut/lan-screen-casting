package com.lanscreen.tv.media

import com.lanscreen.tv.proto.Codec
import com.lanscreen.tv.proto.Protocol
import com.lanscreen.tv.proto.tvCaps
import com.lanscreen.tv.settings.QualityPresets
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 4K 投屏能力链路的纯逻辑回归：
 * - DisplayCaps.pickBestMode：最高显示模式选择（像素优先，其次刷新率）。
 * - tvCaps：RES_2160P / UHD_60 能力位。
 * - QualityPresets：原画 4K 档位、按能力选默认、自定义钳制扩到 4K。
 * - FrameAssembler：超大 fragCount 闸门（与 PC kMaxFragIndex=8192 一致）。
 */
class UhdCapsAndPresetsTest {

    @Test
    fun pickBestModePrefersPixelsThenHz() {
        val modes = listOf(
            DisplayCaps.Mode(1920, 1080, 60),
            DisplayCaps.Mode(3840, 2160, 30),
            DisplayCaps.Mode(3840, 2160, 60),
            DisplayCaps.Mode(1280, 720, 120),
        )
        assertEquals(DisplayCaps.Mode(3840, 2160, 60), DisplayCaps.pickBestMode(modes))
    }

    @Test
    fun pickBestModeFiltersDegenerateAndEmpty() {
        assertNull(DisplayCaps.pickBestMode(emptyList()))
        assertNull(DisplayCaps.pickBestMode(listOf(DisplayCaps.Mode(0, 0, 0))))
        assertEquals(DisplayCaps.Mode(1920, 1080, 60),
            DisplayCaps.pickBestMode(listOf(DisplayCaps.Mode(8, 8, 60), DisplayCaps.Mode(1920, 1080, 60))))
    }

    @Test
    fun tvCapsUhdBits() {
        val base = tvCaps(h265 = true, h264 = true, gamepad = true, wideRes = true,
            lowLatency = true, mouse = true)
        assertEquals(0L, base and Protocol.CAP_RES_2160P)
        assertEquals(0L, base and Protocol.CAP_UHD_60)
        val uhd = tvCaps(h265 = true, h264 = true, gamepad = true, wideRes = true,
            lowLatency = true, mouse = true, uhd = true, uhd60 = true)
        assertTrue(uhd and Protocol.CAP_RES_2160P != 0L)
        assertTrue(uhd and Protocol.CAP_UHD_60 != 0L)
        // 位值与 Windows proto::caps 对齐
        assertEquals(1L shl 9, Protocol.CAP_RES_2160P)
        assertEquals(1L shl 12, Protocol.CAP_UHD_60)
    }

    @Test
    fun uhdPresetsExistWithExpectedConfig() {
        val p60 = QualityPresets.ALL.first { it.id == "uhd4k60" }
        assertEquals(3840, p60.config.width)
        assertEquals(2160, p60.config.height)
        assertEquals(60, p60.config.fps)
        assertEquals(50000, p60.config.bitrateKbps)
        assertEquals(Codec.AUTO, p60.config.codec)
        val p30 = QualityPresets.ALL.first { it.id == "uhd4k30" }
        assertEquals(30, p30.config.fps)
        assertEquals(30000, p30.config.bitrateKbps)
    }

    @Test
    fun defaultPresetByCapability() {
        assertEquals("uhd4k60", QualityPresets.defaultPreset(true, uhd60 = true, uhd30 = true).id)
        assertEquals("uhd4k30", QualityPresets.defaultPreset(true, uhd60 = false, uhd30 = true).id)
        assertEquals("hd", QualityPresets.defaultPreset(true).id)
        assertEquals("balanced", QualityPresets.defaultPreset(false).id)
        // 4K 能力但无 HEVC：仍按硬解能力给 4K（codec AUTO 由 PC 协商回填 H264）
        assertEquals("uhd4k60", QualityPresets.defaultPreset(false, uhd60 = true, uhd30 = true).id)
    }

    @Test
    fun clampCustomAllows4k() {
        val c = QualityPresets.clampCustom(Codec.AUTO, 3840, 2160, 60, 50000)
        assertEquals(3840, c.width)
        assertEquals(2160, c.height)
        assertEquals(60, c.fps)
        assertEquals(50000, c.bitrateKbps)
        // 超界仍钳制
        val over = QualityPresets.clampCustom(Codec.AUTO, 7680, 4320, 120, 99999)
        assertEquals(3840, over.width)
        assertEquals(2160, over.height)
        assertEquals(60, over.fps)
        assertEquals(50000, over.bitrateKbps)
    }

    private class Recorder : FrameAssembler.Callback {
        val completed = ArrayList<Int>()
        override fun onFrameComplete(frameId: Int, data: ByteArray, keyframe: Boolean,
                                     config: Boolean, sendTsUs: Long) {
            completed += frameId
        }
        override fun onFrameTimeout(frameId: Int, fragCount: Int, missingFrags: IntArray) {}
        override fun onDuplicateFragment() {}
    }

    @Test
    fun assemblerRejectsOversizedFragCount() {
        val rec = Recorder()
        val assembler = FrameAssembler(1160, rec)
        // fragCount > 8192：畸形帧，全部分片 offered 也不组帧（防 OOM）
        for (i in 0 until 8193) {
            assembler.offer(1, i, 8193, byteArrayOf(1), keyframe = true, config = false,
                marker = i == 8192, sendTsUs = 0)
        }
        assertTrue(rec.completed.isEmpty())
        // 正常 4K 尺寸帧（1800 片）仍可组帧
        val fragCount = 1800
        for (i in 0 until fragCount) {
            assembler.offer(2, i, fragCount, byteArrayOf(2), keyframe = true, config = false,
                marker = i == fragCount - 1, sendTsUs = 0)
        }
        assertEquals(listOf(2), rec.completed)
    }
}