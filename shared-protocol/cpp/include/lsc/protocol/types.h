// LanScreen 协议库 — 常量、枚举、消息结构（线上格式见 spec/protocol.md）
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>

#include "lsc/protocol/bytes.h"

namespace lsc::protocol {

// ---------- 魔数与版本 ----------

inline constexpr std::uint16_t kControlMagic = 0x4C53;      // "LS"
inline constexpr std::uint16_t kMediaMagic = 0x5653;        // "VS"
inline constexpr std::uint16_t kFeedbackMagic = 0x4C46;     // "LF"
inline constexpr std::uint32_t kDiscoveryMagic = 0x4C534431;  // "LSD1"

inline constexpr std::uint8_t kProtocolVersion = 1;
inline constexpr std::uint8_t kProtocolVersionV2 = 2;
inline constexpr std::uint8_t kProtocolVersionMin = 1;
inline constexpr std::uint8_t kProtocolVersionMax = 2;

// 协议默认端口（实际端口以发现通告为准，见 spec/ports.md）。
inline constexpr std::uint16_t kDefaultControlPort = 47821;
inline constexpr std::uint16_t kDefaultMediaPort = 47822;
inline constexpr std::uint16_t kDefaultAudioPort = 47823;
inline constexpr std::uint16_t kDefaultFeedbackPort = 47824;
inline constexpr std::uint16_t kDiscoveryPort = 47820;

// 限值
inline constexpr std::size_t kControlHeaderSize = 16;
inline constexpr std::size_t kMaxControlBody = 1u << 20;  // 1 MiB
inline constexpr std::size_t kMaxTlvCount = 128;
inline constexpr std::size_t kMaxTlvDepth = 4;
inline constexpr std::size_t kGcmTagSize = 16;
inline constexpr std::size_t kNonceSize = 12;
inline constexpr std::uint32_t kControlReplayWindow = 64;

// ---------- 控制帧头 ----------

enum ControlFlag : std::uint8_t {
    kFlagEncrypted = 0x01,
    kFlagAckReq = 0x02,
    kFlagReply = 0x04,
};

struct ControlHeader {
    std::uint8_t version = kProtocolVersion;
    std::uint8_t type = 0;   // MessageType
    std::uint32_t bodyLen = 0;
    std::uint32_t seq = 0;
    std::uint8_t flags = 0;
    std::uint16_t status = 0;

    // 编码为 16 字节定长头。
    Bytes encode() const;
    static Result<ControlHeader> decode(ByteView data);

    bool encrypted() const noexcept { return (flags & kFlagEncrypted) != 0; }
};

// ---------- 消息类型 ----------

enum class MessageType : std::uint8_t {
    Hello = 0x01,
    HelloAck = 0x02,
    PairConfirm = 0x03,
    PairResult = 0x04,
    AuthReq = 0x05,
    AuthOk = 0x06,
    AuthFail = 0x07,
    StreamConfig = 0x10,
    StreamConfigAck = 0x11,
    StreamStart = 0x12,
    StreamStop = 0x13,
    KeyframeReq = 0x14,
    Nack = 0x15,
    StatsReport = 0x16,
    StatsSnapshot = 0x17,
    InputEvent = 0x18,
    InputAck = 0x19,
    Clipboard = 0x1A,
    LayoutUpdate = 0x1B,
    LayoutAck = 0x1C,
    Ping = 0x20,
    Pong = 0x21,
    ResumeReq = 0x22,
    ResumeOk = 0x23,
    Disconnect = 0x24,
    Error = 0x7F,
};

const char *messageTypeName(MessageType type) noexcept;
bool isKnownMessageType(std::uint8_t type) noexcept;
// 该类型是否允许明文传输（HELLO/HELLO_ACK/AUTH_FAIL）。
bool isPlaintextMessage(MessageType type) noexcept;

// ---------- TLV 标签 ----------

enum class Tag : std::uint16_t {
    ProtoMin = 0x0001,
    ProtoMax = 0x0002,
    DeviceId = 0x0003,     // 也用于 server_id
    DeviceName = 0x0004,   // 也用于 alias
    Model = 0x0005,
    AppVersion = 0x0006,
    AndroidSdk = 0x0007,
    EphPub = 0x0008,
    Nonce = 0x0009,
    Caps = 0x000A,
    Trusted = 0x000B,
    Consent = 0x000C,
    PairingPolicy = 0x000D,
    SasAck = 0x000E,
    Proof = 0x000F,
    SessionId = 0x0010,
    SessionTag = 0x0011,
    ResumeToken = 0x0012,
    HeartbeatMs = 0x0013,
    ServerTimeMs = 0x0014,
    MediaPort = 0x0015,
    ErrorCode = 0x0016,
    ErrorText = 0x0017,
    RetryAfterMs = 0x0018,
    MaxBitrateKbps = 0x0019,
    CapsGranted = 0x001A,
    IdrPending = 0x001B,
    IdentityPub = 0x001C,
    IdentitySig = 0x001D,
    Fingerprint = 0x001E,
    FeedbackPort = 0x001F,

