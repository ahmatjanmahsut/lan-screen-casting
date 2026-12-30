// LanScreen 协议库 — 常量、枚举、消息数据类（对应 spec/protocol.md）
package com.lanscreen.protocol

// ---------- 控制帧 ----------

object ControlFlag {
    const val ENCRYPTED = 0x01
    const val ACK_REQ = 0x02
    const val REPLY = 0x04
}

enum class MessageType(val code: Int) {
    HELLO(0x01),
    HELLO_ACK(0x02),
    PAIR_CONFIRM(0x03),
    PAIR_RESULT(0x04),
    AUTH_REQ(0x05),
    AUTH_OK(0x06),
    AUTH_FAIL(0x07),
    STREAM_CONFIG(0x10),
    STREAM_CONFIG_ACK(0x11),
    STREAM_START(0x12),
    STREAM_STOP(0x13),
    KEYFRAME_REQ(0x14),
    NACK(0x15),
    STATS_REPORT(0x16),
    STATS_SNAPSHOT(0x17),
    INPUT_EVENT(0x18),
    INPUT_ACK(0x19),
    CLIPBOARD(0x1A),
    LAYOUT_UPDATE(0x1B),
    LAYOUT_ACK(0x1C),
    PING(0x20),
    PONG(0x21),
    RESUME_REQ(0x22),
    RESUME_OK(0x23),
    DISCONNECT(0x24),
    ERROR(0x7F);

    val plaintext: Boolean
        get() = this == HELLO || this == HELLO_ACK || this == AUTH_FAIL

    companion object {
        fun fromCode(code: Int): MessageType? = entries.firstOrNull { it.code == code }
    }
}

// ---------- TLV 标签（与 spec/tags.md 一致，标签永不复用） ----------

enum class Tag(val code: Int) {
    PROTO_MIN(0x0001),
    PROTO_MAX(0x0002),
    DEVICE_ID(0x0003),
    DEVICE_NAME(0x0004),
    MODEL(0x0005),
    APP_VERSION(0x0006),
    ANDROID_SDK(0x0007),
    EPH_PUB(0x0008),
    NONCE(0x0009),
    CAPS(0x000A),
    TRUSTED(0x000B),
    CONSENT(0x000C),
    PAIRING_POLICY(0x000D),
    SAS_ACK(0x000E),
    PROOF(0x000F),
    SESSION_ID(0x0010),
    SESSION_TAG(0x0011),
    RESUME_TOKEN(0x0012),
    HEARTBEAT_MS(0x0013),
    SERVER_TIME_MS(0x0014),
    MEDIA_PORT(0x0015),
    ERROR_CODE(0x0016),
    ERROR_TEXT(0x0017),
    RETRY_AFTER_MS(0x0018),
    MAX_BITRATE_KBPS(0x0019),
    CAPS_GRANTED(0x001A),
    IDR_PENDING(0x001B),
    IDENTITY_PUB(0x001C),
    IDENTITY_SIG(0x001D),
    FINGERPRINT(0x001E),
    FEEDBACK_PORT(0x001F),
    CODEC(0x0020),
    WIDTH(0x0021),
    HEIGHT(0x0022),
    FPS(0x0023),
    BITRATE_KBPS(0x0024),
    GOP_MS(0x0025),
    RC_MODE(0x0026),
    QUALITY(0x0027),
    AUDIO(0x0028),
    SCALE_MODE(0x0029),
    ROTATION(0x002A),
    DISPLAY_MODE(0x002B),   // HELLO 可选：u16 宽 || u16 高 || u16 刷新率（LE，6B）
    FRAME_ID(0x0030),
    FRAG_BITMAP(0x0031),
    REASON(0x0032),
    INPUT_KIND(0x0040),
    INPUT_ACTION(0x0041),
    KEY_CODE(0x0042),
    SCAN_CODE(0x0043),
    X_NORM(0x0044),
    Y_NORM(0x0045),
    BUTTONS(0x0046),
    WHEEL(0x0047),
    MODIFIERS(0x0048),
    TEXT(0x0049),
    CLIENT_TS_US(0x004A),
    INPUT_SEQ(0x004B),
    TARGET_ID(0x0050),
    RECT_X(0x0051),
    RECT_Y(0x0052),
    RECT_W(0x0053),
    RECT_H(0x0054),
    SOURCE_KIND(0x0055),
    SOURCE_ID(0x0056),
    SOURCE_RECT(0x0057),
    SOURCE_STATE(0x0058),
    SOURCE_REASON(0x0059),
    INTERVAL_MS(0x0060),
    RECV_PACKETS(0x0061),
    LOST_PACKETS(0x0062),
    RECOVERED_PACKETS(0x0063),
    DECODE_MS_AVG(0x0064),
    DECODE_MS_MAX(0x0065),
    RENDER_FPS(0x0066),
    JITTER_MS(0x0067),
    RTT_MS(0x0068),
    BUFFER_MS(0x0069),
    SEND_KBPS(0x006A),
    ENCODER_MS(0x006B),
    QUEUE_MS(0x006C),
    MIME(0x0070),
    DATA(0x0071),
    T0_US(0x0072),
    T1_US(0x0073),
    T2_US(0x0074),
    CLIPBOARD_MODE(0x0075),
    STATS_INTERVAL_MS(0x0076),
    ENCODER_OUT_KBPS(0x0077),
    QOS_ACTION(0x0079);

