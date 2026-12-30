#pragma once
// LanScreen 私有二进制协议 v1.1 —— 编解码原语
//
// 事实来源：lan-screen-casting 架构设计（protocol 章节 §1-§10）。
// 本文件是 windows-client 侧的协议实现。若仓库中提供 shared-protocol/cpp 静态库
// （lsc_protocol 目标），可通过 CMake 选项 LSC_USE_SHARED_PROTOCOL 替换连接，
// 接口保持同名同布局，便于双端一致性测试共用 vectors。

#include "core/Types.h"

#include <QByteArray>
#include <QHostAddress>
#include <QString>
#include <QVector>
#include <cstdint>

namespace lsc::proto {

// ---------------------------------------------------------------- 端口与常量
inline constexpr quint16 kDiscoveryPort = 47820;
inline constexpr quint16 kControlPort = 47821;
inline constexpr quint16 kVideoPort = 47822;
inline constexpr quint16 kAudioPort = 47823;
inline constexpr quint16 kFeedbackPort = 47824;

inline constexpr quint16 kControlMagic = 0x4C53;      // 'LS'
inline constexpr quint16 kMediaMagic = 0x5653;        // 'VS'
inline constexpr quint16 kFeedbackMagic = 0x4C46;     // 'LF'
inline constexpr quint32 kDiscoveryMagic = 0x4C534431;  // 'LSD1'
// 协议版本：kProtocolVersion 保持 1（默认值/基础版本常量，保护所有 V1 向量逐字节不变）；
// V2 新增常量按协商结果写入各帧头 version 字节（docs/protocol-v2-contract.md §1/附录 A.3）。
inline constexpr quint8 kProtocolVersion = 1;
inline constexpr quint8 kProtocolVersionV2 = 2;
inline constexpr quint8 kProtocolVersionMin = 1;
inline constexpr quint8 kProtocolVersionMax = 2;

inline constexpr int kControlHeaderSize = 16;
inline constexpr int kMediaHeaderSize = 24;
inline constexpr int kDiscoveryHeaderSize = 12;
inline constexpr int kFeedbackHeaderSize = 20;

// 分片载荷上限：1500B MTU - 28B(IP/UDP) - 24B(媒体头) - 16B(GCM tag) = 1432B。
// 取 1400 留 32B 余量（PPPoE/VPN 的 1492 链路也安全）。旧版对端仍按收到的包实际长度组帧，
// 因此新旧版本可互通（分片更少 → 同样丢包率下每帧更容易凑齐）。
inline constexpr int kMediaPayloadMax = 1160;   // 单 UDP 分片有效载荷（规范 §7：24 + 密文 ≤ 1160 + 16）
inline constexpr int kMediaDatagramMax = 1200;  // 含 24B 头 + 16B GCM tag（规范 §7 总载荷上限）
inline constexpr int kFeedbackDatagramMax = 512;
inline constexpr quint32 kMaxControlBody = 1024u * 1024u;
inline constexpr int kMaxTlvCount = 128;

// 控制帧 flags
inline constexpr quint8 kFlagEncrypted = 0x01;
inline constexpr quint8 kFlagAckReq = 0x02;
inline constexpr quint8 kFlagReply = 0x04;

// 媒体帧 flags
inline constexpr quint8 kFlagKeyframe = 0x01;
inline constexpr quint8 kFlagConfig = 0x02;
inline constexpr quint8 kFlagMarker = 0x04;
inline constexpr quint8 kFlagRetransmit = 0x08;
inline constexpr quint8 kFlagEncryptedMedia = 0x10;
// bit7：FEC parity 包（载荷为 12B FEC 前缀 + parity 字节，恒明文，不置 ENCRYPTED）
inline constexpr quint8 kFlagFec = 0x80;

enum class PayloadType : quint8 { H264 = 1, H265 = 2, Opus = 3 };

// ---------------------------------------------------------------- 消息类型
enum class MsgType : quint8 {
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
    Error = 0x7F
};

// ---------------------------------------------------------------- TLV 标签
enum class Tag : quint16 {
    ProtoMin = 0x0001,
    ProtoMax = 0x0002,
    DeviceId = 0x0003,
    DeviceName = 0x0004,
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
    // TV 显示模式（HELLO 可选）：u16 宽 || u16 高 || u16 刷新率（LE，6B）
    DisplayMode = 0x002B,

