// LanScreen 协议库 — 控制消息编解码实现
//
// 编码顺序：所有消息按 tag 升序写出（规范顺序），保证双端逐字节可比。
// 解码：必需字段缺失 → MissingField；长度/值域非法 → BadLength / OutOfRange。
#include "lsc/protocol/codec.h"

#include <algorithm>

namespace lsc::protocol {

// ---------- 名称与分类 ----------

const char *messageTypeName(MessageType type) noexcept {
    switch (type) {
        case MessageType::Hello: return "HELLO";
        case MessageType::HelloAck: return "HELLO_ACK";
        case MessageType::PairConfirm: return "PAIR_CONFIRM";
        case MessageType::PairResult: return "PAIR_RESULT";
        case MessageType::AuthReq: return "AUTH_REQ";
        case MessageType::AuthOk: return "AUTH_OK";
        case MessageType::AuthFail: return "AUTH_FAIL";
        case MessageType::StreamConfig: return "STREAM_CONFIG";
        case MessageType::StreamConfigAck: return "STREAM_CONFIG_ACK";
        case MessageType::StreamStart: return "STREAM_START";
        case MessageType::StreamStop: return "STREAM_STOP";
        case MessageType::KeyframeReq: return "KEYFRAME_REQ";
        case MessageType::Nack: return "NACK";
        case MessageType::StatsReport: return "STATS_REPORT";
        case MessageType::StatsSnapshot: return "STATS_SNAPSHOT";
        case MessageType::InputEvent: return "INPUT_EVENT";
        case MessageType::InputAck: return "INPUT_ACK";
        case MessageType::Clipboard: return "CLIPBOARD";
        case MessageType::LayoutUpdate: return "LAYOUT_UPDATE";
        case MessageType::LayoutAck: return "LAYOUT_ACK";
        case MessageType::Ping: return "PING";
        case MessageType::Pong: return "PONG";
        case MessageType::ResumeReq: return "RESUME_REQ";
        case MessageType::ResumeOk: return "RESUME_OK";
        case MessageType::Disconnect: return "DISCONNECT";
        case MessageType::Error: return "ERROR";
    }
    return "UNKNOWN";
}

bool isKnownMessageType(std::uint8_t type) noexcept {
    switch (static_cast<MessageType>(type)) {
        case MessageType::Hello:
        case MessageType::HelloAck:
        case MessageType::PairConfirm:
        case MessageType::PairResult:
        case MessageType::AuthReq:
        case MessageType::AuthOk:
        case MessageType::AuthFail:
        case MessageType::StreamConfig:
        case MessageType::StreamConfigAck:
        case MessageType::StreamStart:
        case MessageType::StreamStop:
        case MessageType::KeyframeReq:
        case MessageType::Nack:
        case MessageType::StatsReport:
        case MessageType::StatsSnapshot:
        case MessageType::InputEvent:
        case MessageType::InputAck:
        case MessageType::Clipboard:
        case MessageType::LayoutUpdate:
        case MessageType::LayoutAck:
        case MessageType::Ping:
        case MessageType::Pong:
        case MessageType::ResumeReq:
        case MessageType::ResumeOk:
        case MessageType::Disconnect:
        case MessageType::Error:
            return true;
    }
    return false;
}

bool isPlaintextMessage(MessageType type) noexcept {
    return type == MessageType::Hello || type == MessageType::HelloAck ||
           type == MessageType::AuthFail;
}

const char *errorCodeName(ErrorCode code) noexcept {
    switch (code) {
        case ErrorCode::UnsupportedVersion: return "UNSUPPORTED_VERSION";
        case ErrorCode::MalformedMessage: return "MALFORMED_MESSAGE";
        case ErrorCode::ConsentDenied: return "CONSENT_DENIED";
        case ErrorCode::PairingTimeout: return "PAIRING_TIMEOUT";
        case ErrorCode::AuthFailed: return "AUTH_FAILED";
        case ErrorCode::DeviceBlocked: return "DEVICE_BLOCKED";
        case ErrorCode::ServerBusy: return "SERVER_BUSY";
        case ErrorCode::UnsupportedCodec: return "UNSUPPORTED_CODEC";
        case ErrorCode::InvalidState: return "INVALID_STATE";
        case ErrorCode::RateLimited: return "RATE_LIMITED";
        case ErrorCode::ResumeExpired: return "RESUME_EXPIRED";
        case ErrorCode::PairingPolicyUnsupported: return "PAIRING_POLICY_UNSUPPORTED";
        case ErrorCode::IdentityMismatch: return "IDENTITY_MISMATCH";
        case ErrorCode::CaptureFailed: return "CAPTURE_FAILED";
        case ErrorCode::EncoderFailed: return "ENCODER_FAILED";
        case ErrorCode::NetworkError: return "NETWORK_ERROR";
        case ErrorCode::DecoderFailed: return "DECODER_FAILED";
        case ErrorCode::SourceLost: return "SOURCE_LOST";
        case ErrorCode::InputDenied: return "INPUT_DENIED";
        case ErrorCode::CapacityExceeded: return "CAPACITY_EXCEEDED";
        case ErrorCode::PortConflict: return "PORT_CONFLICT";
    }
    return "UNKNOWN";
}

ErrorCode errorCodeFor(Status status) noexcept {
    switch (status) {
        case Status::AuthFailed:
        case Status::CryptoFailed:
            return ErrorCode::AuthFailed;
        case Status::BadSession:
        case Status::Replay:
            return ErrorCode::ResumeExpired;
        case Status::Unsupported:
            return ErrorCode::UnsupportedVersion;
        default:
            return ErrorCode::MalformedMessage;
    }
}

// ---------- 控制帧头 ----------

Bytes ControlHeader::encode() const {
    Bytes out;
    out.reserve(kControlHeaderSize);
    writeU16(out, kControlMagic);
    writeU8(out, version);
    writeU8(out, type);
    writeU32(out, bodyLen);
    writeU32(out, seq);
    writeU8(out, flags);
    writeU8(out, 0);
    writeU16(out, status);
    return out;
}

Result<ControlHeader> ControlHeader::decode(ByteView data) {
    if (data.size() < kControlHeaderSize) return Status::Truncated;
    ByteReader reader(data);
    std::uint16_t magic = 0;
    std::uint8_t reserved = 0;
    ControlHeader header;
    if (!reader.readU16(magic) || magic != kControlMagic) return Status::BadMagic;
    if (!reader.readU8(header.version)) return Status::Truncated;
    if (header.version != kProtocolVersion && header.version != kProtocolVersionV2)
        return Status::BadVersion;
    if (!reader.readU8(header.type)) return Status::Truncated;
    if (!isKnownMessageType(header.type)) return Status::BadType;
    if (!reader.readU32(header.bodyLen)) return Status::Truncated;
    // 单条控制消息 body ≤ 1 MiB（规范 §4）；公共入口必须与 Kotlin 一致地拒绝超长 bodyLen
    if (header.bodyLen > kMaxControlBody) return Status::BadLength;
    if (!reader.readU32(header.seq)) return Status::Truncated;
    if (!reader.readU8(header.flags)) return Status::Truncated;
    if (!reader.readU8(reserved)) return Status::Truncated;
    if (reserved != 0) return Status::BadLength;
    if (!reader.readU16(header.status)) return Status::Truncated;
    if (header.flags & ~(kFlagEncrypted | kFlagAckReq | kFlagReply)) return Status::BadLength;
    return header;
}

// ---------- 校验 ----------

bool isValidRotation(std::uint16_t rotation) noexcept {
    return rotation == 0 || rotation == 90 || rotation == 180 || rotation == 270;
}

bool isValidPairingPolicy(std::uint8_t policy) noexcept {
    return policy == static_cast<std::uint8_t>(PairingPolicy::Sas) ||
           policy == static_cast<std::uint8_t>(PairingPolicy::Pin);
}

bool isValidRect(const LayoutRect &rect) noexcept {
    return rect.w >= 1 && rect.w <= 7680 && rect.h >= 1 && rect.h <= 4320;
}

bool isValidStreamConfig(const StreamConfig &c) noexcept {
    return static_cast<std::uint8_t>(c.codec) <= 2 && c.width >= 640 && c.width <= 3840 &&
           c.height >= 360 && c.height <= 2160 && c.fps >= 24 && c.fps <= 60 &&
           c.bitrateKbps >= 1000 && c.bitrateKbps <= 50000 && c.gopMs <= 10000 &&
           static_cast<std::uint8_t>(c.rc) <= 1 && c.quality >= 1 && c.quality <= 5 &&
           static_cast<std::uint8_t>(c.scale) <= 2 && isValidRotation(c.rotation) &&
           c.statsIntervalMs >= 50 && c.statsIntervalMs <= 2000 && c.qosAction <= 3;
}

// ---------- 内部读取辅助 ----------

namespace {

bool requireField(const TlvReader &reader, Tag tag, Status &status) {
    if (!reader.find(tag)) {
        status = Status::MissingField;
        return false;
    }
    return true;
}

// 读取布尔：必须为 0/1。
std::optional<bool> readBool(const TlvReader &reader, Tag tag, Status &status) {
    auto v = tlvU8(reader, tag, status);
    if (!v) return std::nullopt;
    if (*v > 1) {
        status = Status::InvalidEncoding;
        return std::nullopt;
    }
    return *v == 1;
}

// 读取固定长度字节串。
std::optional<Bytes> readFixed(const TlvReader &reader, Tag tag, std::size_t len, Status &status) {
    auto v = reader.find(tag);
    if (!v) return std::nullopt;
    if (v->size() != len) {
        status = Status::BadLength;
        return std::nullopt;
    }
    return Bytes(v->begin(), v->end());
}

bool requireFixed(const TlvReader &reader, Tag tag, std::size_t len, Status &status) {
    if (!requireField(reader, tag, status)) return false;
    if (reader.find(tag)->size() != len) {
        status = Status::BadLength;
        return false;
    }
    return true;
}

}  // namespace

// ---------- 流配置 ----------

void writeStreamConfig(TlvWriter &writer, const StreamConfig &c) {
    writer.putU8(Tag::Codec, static_cast<std::uint8_t>(c.codec));
    writer.putU16(Tag::Width, c.width);
    writer.putU16(Tag::Height, c.height);
    writer.putU8(Tag::Fps, c.fps);
    writer.putU32(Tag::BitrateKbps, c.bitrateKbps);
    writer.putU16(Tag::GopMs, c.gopMs);
    writer.putU8(Tag::RcMode, static_cast<std::uint8_t>(c.rc));
    writer.putU8(Tag::Quality, c.quality);
    writer.putBool(Tag::Audio, c.audio);
    writer.putU8(Tag::ScaleMode, static_cast<std::uint8_t>(c.scale));
    writer.putU16(Tag::Rotation, c.rotation);
    // V2 可选字段：仅非默认值才写，保证 V1 向量重编码逐字节一致。
    if (c.statsIntervalMs != 500) writer.putU16(Tag::StatsIntervalMs, c.statsIntervalMs);
    if (c.qosAction != 0) writer.putU8(Tag::QosAction, c.qosAction);
}

Result<StreamConfig> readStreamConfig(const TlvReader &reader) {
    Status st = Status::Ok;
    StreamConfig c;

    if (!requireField(reader, Tag::Codec, st) || !requireField(reader, Tag::Width, st) ||
        !requireField(reader, Tag::Height, st) || !requireField(reader, Tag::Fps, st) ||
        !requireField(reader, Tag::BitrateKbps, st)) {
        return st;
    }

    const auto codec = tlvU8(reader, Tag::Codec, st);
    if (!codec || st != Status::Ok) return st;
    c.codec = static_cast<VideoCodec>(*codec);

    const auto width = tlvU16(reader, Tag::Width, st);
    if (!width || st != Status::Ok) return st;
    c.width = *width;

    const auto height = tlvU16(reader, Tag::Height, st);
    if (!height || st != Status::Ok) return st;
    c.height = *height;

    const auto fps = tlvU8(reader, Tag::Fps, st);
    if (!fps || st != Status::Ok) return st;
    c.fps = *fps;

    const auto bitrate = tlvU32(reader, Tag::BitrateKbps, st);
    if (!bitrate || st != Status::Ok) return st;
    c.bitrateKbps = *bitrate;

    if (auto v = tlvU16(reader, Tag::GopMs, st)) c.gopMs = *v;
    if (st != Status::Ok) return st;

    if (auto v = tlvU8(reader, Tag::RcMode, st)) c.rc = static_cast<RateControl>(*v);
    if (st != Status::Ok) return st;

    if (auto v = tlvU8(reader, Tag::Quality, st)) c.quality = *v;
    if (st != Status::Ok) return st;

    if (auto v = readBool(reader, Tag::Audio, st)) c.audio = *v;
    if (st != Status::Ok) return st;

    if (auto v = tlvU8(reader, Tag::ScaleMode, st)) c.scale = static_cast<ScaleMode>(*v);
    if (st != Status::Ok) return st;

    if (auto v = tlvU16(reader, Tag::Rotation, st)) c.rotation = *v;
    if (st != Status::Ok) return st;

    if (auto v = tlvU16(reader, Tag::StatsIntervalMs, st)) {
        if (*v >= 50 && *v <= 2000) c.statsIntervalMs = *v;
    }
    if (st != Status::Ok) return st;

    if (auto v = tlvU8(reader, Tag::QosAction, st)) {
        if (*v <= 3) c.qosAction = *v;
    }
    if (st != Status::Ok) return st;

    if (!isValidStreamConfig(c)) return Status::OutOfRange;
    return c;
}

Bytes encodeStreamConfig(const StreamConfig &msg) {
    TlvWriter w;
    writeStreamConfig(w, msg);
    return w.bytes();
}

Result<StreamConfig> decodeStreamConfig(ByteView body) {
    TlvReader r(body);
    if (!r.ok()) return r.status();
    return readStreamConfig(r);
}

// ---------- HELLO / HELLO_ACK ----------

Bytes encodeHello(const Hello &msg) {
    TlvWriter w;
    w.putU16(Tag::ProtoMin, msg.protoMin);
    w.putU16(Tag::ProtoMax, msg.protoMax);
    w.putBytes(Tag::DeviceId, msg.deviceId);
    w.putBytes(Tag::EphPub, msg.ephPub);
    w.putBytes(Tag::Nonce, msg.nonce);
    w.putU16(Tag::MediaPort, msg.mediaPort);
    w.putBytes(Tag::IdentityPub, msg.identityPub);
    return w.bytes();
}

Result<Hello> decodeHello(ByteView body) {
    TlvReader r(body);
    if (!r.ok()) return r.status();
    Status st = Status::Ok;
    Hello m;

    auto protoMin = tlvU16(r, Tag::ProtoMin, st);
    if (!protoMin) return st == Status::Ok ? Status::MissingField : st;
    m.protoMin = *protoMin;

    auto protoMax = tlvU16(r, Tag::ProtoMax, st);
    if (!protoMax) return st == Status::Ok ? Status::MissingField : st;
    m.protoMax = *protoMax;
    if (m.protoMin > m.protoMax) return Status::OutOfRange;

    if (!requireFixed(r, Tag::DeviceId, 16, st)) return st;
    if (!requireFixed(r, Tag::EphPub, 65, st)) return st;
    if (!requireFixed(r, Tag::Nonce, 16, st)) return st;
    if (!requireFixed(r, Tag::IdentityPub, 65, st)) return st;

    auto mediaPort = tlvU16(r, Tag::MediaPort, st);
    if (!mediaPort) return st == Status::Ok ? Status::MissingField : st;
    m.mediaPort = *mediaPort;

    // 公钥必须是 0x04 开头的非压缩点
    auto eph = r.find(Tag::EphPub);
    auto id = r.find(Tag::IdentityPub);
    if ((*eph)[0] != 0x04 || (*id)[0] != 0x04) return Status::InvalidEncoding;

    m.deviceId = Bytes(r.find(Tag::DeviceId)->begin(), r.find(Tag::DeviceId)->end());
    m.ephPub = Bytes(eph->begin(), eph->end());
    m.nonce = Bytes(r.find(Tag::Nonce)->begin(), r.find(Tag::Nonce)->end());
    m.identityPub = Bytes(id->begin(), id->end());
    return m;
}

Bytes encodeHelloAck(const HelloAck &msg) {
    TlvWriter w;
    w.putU16(Tag::ProtoMin, msg.protoMin);
    w.putU16(Tag::ProtoMax, msg.protoMax);
    w.putBytes(Tag::DeviceId, msg.serverId);
    w.putBytes(Tag::EphPub, msg.ephPub);
    w.putBytes(Tag::Nonce, msg.nonce);
    w.putU8(Tag::PairingPolicy, static_cast<std::uint8_t>(msg.pairingPolicy));
    w.putBytes(Tag::IdentityPub, msg.identityPub);
    w.putBytes(Tag::IdentitySig, msg.identitySig);
    w.putBytes(Tag::Fingerprint, msg.fingerprint);
    if (msg.feedbackPort) w.putU16(Tag::FeedbackPort, *msg.feedbackPort);
    return w.bytes();
}

Result<HelloAck> decodeHelloAck(ByteView body) {
    TlvReader r(body);
    if (!r.ok()) return r.status();
    Status st = Status::Ok;
    HelloAck m;

    auto protoMin = tlvU16(r, Tag::ProtoMin, st);
    if (!protoMin) return st == Status::Ok ? Status::MissingField : st;
    m.protoMin = *protoMin;

    auto protoMax = tlvU16(r, Tag::ProtoMax, st);
    if (!protoMax) return st == Status::Ok ? Status::MissingField : st;
    m.protoMax = *protoMax;

    if (!requireFixed(r, Tag::DeviceId, 16, st)) return st;
    if (!requireFixed(r, Tag::EphPub, 65, st)) return st;
    if (!requireFixed(r, Tag::Nonce, 16, st)) return st;
    if (!requireFixed(r, Tag::IdentityPub, 65, st)) return st;
    if (!requireFixed(r, Tag::IdentitySig, 64, st)) return st;
    if (!requireFixed(r, Tag::Fingerprint, 32, st)) return st;

    auto policy = tlvU8(r, Tag::PairingPolicy, st);
    if (!policy) return st == Status::Ok ? Status::MissingField : st;
    if (!isValidPairingPolicy(*policy)) return Status::OutOfRange;
    m.pairingPolicy = static_cast<PairingPolicy>(*policy);

    if (auto v = tlvU16(r, Tag::FeedbackPort, st)) m.feedbackPort = *v;
    if (st != Status::Ok) return st;

    m.serverId = Bytes(r.find(Tag::DeviceId)->begin(), r.find(Tag::DeviceId)->end());
    m.ephPub = Bytes(r.find(Tag::EphPub)->begin(), r.find(Tag::EphPub)->end());
    m.nonce = Bytes(r.find(Tag::Nonce)->begin(), r.find(Tag::Nonce)->end());
    m.identityPub = Bytes(r.find(Tag::IdentityPub)->begin(), r.find(Tag::IdentityPub)->end());
    m.identitySig = Bytes(r.find(Tag::IdentitySig)->begin(), r.find(Tag::IdentitySig)->end());
    m.fingerprint = Bytes(r.find(Tag::Fingerprint)->begin(), r.find(Tag::Fingerprint)->end());
    if (m.ephPub[0] != 0x04 || m.identityPub[0] != 0x04) return Status::InvalidEncoding;
    return m;
}

// ---------- 配对 / 认证 ----------

Bytes encodePairConfirm(const PairConfirm &msg) {
    TlvWriter w;
    w.putBytes(Tag::DeviceId, msg.deviceId);
    w.putString(Tag::DeviceName, msg.deviceName);
    w.putString(Tag::Model, msg.model);
    w.putString(Tag::AppVersion, msg.appVersion);
    w.putU16(Tag::AndroidSdk, msg.androidSdk);
    w.putU64(Tag::Caps, msg.caps);
    w.putBool(Tag::SasAck, msg.sasAck);
    w.putBytes(Tag::Proof, msg.proof);
    return w.bytes();
}

Result<PairConfirm> decodePairConfirm(ByteView body) {
    TlvReader r(body);
    if (!r.ok()) return r.status();
    Status st = Status::Ok;
    PairConfirm m;

    if (!requireFixed(r, Tag::DeviceId, 16, st)) return st;
    if (!requireFixed(r, Tag::Proof, 32, st)) return st;

    m.deviceId = Bytes(r.find(Tag::DeviceId)->begin(), r.find(Tag::DeviceId)->end());
    m.proof = Bytes(r.find(Tag::Proof)->begin(), r.find(Tag::Proof)->end());

    if (auto v = tlvString(r, Tag::DeviceName, st, 64)) m.deviceName = *v;
    if (st != Status::Ok) return st;
    if (auto v = tlvString(r, Tag::Model, st, 64)) m.model = *v;
    if (st != Status::Ok) return st;
    if (auto v = tlvString(r, Tag::AppVersion, st, 32)) m.appVersion = *v;
    if (st != Status::Ok) return st;
    if (auto v = tlvU16(r, Tag::AndroidSdk, st)) m.androidSdk = *v;
    if (st != Status::Ok) return st;
    if (auto v = tlvU64(r, Tag::Caps, st)) m.caps = *v;
    if (st != Status::Ok) return st;
    if (auto v = readBool(r, Tag::SasAck, st)) m.sasAck = *v;
    if (st != Status::Ok) return st;
    return m;
}

Bytes encodePairResult(const PairResult &msg) {
    TlvWriter w;
    w.putBytes(Tag::DeviceId, msg.serverId);
    w.putString(Tag::DeviceName, msg.alias);
    w.putString(Tag::Model, msg.model);
    w.putU64(Tag::Caps, msg.caps);
    w.putBool(Tag::Trusted, msg.trusted);
    w.putBytes(Tag::Proof, msg.proof);
    return w.bytes();
}

Result<PairResult> decodePairResult(ByteView body) {
    TlvReader r(body);
    if (!r.ok()) return r.status();
    Status st = Status::Ok;
    PairResult m;

    if (!requireFixed(r, Tag::DeviceId, 16, st)) return st;
    if (!requireFixed(r, Tag::Proof, 32, st)) return st;

    m.serverId = Bytes(r.find(Tag::DeviceId)->begin(), r.find(Tag::DeviceId)->end());
    m.proof = Bytes(r.find(Tag::Proof)->begin(), r.find(Tag::Proof)->end());

    if (auto v = tlvString(r, Tag::DeviceName, st, 64)) m.alias = *v;
    if (st != Status::Ok) return st;
    if (auto v = tlvString(r, Tag::Model, st, 64)) m.model = *v;
    if (st != Status::Ok) return st;
    if (auto v = tlvU64(r, Tag::Caps, st)) m.caps = *v;
    if (st != Status::Ok) return st;
    if (auto v = readBool(r, Tag::Trusted, st)) m.trusted = *v;
    if (st != Status::Ok) return st;
    return m;
}

Bytes encodeAuthReq(const AuthReq &msg) {
    TlvWriter w;
    w.putBytes(Tag::DeviceId, msg.deviceId);
    w.putBytes(Tag::Nonce, msg.nonce);
    w.putU64(Tag::Caps, msg.caps);
    w.putU16(Tag::MediaPort, msg.mediaPort);
    w.putBytes(Tag::Proof, msg.proof);
    return w.bytes();
}

Result<AuthReq> decodeAuthReq(ByteView body) {
    TlvReader r(body);
    if (!r.ok()) return r.status();
    Status st = Status::Ok;
    AuthReq m;

    if (!requireFixed(r, Tag::DeviceId, 16, st)) return st;
    if (!requireFixed(r, Tag::Nonce, 16, st)) return st;
    if (!requireFixed(r, Tag::Proof, 32, st)) return st;

    m.deviceId = Bytes(r.find(Tag::DeviceId)->begin(), r.find(Tag::DeviceId)->end());
    m.nonce = Bytes(r.find(Tag::Nonce)->begin(), r.find(Tag::Nonce)->end());
    m.proof = Bytes(r.find(Tag::Proof)->begin(), r.find(Tag::Proof)->end());

    if (auto v = tlvU64(r, Tag::Caps, st)) m.caps = *v;
    if (st != Status::Ok) return st;
    if (auto v = tlvU16(r, Tag::MediaPort, st)) m.mediaPort = *v;
    if (st != Status::Ok) return st;
    return m;
}

Bytes encodeAuthOk(const AuthOk &msg) {
    TlvWriter w;
    w.putU32(Tag::SessionId, msg.sessionId);
    w.putU32(Tag::SessionTag, msg.sessionTag);
    w.putBytes(Tag::ResumeToken, msg.resumeToken);
    w.putU16(Tag::HeartbeatMs, msg.heartbeatMs);
    w.putU64(Tag::ServerTimeMs, msg.serverTimeMs);
    w.putU32(Tag::MaxBitrateKbps, msg.maxBitrateKbps);
    w.putU64(Tag::CapsGranted, msg.capsGranted);
    w.putU16(Tag::FeedbackPort, msg.feedbackPort);
    return w.bytes();
}

Result<AuthOk> decodeAuthOk(ByteView body) {
    TlvReader r(body);
    if (!r.ok()) return r.status();
    Status st = Status::Ok;
    AuthOk m;

    if (!requireFixed(r, Tag::ResumeToken, 16, st)) return st;
    auto sessionId = tlvU32(r, Tag::SessionId, st);
    if (!sessionId) return st == Status::Ok ? Status::MissingField : st;
    m.sessionId = *sessionId;
    auto sessionTag = tlvU32(r, Tag::SessionTag, st);
    if (!sessionTag) return st == Status::Ok ? Status::MissingField : st;
    m.sessionTag = *sessionTag;
    m.resumeToken = Bytes(r.find(Tag::ResumeToken)->begin(), r.find(Tag::ResumeToken)->end());

    if (auto v = tlvU16(r, Tag::HeartbeatMs, st)) m.heartbeatMs = *v;
    if (st != Status::Ok) return st;
    if (auto v = tlvU64(r, Tag::ServerTimeMs, st)) m.serverTimeMs = *v;
    if (st != Status::Ok) return st;
    if (auto v = tlvU32(r, Tag::MaxBitrateKbps, st)) m.maxBitrateKbps = *v;
    if (st != Status::Ok) return st;
    if (auto v = tlvU64(r, Tag::CapsGranted, st)) m.capsGranted = *v;
    if (st != Status::Ok) return st;
    if (auto v = tlvU16(r, Tag::FeedbackPort, st)) m.feedbackPort = *v;
    if (st != Status::Ok) return st;
    return m;
}

Bytes encodeAuthFail(const AuthFail &msg) {
    TlvWriter w;
    w.putU16(Tag::ErrorCode, msg.errorCode);
    w.putString(Tag::ErrorText, msg.errorText);
    if (msg.retryAfterMs) w.putU32(Tag::RetryAfterMs, *msg.retryAfterMs);
    return w.bytes();
}

Result<AuthFail> decodeAuthFail(ByteView body) {
    TlvReader r(body);
    if (!r.ok()) return r.status();
    Status st = Status::Ok;
    AuthFail m;

    auto code = tlvU16(r, Tag::ErrorCode, st);
    if (!code) return st == Status::Ok ? Status::MissingField : st;
    m.errorCode = *code;

    if (auto v = tlvString(r, Tag::ErrorText, st, kMaxErrorTextBytes)) m.errorText = *v;
    if (st != Status::Ok) return st;
    if (auto v = tlvU32(r, Tag::RetryAfterMs, st)) m.retryAfterMs = *v;
    if (st != Status::Ok) return st;
    return m;
}

// ---------- 流控 ----------

Bytes encodeStreamConfigAck(const StreamConfigAck &msg) {
    TlvWriter w;
    if (msg.errorCode) w.putU16(Tag::ErrorCode, *msg.errorCode);
    if (!msg.errorText.empty()) w.putString(Tag::ErrorText, msg.errorText);
    writeStreamConfig(w, msg.actual);
    return w.bytes();
}

Result<StreamConfigAck> decodeStreamConfigAck(ByteView body) {
    TlvReader r(body);
    if (!r.ok()) return r.status();
    Status st = Status::Ok;
    StreamConfigAck m;
    if (auto v = tlvU16(r, Tag::ErrorCode, st)) m.errorCode = *v;
    if (st != Status::Ok) return st;
    if (auto v = tlvString(r, Tag::ErrorText, st, kMaxErrorTextBytes)) m.errorText = *v;
    if (st != Status::Ok) return st;
    auto cfg = readStreamConfig(r);
    if (!cfg.ok()) return cfg.status();
    m.actual = cfg.take();
    return m;
}

Bytes encodeStreamStart(const StreamStart &msg) {
    TlvWriter w;
    w.putU32(Tag::SessionTag, msg.sessionTag);
    writeStreamConfig(w, msg.config);
    return w.bytes();
}

Result<StreamStart> decodeStreamStart(ByteView body) {
    TlvReader r(body);
    if (!r.ok()) return r.status();
    Status st = Status::Ok;
    StreamStart m;
    auto tag = tlvU32(r, Tag::SessionTag, st);
    if (!tag) return st == Status::Ok ? Status::MissingField : st;
    m.sessionTag = *tag;
    auto cfg = readStreamConfig(r);
    if (!cfg.ok()) return cfg.status();
    m.config = cfg.take();
    return m;
}

Bytes encodeStreamStop(const StreamStop &msg) {
    TlvWriter w;
    w.putU8(Tag::Reason, msg.reason);
    return w.bytes();
}

Result<StreamStop> decodeStreamStop(ByteView body) {
    TlvReader r(body);
    if (!r.ok()) return r.status();
    Status st = Status::Ok;
    StreamStop m;
    if (auto v = tlvU8(r, Tag::Reason, st)) m.reason = *v;
    if (st != Status::Ok) return st;
    return m;
}

Bytes encodeKeyframeReq(const KeyframeReq &msg) {
    TlvWriter w;
    w.putU8(Tag::Reason, msg.reason);
    return w.bytes();
}

Result<KeyframeReq> decodeKeyframeReq(ByteView body) {
    TlvReader r(body);
    if (!r.ok()) return r.status();
    Status st = Status::Ok;
    KeyframeReq m;
    auto reason = tlvU8(r, Tag::Reason, st);
    if (!reason) return st == Status::Ok ? Status::MissingField : st;
    m.reason = *reason;
    return m;
}

Bytes encodeNack(const NackMessage &msg) {
    TlvWriter w;
    w.putU32(Tag::FrameId, msg.frameId);
    w.putBytes(Tag::FragBitmap, msg.bitmap);
    w.putU8(Tag::Reason, msg.reason);
    return w.bytes();
}

Result<NackMessage> decodeNack(ByteView body) {
    TlvReader r(body);
    if (!r.ok()) return r.status();
    Status st = Status::Ok;
    NackMessage m;
    auto frameId = tlvU32(r, Tag::FrameId, st);
    if (!frameId) return st == Status::Ok ? Status::MissingField : st;
    m.frameId = *frameId;
    auto bitmap = tlvBytes(r, Tag::FragBitmap, st, kMaxNackBitmapBytes);
    if (!bitmap) return st == Status::Ok ? Status::MissingField : st;
    m.bitmap = std::move(*bitmap);
    if (auto v = tlvU8(r, Tag::Reason, st)) m.reason = *v;
    if (st != Status::Ok) return st;
    return m;
}

// ---------- 统计 ----------

Bytes encodeStatsReport(const StatsReport &msg) {
    TlvWriter w;
    w.putU16(Tag::IntervalMs, msg.intervalMs);
    w.putU32(Tag::RecvPackets, msg.recvPackets);
    w.putU32(Tag::LostPackets, msg.lostPackets);
    w.putU32(Tag::RecoveredPackets, msg.recoveredPackets);
    w.putU16(Tag::DecodeMsAvg, msg.decodeMsAvg);
    w.putU16(Tag::DecodeMsMax, msg.decodeMsMax);
    w.putU16(Tag::RenderFps, msg.renderFps);
    w.putU16(Tag::JitterMs, msg.jitterMs);
    w.putU16(Tag::RttMs, msg.rttMs);
    w.putU16(Tag::BufferMs, msg.bufferMs);
    w.putU32(Tag::SendKbps, msg.sendKbps);
    w.putU16(Tag::EncoderMs, msg.encoderMs);
    w.putU16(Tag::QueueMs, msg.queueMs);
    return w.bytes();
}

Result<StatsReport> decodeStatsReport(ByteView body) {
    TlvReader r(body);
    if (!r.ok()) return r.status();
    Status st = Status::Ok;
    StatsReport m;
    if (auto v = tlvU16(r, Tag::IntervalMs, st)) m.intervalMs = *v;
    if (st != Status::Ok) return st;
    if (auto v = tlvU32(r, Tag::RecvPackets, st)) m.recvPackets = *v;
    if (st != Status::Ok) return st;
    if (auto v = tlvU32(r, Tag::LostPackets, st)) m.lostPackets = *v;
    if (st != Status::Ok) return st;
    if (auto v = tlvU32(r, Tag::RecoveredPackets, st)) m.recoveredPackets = *v;
    if (st != Status::Ok) return st;
    if (auto v = tlvU16(r, Tag::DecodeMsAvg, st)) m.decodeMsAvg = *v;
    if (st != Status::Ok) return st;
    if (auto v = tlvU16(r, Tag::DecodeMsMax, st)) m.decodeMsMax = *v;
    if (st != Status::Ok) return st;
    if (auto v = tlvU16(r, Tag::RenderFps, st)) m.renderFps = *v;
    if (st != Status::Ok) return st;
    if (auto v = tlvU16(r, Tag::JitterMs, st)) m.jitterMs = *v;
    if (st != Status::Ok) return st;
    if (auto v = tlvU16(r, Tag::RttMs, st)) m.rttMs = *v;
    if (st != Status::Ok) return st;
    if (auto v = tlvU16(r, Tag::BufferMs, st)) m.bufferMs = *v;
    if (st != Status::Ok) return st;
    if (auto v = tlvU32(r, Tag::SendKbps, st)) m.sendKbps = *v;
    if (st != Status::Ok) return st;
    if (auto v = tlvU16(r, Tag::EncoderMs, st)) m.encoderMs = *v;
    if (st != Status::Ok) return st;
    if (auto v = tlvU16(r, Tag::QueueMs, st)) m.queueMs = *v;
    if (st != Status::Ok) return st;
    return m;
}

Bytes encodeStatsSnapshot(const StatsSnapshot &msg) {
    TlvWriter w;
    w.putU16(Tag::IntervalMs, msg.intervalMs);
    w.putU32(Tag::LostPackets, msg.lostPackets);
    w.putU16(Tag::RenderFps, msg.renderFps);
    w.putU16(Tag::RttMs, msg.rttMs);
    w.putU32(Tag::SendKbps, msg.sendKbps);
    w.putU16(Tag::EncoderMs, msg.encoderMs);
    w.putU16(Tag::QueueMs, msg.queueMs);
    if (msg.encoderOutKbps != 0) w.putU32(Tag::EncoderOutKbps, msg.encoderOutKbps);
    return w.bytes();
}

Result<StatsSnapshot> decodeStatsSnapshot(ByteView body) {
    TlvReader r(body);
    if (!r.ok()) return r.status();
    Status st = Status::Ok;
    StatsSnapshot m;
    if (auto v = tlvU16(r, Tag::IntervalMs, st)) m.intervalMs = *v;
    if (st != Status::Ok) return st;
    if (auto v = tlvU32(r, Tag::LostPackets, st)) m.lostPackets = *v;
    if (st != Status::Ok) return st;
    if (auto v = tlvU16(r, Tag::RenderFps, st)) m.renderFps = *v;
    if (st != Status::Ok) return st;
    if (auto v = tlvU16(r, Tag::EncoderMs, st)) m.encoderMs = *v;
    if (st != Status::Ok) return st;
    if (auto v = tlvU16(r, Tag::QueueMs, st)) m.queueMs = *v;
    if (st != Status::Ok) return st;
    if (auto v = tlvU16(r, Tag::RttMs, st)) m.rttMs = *v;
    if (st != Status::Ok) return st;
    if (auto v = tlvU32(r, Tag::SendKbps, st)) m.sendKbps = *v;
    if (st != Status::Ok) return st;
    if (auto v = tlvU32(r, Tag::EncoderOutKbps, st)) m.encoderOutKbps = *v;
    if (st != Status::Ok) return st;
    return m;
}

// ---------- 输入 ----------

Bytes encodeInputEvent(const InputEvent &msg) {
    TlvWriter w;
    w.putU8(Tag::InputKind, static_cast<std::uint8_t>(msg.kind));
    w.putU8(Tag::InputAction, static_cast<std::uint8_t>(msg.action));
    w.putU16(Tag::KeyCode, msg.keyCode);
    w.putU16(Tag::ScanCode, msg.scanCode);
    w.putU16(Tag::XNorm, msg.xNorm);
    w.putU16(Tag::YNorm, msg.yNorm);
    w.putU8(Tag::Buttons, msg.buttons);
    w.putI16(Tag::Wheel, msg.wheel);
    w.putU8(Tag::Modifiers, msg.modifiers);
    if (!msg.text.empty()) w.putString(Tag::Text, msg.text);
    w.putU32(Tag::ClientTsUs, msg.clientTsUs);
    w.putU32(Tag::InputSeq, msg.inputSeq);
    return w.bytes();
}

Result<InputEvent> decodeInputEvent(ByteView body) {
    TlvReader r(body);
    if (!r.ok()) return r.status();
    Status st = Status::Ok;
    InputEvent m;

    auto kind = tlvU8(r, Tag::InputKind, st);
    if (!kind) return st == Status::Ok ? Status::MissingField : st;
    if (*kind < 1 || *kind > 6) return Status::OutOfRange;
    m.kind = static_cast<InputKind>(*kind);

    auto action = tlvU8(r, Tag::InputAction, st);
    if (!action) return st == Status::Ok ? Status::MissingField : st;
    if (*action > 4) return Status::OutOfRange;
    m.action = static_cast<InputAction>(*action);

    auto seq = tlvU32(r, Tag::InputSeq, st);
    if (!seq) return st == Status::Ok ? Status::MissingField : st;
    m.inputSeq = *seq;

    if (auto v = tlvU16(r, Tag::KeyCode, st)) m.keyCode = *v;
    if (st != Status::Ok) return st;
    if (auto v = tlvU16(r, Tag::ScanCode, st)) m.scanCode = *v;
    if (st != Status::Ok) return st;
    if (auto v = tlvU16(r, Tag::XNorm, st)) m.xNorm = *v;
    if (st != Status::Ok) return st;
    if (auto v = tlvU16(r, Tag::YNorm, st)) m.yNorm = *v;
    if (st != Status::Ok) return st;
    if (auto v = tlvU8(r, Tag::Buttons, st)) m.buttons = *v;
    if (st != Status::Ok) return st;
    if (auto v = tlvI16(r, Tag::Wheel, st)) m.wheel = *v;
    if (st != Status::Ok) return st;
    if (auto v = tlvU8(r, Tag::Modifiers, st)) m.modifiers = *v;
    if (st != Status::Ok) return st;
    if (auto v = tlvString(r, Tag::Text, st, kMaxInputTextBytes)) m.text = *v;
    if (st != Status::Ok) return st;
    if (auto v = tlvU32(r, Tag::ClientTsUs, st)) m.clientTsUs = *v;
    if (st != Status::Ok) return st;
    return m;
}

Bytes encodeInputAck(const InputAck &msg) {
    TlvWriter w;
    w.putU32(Tag::InputSeq, msg.inputSeq);
    w.putU32(Tag::LostPackets, msg.dropped);
    return w.bytes();
}

Result<InputAck> decodeInputAck(ByteView body) {
    TlvReader r(body);
    if (!r.ok()) return r.status();
    Status st = Status::Ok;
    InputAck m;
    auto seq = tlvU32(r, Tag::InputSeq, st);
    if (!seq) return st == Status::Ok ? Status::MissingField : st;
    m.inputSeq = *seq;
    if (auto v = tlvU32(r, Tag::LostPackets, st)) m.dropped = *v;
    if (st != Status::Ok) return st;
    return m;
}

// ---------- 剪贴板 ----------

Bytes encodeClipboard(const ClipboardMessage &msg) {
    TlvWriter w;
    w.putString(Tag::Mime, msg.mime);
    w.putBytes(Tag::Data, msg.data);
    w.putU8(Tag::ClipboardMode, static_cast<std::uint8_t>(msg.mode));
    return w.bytes();
}

Result<ClipboardMessage> decodeClipboard(ByteView body) {
    TlvReader r(body);
    if (!r.ok()) return r.status();
    Status st = Status::Ok;
    ClipboardMessage m;
    auto mime = tlvString(r, Tag::Mime, st, 64);
    if (!mime) return st == Status::Ok ? Status::MissingField : st;
    m.mime = *mime;
    if (!(m.mime == "text/plain" || m.mime == "text/html" || m.mime == "image/png"))
        return Status::OutOfRange;
    auto data = tlvBytes(r, Tag::Data, st, kMaxClipboardBytes);
    if (!data) return st == Status::Ok ? Status::MissingField : st;
    m.data = std::move(*data);
    if (auto v = tlvU8(r, Tag::ClipboardMode, st)) {
        if (*v > 2) return Status::OutOfRange;
        m.mode = static_cast<ClipboardMode>(*v);
    }
    if (st != Status::Ok) return st;
    return m;
}

// ---------- 布局 ----------

Bytes encodeLayoutUpdate(const LayoutUpdate &msg) {
    TlvWriter w;
    w.putString(Tag::TargetId, msg.targetId);
    w.putI32(Tag::RectX, msg.rect.x);
    w.putI32(Tag::RectY, msg.rect.y);
    w.putU32(Tag::RectW, msg.rect.w);
    w.putU32(Tag::RectH, msg.rect.h);
    if (msg.sourceKind) w.putU8(Tag::SourceKind, static_cast<std::uint8_t>(*msg.sourceKind));
    w.putU32(Tag::SourceId, msg.sourceId);
    w.putBytes(Tag::SourceRect,
               ByteView(reinterpret_cast<const std::uint8_t *>(msg.sourceRect.data()), 16));
    w.putU8(Tag::SourceState, static_cast<std::uint8_t>(msg.sourceState));
    w.putU8(Tag::SourceReason, static_cast<std::uint8_t>(msg.sourceReason));
    return w.bytes();
}

Result<LayoutUpdate> decodeLayoutUpdate(ByteView body) {
    TlvReader r(body);
    if (!r.ok()) return r.status();
    Status st = Status::Ok;
    LayoutUpdate m;

    auto target = tlvString(r, Tag::TargetId, st, kMaxTargetIdBytes);
    if (!target) return st == Status::Ok ? Status::MissingField : st;
    m.targetId = *target;

    auto x = tlvI32(r, Tag::RectX, st);
    if (!x) return st == Status::Ok ? Status::MissingField : st;
    m.rect.x = *x;
    auto y = tlvI32(r, Tag::RectY, st);
    if (!y) return st == Status::Ok ? Status::MissingField : st;
    m.rect.y = *y;
    auto wv = tlvU32(r, Tag::RectW, st);
    if (!wv) return st == Status::Ok ? Status::MissingField : st;
    m.rect.w = *wv;
    auto hv = tlvU32(r, Tag::RectH, st);
    if (!hv) return st == Status::Ok ? Status::MissingField : st;
    m.rect.h = *hv;

    auto state = tlvU8(r, Tag::SourceState, st);
    if (!state) return st == Status::Ok ? Status::MissingField : st;
    if (*state > 4) return Status::OutOfRange;
    m.sourceState = static_cast<SourceState>(*state);

    if (auto v = tlvU8(r, Tag::SourceKind, st)) {
        if (*v > 3) return Status::OutOfRange;
        m.sourceKind = static_cast<SourceKind>(*v);
    }
    if (st != Status::Ok) return st;
    if (auto v = tlvU32(r, Tag::SourceId, st)) m.sourceId = *v;
    if (st != Status::Ok) return st;
    if (auto v = r.find(Tag::SourceRect)) {
        if (v->size() != 16) return Status::BadLength;
        // 四个 i32（小端），顺序 x,y,w,h
        for (int i = 0; i < 4; ++i) {
            std::uint32_t raw = 0;
            for (int k = 0; k < 4; ++k)
                raw |= static_cast<std::uint32_t>((*v)[i * 4 + k]) << (8 * k);
            m.sourceRect[i] = static_cast<std::int32_t>(raw);
        }
    }
    if (auto v = tlvU8(r, Tag::SourceReason, st)) {
        if (*v > 5) return Status::OutOfRange;
        m.sourceReason = static_cast<SourceReason>(*v);
    }
    if (st != Status::Ok) return st;
    if (!isValidRect(m.rect)) return Status::OutOfRange;
    return m;
}

Bytes encodeLayoutAck(const LayoutAck &msg) {
    TlvWriter w;
    w.putString(Tag::TargetId, msg.targetId);
    w.putI32(Tag::RectX, msg.rect.x);
    w.putI32(Tag::RectY, msg.rect.y);
    w.putU32(Tag::RectW, msg.rect.w);
    w.putU32(Tag::RectH, msg.rect.h);
    return w.bytes();
}

Result<LayoutAck> decodeLayoutAck(ByteView body) {
    TlvReader r(body);
    if (!r.ok()) return r.status();
    Status st = Status::Ok;
    LayoutAck m;
    auto target = tlvString(r, Tag::TargetId, st, kMaxTargetIdBytes);
    if (!target) return st == Status::Ok ? Status::MissingField : st;
    m.targetId = *target;
    auto x = tlvI32(r, Tag::RectX, st);
    if (!x) return st == Status::Ok ? Status::MissingField : st;
    m.rect.x = *x;
    auto y = tlvI32(r, Tag::RectY, st);
    if (!y) return st == Status::Ok ? Status::MissingField : st;
    m.rect.y = *y;
    auto wv = tlvU32(r, Tag::RectW, st);
    if (!wv) return st == Status::Ok ? Status::MissingField : st;
    m.rect.w = *wv;
    auto hv = tlvU32(r, Tag::RectH, st);
    if (!hv) return st == Status::Ok ? Status::MissingField : st;
    m.rect.h = *hv;
    return m;
}

// ---------- 心跳 ----------

Bytes encodePing(const Ping &msg) {
    TlvWriter w;
    w.putU64(Tag::T0Us, msg.t0Us);
    return w.bytes();
}

Result<Ping> decodePing(ByteView body) {
    TlvReader r(body);
    if (!r.ok()) return r.status();
    Status st = Status::Ok;
    Ping m;
    auto t0 = tlvU64(r, Tag::T0Us, st);
    if (!t0) return st == Status::Ok ? Status::MissingField : st;
    m.t0Us = *t0;
    return m;
}

Bytes encodePong(const Pong &msg) {
    TlvWriter w;
    w.putU64(Tag::T0Us, msg.t0Us);
    w.putU64(Tag::T1Us, msg.t1Us);
    w.putU64(Tag::T2Us, msg.t2Us);
    return w.bytes();
}

Result<Pong> decodePong(ByteView body) {
    TlvReader r(body);
    if (!r.ok()) return r.status();
    Status st = Status::Ok;
    Pong m;
    auto t0 = tlvU64(r, Tag::T0Us, st);
    if (!t0) return st == Status::Ok ? Status::MissingField : st;
    m.t0Us = *t0;
    auto t1 = tlvU64(r, Tag::T1Us, st);
    if (!t1) return st == Status::Ok ? Status::MissingField : st;
    m.t1Us = *t1;
    auto t2 = tlvU64(r, Tag::T2Us, st);
    if (!t2) return st == Status::Ok ? Status::MissingField : st;
    m.t2Us = *t2;
    return m;
}

// ---------- 恢复 ----------

Bytes encodeResumeReq(const ResumeReq &msg) {
    TlvWriter w;
    w.putBytes(Tag::Nonce, msg.nonce);
    w.putBytes(Tag::ResumeToken, msg.resumeToken);
    return w.bytes();
}

Result<ResumeReq> decodeResumeReq(ByteView body) {
    TlvReader r(body);
    if (!r.ok()) return r.status();
    Status st = Status::Ok;
    ResumeReq m;
    if (!requireFixed(r, Tag::ResumeToken, 16, st)) return st;
    if (!requireFixed(r, Tag::Nonce, 16, st)) return st;
    m.resumeToken = Bytes(r.find(Tag::ResumeToken)->begin(), r.find(Tag::ResumeToken)->end());
    m.nonce = Bytes(r.find(Tag::Nonce)->begin(), r.find(Tag::Nonce)->end());
    return m;
}

Bytes encodeResumeOk(const ResumeOk &msg) {
    TlvWriter w;
    w.putBytes(Tag::Nonce, msg.nonce);
    w.putU32(Tag::SessionId, msg.sessionId);
    w.putU32(Tag::SessionTag, msg.sessionTag);
    w.putBool(Tag::IdrPending, msg.idrPending);
    w.putU16(Tag::FeedbackPort, msg.feedbackPort);
    writeStreamConfig(w, msg.config);
    return w.bytes();
}

Result<ResumeOk> decodeResumeOk(ByteView body) {
    TlvReader r(body);
    if (!r.ok()) return r.status();
    Status st = Status::Ok;
    ResumeOk m;
    if (!requireFixed(r, Tag::Nonce, 16, st)) return st;
    m.nonce = Bytes(r.find(Tag::Nonce)->begin(), r.find(Tag::Nonce)->end());
    auto sessionId = tlvU32(r, Tag::SessionId, st);
    if (!sessionId) return st == Status::Ok ? Status::MissingField : st;
    m.sessionId = *sessionId;
    auto tag = tlvU32(r, Tag::SessionTag, st);
    if (!tag) return st == Status::Ok ? Status::MissingField : st;
    m.sessionTag = *tag;
    if (auto v = readBool(r, Tag::IdrPending, st)) m.idrPending = *v;
    if (st != Status::Ok) return st;
    if (auto v = tlvU16(r, Tag::FeedbackPort, st)) m.feedbackPort = *v;
    if (st != Status::Ok) return st;
    auto cfg = readStreamConfig(r);
    if (!cfg.ok()) return cfg.status();
    m.config = cfg.take();
    return m;
}

// ---------- 断开 / 错误 ----------

Bytes encodeDisconnect(const DisconnectMessage &msg) {
    TlvWriter w;
    if (msg.errorCode) w.putU16(Tag::ErrorCode, *msg.errorCode);
    if (!msg.errorText.empty()) w.putString(Tag::ErrorText, msg.errorText);
    if (msg.reason) w.putU8(Tag::Reason, *msg.reason);
    return w.bytes();
}

Result<DisconnectMessage> decodeDisconnect(ByteView body) {
    TlvReader r(body);
    if (!r.ok()) return r.status();
    Status st = Status::Ok;
    DisconnectMessage m;
    if (auto v = tlvU16(r, Tag::ErrorCode, st)) m.errorCode = *v;
    if (st != Status::Ok) return st;
    if (auto v = tlvString(r, Tag::ErrorText, st, kMaxErrorTextBytes)) m.errorText = *v;
    if (st != Status::Ok) return st;
    if (auto v = tlvU8(r, Tag::Reason, st)) m.reason = *v;
    if (st != Status::Ok) return st;
    return m;
}

Bytes encodeError(const ErrorMessage &msg) {
    TlvWriter w;
    w.putU16(Tag::ErrorCode, msg.errorCode);
    w.putString(Tag::ErrorText, msg.errorText);
    return w.bytes();
}

Result<ErrorMessage> decodeError(ByteView body) {
    TlvReader r(body);
    if (!r.ok()) return r.status();
    Status st = Status::Ok;
    ErrorMessage m;
    auto code = tlvU16(r, Tag::ErrorCode, st);
    if (!code) return st == Status::Ok ? Status::MissingField : st;
    m.errorCode = *code;
    if (auto v = tlvString(r, Tag::ErrorText, st, kMaxErrorTextBytes)) m.errorText = *v;
    if (st != Status::Ok) return st;
    return m;
}

}  // namespace lsc::protocol
