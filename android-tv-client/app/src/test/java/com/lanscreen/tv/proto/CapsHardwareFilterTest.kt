package com.lanscreen.tv.proto

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * A2：TV 能力位按硬件解码器过滤 —— 纯逻辑（tvCaps 组合式）JVM 单测。
 *
 * 被测生产路径：ControlClient.caps（ControlClient.kt:95-107）
 *   tvCaps(h265 = hwH265Supported(), h264 = hwH264Supported(), gamepad = true,
 *          wideRes = hwH265Supported(), lowLatency = true, mouse = true)
 * 本测试按同一组合式调用 tvCaps，断言"软解传入 false 时 H265_DEC 不通告"（A2 验收点）
 * 与"输入位/低延迟位不因解码能力缺失而丢失"（A2 回归约束：仅探测来源改硬解，其余语义不变）。
 *
 * 不覆盖（notCovered）：
 * - VideoDecoder.probeHardwareDecoder / isHardwareStatic 的 MediaCodecList 硬件枚举
 *   （依赖 Android MediaCodec 运行时，无法在 JVM 单测运行）；
 * - hwH264Supported()/hwH265Supported() 的真实探测结果（同上）。
 */
class CapsHardwareFilterTest {

    /**
     * ControlClient.caps 的组合式镜像（生产代码改动组合参数时须同步本处；
     * 参数来自硬解探测，本测试用场景值代入验证能力位计算）。
     */
    private fun capsAsAdvertised(hwH265: Boolean, hwH264: Boolean): Long =
        tvCaps(h265 = hwH265, h264 = hwH264, gamepad = true, wideRes = hwH265, lowLatency = true, mouse = true)

    // ---- 软 HEVC 存在（硬解无）→ 不得通告 H265_DEC（A2 验收点：旧 hasDecoder 误通告的回归）----
    @Test
    fun softHevcDoesNotAdvertiseH265() {
        val caps = capsAsAdvertised(hwH265 = false, hwH264 = true)
        assertTrue(caps and Protocol.CAP_H264_DEC != 0L)
        assertFalse(caps and Protocol.CAP_H265_DEC != 0L)
        // 回归约束：输入类能力位不丢失（旧实现恒 true 的 gamepad/mouse/lowLatency 保持恒通告）
        assertTrue(caps and Protocol.CAP_INPUT_GAMEPAD != 0L)
        assertTrue(caps and Protocol.CAP_MOUSE_MODE != 0L)
        assertTrue(caps and Protocol.CAP_LOW_LATENCY_DEC != 0L)
        // wideRes 跟随 HEVC 硬解（与生产组合式一致）
        assertFalse(caps and Protocol.CAP_RES_1440P != 0L)
    }

    // ---- 两类硬解都存在：全部照常通告 ----
    @Test
    fun bothHardwareDecodersAdvertiseFullCaps() {
        val caps = capsAsAdvertised(hwH265 = true, hwH264 = true)
        assertTrue(caps and Protocol.CAP_H264_DEC != 0L)
        assertTrue(caps and Protocol.CAP_H265_DEC != 0L)
        assertTrue(caps and Protocol.CAP_RES_1440P != 0L)
        assertTrue(caps and Protocol.CAP_LOW_LATENCY_DEC != 0L)
        assertTrue(caps and Protocol.CAP_INPUT_GAMEPAD != 0L)
        assertTrue(caps and Protocol.CAP_MOUSE_MODE != 0L)
    }

    // ---- 只有 HEVC 硬解 ----
    @Test
    fun hevcOnlyDoesNotAdvertiseH264() {
        val caps = capsAsAdvertised(hwH265 = true, hwH264 = false)
        assertTrue(caps and Protocol.CAP_H265_DEC != 0L)
        assertFalse(caps and Protocol.CAP_H264_DEC != 0L)
        assertTrue(caps and Protocol.CAP_RES_1440P != 0L)
        // 输入位仍恒通告（A2 回归约束）
        assertTrue(caps and Protocol.CAP_INPUT_GAMEPAD != 0L)
        assertTrue(caps and Protocol.CAP_MOUSE_MODE != 0L)
    }

    // ---- 都没有硬解：只通告非解码类能力位（输入/低延迟语义与旧实现一致恒通告）----
    @Test
    fun noHardwareDecoderAdvertisesOnlyNonDecodeCaps() {
        val caps = capsAsAdvertised(hwH265 = false, hwH264 = false)
        assertEquals(0L, caps and Protocol.CAP_H264_DEC)
        assertEquals(0L, caps and Protocol.CAP_H265_DEC)
        assertEquals(0L, caps and Protocol.CAP_RES_1440P)
        assertTrue(caps and Protocol.CAP_INPUT_GAMEPAD != 0L)
        assertTrue(caps and Protocol.CAP_MOUSE_MODE != 0L)
        assertTrue(caps and Protocol.CAP_LOW_LATENCY_DEC != 0L)
    }
}