    FrameId = 0x0030,
    FragBitmap = 0x0031,
    Reason = 0x0032,

    InputKind = 0x0040,
    Action = 0x0041,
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
    SourceStateTag = 0x0058,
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

    // 协议 V2 新增（tags.md 0x0076-0x0079；全部可选，未知 tag 跳过）
    StatsIntervalMs = 0x0076,   // u16：STREAM_CONFIG/ACK/START，期望 TV 上报 STATS 周期（[50,2000]，默认 500）
    EncoderOutKbps = 0x0077,    // u32：STATS_SNAPSHOT，PC 编码器近 1s 实际输出 kbps（诊断）
    QosAction = 0x0079          // u8：STREAM_START/STREAM_CONFIG_ACK 流内动态降级标志（0..3）
};

// ---------------------------------------------------------------- 错误码
enum ErrorCode : quint16 {
    ErrNone = 0x0000,
    ErrUnsupportedVersion = 0x1001,
    ErrMalformedMessage = 0x1002,
    ErrConsentDenied = 0x1003,
    ErrPairingTimeout = 0x1004,
    ErrAuthFailed = 0x1005,
    ErrDeviceBlocked = 0x1006,
    ErrServerBusy = 0x1007,
    ErrUnsupportedCodec = 0x1008,
    ErrInvalidState = 0x1009,
    ErrRateLimited = 0x100A,
    ErrResumeExpired = 0x100B,
    ErrPairingPolicyUnsupported = 0x100C,
    ErrIdentityMismatch = 0x100D,
    ErrCaptureFailed = 0x2001,
    ErrEncoderFailed = 0x2002,
    ErrNetworkError = 0x2003,
    ErrDecoderFailed = 0x2004,
    ErrSourceLost = 0x2005,
    ErrInputDenied = 0x2006,
    ErrCapacityExceeded = 0x2007,
    ErrPortConflict = 0x2008
};

QString errorText(quint16 code);

// ---------------------------------------------------------------- 能力位（协议 §12）
namespace caps {
constexpr quint64 kH264Dec = 1ULL << 0;
constexpr quint64 kH265Dec = 1ULL << 1;
constexpr quint64 kH264Enc = 1ULL << 2;
constexpr quint64 kH265Enc = 1ULL << 3;
constexpr quint64 kCapAudioOpus = 1ULL << 4;
constexpr quint64 kRes1440p = 1ULL << 8;    // 硬解 ≥2560x1440
constexpr quint64 kRes2160p = 1ULL << 9;    // 硬解 3840x2160@30+
constexpr quint64 kUhd60 = 1ULL << 12;      // 硬解 3840x2160@60
constexpr quint64 kMultiTarget = 1ULL << 13;
}  // namespace caps

// ---------------------------------------------------------------- 字节读写
class ByteWriter {
public:
    void u8(quint8 v) { m_buf.append(char(v)); }
    void u16(quint16 v) {
        m_buf.append(char(v & 0xFF));
        m_buf.append(char((v >> 8) & 0xFF));
    }
    void u32(quint32 v) {
        for (int i = 0; i < 4; ++i) m_buf.append(char((v >> (8 * i)) & 0xFF));
    }
    void u64(quint64 v) {
        for (int i = 0; i < 8; ++i) m_buf.append(char((v >> (8 * i)) & 0xFF));
    }
    void i16(qint16 v) { u16(quint16(v)); }
    void i32(qint32 v) { u32(quint32(v)); }
    void raw(const char* data, int len) { m_buf.append(data, len); }
    void bytes(const QByteArray& b) { m_buf.append(b); }
    void pad(int n) { for (int i = 0; i < n; ++i) m_buf.append('\0'); }
    QByteArray take() { return std::move(m_buf); }
    int size() const { return int(m_buf.size()); }
    const QByteArray& data() const { return m_buf; }

private:
    QByteArray m_buf;
};

class ByteReader {
public:
    explicit ByteReader(const QByteArray& data) : m_data(data) {}
    bool ok() const { return m_ok; }
    int remaining() const { return m_ok ? int(m_data.size()) - m_pos : 0; }
    int pos() const { return m_pos; }