    companion object {
        private val byCode = entries.associateBy { it.code }
        fun fromCode(code: Int): Tag? = byCode[code]
    }
}

// ---------- 枚举 ----------

enum class VideoCodec(val code: Int) { AUTO(0), H264(1), HEVC(2) }
enum class RateControl(val code: Int) { CBR(0), VBR(1) }
enum class ScaleMode(val code: Int) { FIT(0), FILL(1), STRETCH(2) }
enum class SourceKind(val code: Int) { MIRROR(0), WINDOW(1), REGION(2), VIRTUAL(3) }
enum class SourceState(val code: Int) { STARTING(0), ACTIVE(1), SUSPENDED(2), FALLBACK(3), LOST(4) }
enum class SourceReason(val code: Int) { NONE(0), MINIMIZED(1), CLOSED(2), TOPOLOGY_CHANGED(3), CAPTURE_LOST(4), PERMISSION(5) }
enum class InputKind(val code: Int) { KEY(1), MOUSE(2), WHEEL(3), TEXT(4), GAMEPAD(5), RELEASE(6) }
enum class InputAction(val code: Int) { DOWN(0), UP(1), MOVE(2), CLICK(3), RELEASE(4) }
enum class ClipboardMode(val code: Int) { OFF(0), PC_TO_TV(1), BIDIRECTIONAL(2) }
enum class PairingPolicy(val code: Int) { SAS(1), PIN(2) }

enum class StreamReason(val code: Int) {
    STARTUP(1), PACKET_LOSS(2), DECODE_ERROR(3), CONFIG_CHANGE(4), RESUME(5)
}

// ---------- 错误码 ----------

enum class ErrorCode(val code: Int) {
    UNSUPPORTED_VERSION(0x1001),
    MALFORMED_MESSAGE(0x1002),
    CONSENT_DENIED(0x1003),
    PAIRING_TIMEOUT(0x1004),
    AUTH_FAILED(0x1005),
    DEVICE_BLOCKED(0x1006),
    SERVER_BUSY(0x1007),
    UNSUPPORTED_CODEC(0x1008),
    INVALID_STATE(0x1009),
    RATE_LIMITED(0x100A),
    RESUME_EXPIRED(0x100B),
    PAIRING_POLICY_UNSUPPORTED(0x100C),
    IDENTITY_MISMATCH(0x100D),
    CAPTURE_FAILED(0x2001),
    ENCODER_FAILED(0x2002),
    NETWORK_ERROR(0x2003),
    DECODER_FAILED(0x2004),
    SOURCE_LOST(0x2005),
    INPUT_DENIED(0x2006),
    CAPACITY_EXCEEDED(0x2007),
    PORT_CONFLICT(0x2008),
}

fun errorCodeFor(status: Status): ErrorCode = when (status) {
    Status.AUTH_FAILED, Status.CRYPTO_FAILED -> ErrorCode.AUTH_FAILED
    Status.REPLAY, Status.BAD_SESSION -> ErrorCode.RESUME_EXPIRED
    Status.UNSUPPORTED -> ErrorCode.UNSUPPORTED_VERSION
    else -> ErrorCode.MALFORMED_MESSAGE
}

// ---------- 能力位 ----------

