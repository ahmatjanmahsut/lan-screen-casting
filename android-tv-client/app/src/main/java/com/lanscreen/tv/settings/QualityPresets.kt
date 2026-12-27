package com.lanscreen.tv.settings

import com.lanscreen.tv.proto.Codec
import com.lanscreen.tv.proto.StreamConfig

/**
 * 画质档位（协议 §16）：
 * 流畅 720p30/4M H.264；均衡 1080p30/8M H.265；高清 1080p60/16M H.265；
 * 超清 1440p60/25M H.265；原画 4K30/30M、4K60/50M（codec AUTO 按双端硬解协商）；
 * 自定义 640x360–3840x2160 / 24-60fps / 1-50Mbps。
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

    val UHD4K30 = Preset("uhd4k30", "原画 4K30", StreamConfig(
        codec = Codec.AUTO, width = 3840, height = 2160, fps = 30, bitrateKbps = 30000, gopMs = 2000), false)

    val UHD4K60 = Preset("uhd4k60", "原画 4K60", StreamConfig(
        codec = Codec.AUTO, width = 3840, height = 2160, fps = 60, bitrateKbps = 50000, gopMs = 2000), false)

    /** 自动档：config 为占位，实际由 defaultPreset(能力) 解析（PlaybackActivity.currentConfig） */
    val AUTO = Preset("auto", "自动（按本机能力）", StreamConfig(), false)

    val ALL = listOf(AUTO, FLUENT, BALANCED, HD, UHD, UHD4K30, UHD4K60)

    /** 自定义配置上限校验（协议 §16 自定义范围） */
    fun clampCustom(codec: Codec, w: Int, h: Int, fps: Int, kbps: Int): StreamConfig {
        return StreamConfig(
            codec = codec,
            width = w.coerceIn(640, 3840),
            height = h.coerceIn(360, 2160),
            fps = fps.coerceIn(24, 60),
            bitrateKbps = kbps.coerceIn(1000, 50_000),
            gopMs = 2000,
        )
    }

    /**
     * 按 TV 能力选默认档：4K 屏 + 硬解 4K60 → 原画 4K60；硬解 4K30 → 原画 4K30；
     * 支持 HEVC → 高清 1080p60；否则均衡。uhd60/uhd30 由 DisplayCaps 探测传入。
     */
    fun defaultPreset(supportsH265: Boolean, uhd60: Boolean = false, uhd30: Boolean = false): Preset = when {
        uhd60 -> UHD4K60
        uhd30 -> UHD4K30
        supportsH265 -> HD
        else -> BALANCED
    }
}