    quint8 u8() {
        if (!need(1)) return 0;
        return quint8(m_data.at(m_pos++));
    }
    quint16 u16() {
        if (!need(2)) return 0;
        const quint16 v = quint16(quint8(m_data.at(m_pos)) | (quint16(quint8(m_data.at(m_pos + 1))) << 8));
        m_pos += 2;
        return v;
    }
    quint32 u32() {
        if (!need(4)) return 0;
        quint32 v = 0;
        for (int i = 0; i < 4; ++i) v |= quint32(quint8(m_data.at(m_pos + i))) << (8 * i);
        m_pos += 4;
        return v;
    }
    quint64 u64() {
        if (!need(8)) return 0;
        quint64 v = 0;
        for (int i = 0; i < 8; ++i) v |= quint64(quint8(m_data.at(m_pos + i))) << (8 * i);
        m_pos += 8;
        return v;
    }
    qint16 i16() { return qint16(u16()); }
    qint32 i32() { return qint32(u32()); }
    QByteArray bytes(int len) {
        if (!need(len)) return {};
        QByteArray out = m_data.mid(m_pos, len);
        m_pos += len;
        return out;
    }
    void skip(int len) {
        if (need(len)) m_pos += len;
    }

private:
    bool need(int n) {
        if (!m_ok) return false;
        if (m_pos + n > int(m_data.size())) {
            m_ok = false;
            return false;
        }
        return true;
    }
    QByteArray m_data;
    int m_pos = 0;
    bool m_ok = true;
};

// ---------------------------------------------------------------- TLV
struct TlvField {
    quint16 tag = 0;
    QByteArray value;
};

class TlvWriter {
public:
    bool addRaw(Tag tag, const QByteArray& value) {
        if (m_count >= kMaxTlvCount) return false;
        ByteWriter head;
        head.u16(quint16(tag));
        head.u16(quint16(value.size()));  // 单 TLV 上限 65535
        if (value.size() > 65535) return false;
        m_w.bytes(head.take());
        m_w.bytes(value);
        ++m_count;
        return true;
    }
    bool addU8(Tag tag, quint8 v) {
        ByteWriter b;
        b.u8(v);
        return addRaw(tag, b.take());
    }
    bool addU16(Tag tag, quint16 v) {
        ByteWriter b;
        b.u16(v);
        return addRaw(tag, b.take());
    }
    bool addU32(Tag tag, quint32 v) {
        ByteWriter b;
        b.u32(v);
        return addRaw(tag, b.take());
    }
    bool addU64(Tag tag, quint64 v) {
        ByteWriter b;
        b.u64(v);
        return addRaw(tag, b.take());
    }
    bool addI16(Tag tag, qint16 v) {
        ByteWriter b;
        b.i16(v);
        return addRaw(tag, b.take());
    }
    bool addI32(Tag tag, qint32 v) {
        ByteWriter b;
        b.i32(v);
        return addRaw(tag, b.take());
    }
    bool addStr(Tag tag, const QString& s) { return addRaw(tag, s.toUtf8()); }
    bool addBytes(Tag tag, const QByteArray& b) { return addRaw(tag, b); }