    Codec = 0x0020,
    Width = 0x0021,
    Height = 0x0022,
    Fps = 0x0023,
    BitrateKbps = 0x0024,
    GopMs = 0x0025,
    RcMode = 0x0026,
    Quality = 0x0027,
    Audio = 0x0028,
    ScaleMode = 0x0029,
    Rotation = 0x002A,
    DisplayMode = 0x002B,   // HELLO 可选：u16 宽 || u16 高 || u16 刷新率（LE，6B）

    FrameId = 0x0030,
    FragBitmap = 0x0031,
    Reason = 0x0032,

    InputKind = 0x0040,
    InputAction = 0x0041,
    KeyCode = 0x0042,
    ScanCode = 0x0043,
    XNorm = 0x0044,
    YNorm = 0x0045,
    Buttons = 0x0046,
    Wheel = 0x0047,
    Modifiers = 0x0048,
    Text = 0x0049,
    ClientTsUs = 0x004A,
    InputSeq = 0x004B,

    TargetId = 0x0050,
    RectX = 0x0051,
    RectY = 0x0052,
    RectW = 0x0053,
    RectH = 0x0054,
    SourceKind = 0x0055,
    SourceId = 0x0056,
    SourceRect = 0x0057,
    SourceState = 0x0058,
    SourceReason = 0x0059,

    IntervalMs = 0x0060,
    RecvPackets = 0x0061,
    LostPackets = 0x0062,
    RecoveredPackets = 0x0063,
    DecodeMsAvg = 0x0064,
    DecodeMsMax = 0x0065,
    RenderFps = 0x0066,
    JitterMs = 0x0067,
    RttMs = 0x0068,
    BufferMs = 0x0069,
    SendKbps = 0x006A,
    EncoderMs = 0x006B,
    QueueMs = 0x006C,

