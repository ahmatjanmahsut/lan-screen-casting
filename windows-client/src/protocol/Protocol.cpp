#include "Protocol.h"
#include "security/Crypto.h"

#include <QHostAddress>

namespace lsc::proto {

QString errorText(quint16 code) {
    switch (code) {
        case ErrUnsupportedVersion: return QStringLiteral("协议版本不受支持");
        case ErrMalformedMessage: return QStringLiteral("报文格式非法");
        case ErrConsentDenied: return QStringLiteral("电脑端拒绝或确认超时");
        case ErrPairingTimeout: return QStringLiteral("配对超时");
        case ErrAuthFailed: return QStringLiteral("认证失败");
        case ErrDeviceBlocked: return QStringLiteral("设备已被阻止");
        case ErrServerBusy: return QStringLiteral("电脑端忙");
        case ErrUnsupportedCodec: return QStringLiteral("编解码能力不匹配");
        case ErrInvalidState: return QStringLiteral("当前状态不接受该消息");
        case ErrRateLimited: return QStringLiteral("触发限流");
        case ErrResumeExpired: return QStringLiteral("恢复令牌过期");
        case ErrPairingPolicyUnsupported: return QStringLiteral("配对策略不受支持");
        case ErrIdentityMismatch: return QStringLiteral("身份指纹不匹配");
        case ErrCaptureFailed: return QStringLiteral("采集失败");
        case ErrEncoderFailed: return QStringLiteral("编码失败");
        case ErrNetworkError: return QStringLiteral("网络错误");
        case ErrDecoderFailed: return QStringLiteral("解码失败");
        case ErrSourceLost: return QStringLiteral("画面源已失效");
        case ErrInputDenied: return QStringLiteral("输入未授权");
        case ErrCapacityExceeded: return QStringLiteral("编码会话容量不足");
        case ErrPortConflict: return QStringLiteral("端口被占用");
        default: return QStringLiteral("未知错误");
    }
}

// ---------------------------------------------------------------- TLV
bool parseTlv(const QByteArray& body, QVector<TlvField>* out, int maxFields) {
    if (!out) return false;
    out->clear();
    ByteReader r(body);
    while (r.remaining() > 0) {
        if (out->size() >= maxFields) return false;
        if (r.remaining() < 4) return false;
        const quint16 tag = r.u16();
        const quint16 len = r.u16();
        if (!r.ok()) return false;
        if (r.remaining() < int(len)) return false;
        TlvField f;
        f.tag = tag;
        f.value = r.bytes(len);
        if (!r.ok()) return false;
        out->append(f);
    }
    return true;
}

const TlvField* findTlv(const QVector<TlvField>& fields, Tag tag) {
    const quint16 t = quint16(tag);
    for (const TlvField& f : fields) {
        if (f.tag == t) return &f;
    }
    return nullptr;
}

quint8 tlvU8(const QVector<TlvField>& fields, Tag tag, quint8 defaultValue) {
    const TlvField* f = findTlv(fields, tag);
    if (!f || f->value.size() < 1) return defaultValue;
    return quint8(f->value.at(0));
}

quint16 tlvU16(const QVector<TlvField>& fields, Tag tag, quint16 defaultValue) {
    const TlvField* f = findTlv(fields, tag);
    if (!f || f->value.size() < 2) return defaultValue;
    ByteReader r(f->value);
    return r.u16();
}

quint32 tlvU32(const QVector<TlvField>& fields, Tag tag, quint32 defaultValue) {
    const TlvField* f = findTlv(fields, tag);
    if (!f || f->value.size() < 4) return defaultValue;
    ByteReader r(f->value);
    return r.u32();
}

quint64 tlvU64(const QVector<TlvField>& fields, Tag tag, quint64 defaultValue) {
    const TlvField* f = findTlv(fields, tag);
    if (!f || f->value.size() < 8) return defaultValue;
    ByteReader r(f->value);
    return r.u64();
}

qint32 tlvI32(const QVector<TlvField>& fields, Tag tag, qint32 defaultValue) {
    const TlvField* f = findTlv(fields, tag);
    if (!f || f->value.size() < 4) return defaultValue;
    ByteReader r(f->value);
    return r.i32();
}

QString tlvStr(const QVector<TlvField>& fields, Tag tag, const QString& defaultValue) {
    const TlvField* f = findTlv(fields, tag);
    if (!f) return defaultValue;
    return QString::fromUtf8(f->value);
}

QByteArray tlvBytes(const QVector<TlvField>& fields, Tag tag) {
    const TlvField* f = findTlv(fields, tag);
    return f ? f->value : QByteArray();
}

// ---------------------------------------------------------------- 控制帧
QByteArray ControlFrame::encodeHeader() const {
    ByteWriter w;
    w.u16(kControlMagic);
    w.u8(version);
    w.u8(type);
    w.u32(quint32(body.size()));
    w.u32(seq);
    w.u8(flags);
    w.u8(0);
    w.u16(status);
    return w.take();
}

bool ControlFrame::parseHeader(const QByteArray& header16, ControlFrame* out) {
    if (!out || header16.size() < kControlHeaderSize) return false;
    ByteReader r(header16);
    const quint16 magic = r.u16();
    const quint8 ver = r.u8();
    const quint8 t = r.u8();
    const quint32 bodyLen = r.u32();
    const quint32 seq = r.u32();
    const quint8 flags = r.u8();
    r.u8();
    const quint16 status = r.u16();
    // 协议 V2：接受 version 1 或 2（握手早期两端都可能发 1/2；严格等于会话版本由上层校验）
    if (!r.ok() || magic != kControlMagic ||
        (ver != kProtocolVersion && ver != kProtocolVersionV2)) return false;
    if (bodyLen > kMaxControlBody) return false;
    out->version = ver;
    out->type = t;
    out->seq = seq;
    out->flags = flags;
    out->status = status;
    out->body.clear();
    return true;
}

QByteArray buildControlFrame(MsgType type, quint32 seq, quint8 flags, quint16 status,
                             const QByteArray& body, quint8 version) {
    ControlFrame f;
    f.version = version;
    f.type = quint8(type);
    f.seq = seq;
    f.flags = flags;
    f.status = status;
    f.body = body;
    QByteArray out = f.encodeHeader();
    out.append(body);
    return out;
}

// ---------------------------------------------------------------- 媒体包
QByteArray MediaHeader::encode() const {
    ByteWriter w;
    w.u16(kMediaMagic);
    w.u8(version);
    // bits5-6 来自 payloadType；flags 保留 bit0-4 与 bit7（kFlagFec），
    // ((flags & 0x9F) | (payloadType << 5)) 既不抹掉 FEC 位，也不让 payloadType 冲突（附录 A.4）。
    w.u8(quint8((flags & 0x9F) | (quint8(payloadType) << 5)));
    w.u32(sessionTag);
    w.u32(packetSeq);
    w.u32(frameId);
    w.u16(fragIndex);
    w.u16(fragCount);
    w.u32(sendTsUs);
    return w.take();
}

bool MediaHeader::parse(const QByteArray& header24, MediaHeader* out) {
    if (!out || header24.size() < kMediaHeaderSize) return false;
    ByteReader r(header24);
    const quint16 magic = r.u16();
    const quint8 ver = r.u8();
    const quint8 flagsByte = r.u8();
    const quint32 tag = r.u32();
    const quint32 pseq = r.u32();
    const quint32 fid = r.u32();
    const quint16 fi = r.u16();
    const quint16 fc = r.u16();
    const quint32 ts = r.u32();
    if (!r.ok() || magic != kMediaMagic ||
        (ver != kProtocolVersion && ver != kProtocolVersionV2)) return false;
    // & 0x9F：保留 bit0-4（KEYFRAME/CONFIG/MARKER/RETRANSMIT/ENCRYPTED）与 bit7（kFlagFec）。
    // payloadType 取 (flagsByte >> 5) & 0x03：bit7 是 kFlagFec，& 0x07 会把 FEC 位
    // 折进 payloadType（向量的 FEC parity 包 0xA0 → (0xA0>>5)&0x03 = 1 = H264）。
    out->version = ver;
    out->flags = quint8(flagsByte & 0x9F);
    out->payloadType = PayloadType(quint8((flagsByte >> 5) & 0x03));
    out->sessionTag = tag;
    out->packetSeq = pseq;
    out->frameId = fid;
    out->fragIndex = fi;
    out->fragCount = fc;
    out->sendTsUs = ts;
    return true;
}

QByteArray buildMediaDatagram(const MediaHeader& h, const QByteArray& payload) {
    QByteArray out = h.encode();
    out.append(payload);
    return out;
}

MediaFragmentPlan planFragments(int frameBytes) {
    MediaFragmentPlan p;
    if (frameBytes <= 0) {
        p.fragCount = 1;
        return p;
    }
    p.fragCount = (frameBytes + kMediaPayloadMax - 1) / kMediaPayloadMax;
    return p;
}

// ---------------------------------------------------------------- 反馈包
QByteArray buildFeedbackPacket(const FeedbackPacket& p) {
    ByteWriter w;
    w.u16(kFeedbackMagic);
    w.u8(p.version);
    w.u8(p.type);
    w.u32(p.sessionTag);
    w.u32(p.feedbackSeq);
    w.u32(p.frameId);
    w.u16(quint16(p.bitmap.size()));
    w.u16(p.reason);
    w.bytes(p.bitmap);
    return w.take();
}

bool parseFeedbackPacket(const QByteArray& datagram, FeedbackPacket* out) {
    if (!out) return false;
    if (datagram.size() < kFeedbackHeaderSize + 8) return false;
    const int bodyLen = datagram.size() - 8;  // 末尾 8B HMAC
    ByteReader r(datagram.left(bodyLen));
    const quint16 magic = r.u16();
    const quint8 ver = r.u8();
    const quint8 type = r.u8();
    const quint32 tag = r.u32();
    const quint32 fseq = r.u32();
    const quint32 fid = r.u32();
    const quint16 bitmapLen = r.u16();
    const quint16 reason = r.u16();
    // 协议 V2：接受 version 1 或 2（TV V2 会话的 NACK/KEYFRAME_REQ/STATS_FAST 都用 2）
    if (!r.ok() || magic != kFeedbackMagic ||
        (ver != kProtocolVersion && ver != kProtocolVersionV2)) return false;
    if (bitmapLen > 480) return false;
    if (r.remaining() < int(bitmapLen)) return false;
    out->version = ver;
    out->type = type;
    out->sessionTag = tag;
    out->feedbackSeq = fseq;
    out->frameId = fid;
    out->reason = reason;
    out->bitmap = r.bytes(bitmapLen);
    return r.ok();
}

// ---------------------------------------------------------------- 发现
QByteArray encodeDiscovery(const DiscoveryMessage& m) {
    // 规范 §9.1 / shared-protocol vectors：ProtoMin/ProtoMax 在前；
    // MediaPort/Fingerprint/Consent 仅 ANNOUNCE 携带（BYE 只带 proto + server_id，
    // 避免泄露端口信息）。解码端按 tag 取值，顺序无关，兼容旧报文。
    TlvWriter t;
    t.addU16(Tag::ProtoMin, m.protoMin);
    t.addU16(Tag::ProtoMax, m.protoMax);
    if (!m.serverId.isEmpty()) t.addBytes(Tag::DeviceId, m.serverId);
    if (!m.alias.isEmpty()) t.addStr(Tag::DeviceName, m.alias);
    if (m.type == DiscoveryMessage::Announce) {
        t.addU16(Tag::MediaPort, m.tcpPort);
        t.addBytes(Tag::Fingerprint, m.fingerprint);
        t.addU8(Tag::Consent, m.consent);
    }
    const QByteArray body = t.take();

    ByteWriter w;
    w.u32(kDiscoveryMagic);
    w.u8(kProtocolVersion);
    w.u8(m.type);
    w.u16(quint16(body.size()));
    w.u32(m.requestId);
    w.bytes(body);
    return w.take();
}

bool decodeDiscovery(const QByteArray& datagram, DiscoveryMessage* out) {
    if (!out || datagram.size() < kDiscoveryHeaderSize) return false;
    ByteReader r(datagram);
    const quint32 magic = r.u32();
    const quint8 ver = r.u8();
    const quint8 type = r.u8();
    const quint16 bodyLen = r.u16();
    const quint32 requestId = r.u32();
    if (!r.ok() || magic != kDiscoveryMagic || ver != kProtocolVersion) return false;
    if (bodyLen > 1024 || r.remaining() < int(bodyLen)) return false;
    const QByteArray body = r.bytes(bodyLen);
    QVector<TlvField> fields;
    if (!parseTlv(body, &fields)) return false;

    out->type = type;
    out->requestId = requestId;
    out->serverId = tlvBytes(fields, Tag::DeviceId);
    out->alias = tlvStr(fields, Tag::DeviceName);
    out->protoMin = tlvU16(fields, Tag::ProtoMin, 1);
    out->protoMax = tlvU16(fields, Tag::ProtoMax, 1);
    out->tcpPort = tlvU16(fields, Tag::MediaPort, kControlPort);
    out->fingerprint = tlvBytes(fields, Tag::Fingerprint);
    out->consent = tlvU8(fields, Tag::Consent, 0);
    return true;
}

// ---------------------------------------------------------------- HELLO
QByteArray encodeHello(const HelloInfo& h) {
    TlvWriter t;
    t.addU16(Tag::ProtoMin, h.protoMin);
    t.addU16(Tag::ProtoMax, h.protoMax);
    t.addBytes(Tag::DeviceId, h.deviceId);
    t.addBytes(Tag::EphPub, h.ephPub);
    t.addBytes(Tag::Nonce, h.nonce);
    t.addU16(Tag::MediaPort, h.mediaPort);
    t.addBytes(Tag::IdentityPub, h.identityPub);
    // caps 在 HELLO 中是可选字段（协议 §5 / §12）：0 时不写，保持与旧端一致的字节布局
    if (h.caps != 0) t.addU64(Tag::Caps, h.caps);
    // 显示模式（0x002B）同样可选：宽/高/刷新率任一非 0 才写（6B LE）
    if (h.displayWidth != 0 || h.displayHeight != 0 || h.displayHz != 0) {
        QByteArray mode;
        mode.reserve(6);
        const quint16 v[3] = {h.displayWidth, h.displayHeight, h.displayHz};
        for (quint16 x : v) {
            mode.append(char(x & 0xFF));
            mode.append(char((x >> 8) & 0xFF));
        }
        t.addBytes(Tag::DisplayMode, mode);
    }
    return t.take();
}

bool decodeHello(const QByteArray& body, HelloInfo* out) {
    QVector<TlvField> f;
    if (!parseTlv(body, &f)) return false;
    out->protoMin = tlvU16(f, Tag::ProtoMin, 1);
    out->protoMax = tlvU16(f, Tag::ProtoMax, 1);
    out->deviceId = tlvBytes(f, Tag::DeviceId);
    out->ephPub = tlvBytes(f, Tag::EphPub);
    out->nonce = tlvBytes(f, Tag::Nonce);
    out->mediaPort = tlvU16(f, Tag::MediaPort, kVideoPort);
    out->identityPub = tlvBytes(f, Tag::IdentityPub);
    out->caps = tlvU64(f, Tag::Caps, 0);
    // 显示模式（可选）：6B = u16 宽 || u16 高 || u16 刷新率；长度不符按缺省 0 处理
    const QByteArray mode = tlvBytes(f, Tag::DisplayMode);
    out->displayWidth = out->displayHeight = out->displayHz = 0;
    if (mode.size() == 6) {
        out->displayWidth = quint16(quint8(mode.at(0)) | (quint8(mode.at(1)) << 8));
        out->displayHeight = quint16(quint8(mode.at(2)) | (quint8(mode.at(3)) << 8));
        out->displayHz = quint16(quint8(mode.at(4)) | (quint8(mode.at(5)) << 8));
    }
    // 必选字段校验
    if (out->deviceId.size() != 16 || out->ephPub.size() != 65 || out->nonce.size() != 16 ||
        out->identityPub.size() != 65) {
        return false;
    }
    return true;
}

// ---------------------------------------------------------------- 流配置
QByteArray encodeStreamConfig(const StreamConfig& c) {
    TlvWriter t;
    t.addU8(Tag::Codec, quint8(c.codec));
    t.addU16(Tag::Width, c.width);
    t.addU16(Tag::Height, c.height);
    t.addU8(Tag::Fps, c.fps);
    t.addU32(Tag::BitrateKbps, c.bitrateKbps);
    t.addU16(Tag::GopMs, c.gopMs);
    t.addU8(Tag::RcMode, quint8(c.rc));
    t.addU8(Tag::Quality, c.quality);
    t.addU8(Tag::Audio, c.audio ? 1 : 0);
    // V2 可选字段（附录 A.3）：**仅非默认值才写**，保证 V1 control_frames.json
    // 重编码逐字节一致；未知 tag 对旧端是被跳过的，安全。
    if (c.statsIntervalMs != 500) t.addU16(Tag::StatsIntervalMs, c.statsIntervalMs);
    if (c.qosAction != 0) t.addU8(Tag::QosAction, c.qosAction);
    return t.take();
}

bool decodeStreamConfig(const QByteArray& body, StreamConfig* out) {
    QVector<TlvField> f;
    if (!parseTlv(body, &f)) return false;
    out->codec = Codec(tlvU8(f, Tag::Codec, 0));
    out->width = tlvU16(f, Tag::Width, 1920);
    out->height = tlvU16(f, Tag::Height, 1080);
    out->fps = tlvU8(f, Tag::Fps, 60);
    out->bitrateKbps = tlvU32(f, Tag::BitrateKbps, 16000);
    out->gopMs = tlvU16(f, Tag::GopMs, 2000);
    out->rc = RateControl(tlvU8(f, Tag::RcMode, 0));
    out->quality = tlvU8(f, Tag::Quality, 3);
    out->audio = tlvU8(f, Tag::Audio, 0) != 0;
    // V2 可选：statsIntervalMs 越出 [50,2000] 取默认 500；qosAction > 3 归 0（附录 A.3）
    out->statsIntervalMs = 500;
    {
        const TlvField* s = findTlv(f, Tag::StatsIntervalMs);
        if (s && s->value.size() >= 2) {
            const quint16 v = tlvU16(f, Tag::StatsIntervalMs, 500);
            if (v >= 50 && v <= 2000) out->statsIntervalMs = v;
        }
    }
    out->qosAction = 0;
    {
        const quint8 v = tlvU8(f, Tag::QosAction, 0);
        if (v <= 3) out->qosAction = v;
    }
    return true;
}

QByteArray encodeStreamConfigAck(const StreamConfig& c, quint16 err, const QString& text) {
    TlvWriter t;
    t.addU8(Tag::Codec, quint8(c.codec));
    t.addU16(Tag::Width, c.width);
    t.addU16(Tag::Height, c.height);
    t.addU8(Tag::Fps, c.fps);
    t.addU32(Tag::BitrateKbps, c.bitrateKbps);
    t.addU16(Tag::GopMs, c.gopMs);
    t.addU8(Tag::RcMode, quint8(c.rc));
    t.addU8(Tag::Quality, c.quality);
    t.addU8(Tag::Audio, c.audio ? 1 : 0);
    // V2 可选字段：与 encodeStreamConfig 相同的"非默认才写"规则
    if (c.statsIntervalMs != 500) t.addU16(Tag::StatsIntervalMs, c.statsIntervalMs);
    if (c.qosAction != 0) t.addU8(Tag::QosAction, c.qosAction);
    if (err != 0) {
        t.addU16(Tag::ErrorCode, err);
        if (!text.isEmpty()) t.addStr(Tag::ErrorText, text);
    }
    return t.take();
}

bool decodeStreamConfigAck(const QByteArray& body, StreamConfigAck* out) {
    QVector<TlvField> f;
    if (!parseTlv(body, &f)) return false;
    if (!decodeStreamConfig(body, &out->config)) return false;
    out->errorCode = tlvU16(f, Tag::ErrorCode, 0);
    out->errorText = tlvStr(f, Tag::ErrorText);
    return true;
}

// ---------------------------------------------------------------- 输入
QByteArray encodeInputEvent(const InputEventMsg& e) {
    TlvWriter t;
    t.addU8(Tag::InputKind, e.kind);
    t.addU8(Tag::Action, e.action);
    t.addU16(Tag::KeyCode, e.keyCode);
    t.addU16(Tag::ScanCode, e.scanCode);
    t.addU16(Tag::XNorm, e.xNorm);
    t.addU16(Tag::YNorm, e.yNorm);
    t.addU8(Tag::Buttons, e.buttons);
    t.addI16(Tag::Wheel, e.wheel);
    t.addU8(Tag::Modifiers, e.modifiers);
    if (!e.text.isEmpty()) t.addStr(Tag::Text, e.text);
    t.addU32(Tag::ClientTsUs, e.clientTsUs);
    t.addU32(Tag::InputSeq, e.inputSeq);
    return t.take();
}

bool decodeInputEvent(const QByteArray& body, InputEventMsg* out) {
    QVector<TlvField> f;
    if (!parseTlv(body, &f)) return false;
    out->kind = tlvU8(f, Tag::InputKind, 0);
    out->action = tlvU8(f, Tag::Action, 0);
    out->keyCode = tlvU16(f, Tag::KeyCode, 0);
    out->scanCode = tlvU16(f, Tag::ScanCode, 0);
    out->xNorm = tlvU16(f, Tag::XNorm, 0);
    out->yNorm = tlvU16(f, Tag::YNorm, 0);
    out->buttons = tlvU8(f, Tag::Buttons, 0);
    {
        const TlvField* wf = findTlv(f, Tag::Wheel);
        if (wf && wf->value.size() >= 2) {
            ByteReader r(wf->value);
            out->wheel = r.i16();
        }
    }
    out->modifiers = tlvU8(f, Tag::Modifiers, 0);
    out->text = tlvStr(f, Tag::Text);
    out->clientTsUs = tlvU32(f, Tag::ClientTsUs, 0);
    out->inputSeq = tlvU32(f, Tag::InputSeq, 0);
    return out->kind != 0;
}

// ---------------------------------------------------------------- 统计
QByteArray encodeStatsReport(const SessionStats& s) {
    TlvWriter t;
    t.addU16(Tag::RttMs, quint16(s.rttMs));
    t.addU16(Tag::JitterMs, quint16(s.jitterMs));
    t.addU16(Tag::DecodeMsAvg, quint16(s.decodeMs));
    t.addU16(Tag::RenderFps, quint16(s.renderFps));
    t.addU32(Tag::SendKbps, s.sendKbps);
    // 累计计数用 u32（单会话 4G 包足够；溢出前会话早已结束）
    t.addU32(Tag::RecvPackets, quint32(s.recvPackets & 0xFFFFFFFF));
    t.addU32(Tag::LostPackets, quint32(s.lostPackets & 0xFFFFFFFF));
    t.addU32(Tag::RecoveredPackets, quint32(s.recoveredPackets & 0xFFFFFFFF));
    t.addU16(Tag::IntervalMs, quint16(s.intervalMs));
    return t.take();
}

bool decodeStatsReport(const QByteArray& body, SessionStats* out) {
    QVector<TlvField> f;
    if (!parseTlv(body, &f)) return false;
    out->rttMs = tlvU16(f, Tag::RttMs, 0);
    out->jitterMs = tlvU16(f, Tag::JitterMs, 0);
    out->decodeMs = tlvU16(f, Tag::DecodeMsAvg, 0);
    out->renderFps = tlvU16(f, Tag::RenderFps, 0);
    out->sendKbps = tlvU32(f, Tag::SendKbps, 0);
    out->recvPackets = tlvU32(f, Tag::RecvPackets, 0);
    out->lostPackets = tlvU32(f, Tag::LostPackets, 0);
    out->recoveredPackets = tlvU32(f, Tag::RecoveredPackets, 0);
    out->intervalMs = tlvU16(f, Tag::IntervalMs, 0);
    return true;
}

// ---------------------------------------------------------------- 布局
QByteArray encodeLayoutUpdate(const ScreenTarget& t, quint8 reason) {
    TlvWriter w;
    w.addStr(Tag::TargetId, t.id);
    w.addI32(Tag::RectX, t.layout.x);
    w.addI32(Tag::RectY, t.layout.y);
    w.addU32(Tag::RectW, t.layout.w);
    w.addU32(Tag::RectH, t.layout.h);
    w.addU8(Tag::SourceKind, quint8(t.sourceKind));
    w.addU32(Tag::SourceId, t.displayId);
    {
        ByteWriter b;
        b.i32(t.sourceRect.x());
        b.i32(t.sourceRect.y());
        b.i32(t.sourceRect.width());
        b.i32(t.sourceRect.height());
        w.addRaw(Tag::SourceRect, b.take());
    }
    w.addU8(Tag::SourceStateTag, quint8(t.sourceState));
    w.addU8(Tag::SourceReason, reason);
    w.addU8(Tag::ScaleMode, quint8(t.layout.scale));
    w.addU16(Tag::Rotation, t.layout.rotation);
    return w.take();
}

bool decodeLayoutUpdate(const QByteArray& body, ScreenTarget* out, quint8* reason) {
    QVector<TlvField> f;
    if (!parseTlv(body, &f)) return false;
    out->id = tlvStr(f, Tag::TargetId);
    out->layout.x = tlvI32(f, Tag::RectX, 0);
    out->layout.y = tlvI32(f, Tag::RectY, 0);
    out->layout.w = tlvU32(f, Tag::RectW, 1920);
    out->layout.h = tlvU32(f, Tag::RectH, 1080);
    out->sourceKind = SourceKind(tlvU8(f, Tag::SourceKind, 0));
    out->displayId = tlvU32(f, Tag::SourceId, 0);
    {
        const TlvField* sr = findTlv(f, Tag::SourceRect);
        if (sr && sr->value.size() >= 16) {
            ByteReader r(sr->value);
            const int x = r.i32(), y = r.i32(), w = r.i32(), h = r.i32();
            out->sourceRect = QRect(x, y, w, h);
        }
    }
    out->sourceState = SourceState(tlvU8(f, Tag::SourceStateTag, 0));
    out->layout.scale = ScaleMode(tlvU8(f, Tag::ScaleMode, 0));
    out->layout.rotation = tlvU16(f, Tag::Rotation, 0);
    if (reason) *reason = tlvU8(f, Tag::SourceReason, 0);
    return !out->id.isEmpty();
}

// ---------------------------------------------------------------- 错误
QByteArray encodeError(quint16 code, const QString& text, quint32 retryAfterMs) {
    TlvWriter t;
    t.addU16(Tag::ErrorCode, code);
    t.addStr(Tag::ErrorText, text.isEmpty() ? errorText(code) : text);
    if (retryAfterMs) t.addU32(Tag::RetryAfterMs, retryAfterMs);
    return t.take();
}

bool decodeError(const QByteArray& body, quint16* code, QString* text) {
    QVector<TlvField> f;
    if (!parseTlv(body, &f)) return false;
    if (code) *code = tlvU16(f, Tag::ErrorCode, 0);
    if (text) *text = tlvStr(f, Tag::ErrorText);
    return true;
}

// ---------------------------------------------------------------- 握手辅助
QByteArray transcriptHash(const TranscriptInput& in) {
    QByteArray buf;
    buf.append("LanScreen/1");
    {
        ByteWriter w;
        w.u16(in.proto);
        w.bytes(in.serverId);
        w.bytes(in.deviceId);
        w.bytes(in.identityPubS);
        w.bytes(in.identityPubC);
        w.bytes(in.ephPubS);
        w.bytes(in.ephPubC);
        w.bytes(in.nonceS);
        w.bytes(in.nonceC);
        w.u8(in.pairingPolicy);
        buf.append(w.take());
    }
    return crypto::sha256(buf);
}

QString pairingCode(const QByteArray& transcript) {
    if (transcript.size() < 4) return QStringLiteral("000000");
    const quint32 be = (quint32(quint8(transcript.at(0))) << 24) |
                       (quint32(quint8(transcript.at(1))) << 16) |
                       (quint32(quint8(transcript.at(2))) << 8) |
                       quint32(quint8(transcript.at(3)));
    return QString::number(be % 1000000u).rightJustified(6, QLatin1Char('0'));
}

QString fingerprintHex(const QByteArray& identityPub) {
    // FP-FULL：64 位小写 hex，8 组 × 8，'-' 连接（§6.13）。
    const QByteArray fp = crypto::sha256(identityPub);
    const QString hex = QString::fromLatin1(fp.toHex());
    QString out;
    for (int group = 0; group < 8; ++group) {
        if (!out.isEmpty()) out.append(QLatin1Char('-'));
        out.append(hex.mid(group * 8, 8));
    }
    return out;
}

QString compactFingerprint(const QByteArray& identityPub) {
    // FP-COMPACT：取 FP-FULL 前 16 位 hex，4 组 × 4（§6.13）。
    const QByteArray fp = crypto::sha256(identityPub);
    const QString hex = QString::fromLatin1(fp.toHex().left(16));
    QString out;
    for (int group = 0; group < 4; ++group) {
        if (!out.isEmpty()) out.append(QLatin1Char('-'));
        out.append(hex.mid(group * 4, 4));
    }
    return out;
}

// ---------------------------------------------------------------- 握手密钥派生

QByteArray pairingSecret(const QByteArray& ecdhShared, const QByteArray& transcript) {
    return crypto::hkdfSha256(ecdhShared, transcript, QByteArrayLiteral("LanScreen-PSK-v1"), 32);
}

QByteArray combinePsk(const QByteArray& storedPsk, const QByteArray& secret,
                      const QByteArray& transcript) {
    QByteArray ikm = storedPsk;
    ikm.append(secret);
    return crypto::hkdfSha256(ikm, transcript, QByteArrayLiteral("LanScreen-PSK-Combine-v1"), 32);
}

QByteArray pairProof(const QByteArray& psk, bool client, const QByteArray& transcript,
                     quint8 msgType, const QByteArray& bodyWithoutProof) {
    QByteArray input(client ? "LSPAIR1/client" : "LSPAIR1/server");
    if (!transcript.isEmpty()) input.append(transcript);
    input.append(char(msgType));
    // 规范 §6.6：u16 长度必须是小端（与客户端/HMAC 向量一致）
    input.append(char(bodyWithoutProof.size() & 0xFF));
    input.append(char((bodyWithoutProof.size() >> 8) & 0xFF));
    input.append(bodyWithoutProof);
    return crypto::hmacSha256(psk, input);
}

QByteArray authProof(const QByteArray& psk, const QByteArray& deviceId,
                     const QByteArray& nonceC2, const QByteArray& nonceS) {
    QByteArray input("LSAUTH1");
    input.append(deviceId);
    input.append(nonceC2);
    input.append(nonceS);
    return crypto::hmacSha256(psk, input);
}

}  // namespace lsc::proto
