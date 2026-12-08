package com.lanscreen.tv.settings

import com.lanscreen.tv.proto.Codec
import com.lanscreen.tv.proto.StreamConfig

/**
 * 画质档位（协议 §16）：
 * 流畅 720p30/4M H.264；均衡 1080p30/8M H.265；高清 1080p60/16M H.265；
 * 超清 1440p60/25M H.265；自定义 640x360–2560x1440 / 24-60fps / 1-50Mbps。
 */
object QualityPresets {

    data class Preset(
        val id: String,
        val title: String,
        val config: StreamConfig,
        val requiresH265: Boolean,
    )

    val FLUENT = Preset("fluent", "流畅 720p30", StreamConfig(
        codec = Codec.H264, width = 1280, height = 720, fps = 30, bitrateKbps = 4000, gopMs = 2000), false)

    val BALANCED = Preset("balanced", "均衡 1080p30", StreamConfig(
        codec = Codec.AUTO, width = 1920, height = 1080, fps = 30, bitrateKbps = 8000, gopMs = 2000), false)

    val HD = Preset("hd", "高清 1080p60", StreamConfig(
        codec = Codec.AUTO, width = 1920, height = 1080, fps = 60, bitrateKbps = 16000, gopMs = 2000), false)

    val UHD = Preset("uhd", "超清 1440p60", StreamConfig(
        codec = Codec.AUTO, width = 2560, height = 1440, fps = 60, bitrateKbps = 25000, gopMs = 2000), true)

    val ALL = listOf(FLUENT, BALANCED, HD, UHD)

    /** 自定义配置上限校验（协议 §16 自定义范围） */
    fun clampCustom(codec: Codec, w: Int, h: Int, fps: Int, kbps: Int): StreamConfig {
        return StreamConfig(
            codec = codec,
            width = w.coerceIn(640, 2560),
            height = h.coerceIn(360, 1440),
            fps = fps.coerceIn(24, 60),
            bitrateKbps = kbps.coerceIn(1000, 50_000),
            gopMs = 2000,
        )
    }

    /** 按 TV 能力选默认档：支持 HEVC + 1080p60 → 高清；否则均衡 */
    fun defaultPreset(supportsH265: Boolean): Preset = if (supportsH265) HD else BALANCED
}