object Capability {
    const val H264_DEC = 1L shl 0
    const val H265_DEC = 1L shl 1
    const val H264_ENC = 1L shl 2
    const val H265_ENC = 1L shl 3
    const val AUDIO_OPUS = 1L shl 4
    const val INPUT_GAMEPAD = 1L shl 5
    const val CLIPBOARD = 1L shl 6
    const val STATS_OVERLAY = 1L shl 7
    const val RES_1440P = 1L shl 8
    const val RES_2160P = 1L shl 9   // 硬解 3840x2160@30+（原预留 RES_4K）
    const val LOW_LATENCY_DEC = 1L shl 10
    const val MOUSE_MODE = 1L shl 11
    const val UHD_60 = 1L shl 12     // 硬解 3840x2160@60（原预留 WOL，未实现即复用）
    const val MULTI_TARGET = 1L shl 13
    const val HDR10 = 1L shl 14
    const val TEN_BIT_DEC = 1L shl 15
    const val PIN_PAIRING = 1L shl 16
    const val V2_FEATURES = 1L shl 17
}

// ---------- 控制帧头 ----------

data class ControlHeader(
    val type: MessageType,
    val bodyLen: Int,
    val seq: Long,
    val flags: Int = 0,
    val status: Int = 0,
    val version: Int = Protocol.VERSION,
) {
    val encrypted: Boolean get() = (flags and ControlFlag.ENCRYPTED) != 0

    fun encode(): ByteArray {
        val w = ByteWriter()
        w.u16(Protocol.CONTROL_MAGIC)
        w.u8(version)
        w.u8(type.code)
        w.u32(bodyLen.toLong())
        w.u32(seq)
        w.u8(flags)
        w.u8(0)
        w.u16(status)
        return w.toByteArray()
    }

    companion object {
        fun decode(data: ByteArray): ControlHeader {
            if (data.size < Protocol.CONTROL_HEADER_SIZE) fail(Status.TRUNCATED)
            val r = ByteReader(data)
            if (r.u16() != Protocol.CONTROL_MAGIC) fail(Status.BAD_MAGIC)
            val version = r.u8()
            if (version != Protocol.PROTO_V1 && version != Protocol.PROTO_V2) fail(Status.BAD_VERSION)
            val typeCode = r.u8()
            val type = MessageType.fromCode(typeCode) ?: fail(Status.BAD_TYPE)
            val bodyLen = r.u32()
            if (bodyLen > Protocol.MAX_CONTROL_BODY) fail(Status.BAD_LENGTH)
            val seq = r.u32()
            val flags = r.u8()
            if (r.u8() != 0) fail(Status.BAD_LENGTH)
            val status = r.u16()
            if (flags and (ControlFlag.ENCRYPTED or ControlFlag.ACK_REQ or ControlFlag.REPLY).inv() != 0) {
                fail(Status.BAD_LENGTH)
            }
            return ControlHeader(type, bodyLen.toInt(), seq, flags, status, version)
        }
    }
}

// ---------- 消息数据类 ----------

data class Hello(
    val protoMin: Int = 1,
    val protoMax: Int = Protocol.VERSION,
    val deviceId: ByteArray,
    val ephPub: ByteArray,
    val nonce: ByteArray,
    val mediaPort: Int = Protocol.DEFAULT_MEDIA_PORT,
    val identityPub: ByteArray,
)

data class HelloAck(
    val protoMin: Int = 1,
    val protoMax: Int = Protocol.VERSION,
    val serverId: ByteArray,
    val ephPub: ByteArray,
    val nonce: ByteArray,
    val identityPub: ByteArray,
    val identitySig: ByteArray,
    val fingerprint: ByteArray,
    val pairingPolicy: PairingPolicy = PairingPolicy.SAS,
    val feedbackPort: Int? = null,
)

data class PairConfirm(
    val deviceId: ByteArray,
    val deviceName: String = "",
    val model: String = "",
    val appVersion: String = "",
    val androidSdk: Int = 0,
    val caps: Long = 0,
    val sasAck: Boolean = false,
    val proof: ByteArray,
)

data class PairResult(
    val serverId: ByteArray,
    val alias: String = "",
    val model: String = "",
    val caps: Long = 0,
    val trusted: Boolean = false,
    val proof: ByteArray,
)

data class AuthReq(
    val deviceId: ByteArray,
    val nonce: ByteArray,
    val caps: Long = 0,
    val mediaPort: Int = Protocol.DEFAULT_MEDIA_PORT,
    val proof: ByteArray,
)