    bool full() const { return m_count >= kMaxTlvCount; }
    int count() const { return m_count; }
    QByteArray take() { return m_w.take(); }

private:
    ByteWriter m_w;
    int m_count = 0;
};

// 一次性解析整条 TLV body；失败（越界/数量超限/嵌套超限）返回 false。
bool parseTlv(const QByteArray& body, QVector<TlvField>* out, int maxFields = kMaxTlvCount);

const TlvField* findTlv(const QVector<TlvField>& fields, Tag tag);
quint8 tlvU8(const QVector<TlvField>& fields, Tag tag, quint8 defaultValue = 0);
quint16 tlvU16(const QVector<TlvField>& fields, Tag tag, quint16 defaultValue = 0);
quint32 tlvU32(const QVector<TlvField>& fields, Tag tag, quint32 defaultValue = 0);
quint64 tlvU64(const QVector<TlvField>& fields, Tag tag, quint64 defaultValue = 0);
qint32 tlvI32(const QVector<TlvField>& fields, Tag tag, qint32 defaultValue = 0);
QString tlvStr(const QVector<TlvField>& fields, Tag tag, const QString& defaultValue = {});
QByteArray tlvBytes(const QVector<TlvField>& fields, Tag tag);

// ---------------------------------------------------------------- 控制帧头
struct ControlFrame {
    quint8 version = kProtocolVersion;  // 帧头 version 字节（V1=1；V2 会话握手后=2，HELLO/HELLO_ACK 固定 1）
    quint8 type = 0;
    quint32 seq = 0;
    quint8 flags = 0;
    quint16 status = 0;
    QByteArray body;  // ENCRYPTED 时含 16B tag

    QByteArray encodeHeader() const;
    static bool parseHeader(const QByteArray& header16, ControlFrame* out);

    bool encrypted() const { return (flags & kFlagEncrypted) != 0; }
    MsgType msgType() const { return MsgType(type); }
};

QByteArray buildControlFrame(MsgType type, quint32 seq, quint8 flags, quint16 status, const QByteArray& body,
                             quint8 version = kProtocolVersion);

// ---------------------------------------------------------------- 媒体包
struct MediaHeader {
    quint8 version = kProtocolVersion;  // 头 version 字节（V1=1；V2 会话=2，同时决定 GCM AAD 是否掩 RETRANSMIT）
    quint8 flags = 0;
    PayloadType payloadType = PayloadType::H264;
    quint32 sessionTag = 0;
    quint32 packetSeq = 0;
    quint32 frameId = 0;
    quint16 fragIndex = 0;
    quint16 fragCount = 1;
    quint32 sendTsUs = 0;

