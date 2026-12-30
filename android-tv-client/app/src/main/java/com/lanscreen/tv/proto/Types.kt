package com.lanscreen.tv.proto

import kotlin.math.ceil

/**
 * 双端共享数据类型（与架构文档 interfaces §4 对齐）。
 */
enum class Codec(val code: Int) { AUTO(0), H264(1), H265(2);

    companion object {
        fun from(code: Int): Codec = entries.firstOrNull { it.code == code } ?: AUTO
    }
}

enum class RateControl(val code: Int) { CBR(0), VBR(1) }

enum class ScaleMode(val code: Int) { FIT(0), FILL(1), STRETCH(2) }

/** 流配置（画质档位/自定义参数，双端协商后以 ACK 为准） */
data class StreamConfig(
    val codec: Codec = Codec.AUTO,
    val width: Int = 1920,
    val height: Int = 1080,
    val fps: Int = 60,
    val bitrateKbps: Int = 16000,
    val gopMs: Int = 2000,
    val rc: RateControl = RateControl.CBR,
    val quality: Int = 3,
    val audio: Boolean = false,
    val scale: ScaleMode = ScaleMode.FIT,
    val rotation: Int = 0,
) {
    fun encodeTlv(out: java.io.ByteArrayOutputStream) {
        Tlv.u8(out, Protocol.TAG_CODEC, codec.code)
        Tlv.u16(out, Protocol.TAG_WIDTH, width)
        Tlv.u16(out, Protocol.TAG_HEIGHT, height)
        Tlv.u8(out, Protocol.TAG_FPS, fps)
        Tlv.u32(out, Protocol.TAG_BITRATE_KBPS, bitrateKbps)
        Tlv.u16(out, Protocol.TAG_GOP_MS, gopMs)
        Tlv.u8(out, Protocol.TAG_RC_MODE, rc.code)
        Tlv.u8(out, Protocol.TAG_QUALITY, quality)
        Tlv.u8(out, Protocol.TAG_AUDIO, if (audio) 1 else 0)
        // spec §5：0x0029 scale_mode、0x002A rotation 也在 STREAM_CONFIG 载荷内
        Tlv.u8(out, Protocol.TAG_SCALE_MODE, scale.code)
        Tlv.u16(out, Protocol.TAG_ROTATION, rotation)
    }

    companion object {
        fun fromTlv(m: Map<Int, Tlv.Entry>): StreamConfig {
            val c = StreamConfig()
            return StreamConfig(
                codec = m[Protocol.TAG_CODEC]?.asInt()?.let { Codec.from(it) } ?: c.codec,
                width = m[Protocol.TAG_WIDTH]?.asInt() ?: c.width,
                height = m[Protocol.TAG_HEIGHT]?.asInt() ?: c.height,
                fps = m[Protocol.TAG_FPS]?.asInt() ?: c.fps,
                bitrateKbps = m[Protocol.TAG_BITRATE_KBPS]?.asInt() ?: c.bitrateKbps,
                gopMs = m[Protocol.TAG_GOP_MS]?.asInt() ?: c.gopMs,
                rc = m[Protocol.TAG_RC_MODE]?.asInt()?.let { rc -> RateControl.entries.firstOrNull { it.code == rc } } ?: c.rc,
                quality = m[Protocol.TAG_QUALITY]?.asInt() ?: c.quality,
                audio = m[Protocol.TAG_AUDIO]?.asBool() ?: c.audio,
                scale = m[Protocol.TAG_SCALE_MODE]?.asInt()?.let { v -> ScaleMode.entries.firstOrNull { it.code == v } } ?: c.scale,
                rotation = m[Protocol.TAG_ROTATION]?.asInt() ?: c.rotation,
            )
        }
    }
}

/** 屏幕布局（LAYOUT_UPDATE 下发） */
data class LayoutRect(
    val x: Int = 0, val y: Int = 0, val w: Int = 1920, val h: Int = 1080,
    val scale: ScaleMode = ScaleMode.FIT, val rotation: Int = 0,
) {
    companion object {
        fun fromTlv(m: Map<Int, Tlv.Entry>): LayoutRect {
            val d = LayoutRect()
            return LayoutRect(
                x = m[Protocol.TAG_RECT_X]?.asInt() ?: d.x,
                y = m[Protocol.TAG_RECT_Y]?.asInt() ?: d.y,
                w = m[Protocol.TAG_RECT_W]?.asInt() ?: d.w,
                h = m[Protocol.TAG_RECT_H]?.asInt() ?: d.h,
                scale = m[Protocol.TAG_SCALE_MODE]?.asInt()?.let { v -> ScaleMode.entries.firstOrNull { it.code == v } } ?: d.scale,
                rotation = m[Protocol.TAG_ROTATION]?.asInt() ?: d.rotation,
            )
        }
    }
}

/** 会话实时统计（TV↔PC 上报/下发共用） */
data class SessionStats(
    val rttMs: Int = 0,
    val lossPermille: Int = 0,
    val jitterMs: Int = 0,
    val decodeMsAvg: Int = 0,
    val decodeMsMax: Int = 0,
    val renderFps: Int = 0,
    val sendKbps: Int = 0,
    val bufferMs: Int = 0,
    val recvPackets: Long = 0,
    val lostPackets: Long = 0,
    val recoveredPackets: Long = 0,
)

/** 发现的 PC 设备（跨发现通道统一） */
data class DeviceInfo(
    val id: String,                 // server_id 的 hex（去重键）
    val name: String,               // 别名
    val host: String,               // IP
    val controlPort: Int = Protocol.PORT_CONTROL,
    val caps: Long = 0,
    val trusted: Boolean = false,   // TV 端已固定该 PC 指纹
    val pcFingerprint: ByteArray? = null,
    val needConsent: Boolean = false, // consent=1：新设备需 Windows 确认
    val viaNsd: Boolean = false,      // 来源：mDNS / UDP 广播 / 手动 IP
    val lastSeenMs: Long = 0,
) {
    override fun equals(other: Any?): Boolean = other is DeviceInfo && other.id == id
    override fun hashCode(): Int = id.hashCode()
}

/** TV 能力位计算（audio = 本机具备 audio/opus 解码器 → 通告 CAP_AUDIO_OPUS；
 *  uhd/uhd60 = 硬解 3840x2160@30+/@60 → 通告 CAP_RES_2160P/CAP_UHD_60） */
fun tvCaps(h265: Boolean, h264: Boolean, gamepad: Boolean, wideRes: Boolean, lowLatency: Boolean, mouse: Boolean, audio: Boolean = false, uhd: Boolean = false, uhd60: Boolean = false): Long {
    var caps = 0L
    if (h264) caps = caps or Protocol.CAP_H264_DEC
    if (h265) caps = caps or Protocol.CAP_H265_DEC
    if (audio) caps = caps or Protocol.CAP_AUDIO_OPUS
    if (gamepad) caps = caps or Protocol.CAP_INPUT_GAMEPAD
    if (wideRes) caps = caps or Protocol.CAP_RES_1440P
    if (lowLatency) caps = caps or Protocol.CAP_LOW_LATENCY_DEC
    if (mouse) caps = caps or Protocol.CAP_MOUSE_MODE
    if (uhd) caps = caps or Protocol.CAP_RES_2160P
    if (uhd60) caps = caps or Protocol.CAP_UHD_60
    // V2 传输特性声明（FEC / STATS_FAST / RETRANSMIT 掩码 AAD）
    caps = caps or Protocol.CAP_V2_FEATURES
    return caps
}