data class AuthOk(
    val sessionId: Long,
    val sessionTag: Long,
    val capsGranted: Long = 0,
    val resumeToken: ByteArray,
    val heartbeatMs: Int = 2000,
    val serverTimeMs: Long = 0,
    val maxBitrateKbps: Long = 0,
    val feedbackPort: Int = Protocol.DEFAULT_FEEDBACK_PORT,
)

data class AuthFail(
    val errorCode: Int,
    val errorText: String = "",
    val retryAfterMs: Long? = null,
)

data class StreamConfig(
    val codec: VideoCodec = VideoCodec.AUTO,
    val width: Int = 1920,
    val height: Int = 1080,
    val fps: Int = 60,
    val bitrateKbps: Long = 16000,
    val gopMs: Int = 2000,
    val rc: RateControl = RateControl.CBR,
    val quality: Int = 3,
    val audio: Boolean = false,
    val scale: ScaleMode = ScaleMode.FIT,
    val rotation: Int = 0,
    val statsIntervalMs: Int = 500,
    val qosAction: Int = 0,
)

data class StreamConfigAck(
    val actual: StreamConfig,
    val errorCode: Int? = null,
    val errorText: String = "",
)

data class StreamStart(val sessionTag: Long, val config: StreamConfig)

data class StreamStop(val reason: Int = 0)

data class KeyframeReq(val reason: Int = 1)

data class NackMessage(val frameId: Long, val bitmap: ByteArray, val reason: Int = 0)

data class StatsReport(
    val intervalMs: Int = 500,
    val recvPackets: Long = 0,
    val lostPackets: Long = 0,
    val recoveredPackets: Long = 0,
    val decodeMsAvg: Int = 0,
    val decodeMsMax: Int = 0,
    val renderFps: Int = 0,
    val jitterMs: Int = 0,
    val rttMs: Int = 0,
    val bufferMs: Int = 0,
    val sendKbps: Long = 0,
    val encoderMs: Int = 0,
    val queueMs: Int = 0,
)

data class StatsSnapshot(
    val intervalMs: Int = 500,
    val renderFps: Int = 0,
    val sendKbps: Long = 0,
    val encoderMs: Int = 0,
    val queueMs: Int = 0,
    val rttMs: Int = 0,
    val lostPackets: Long = 0,
    val encoderOutKbps: Long = 0,
)

data class InputEvent(
    val kind: InputKind,
    val action: InputAction,
    val keyCode: Int = 0,
    val scanCode: Int = 0,
    val xNorm: Int = 0,
    val yNorm: Int = 0,
    val buttons: Int = 0,
    val wheel: Int = 0,
    val modifiers: Int = 0,
    val text: String = "",
    val clientTsUs: Long = 0,
    val inputSeq: Long,
)

data class InputAck(val inputSeq: Long, val dropped: Long = 0)

data class ClipboardMessage(
    val mime: String,
    val data: ByteArray,
    val mode: ClipboardMode = ClipboardMode.OFF,
)

data class LayoutRect(
    val x: Int = 0,
    val y: Int = 0,
    val w: Long = 1920,
    val h: Long = 1080,
)

data class LayoutUpdate(
    val targetId: String,
    val rect: LayoutRect,
    val sourceKind: SourceKind? = null,
    val sourceId: Long = 0,
    val sourceRect: IntArray = intArrayOf(0, 0, 0, 0),
    val sourceState: SourceState = SourceState.ACTIVE,
    val sourceReason: SourceReason = SourceReason.NONE,
)

data class LayoutAck(val targetId: String, val rect: LayoutRect)

data class Ping(val t0Us: Long)

data class Pong(val t0Us: Long, val t1Us: Long, val t2Us: Long)

data class ResumeReq(val resumeToken: ByteArray, val nonce: ByteArray)

data class ResumeOk(
    val sessionId: Long,
    val sessionTag: Long,
    val nonce: ByteArray,
    val config: StreamConfig,
    val idrPending: Boolean = false,
    val feedbackPort: Int = Protocol.DEFAULT_FEEDBACK_PORT,
)

data class DisconnectMessage(
    val reason: Int? = null,
    val errorCode: Int? = null,
    val errorText: String = "",
)

data class ErrorMessage(val errorCode: Int, val errorText: String = "")