    Mime = 0x0070,
    Data = 0x0071,
    T0Us = 0x0072,
    T1Us = 0x0073,
    T2Us = 0x0074,
    ClipboardMode = 0x0075,
    StatsIntervalMs = 0x0076,
    EncoderOutKbps = 0x0077,
    QosAction = 0x0079,
};

// ---------- 枚举 ----------

enum class VideoCodec : std::uint8_t { Auto = 0, H264 = 1, Hevc = 2 };
enum class RateControl : std::uint8_t { Cbr = 0, Vbr = 1 };
enum class ScaleMode : std::uint8_t { Fit = 0, Fill = 1, Stretch = 2 };
enum class SourceKind : std::uint8_t { Mirror = 0, Window = 1, Region = 2, Virtual = 3 };
enum class SourceState : std::uint8_t { Starting = 0, Active = 1, Suspended = 2, Fallback = 3, Lost = 4 };
enum class SourceReason : std::uint8_t {
    None = 0,
    Minimized = 1,
    Closed = 2,
    TopologyChanged = 3,
    CaptureLost = 4,
    Permission = 5,
};
enum class InputKind : std::uint8_t { Key = 1, Mouse = 2, Wheel = 3, Text = 4, Gamepad = 5, Release = 6 };
enum class InputAction : std::uint8_t { Down = 0, Up = 1, Move = 2, Click = 3, Release = 4 };
enum class ClipboardMode : std::uint8_t { Off = 0, PcToTv = 1, Bidirectional = 2 };
enum class PairingPolicy : std::uint8_t { Sas = 1, Pin = 2 };

// 关键帧/NACK 原因
enum class StreamReason : std::uint8_t {
    Startup = 1,
    PacketLoss = 2,
    DecodeError = 3,
    ConfigChange = 4,
    Resume = 5,
};

// ---------- 错误码（spec/protocol.md §13） ----------

enum class ErrorCode : std::uint16_t {
    UnsupportedVersion = 0x1001,
    MalformedMessage = 0x1002,
    ConsentDenied = 0x1003,
    PairingTimeout = 0x1004,
    AuthFailed = 0x1005,
    DeviceBlocked = 0x1006,
    ServerBusy = 0x1007,
    UnsupportedCodec = 0x1008,
    InvalidState = 0x1009,
    RateLimited = 0x100A,
    ResumeExpired = 0x100B,
    PairingPolicyUnsupported = 0x100C,
    IdentityMismatch = 0x100D,
    CaptureFailed = 0x2001,
    EncoderFailed = 0x2002,
    NetworkError = 0x2003,
    DecoderFailed = 0x2004,
    SourceLost = 0x2005,
    InputDenied = 0x2006,
    CapacityExceeded = 0x2007,
    PortConflict = 0x2008,
};

const char *errorCodeName(ErrorCode code) noexcept;
// 把解析状态映射为线上错误码（供会话层直接回 ERROR）。
ErrorCode errorCodeFor(Status status) noexcept;

// ---------- 能力位 ----------

inline constexpr std::uint64_t kCapH264Dec = 1ull << 0;
inline constexpr std::uint64_t kCapH265Dec = 1ull << 1;
inline constexpr std::uint64_t kCapH264Enc = 1ull << 2;
inline constexpr std::uint64_t kCapH265Enc = 1ull << 3;
inline constexpr std::uint64_t kCapAudioOpus = 1ull << 4;
inline constexpr std::uint64_t kCapInputGamepad = 1ull << 5;
inline constexpr std::uint64_t kCapClipboard = 1ull << 6;
inline constexpr std::uint64_t kCapStatsOverlay = 1ull << 7;
inline constexpr std::uint64_t kCapRes1440p = 1ull << 8;
inline constexpr std::uint64_t kCapRes2160p = 1ull << 9;   // 硬解 3840x2160@30+（原预留 RES_4K）
inline constexpr std::uint64_t kCapLowLatencyDec = 1ull << 10;
inline constexpr std::uint64_t kCapMouseMode = 1ull << 11;
inline constexpr std::uint64_t kCapUhd60 = 1ull << 12;     // 硬解 3840x2160@60（原预留 WOL，未实现即复用）
inline constexpr std::uint64_t kCapMultiTarget = 1ull << 13;
inline constexpr std::uint64_t kCapHdr10 = 1ull << 14;
inline constexpr std::uint64_t kCap10BitDec = 1ull << 15;
inline constexpr std::uint64_t kCapPinPairing = 1ull << 16;
inline constexpr std::uint64_t kCapV2Features = 1ull << 17;

// ---------- 消息结构 ----------

struct Hello {
    std::uint16_t protoMin = 1;
    std::uint16_t protoMax = kProtocolVersion;
    Bytes deviceId;       // 16 B
    Bytes ephPub;         // 65 B
    Bytes nonce;          // 16 B
    std::uint16_t mediaPort = kDefaultMediaPort;
    Bytes identityPub;    // 65 B
};

struct HelloAck {
    std::uint16_t protoMin = 1;
    std::uint16_t protoMax = kProtocolVersion;
    Bytes serverId;       // 16 B
    Bytes ephPub;         // 65 B
    Bytes nonce;          // 16 B
    Bytes identityPub;    // 65 B
    Bytes identitySig;    // 64 B
    Bytes fingerprint;    // 32 B
    PairingPolicy pairingPolicy = PairingPolicy::Sas;
    std::optional<std::uint16_t> feedbackPort;
};

struct PairConfirm {
    Bytes deviceId;             // 16 B
    std::string deviceName;
    std::string model;
    std::string appVersion;
    std::uint16_t androidSdk = 0;
    std::uint64_t caps = 0;
    bool sasAck = false;
    Bytes proof;                // 32 B
};

struct PairResult {
    Bytes serverId;             // 16 B
    std::string alias;
    std::string model;
    std::uint64_t caps = 0;
    bool trusted = false;
    Bytes proof;                // 32 B
};

struct AuthReq {
    Bytes deviceId;             // 16 B
    Bytes nonce;                // 16 B（nonceC2）
    std::uint64_t caps = 0;
    std::uint16_t mediaPort = kDefaultMediaPort;
    Bytes proof;                // 32 B（proofAuth）
};

struct AuthOk {
    std::uint32_t sessionId = 0;
    std::uint32_t sessionTag = 0;
    std::uint64_t capsGranted = 0;
    Bytes resumeToken;          // 16 B
    std::uint16_t heartbeatMs = 2000;
    std::uint64_t serverTimeMs = 0;
    std::uint32_t maxBitrateKbps = 0;
    std::uint16_t feedbackPort = kDefaultFeedbackPort;
};

struct AuthFail {
    std::uint16_t errorCode = 0;
    std::string errorText;
    std::optional<std::uint32_t> retryAfterMs;
};

struct StreamConfig {
    VideoCodec codec = VideoCodec::Auto;
    std::uint16_t width = 1920;
    std::uint16_t height = 1080;
    std::uint8_t fps = 60;
    std::uint32_t bitrateKbps = 16000;
    std::uint16_t gopMs = 2000;
    RateControl rc = RateControl::Cbr;
    std::uint8_t quality = 3;
    bool audio = false;
    ScaleMode scale = ScaleMode::Fit;
    std::uint16_t rotation = 0;
    std::uint16_t statsIntervalMs = 500;
    std::uint8_t qosAction = 0;
};

struct StreamConfigAck {
    StreamConfig actual;
    std::optional<std::uint16_t> errorCode;
    std::string errorText;
};

struct StreamStart {
    std::uint32_t sessionTag = 0;
    StreamConfig config;
};

struct StreamStop {
    std::uint8_t reason = 0;
};

struct KeyframeReq {
    std::uint8_t reason = 1;
};

struct NackMessage {
    std::uint32_t frameId = 0;
    Bytes bitmap;
    std::uint8_t reason = 0;
};

struct StatsReport {
    std::uint16_t intervalMs = 500;
    std::uint32_t recvPackets = 0;
    std::uint32_t lostPackets = 0;
    std::uint32_t recoveredPackets = 0;
    std::uint16_t decodeMsAvg = 0;
    std::uint16_t decodeMsMax = 0;
    std::uint16_t renderFps = 0;
    std::uint16_t jitterMs = 0;
    std::uint16_t rttMs = 0;
    std::uint16_t bufferMs = 0;
    std::uint32_t sendKbps = 0;
    std::uint16_t encoderMs = 0;
    std::uint16_t queueMs = 0;
};

// STATS_SNAPSHOT 只携带服务端关心的子集。
struct StatsSnapshot {
    std::uint16_t intervalMs = 500;
    std::uint16_t renderFps = 0;
    std::uint32_t sendKbps = 0;
    std::uint16_t encoderMs = 0;
    std::uint16_t queueMs = 0;
    std::uint16_t rttMs = 0;
    std::uint32_t lostPackets = 0;
    std::uint32_t encoderOutKbps = 0;
};

struct InputEvent {
    InputKind kind = InputKind::Key;
    InputAction action = InputAction::Down;
    std::uint16_t keyCode = 0;
    std::uint16_t scanCode = 0;
    std::uint16_t xNorm = 0;
    std::uint16_t yNorm = 0;
    std::uint8_t buttons = 0;
    std::int16_t wheel = 0;
    std::uint8_t modifiers = 0;
    std::string text;
    std::uint32_t clientTsUs = 0;
    std::uint32_t inputSeq = 0;
};

struct InputAck {
    std::uint32_t inputSeq = 0;
    std::uint32_t dropped = 0;
};

struct ClipboardMessage {
    std::string mime;
    Bytes data;
    ClipboardMode mode = ClipboardMode::Off;
};

struct LayoutRect {
    std::int32_t x = 0;
    std::int32_t y = 0;
    std::uint32_t w = 1920;
    std::uint32_t h = 1080;
};

struct LayoutUpdate {
    std::string targetId;
    LayoutRect rect;
    std::optional<SourceKind> sourceKind;
    std::uint32_t sourceId = 0;
    std::array<std::int32_t, 4> sourceRect{0, 0, 0, 0};
    SourceState sourceState = SourceState::Active;
    SourceReason sourceReason = SourceReason::None;
};

struct LayoutAck {
    std::string targetId;
    LayoutRect rect;
};

struct Ping {
    std::uint64_t t0Us = 0;
};

struct Pong {
    std::uint64_t t0Us = 0;
    std::uint64_t t1Us = 0;
    std::uint64_t t2Us = 0;
};

struct ResumeReq {
    Bytes resumeToken;  // 16 B
    Bytes nonce;        // 16 B（nonceC3）
};

struct ResumeOk {
    std::uint32_t sessionId = 0;
    std::uint32_t sessionTag = 0;
    Bytes nonce;        // 16 B（nonceS2）
    StreamConfig config;
    bool idrPending = false;
    std::uint16_t feedbackPort = kDefaultFeedbackPort;
};

struct DisconnectMessage {
    std::optional<std::uint8_t> reason;
    std::optional<std::uint16_t> errorCode;
    std::string errorText;
};

struct ErrorMessage {
    std::uint16_t errorCode = 0;
    std::string errorText;
};

}  // namespace lsc::protocol
