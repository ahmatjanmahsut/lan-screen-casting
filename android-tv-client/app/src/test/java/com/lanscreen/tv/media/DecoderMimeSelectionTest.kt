package com.lanscreen.tv.media

import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * C1(b)/A2：解码 mime 与硬解名单的纯逻辑单测。
 *
 * 被测生产路径：
 * - [VideoDecoder.isLikelyHardwareCodecName] —— configure()/hardwareDecoders() 选硬解候选的
 *   唯一名单过滤（API < 29 经 isHardwareStatic 调用；是"HEVC 严格 mime、无硬解即报错"
 *   能否成立的基础）。
 *
 * 不覆盖（notCovered）：configure() 本体（MediaCodec/MediaFormat 依赖 Android 运行时，
 * 无法在 JVM 单测运行）；configure 的"严格按流编码选 mime、无硬解报错"行为须真机验证。
 */
class DecoderMimeSelectionTest {

    // ---- AOSP 软解两族全排除（A2 复核修复：c2.android.hevc.decoder 不含 "sw" 也必须排除）----

    @Test
    fun aospC2DecoderExcluded() {
        // API 28 AOSP 软 HEVC（旧实现漏排除的成员：名字里没有 "sw"）
        assertFalse(VideoDecoder.isLikelyHardwareCodecName("c2.android.hevc.decoder"))
        assertFalse(VideoDecoder.isLikelyHardwareCodecName("c2.android.hevc.encoder"))
        assertFalse(VideoDecoder.isLikelyHardwareCodecName("c2.android.avc.decoder"))
        assertFalse(VideoDecoder.isLikelyHardwareCodecName("c2.android.software.avc.decoder"))
        assertFalse(VideoDecoder.isLikelyHardwareCodecName("c2.android.aac.decoder"))
    }

    @Test
    fun legacyOmxGoogleDecoderExcluded() {
        assertFalse(VideoDecoder.isLikelyHardwareCodecName("OMX.google.h264.decoder"))
        assertFalse(VideoDecoder.isLikelyHardwareCodecName("OMX.google.hevc.decoder"))
    }

    // ---- 第三方硬件解码器保留（TV 真实设备上的厂商解码器名）----

    @Test
    fun vendorHardwareDecodersKept() {
        assertTrue(VideoDecoder.isLikelyHardwareCodecName("OMX.qcom.video.decoder.hevc"))
        assertTrue(VideoDecoder.isLikelyHardwareCodecName("OMX.MTK.VIDEO.DECODER.HEVC"))
        assertTrue(VideoDecoder.isLikelyHardwareCodecName("OMX.Exynos.HEVC.Decoder"))
        assertTrue(VideoDecoder.isLikelyHardwareCodecName("OMX.amlogic.hevc.decoder.awesome"))
        assertTrue(VideoDecoder.isLikelyHardwareCodecName("c2.mtk.hevc.decoder"))
        assertTrue(VideoDecoder.isLikelyHardwareCodecName("c2.qti.avc.decoder"))
        assertTrue(VideoDecoder.isLikelyHardwareCodecName("c2.intel.hevc.decoder"))
        assertTrue(VideoDecoder.isLikelyHardwareCodecName("OMX.hisi.video.decoder.hevc"))
    }

    // ---- 前缀匹配语义：不误伤非 android/google 命名空间 ----

    @Test
    fun prefixDoesNotOvermatch() {
        // "c2.androidsomething" 不是 AOSP 命名空间（前缀必须带 .）
        assertTrue(VideoDecoder.isLikelyHardwareCodecName("c2.androidlike.vendor.decoder"))
        // google 厂商自有 OMX 名（非 OMX.google.* 软解族）
        assertTrue(VideoDecoder.isLikelyHardwareCodecName("OMX.googlevendor.hw.decoder"))
    }

    // ---- C1(b) 协议 payload 常量（防止常量漂移导致 mime 判定错乱）----
    @Test
    fun payloadConstantsMatchProtocol() {
        com.lanscreen.tv.proto.Protocol.let {
            org.junit.Assert.assertEquals(1, com.lanscreen.tv.proto.Protocol.PAYLOAD_H264)
            org.junit.Assert.assertEquals(2, com.lanscreen.tv.proto.Protocol.PAYLOAD_H265)
        }
    }
}