    QByteArray encode() const;
    static bool parse(const QByteArray& header24, MediaHeader* out);
};

QByteArray buildMediaDatagram(const MediaHeader& h, const QByteArray& payload);

struct MediaFragmentPlan {
    int fragCount = 1;
    int fragSize = kMediaPayloadMax;
};
MediaFragmentPlan planFragments(int frameBytes);

// ---------------------------------------------------------------- 反馈包
struct FeedbackPacket {
    enum Type : quint8 { Nack = 1, KeyframeReq = 2, StatsFast = 3 };
    quint8 version = kProtocolVersion;  // 头 version 字节：接受 1/2（TV V2 会话发 STATS_FAST 用 2）
    quint8 type = Nack;
    quint32 sessionTag = 0;
    quint32 feedbackSeq = 0;
    quint32 frameId = 0;
    quint16 reason = 0;
    QByteArray bitmap;
};

QByteArray buildFeedbackPacket(const FeedbackPacket& p);  // 不含 HMAC
bool parseFeedbackPacket(const QByteArray& datagram, FeedbackPacket* out);  // 不含 HMAC 校验

// ---------------------------------------------------------------- 发现报文
struct DiscoveryMessage {
    enum Type : quint8 { Probe = 1, Announce = 2, Bye = 3 };
    quint8 type = Probe;
    quint32 requestId = 0;
    QByteArray serverId;   // 16B
    QString alias;
    quint16 protoMin = 1;
    quint16 protoMax = 1;
    quint16 tcpPort = kControlPort;
    QByteArray fingerprint;  // 32B
    quint8 consent = 0;
};

QByteArray encodeDiscovery(const DiscoveryMessage& m);
bool decodeDiscovery(const QByteArray& datagram, DiscoveryMessage* out);

// ---------------------------------------------------------------- 消息载荷
struct HelloInfo {
    quint16 protoMin = 1;
    quint16 protoMax = 1;
    QByteArray deviceId;
    QByteArray ephPub;       // 65B
    QByteArray nonce;        // 16B
    QByteArray identityPub;  // 65B
    quint16 mediaPort = kVideoPort;
    // 能力位（协议 §12，HELLO 中为可选字段；旧端省略时为 0）
    quint64 caps = 0;
    // TV 显示模式（0x002B，可选；旧端省略时为 0）：屏幕支持的最高 宽x高@刷新率
    quint16 displayWidth = 0;
    quint16 displayHeight = 0;
    quint16 displayHz = 0;
};

QByteArray encodeHello(const HelloInfo& h);
bool decodeHello(const QByteArray& body, HelloInfo* out);

struct StreamConfigAck {
    StreamConfig config;
    quint16 errorCode = 0;
    QString errorText;
};

QByteArray encodeStreamConfig(const StreamConfig& c);
bool decodeStreamConfig(const QByteArray& body, StreamConfig* out);
QByteArray encodeStreamConfigAck(const StreamConfig& c, quint16 err = 0, const QString& text = {});
bool decodeStreamConfigAck(const QByteArray& body, StreamConfigAck* out);

// 输入事件（android KeyCode → Windows 映射在 input/InputInjector 内完成）
struct InputEventMsg {
    quint8 kind = 0;   // 1 key / 2 mouse / 3 wheel / 4 text / 5 gamepad / 6 release（spec/tags.md 0x0040）
    quint8 action = 0; // 0 down / 1 up / 2 move / 3 click / 4 release（spec/tags.md 0x0041）
    quint16 keyCode = 0;
    quint16 scanCode = 0;
    quint16 xNorm = 0;
    quint16 yNorm = 0;
    quint8 buttons = 0;
    qint16 wheel = 0;
    quint8 modifiers = 0;
    QString text;
    quint32 clientTsUs = 0;
    quint32 inputSeq = 0;
};

QByteArray encodeInputEvent(const InputEventMsg& e);
bool decodeInputEvent(const QByteArray& body, InputEventMsg* out);

QByteArray encodeStatsReport(const SessionStats& s);
bool decodeStatsReport(const QByteArray& body, SessionStats* out);

QByteArray encodeLayoutUpdate(const ScreenTarget& t, quint8 reason = 0);
bool decodeLayoutUpdate(const QByteArray& body, ScreenTarget* out, quint8* reason);

QByteArray encodeError(quint16 code, const QString& text, quint32 retryAfterMs = 0);
bool decodeError(const QByteArray& body, quint16* code, QString* text);

// ---------------------------------------------------------------- 握手辅助
struct TranscriptInput {
    quint16 proto = 1;
    QByteArray serverId;
    QByteArray deviceId;
    QByteArray identityPubS;
    QByteArray identityPubC;
    QByteArray ephPubS;
    QByteArray ephPubC;
    QByteArray nonceS;
    QByteArray nonceC;
    quint8 pairingPolicy = 1;
};
QByteArray transcriptHash(const TranscriptInput& in);
QString pairingCode(const QByteArray& transcript);  // 6 位十进制

// 握手密钥派生（规范 §6.4–§6.6）：ControlServer 与 selftest 共享向量门禁共用同一实现。
QByteArray pairingSecret(const QByteArray& ecdhShared, const QByteArray& transcript);
QByteArray combinePsk(const QByteArray& storedPsk, const QByteArray& secret,
                      const QByteArray& transcript);
// PAIR_CONFIRM/PAIR_RESULT 证明：HMAC(psk, prefix || transcript || type || u16le(len) || body)
QByteArray pairProof(const QByteArray& psk, bool client, const QByteArray& transcript,
                     quint8 msgType, const QByteArray& bodyWithoutProof);
// AUTH_REQ 证明：HMAC(psk, "LSAUTH1" || deviceId || nonceC2 || nonceS)
QByteArray authProof(const QByteArray& psk, const QByteArray& deviceId,
                     const QByteArray& nonceC2, const QByteArray& nonceS);

QString fingerprintHex(const QByteArray& identityPub);  // FP-FULL：64 位小写 hex，8 组 × 8
QString compactFingerprint(const QByteArray& identityPub);  // FP-COMPACT：前 16 位，4 组 × 4

}  // namespace lsc::proto

Q_DECLARE_METATYPE(lsc::proto::InputEventMsg)
