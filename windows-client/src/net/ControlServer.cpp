#include "ControlServer.h"

#include <QDebug>
#include <QHostAddress>
#include <QLoggingCategory>
#include <QTcpSocket>

#include <algorithm>

Q_LOGGING_CATEGORY(lcControl, "lsc.net.control")

namespace lsc {
namespace {

constexpr int kMaxHandshakeBuffer = 64 * 1024;
constexpr int kMaxReadBuffer = 2 * 1024 * 1024;

QByteArray tlvWithoutTag(const QByteArray& body, quint16 tagToRemove) {
    QVector<proto::TlvField> fields;
    if (!proto::parseTlv(body, &fields)) return {};
    proto::TlvWriter w;
    for (const auto& f : fields) {
        if (f.tag == tagToRemove) continue;
        w.addRaw(proto::Tag(f.tag), f.value);
    }
    return w.take();
}

bool isPrivateAddress(const QHostAddress& addr) {
    if (addr.isLoopback()) return true;
    if (addr.protocol() == QAbstractSocket::IPv4Protocol) {
        return addr.isInSubnet(QHostAddress(QStringLiteral("10.0.0.0")), 8) ||
               addr.isInSubnet(QHostAddress(QStringLiteral("172.16.0.0")), 12) ||
               addr.isInSubnet(QHostAddress(QStringLiteral("192.168.0.0")), 16) ||
               addr.isInSubnet(QHostAddress(QStringLiteral("169.254.0.0")), 16);
    }
    if (addr.protocol() == QAbstractSocket::IPv6Protocol) {
        return addr.isInSubnet(QHostAddress(QStringLiteral("fe80::")), 10) ||
               addr.isInSubnet(QHostAddress(QStringLiteral("fc00::")), 7);
    }
    return false;
}

}  // namespace

// ============================================================================
ControlSession::ControlSession(QTcpSocket* socket, ControlServer* server, QObject* parent)
    : QObject(parent), m_server(server), m_socket(socket) {
    m_createdAtMs = QDateTime::currentMSecsSinceEpoch();
    m_lastPacketMs = m_createdAtMs;
    m_sessionId = m_server->allocateSessionId();
    m_serverId = m_server->serverId();
    m_identity = m_server->identity();

    m_socket->setParent(this);
    m_socket->setSocketOption(QAbstractSocket::LowDelayOption, 1);
    m_socket->setReadBufferSize(kMaxReadBuffer);
    connect(m_socket, &QTcpSocket::readyRead, this, &ControlSession::onReadyRead);
    connect(m_socket, &QTcpSocket::disconnected, this, &ControlSession::onDisconnected);
}

ControlSession::~ControlSession() = default;

QHostAddress ControlSession::peerAddress() const {
    return m_socket ? m_socket->peerAddress() : QHostAddress();
}

int ControlSession::secondsSinceLastPacket() const {
    return int((QDateTime::currentMSecsSinceEpoch() - m_lastPacketMs) / 1000);
}

void ControlSession::onReadyRead() {
    m_readBuffer.append(m_socket->readAll());
    if (m_readBuffer.size() > kMaxReadBuffer) {
        closeSession(proto::ErrMalformedMessage, QStringLiteral("控制消息过大"));
        return;
    }
    processBuffer();
}

void ControlSession::onDisconnected() {
    if (m_phase == Phase::Closed) return;
    m_phase = Phase::Closed;
    // 弹窗（嵌套事件循环）打开期间不能销毁本对象：等 runConsent 返回后补发 closed。
    if (m_consentInFlight) return;
    emit closed(this);
}

void ControlSession::processBuffer() {
    while (m_phase != Phase::Closed) {
        if (m_readBuffer.size() < proto::kControlHeaderSize) break;
        proto::ControlFrame frame;
        if (!proto::ControlFrame::parseHeader(m_readBuffer.left(proto::kControlHeaderSize), &frame)) {
            sendError(proto::ErrMalformedMessage, QStringLiteral("控制帧头非法"));
            m_socket->disconnectFromHost();
            m_phase = Phase::Closing;
            break;
        }
        // parseHeader 不暴露原始长度，这里直接读头部 bodyLen 字段
        const quint32 declaredLen = quint32(quint8(m_readBuffer.at(4))) |
                                    (quint32(quint8(m_readBuffer.at(5))) << 8) |
                                    (quint32(quint8(m_readBuffer.at(6))) << 16) |
                                    (quint32(quint8(m_readBuffer.at(7))) << 24);
        if (declaredLen > proto::kMaxControlBody) {
            sendError(proto::ErrMalformedMessage, QStringLiteral("body 超限"));
            m_socket->disconnectFromHost();
            m_phase = Phase::Closing;
            break;
        }
        if (m_readBuffer.size() < proto::kControlHeaderSize + int(declaredLen)) break;

        const QByteArray rawHeader = m_readBuffer.left(proto::kControlHeaderSize);
        frame.body = m_readBuffer.mid(proto::kControlHeaderSize, int(declaredLen));
        m_readBuffer.remove(0, proto::kControlHeaderSize + int(declaredLen));
        m_lastPacketMs = QDateTime::currentMSecsSinceEpoch();

        handleFrame(rawHeader, frame);
    }
}

void ControlSession::handleFrame(const QByteArray& rawHeader, proto::ControlFrame& frame) {
    Q_UNUSED(rawHeader)
    // 契约 §1 精确规则：握手早期接受 1..2；握手完成后（密钥已建立，能解密意味着
    // m_pskEstablished）严格校验 version == 本会话协商版本。RESUME 已在
    // handlePlainMessage 的 ResumeReq 分支先按帧头 version 恢复 m_protoVersion。
    if (m_pskEstablished && m_protoVersion != 0 &&
        frame.version != m_protoVersion &&
        frame.msgType() != proto::MsgType::ResumeReq) {
        sendError(proto::ErrUnsupportedVersion, QStringLiteral("控制帧版本与会话协商版本不一致"));
        m_socket->disconnectFromHost();
        m_phase = Phase::Closing;
        return;
    }
    if (frame.encrypted()) {
        handleEncryptedMessage(frame);
    } else {
        handlePlainMessage(frame);
    }
}

void ControlSession::handlePlainMessage(proto::ControlFrame& frame) {
    switch (frame.msgType()) {
        case proto::MsgType::Hello:
            handleHello(frame.body);
            break;
        case proto::MsgType::ResumeReq:
            // RESUME 不经 HELLO：TV 在新连接上直接发 RESUME_REQ，帧头 version =
            // TV 保存的会话协商版本（ControlClient.kt startResume 用 hs.protoVersion 写头）。
            // 新 ControlSession 的 m_protoVersion 默认 1，若不从这里恢复，V2 会话
            // RESUME 后 PC 会按 V1 的 144B 密钥派生 → 与 TV 的 208B 密钥不一致，
            // RESUME 后所有加密控制帧解密失败。限幅到 1..2 防伪造值。
            if (frame.version == proto::kProtocolVersion ||
                frame.version == proto::kProtocolVersionV2) {
                m_protoVersion = frame.version;
            }
            handleResumeReq(frame.body);
            break;
        case proto::MsgType::Ping:
            sendPong(0, 0);
            break;
        case proto::MsgType::Disconnect:
            closeSession(0, QStringLiteral("对端主动断开"));
            break;
        case proto::MsgType::PairConfirm:
        case proto::MsgType::AuthReq:
            sendError(proto::ErrMalformedMessage, QStringLiteral("配对/认证消息必须加密"));
            break;
        default:
            sendError(proto::ErrInvalidState, QStringLiteral("认证前不接受该消息"));
            break;
    }
}

void ControlSession::handleEncryptedMessage(proto::ControlFrame& frame) {
    QByteArray plain;
    bool ok = false;
    if (m_phase == Phase::Authenticated || m_phase == Phase::Streaming ||
        m_phase == Phase::Closing) {
        if (!m_aesC2S) {
            sendError(proto::ErrInvalidState, QString());
            return;
        }
        const QByteArray nonce = crypto::makeNonce(m_sessionKeys.ctrlSaltC2S, frame.seq);
        if (!acceptSequence(frame.seq)) {
            qCWarning(lcControl) << "控制帧序号重放/越界" << frame.seq;
            return;
        }
        ok = m_aesC2S->open(nonce, frame.encodeHeader(), frame.body, &plain);
    } else if (m_pskEstablished && (m_phase == Phase::ConsentPending || m_phase == Phase::Pairing ||
                                    m_phase == Phase::AuthPending)) {
        // 配对相位：PSK 只依赖 HELLO 阶段的 ECDH，与人工确认无关，因此确认弹窗
        // 打开期间到达的 PAIR_CONFIRM/AUTH_REQ 也能用配对密钥解开。
        const QByteArray nonce = crypto::makeNonce(m_pairKeys.saltC2S, frame.seq);
        if (!m_aesC2S) m_aesC2S = std::make_shared<crypto::AesGcm>(m_pairKeys.keyC2S);
        ok = m_aesC2S->open(nonce, frame.encodeHeader(), frame.body, &plain);
    }
    if (!ok) {
        qCWarning(lcControl) << "控制帧解密/校验失败 type=" << int(frame.type);
        ++m_decryptFailures;
        IControlHost* host = m_server ? m_server->host() : nullptr;
        const bool pairingPhase = m_phase == Phase::ConsentPending || m_phase == Phase::Pairing ||
                                  m_phase == Phase::AuthPending;
        // 本端仍持有该设备 PSK ⇒ 若此刻是结对阶段的首次解密失败，基本可判定双方 PSK 已不一致
        // （TV 重装/清数据、PC 端残留旧 PSK、旧组合 PSK 等）。
        const bool haveStoredPsk =
            host && !m_deviceId.isEmpty() && host->storedPsk(m_deviceId).size() == 32;
        if (haveStoredPsk && pairingPhase && m_decryptFailures == 1) {
            // 恢复流程（PC 端发起）：一次连接内给 TV 明确信号，不再等 8 次连接。
            // 同时清掉本端 stale 配对，下一次握手退回"未配对 → 人工确认"，
            // 否则 TV 修复后重连仍会被旧 PSK 组合出不一致的密钥。
            qCWarning(lcControl) << "PSK 不一致（首次解密失败），清除旧配对并通知 TV 修复 device="
                                 << m_deviceId.left(4).toHex();
            host->forgetPairing(m_deviceId);
            m_server->clearDecryptFailures(m_deviceId);
            const QString text =
                QStringLiteral("psk_mismatch_please_repair: 已清除本端旧配对，请重新配对");
            // 双方密钥已不一致，加密的 ERROR 对端也解不开：此恢复通道必须走明文，
            // TV 的 MSG_ERROR 处理对明文帧直接解析（ControlClient:247）。
            sendPlainControl(proto::MsgType::Error,
                             proto::encodeError(proto::ErrAuthFailed, text), proto::ErrAuthFailed);
            {
                proto::TlvWriter w;
                w.addU16(proto::Tag::ErrorCode, proto::ErrAuthFailed);
                w.addStr(proto::Tag::ErrorText, text);
                sendPlainControl(proto::MsgType::Disconnect, w.take());
            }
            if (m_socket) {
                m_socket->flush();
                m_socket->disconnectFromHost();
            }
            m_phase = Phase::Closed;
            // 明确恢复流程不计入"5 次/IP 封禁"（noteAuthFailure），否则一次重配后
            // 正常配对会被上一次失败的计数误伤。
            if (!m_consentInFlight) emit closed(this);
            return;
        }
        // 兜底自愈：同一设备跨会话连续 8 次解密失败视为协议攻击/凭据长期不一致
        // （对齐 shared-protocol/spec/protocol.md §3.1：连续 8 次失败断开 + 0x1005）。
        const int streak = m_server ? m_server->noteDecryptFailure(m_deviceId) : 0;
        if (streak >= 8 && host && !m_deviceId.isEmpty()) {
            qCWarning(lcControl) << "连续解密失败达到 8 次，清除配对兜底 device="
                                 << m_deviceId.left(4).toHex();
            host->forgetPairing(m_deviceId);
            m_server->clearDecryptFailures(m_deviceId);
        }
        sendError(proto::ErrAuthFailed, QStringLiteral("消息解密失败"));
        m_server->noteAuthFailure(peerAddress().toString());
        closeSession(proto::ErrAuthFailed, QStringLiteral("消息解密失败"));
        return;
    }
    m_decryptFailures = 0;
    if (m_server && !m_deviceId.isEmpty()) m_server->clearDecryptFailures(m_deviceId);

    switch (frame.msgType()) {
        case proto::MsgType::PairConfirm:
            if (m_phase == Phase::ConsentPending) {
                // 人工确认尚未返回：先缓存，确认通过后再校验 proof 并回 PAIR_RESULT。
                m_pendingPairBody = plain;
                break;
            }
            handlePairConfirm(plain);
            break;
        case proto::MsgType::AuthReq:
            if (m_phase == Phase::ConsentPending) {
                m_pendingAuthBody = plain;
                break;
            }
            handleAuthReq(plain);
            break;
        case proto::MsgType::StreamConfig: {
            if (m_phase != Phase::Authenticated && m_phase != Phase::Streaming) {
                sendError(proto::ErrInvalidState, QString());
                break;
            }
            StreamConfig requested;
            if (!proto::decodeStreamConfig(plain, &requested)) {
                sendError(proto::ErrMalformedMessage, QString());
                break;
            }
            quint16 err = 0;
            QString text;
            StreamConfig actual = m_server->host()->applyStreamConfig(this, requested, &err, &text);
            // 协议 V2：ACK 携带 statsIntervalMs（0x0076，仅 V2 会话非默认值写出），
            // TV 收到后按 200ms 周期上报 STATS_REPORT（不必重启会话）。
            StreamConfig wireAck = actual;
            wireAck.statsIntervalMs = m_protoVersion >= proto::kProtocolVersionV2 ? 200 : 500;
            sendControl(proto::MsgType::StreamConfigAck,
                        proto::encodeStreamConfigAck(wireAck, err, text));
            // 0x1008 = 编解码能力不匹配：ACK 已回填"实际生效值"（协议允许）。
            // 例如显式请求 H.265 但 TV 未声明 H265_DEC / PC 无硬 HEVC → 实际 H.264，
            // 此时仍应启动串流，TV 按 ACK 的 codec 配置解码器，避免黑屏。
            const bool adjustedCodec = err == proto::ErrUnsupportedCodec;
            if (err == 0 || adjustedCodec) {
                if (adjustedCodec) {
                    qCWarning(lcControl) << "流配置回填实际 codec=" << int(actual.codec)
                                         << "原因:" << text;
                }
                quint16 startErr = 0;
                if (m_server->host()->startStream(this, &startErr, &text)) {
                    enterStreaming(actual);
                } else {
                    sendError(startErr ? startErr : proto::ErrEncoderFailed, text);
                }
            }
            break;
        }
        case proto::MsgType::StreamStop:
            if (m_server->host()) m_server->host()->stopStream(this, 0);
            setStreaming(false);
            break;
        case proto::MsgType::KeyframeReq:
            if (m_server->host()) {
                QVector<proto::TlvField> f;
                proto::parseTlv(plain, &f);
                m_server->host()->onKeyframeRequest(this, proto::tlvU8(f, proto::Tag::Reason, 1));
            }
            break;
        case proto::MsgType::Nack: {
            QVector<proto::TlvField> f;
            if (!proto::parseTlv(plain, &f)) break;
            const quint32 frameId = proto::tlvU32(f, proto::Tag::FrameId, 0);
            const QByteArray bitmap = proto::tlvBytes(f, proto::Tag::FragBitmap);
            if (m_server->host()) m_server->host()->onNack(this, frameId, bitmap);
            break;
        }
        case proto::MsgType::StatsReport: {
            SessionStats stats;
            if (proto::decodeStatsReport(plain, &stats) && m_server->host()) {
                m_server->host()->onStats(this, stats);
            }
            break;
        }
        case proto::MsgType::InputEvent: {
            proto::InputEventMsg ev;
            if (!proto::decodeInputEvent(plain, &ev)) break;
            quint32 dropped = 0;
            if (m_phase != Phase::Streaming || m_inputPaused ||
                m_inputGrant == InputGrant::None) {
                ++m_inputDropped;
                dropped = m_inputDropped;
            } else if (m_server->host()) {
                m_server->host()->onInputEvent(this, ev, &m_inputDropped);
                dropped = m_inputDropped;
            }
            proto::TlvWriter w;
            w.addU32(proto::Tag::InputSeq, ev.inputSeq);
            w.addU32(proto::Tag::LostPackets, dropped);
            sendControl(proto::MsgType::InputAck, w.take());
            break;
        }
        case proto::MsgType::Clipboard: {
            QVector<proto::TlvField> f;
            if (!proto::parseTlv(plain, &f)) break;
            const QString mime = proto::tlvStr(f, proto::Tag::Mime);
            const QByteArray data = proto::tlvBytes(f, proto::Tag::Data);
            const quint8 mode = proto::tlvU8(f, proto::Tag::ClipboardMode, 0);
            if (m_server->host()) m_server->host()->onClipboard(this, mime, data, mode);
            break;
        }
        case proto::MsgType::Ping:
            sendPong(0, 0);
            break;
        case proto::MsgType::Disconnect:
            closeSession(0, QStringLiteral("对端主动断开"));
            break;
        case proto::MsgType::LayoutAck:
            break;
        case proto::MsgType::Hello:
        case proto::MsgType::AuthOk:
            sendError(proto::ErrInvalidState, QString());
            break;
        default:
            break;
    }
}

bool ControlSession::handleHello(const QByteArray& body) {
    if (m_phase != Phase::Handshaking) {
        sendError(proto::ErrInvalidState, QString());
        return false;
    }
    proto::HelloInfo hello;
    if (!proto::decodeHello(body, &hello)) {
        sendError(proto::ErrMalformedMessage, QStringLiteral("HELLO 字段非法"));
        return false;
    }
    // 协议 V2 版本协商（契约 §1）：交集检查 protoMin <= 2 && protoMax >= 1；
    // 协商版本 = min(client.protoMax, kProtocolVersionMax)（本端支持 [1,2]）。
    if (hello.protoMax < proto::kProtocolVersionMin || hello.protoMin > proto::kProtocolVersionMax) {
        sendError(proto::ErrUnsupportedVersion, QString());
        return false;
    }
    m_protoVersion = std::min<quint16>(hello.protoMax, proto::kProtocolVersionMax);
    if (m_server->isBanned(peerAddress().toString())) {
        sendControl(proto::MsgType::Error,
                    proto::encodeError(proto::ErrRateLimited,
                                       QStringLiteral("请求过于频繁，请稍后再试"), 30000),
                    0, proto::ErrRateLimited);
        return false;
    }

    m_deviceId = hello.deviceId;
    m_clientIdentityPub = hello.identityPub;
    m_nonceC = hello.nonce;
    m_mediaPort = hello.mediaPort;
    // HELLO 里的 caps 是可选字段（协议 §5/§12）；PAIR_CONFIRM 会再次覆盖。
    // 流配置协商（H.265 可用性）依赖它，必须在这里存进会话。
    m_clientCaps = hello.caps;
    // TV 显示模式（0x002B，可选）：副屏按 TV 最高支持分辨率设置时读取
    m_displayWidth = hello.displayWidth;
    m_displayHeight = hello.displayHeight;
    m_displayHz = hello.displayHz;
    // 新的握手阶段从零计"本会话首次解密失败"（HELLO 前到达的垃圾帧不应影响恢复判定）
    m_decryptFailures = 0;

    m_eph = crypto::EcdhKey::generate();
    if (!m_eph.isValid()) {
        sendError(proto::ErrAuthFailed, QStringLiteral("密钥生成失败"));
        return false;
    }
    m_nonceS = crypto::randomBytes(16);
    const crypto::EcdhKey clientEph = crypto::EcdhKey::fromPublicKey(hello.ephPub);
    if (!clientEph.isValid()) {
        sendError(proto::ErrMalformedMessage, QStringLiteral("客户端临时公钥非法"));
        return false;
    }
    const QByteArray shared = m_eph.deriveShared(clientEph);
    if (shared.size() != 32) {
        sendError(proto::ErrAuthFailed, QStringLiteral("ECDH 失败"));
        return false;
    }

    proto::TranscriptInput ti;
    ti.proto = m_protoVersion;  // u16 proto = 协商版本（V2 向量 proto=2；前缀仍 "LanScreen/1"）
    ti.serverId = m_serverId;
    ti.deviceId = m_deviceId;
    ti.identityPubS = m_identity.publicKey();
    ti.identityPubC = m_clientIdentityPub;
    ti.ephPubS = m_eph.publicKey();
    ti.ephPubC = hello.ephPub;
    ti.nonceS = m_nonceS;
    ti.nonceC = m_nonceC;
    ti.pairingPolicy = 1;
    m_transcript = proto::transcriptHash(ti);
    if (m_transcript.size() != 32) {
        sendError(proto::ErrAuthFailed, QStringLiteral("transcript 计算失败"));
        return false;
    }

    // 首次配对：psk = HKDF(shared, transcript, LanScreen-PSK-v1, 32)
    m_pairingSecret = proto::pairingSecret(shared, m_transcript);
    if (m_pairingSecret.size() != 32) {
        sendError(proto::ErrAuthFailed, QStringLiteral("PSK 派生失败"));
        return false;
    }

    const QString code = proto::pairingCode(m_transcript);
    const QString fingerprint = proto::fingerprintHex(m_identity.publicKey());

    // 设备记录与信任
    bool blocked = false, autoAllow = false;
    QString storedName;
    QByteArray storedIdentity;
    const bool known = m_server->host()->lookupDevice(m_deviceId, &blocked, &autoAllow, &storedName,
                                                      &storedIdentity);
    if (blocked) {
        sendError(proto::ErrDeviceBlocked, QString());
        m_phase = Phase::Closing;
        return false;
    }
    if (known && !storedIdentity.isEmpty() &&
        !crypto::constantTimeEquals(storedIdentity, m_clientIdentityPub)) {
        // 身份漂移（TV 清数据/重装、identity 密钥轮换）：旧 device_id 的信任记录已失效。
        // 自动 forget 而不是硬失败留在 stale 注册项上——否则 TV 每次重连都撞 0x100D，
        // 必须让下一次握手退回"未配对 → 人工确认"才能恢复。
        // 该自动 forget 不加拒绝冷却（区别于 UI 的手动"移除设备"）。
        qCWarning(lcControl) << "设备身份公钥变化，自动清除旧配对 device="
                             << m_deviceId.left(4).toHex();
        m_server->host()->forgetPairing(m_deviceId);
        sendError(proto::ErrIdentityMismatch,
                  QStringLiteral("设备身份公钥变化，已清除旧配对，请重新发起配对"));
        m_phase = Phase::Closing;
        return false;
    }

    m_deviceName = known && !storedName.isEmpty() ? storedName
                                                  : QStringLiteral("TV-%1").arg(QString::fromLatin1(m_deviceId.left(4).toHex()));
    DeviceInfo device;
    device.id = QString::fromLatin1(m_deviceId.toHex());
    device.name = m_deviceName;
    device.ip = peerAddress().toString();
    device.identityPub = m_clientIdentityPub;

    // PSK / 配对密钥只依赖 HELLO 阶段的 ECDH 与 transcript，与人工确认无关。
    // 必须在弹窗之前派生完毕：确认对话框打开期间 TV 会立即发来用配对密钥加密的
    // PAIR_CONFIRM；若此时还没有密钥，只能按“解密失败”丢弃整条会话。
    Phase nextPhase = Phase::Pairing;
    if (known) {
        const QByteArray storedPsk = m_server->host()->storedPsk(m_deviceId);
        if (storedPsk.size() == 32) {
            m_psk = proto::combinePsk(storedPsk, m_pairingSecret, m_transcript);
            nextPhase = Phase::AuthPending;
        } else {
            m_psk = m_pairingSecret;
        }
    } else {
        m_psk = m_pairingSecret;
    }
    m_pairKeys = crypto::PairKeyMaterial::derive(m_psk, m_transcript);
    m_pskEstablished = m_pairKeys.keyC2S.size() == 32;
    if (!m_pskEstablished) {
        sendError(proto::ErrAuthFailed, QStringLiteral("配对密钥派生失败"));
        return false;
    }

    // HELLO_ACK（明文）：TV 此时还没有配对密钥，必须显式按明文发送，
    // 不能让它走 sealControl 的相位判断（否则已配对设备会被加密成不可解）。
    // 帧头 version 固定 1（旧 TV 必须能解析）；协商结果经 TLV proto_min/proto_max 传递。
    {
        proto::TlvWriter w;
        w.addU16(proto::Tag::ProtoMin, proto::kProtocolVersionMin);
        w.addU16(proto::Tag::ProtoMax, proto::kProtocolVersionMax);
        w.addBytes(proto::Tag::DeviceId, m_serverId);
        w.addBytes(proto::Tag::EphPub, m_eph.publicKey());
        w.addBytes(proto::Tag::Nonce, m_nonceS);
        w.addU8(proto::Tag::PairingPolicy, 1);
        w.addBytes(proto::Tag::IdentityPub, m_identity.publicKey());
        w.addBytes(proto::Tag::IdentitySig, m_identity.sign(m_transcript));
        w.addBytes(proto::Tag::Fingerprint, crypto::sha256(m_identity.publicKey()));
        w.addU16(proto::Tag::FeedbackPort, m_server->host()->feedbackPort());
        sendPlainControl(proto::MsgType::HelloAck, w.take());
    }

    // 人工确认：未知设备必弹窗；已知设备仅在 autoAllow 且指纹一致时跳过
    if (!known || !autoAllow) {
        m_consentDevice = device;
        m_consentFingerprint = fingerprint;
        m_consentCode = code;
        m_nextPhase = nextPhase;
        m_phase = Phase::ConsentPending;
        // 关键：不能在 readyRead 调用栈里 exec() 模态框。否则嵌套事件循环期间
        // 本 socket 的 readyRead 不会被派发，TV 发来的 PAIR_CONFIRM 会一直滞留
        // （表现为电脑端弹窗后配对永远不完成）。排队到下一轮事件循环再弹窗。
        QTimer::singleShot(0, this, [this]() { runConsent(); });
        qCInfo(lcControl) << "HELLO 接受，等待人工确认，设备" << m_deviceName << "指纹:" << fingerprint;
        return true;
    }

    m_consent.allow = true;
    m_consent.always = true;
    m_inputGrant = InputGrant::Remote;
    m_phase = nextPhase;
    qCInfo(lcControl) << "HELLO 接受，设备" << m_deviceName << "已配对:" << known
                      << "指纹:" << fingerprint;
    return true;
}

// 人工确认弹窗（异步）：此时 readyRead 已返回，事件循环正常运行，
// 确认期间到达的 PAIR_CONFIRM/AUTH_REQ 会被解密并按相位缓存。
void ControlSession::runConsent() {
    if (m_phase != Phase::ConsentPending) return;
    m_consentInFlight = true;
    ConsentDecision decision;
    if (m_server && m_server->host()) {
        decision = m_server->host()->requestConsent(m_consentDevice, m_consentFingerprint,
                                                    m_consentCode,
                                                    m_server->options().consentTimeoutMs);
    }
    m_consentInFlight = false;

    if (m_phase == Phase::Closed) {
        // 弹窗期间对端断开：onDisconnected 已把 closed 延迟到这里补发。
        emit closed(this);
        return;
    }
    if (!decision.allow) {
        qCInfo(lcControl) << "人工确认被拒绝或超时，关闭会话";
        closeSession(proto::ErrConsentDenied, QStringLiteral("电脑端拒绝或确认超时"));
        return;
    }

    m_consent = decision;
    m_inputGrant = decision.allowInput ? InputGrant::Remote : InputGrant::None;
    m_clipboard = decision.clipboard;
    m_phase = m_nextPhase;
    qCInfo(lcControl) << "人工确认通过，设备" << m_deviceName << "进入相位" << int(m_phase);

    // 确认期间排队的配对消息：按到达顺序补处理
    if (!m_pendingPairBody.isEmpty()) {
        const QByteArray body = m_pendingPairBody;
        m_pendingPairBody.clear();
        if (!handlePairConfirm(body)) return;
    }
    if (!m_pendingAuthBody.isEmpty()) {
        const QByteArray body = m_pendingAuthBody;
        m_pendingAuthBody.clear();
        if (!handleAuthReq(body)) return;
    }
}

bool ControlSession::handlePairConfirm(const QByteArray& body) {
    if (m_phase != Phase::Pairing) {
        sendError(proto::ErrInvalidState, QString());
        return false;
    }
    QVector<proto::TlvField> fields;
    if (!proto::parseTlv(body, &fields)) {
        sendError(proto::ErrMalformedMessage, QString());
        return false;
    }
    const QByteArray proof = proto::tlvBytes(fields, proto::Tag::Proof);
    const QByteArray bodyWithoutProof = tlvWithoutTag(body, quint16(proto::Tag::Proof));
    const QByteArray expected =
        proto::pairProof(m_psk, true, m_transcript, 0x03, bodyWithoutProof);
    if (proof.size() != 32 || !crypto::constantTimeEquals(proof, expected)) {
        qCWarning(lcControl) << "PAIR_CONFIRM proof 不匹配 body=" << bodyWithoutProof.size()
                             << "proofLen=" << proof.size();
        m_server->noteAuthFailure(peerAddress().toString());
        sendError(proto::ErrAuthFailed, QStringLiteral("配对校验收不到有效证明"));
        closeSession(proto::ErrAuthFailed, QStringLiteral("配对失败"));
        return false;
    }

    const QString name = proto::tlvStr(fields, proto::Tag::DeviceName, m_deviceName);
    const QString model = proto::tlvStr(fields, proto::Tag::Model);
    const quint64 caps = proto::tlvU64(fields, proto::Tag::Caps, 0);
    m_deviceName = name;
    m_model = model;
    // caps 在 PAIR_CONFIRM 中同样是可选字段：旧端省略时保留 HELLO 声明的值
    if (caps != 0) m_clientCaps = caps;

    DeviceInfo device;
    device.id = QString::fromLatin1(m_deviceId.toHex());
    device.name = name;
    device.model = model;
    device.ip = peerAddress().toString();
    device.identityPub = m_clientIdentityPub;
    device.caps = caps;
    device.trusted = true;
    if (!m_server->host()->storePairing(device, m_psk, m_consent)) {
        sendError(proto::ErrAuthFailed, QStringLiteral("保存配对信息失败"));
        return false;
    }

    // PAIR_RESULT（配对密钥 S2C）
    QByteArray serverBody;
    {
        proto::TlvWriter w;
        w.addBytes(proto::Tag::DeviceId, m_serverId);
        w.addStr(proto::Tag::DeviceName, m_server->options().alias);
        w.addStr(proto::Tag::Model, QStringLiteral("Windows"));
        w.addU64(proto::Tag::Caps, 0);
        w.addU8(proto::Tag::Trusted, 1);
        serverBody = w.take();
    }
    const QByteArray serverProof =
        proto::pairProof(m_psk, false, m_transcript, 0x04, serverBody);
    {
        proto::TlvWriter w;
        w.addBytes(proto::Tag::Proof, serverProof);
        serverBody.append(w.take());
    }

    // 加密（pairKeyS2C, seq=1）
    proto::ControlFrame f;
    f.version = m_protoVersion;  // 配对相位帧头 version = 协商版本（附录 A.2）
    f.type = quint8(proto::MsgType::PairResult);
    f.seq = 1;
    f.flags = proto::kFlagEncrypted;
    f.status = 0;
    f.body = QByteArray(serverBody.size() + 16, '\0');
    const QByteArray header = f.encodeHeader();
    const QByteArray nonce = crypto::makeNonce(m_pairKeys.saltS2C, 1);
    crypto::AesGcm aes(m_pairKeys.keyS2C);
    bool sealed = false;
    const QByteArray cipher = aes.seal(nonce, header, serverBody, &sealed);
    if (!sealed) {
        sendError(proto::ErrAuthFailed, QStringLiteral("PAIR_RESULT 加密失败"));
        return false;
    }
    f.body = cipher;
    m_socket->write(f.encodeHeader() + cipher);

    m_phase = Phase::AuthPending;
    return true;
}

bool ControlSession::handleAuthReq(const QByteArray& body) {
    if (m_phase != Phase::AuthPending && m_phase != Phase::Pairing) {
        sendError(proto::ErrInvalidState, QString());
        return false;
    }
    QVector<proto::TlvField> fields;
    if (!proto::parseTlv(body, &fields)) {
        sendError(proto::ErrMalformedMessage, QString());
        return false;
    }
    const QByteArray deviceId = proto::tlvBytes(fields, proto::Tag::DeviceId);
    const QByteArray nonceC2 = proto::tlvBytes(fields, proto::Tag::Nonce);
    const QByteArray proof = proto::tlvBytes(fields, proto::Tag::Proof);
    if (deviceId.size() != 16 || nonceC2.size() != 16 || proof.size() != 32 ||
        !crypto::constantTimeEquals(deviceId, m_deviceId)) {
        sendError(proto::ErrMalformedMessage, QString());
        return false;
    }
    const QByteArray expected = proto::authProof(m_psk, deviceId, nonceC2, m_nonceS);
    if (!crypto::constantTimeEquals(proof, expected)) {
        m_server->noteAuthFailure(peerAddress().toString());
        sendError(proto::ErrAuthFailed, QStringLiteral("AUTH 证明无效"));
        closeSession(proto::ErrAuthFailed, QStringLiteral("认证失败"));
        return false;
    }

    m_nonceC2 = nonceC2;
    // 会话密钥按协商版本派生（V2 = "LanScreen-Session-v2" 208B 含 fecKey/fecSalt）
    m_sessionKeys = crypto::SessionKeyMaterial::derive(m_psk, m_nonceC2, m_nonceS, m_protoVersion);
    if (m_sessionKeys.ctrlKeyS2C.size() != 32) {
        sendError(proto::ErrAuthFailed, QStringLiteral("会话密钥派生失败"));
        return false;
    }
    m_aesC2S = std::make_shared<crypto::AesGcm>(m_sessionKeys.ctrlKeyC2S);
    m_aesS2C = std::make_shared<crypto::AesGcm>(m_sessionKeys.ctrlKeyS2C);
    m_outSeq = 0;
    m_sessionTag = m_server->allocateSessionTag();
    m_resumeToken = crypto::randomBytes(16);

    // 登记 resume token（30s）
    {
        ControlServer::ResumeEntry entry;
        entry.deviceId = m_deviceId;
        entry.psk = m_psk;
        entry.sessionId = m_sessionId;
        entry.expiresMs = QDateTime::currentMSecsSinceEpoch() + 30000;
        m_server->m_resumeTokens.insert(m_resumeToken, entry);
    }

    proto::TlvWriter w;
    w.addU32(proto::Tag::SessionId, m_sessionId);
    w.addU32(proto::Tag::SessionTag, m_sessionTag);
    quint64 capsGranted = 1ULL << 13;  // MULTI_TARGET
    // 协议 V2：协商版本 == 2 时声明 CAP_LANSCREEN_V2_FEATURES（bit17）：
    // FEC parity / STATS_FAST 快反馈 / 媒体头 RETRANSMIT 掩码 AAD（契约 §1）
    if (m_protoVersion >= proto::kProtocolVersionV2) {
        capsGranted |= (1ULL << 17);
    }
    if (m_server->host() && m_server->host()->audioAvailable()) {
        capsGranted |= proto::caps::kCapAudioOpus;
    }
    w.addU64(proto::Tag::CapsGranted, capsGranted);
    w.addBytes(proto::Tag::ResumeToken, m_resumeToken);
    w.addU16(proto::Tag::HeartbeatMs, 2000);
    w.addU64(proto::Tag::ServerTimeMs, quint64(QDateTime::currentMSecsSinceEpoch()));
    w.addU32(proto::Tag::MaxBitrateKbps, m_server->host()->maxBitrateKbps());
    w.addU16(proto::Tag::FeedbackPort, m_server->host()->feedbackPort());

    m_phase = Phase::Authenticated;
    sendControl(proto::MsgType::AuthOk, w.take());  // 用 ctrlKeyS2C seq=1
    qCInfo(lcControl) << "会话认证成功 sessionId=" << m_sessionId << "tag=" << m_sessionTag;
    emit m_server->sessionAuthenticated(this);
    return true;
}

bool ControlSession::handleResumeReq(const QByteArray& body) {
    QVector<proto::TlvField> fields;
    if (!proto::parseTlv(body, &fields)) return false;
    const QByteArray token = proto::tlvBytes(fields, proto::Tag::ResumeToken);
    const QByteArray nonceC3 = proto::tlvBytes(fields, proto::Tag::Nonce);
    if (token.size() != 16 || nonceC3.size() != 16) {
        sendError(proto::ErrMalformedMessage, QString());
        return false;
    }
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    auto it = m_server->m_resumeTokens.find(token);
    if (it == m_server->m_resumeTokens.end() || it.value().expiresMs < now) {
        sendError(proto::ErrResumeExpired, QString());
        return false;
    }
    const QByteArray cacheKey = token + nonceC3;
    // 规范 §10：同一 token 使用不同 nonce 视为二次消费 → 0x100B
    for (auto cit = m_server->m_resumeCache.constBegin(); cit != m_server->m_resumeCache.constEnd(); ++cit) {
        if (cit.key().startsWith(token) && cit.key() != cacheKey && cit.value().expiresMs > now) {
            sendError(proto::ErrResumeExpired, QString());
            return false;
        }
    }
    auto cacheIt = m_server->m_resumeCache.find(cacheKey);
    quint32 tag = 0;
    QByteArray nonceS2;
    if (cacheIt != m_server->m_resumeCache.end() && cacheIt.value().expiresMs > now) {
        tag = cacheIt.value().sessionTag;
        nonceS2 = cacheIt.value().nonceS2;
    } else {
        tag = m_server->allocateSessionTag();
        nonceS2 = crypto::randomBytes(16);
        ControlServer::ResumeCacheEntry ce;
        ce.sessionId = it.value().sessionId;
        ce.sessionTag = tag;
        ce.nonceS2 = nonceS2;
        ce.expiresMs = now + 5000;
        m_server->m_resumeCache.insert(cacheKey, ce);
    }

    m_psk = it.value().psk;
    m_sessionTag = tag;
    // RESUME 会话沿用原会话的协商版本：客户端支持 V2（本端新的 HELLO 已带 proto_max=2）
    // 时允许 2，否则保持对象内当前值（新对象默认 1）。token 建立时两端版本未单独记录，
    // 以本会话 HELLO 协商结果为准（同一次连接发起 RESUME）。

    // RESUME_OK 必须在派生新 epoch 密钥之前以明文发送：客户端还不知道 nonceS2，
    // 无法用新会话密钥解密；它需要用明文里的 nonceS2 派生密钥后，后续消息才加密。
    {
        proto::TlvWriter w;
        w.addU32(proto::Tag::SessionId, m_sessionId);
        w.addU32(proto::Tag::SessionTag, tag);
        w.addBytes(proto::Tag::Nonce, nonceS2);
        w.addU8(proto::Tag::IdrPending, 1);
        w.addU16(proto::Tag::FeedbackPort, m_server->host()->feedbackPort());
        w.addU32(proto::Tag::MaxBitrateKbps, m_server->host()->maxBitrateKbps());
        sendControl(proto::MsgType::ResumeOk, w.take());
    }

    // 发出后立即启用新 epoch：旧 tag/旧密钥作废（密钥按协商版本派生）
    m_sessionKeys = crypto::SessionKeyMaterial::derive(m_psk, nonceC3, nonceS2, m_protoVersion);
    m_aesC2S = std::make_shared<crypto::AesGcm>(m_sessionKeys.ctrlKeyC2S);
    m_aesS2C = std::make_shared<crypto::AesGcm>(m_sessionKeys.ctrlKeyS2C);
    m_outSeq = 0;
    m_phase = Phase::Authenticated;

    // 旧会话立即作废（同 deviceId）
    for (ControlSession* s : m_server->m_sessions) {
        if (s != this && s->deviceId() == it.value().deviceId) {
            s->closeSession(0, QStringLiteral("已被新会话恢复取代"));
        }
    }

    emit m_server->sessionAuthenticated(this);
    return true;
}

void ControlSession::enterStreaming(const StreamConfig& config) {
    m_config = config;
    m_phase = Phase::Streaming;
    QByteArray merged;
    {
        proto::TlvWriter w;
        w.addU32(proto::Tag::SessionTag, m_sessionTag);
        merged = w.take();
    }
    // 协议 V2：V2 会话请求 200ms STATS 上报周期（写入 0x0076）；V1 保持 500（不写 tag，
    // 保证 V1 线上字节与旧版完全一致，TV 旧端按默认 500ms 上报）。
    StreamConfig wire = config;
    wire.statsIntervalMs = m_protoVersion >= proto::kProtocolVersionV2 ? 200 : 500;
    merged.append(proto::encodeStreamConfig(wire));
    sendControl(proto::MsgType::StreamStart, merged);
}

void ControlSession::setStreaming(bool on) {
    if (!on) {
        m_phase = Phase::Authenticated;
        return;
    }
    m_phase = Phase::Streaming;
}

bool ControlSession::acceptSequence(quint32 seq) {
    if (seq == 0) return false;
    if (m_highestInSeq == 0) {
        m_highestInSeq = seq;
        m_seenSeqs.insert(seq);
        return true;
    }
    if (seq > m_highestInSeq) {
        m_highestInSeq = seq;
        m_seenSeqs.insert(seq);
        // 清理窗口外
        QSet<quint32> kept;
        for (quint32 s : m_seenSeqs) {
            if (m_highestInSeq - s < 64) kept.insert(s);
        }
        m_seenSeqs = kept;
        return true;
    }
    if (m_highestInSeq - seq >= 64) return false;
    if (m_seenSeqs.contains(seq)) return false;
    m_seenSeqs.insert(seq);
    return true;
}

// 显式明文控制帧：只用于 HELLO/HELLO_ACK 与配对前必需的错误通知。
// 不受当前相位/密钥状态影响，避免“已配对设备在 HELLO_ACK 阶段被加密”。
// 帧头 version：HELLO/HELLO_ACK 固定 1（旧 TV 必须能解析，契约 §1 精确规则）；
// 其它明文帧（如 psk_mismatch 的 ERROR/Disconnect）按协商版本写。
void ControlSession::sendPlainControl(proto::MsgType type, const QByteArray& body, quint16 status) {
    if (!m_socket || m_socket->state() != QAbstractSocket::ConnectedState) return;
    proto::ControlFrame f;
    f.type = quint8(type);
    f.flags = 0;
    f.seq = 0;
    f.status = status;
    f.body = body;
    f.version = (type == proto::MsgType::Hello || type == proto::MsgType::HelloAck)
                    ? proto::kProtocolVersion
                    : m_protoVersion;
    m_socket->write(f.encodeHeader() + body);
}

QByteArray ControlSession::sealControl(proto::MsgType type, const QByteArray& body, quint8 flags,
                                       quint16 status) {
    proto::ControlFrame f;
    f.type = quint8(type);
    f.status = status;
    f.flags = flags;
    // 帧头 version（附录 A.2）：HELLO/HELLO_ACK 固定 1；其它控制帧按会话协商版本。
    f.version = (type == proto::MsgType::Hello || type == proto::MsgType::HelloAck)
                    ? proto::kProtocolVersion
                    : m_protoVersion;

    const bool useSession = m_aesS2C && m_aesS2C->isValid() &&
                            (m_phase == Phase::Authenticated || m_phase == Phase::Streaming ||
                             m_phase == Phase::Closing);
    const bool usePair = !useSession && m_pskEstablished &&
                         (m_phase == Phase::Pairing || m_phase == Phase::AuthPending);

    if (!useSession && !usePair) {
        f.flags = flags;
        f.seq = ++m_outSeq;
        f.body = body;
        return f.encodeHeader() + body;
    }

    f.flags = quint8(flags | proto::kFlagEncrypted);
    f.seq = useSession ? ++m_outSeq : 1;
    // bodyLen 必须包含 16B tag，且 AAD 使用的头与实际发送的头逐字节一致
    f.body = QByteArray(body.size() + 16, '\0');
    const QByteArray header = f.encodeHeader();
    crypto::AesGcm* aes = useSession ? m_aesS2C.get() : nullptr;
    std::shared_ptr<crypto::AesGcm> pairAes;
    if (!useSession) pairAes = std::make_shared<crypto::AesGcm>(m_pairKeys.keyS2C);
    const QByteArray nonce = crypto::makeNonce(useSession ? m_sessionKeys.ctrlSaltS2C
                                                         : m_pairKeys.saltS2C,
                                              f.seq);
    bool ok = false;
    const QByteArray cipher = (useSession ? aes : pairAes.get())->seal(nonce, header, body, &ok);
    if (!ok) return {};
    f.body = cipher;
    return f.encodeHeader() + cipher;
}

void ControlSession::sendControl(proto::MsgType type, const QByteArray& body, quint8 flags,
                                 quint16 status) {
    if (!m_socket || m_socket->state() != QAbstractSocket::ConnectedState) return;
    const QByteArray datagram = sealControl(type, body, flags, status);
    if (datagram.isEmpty()) return;
    m_socket->write(datagram);
}

void ControlSession::sendError(quint16 code, const QString& text) {
    sendControl(proto::MsgType::Error, proto::encodeError(code, text), 0, code);
}

void ControlSession::sendLayoutUpdate(const ScreenTarget& target) {
    sendControl(proto::MsgType::LayoutUpdate, proto::encodeLayoutUpdate(target));
}

void ControlSession::sendPong(quint32 t0us, quint32 t1us) {
    proto::TlvWriter w;
    w.addU64(proto::Tag::T0Us, quint64(t0us));
    w.addU64(proto::Tag::T1Us, quint64(t1us));
    w.addU64(proto::Tag::T2Us, quint64(QDateTime::currentMSecsSinceEpoch()));
    sendControl(proto::MsgType::Pong, w.take());
}

void ControlSession::closeSession(quint16 code, const QString& text) {
    if (m_phase == Phase::Closed) return;
    if (m_socket && m_socket->state() == QAbstractSocket::ConnectedState) {
        if (code != 0) sendError(code, text);
        proto::TlvWriter w;
        w.addU16(proto::Tag::ErrorCode, code);
        w.addStr(proto::Tag::ErrorText, text);
        sendControl(proto::MsgType::Disconnect, w.take());
        m_socket->flush();
        m_socket->disconnectFromHost();
    }
    m_phase = Phase::Closed;
    // 弹窗（嵌套事件循环）仍在栈上时不能销毁本对象，closed 由 runConsent 补发。
    if (m_consentInFlight) return;
    emit closed(this);
}

// ============================================================================
ControlServer::ControlServer(QObject* parent) : QObject(parent) {}

ControlServer::~ControlServer() { stop(); }

void ControlServer::setIdentity(const QByteArray& serverId, const crypto::EcdsaKey& identity) {
    m_serverId = serverId;
    m_identity = identity;
    m_options.serverId = serverId;
}

bool ControlServer::start(const ControlServerOptions& options, QString* error) {
    stop();
    m_options = options;
    if (!m_options.serverId.isEmpty()) m_serverId = m_options.serverId;
    if (m_serverId.isEmpty() || m_serverId.size() != 16) {
        m_serverId = crypto::randomBytes(16);
    }
    if (!m_identity.isValid()) {
        m_identity = crypto::EcdsaKey::generate();
    }

    m_tcpServer = new QTcpServer(this);
    connect(m_tcpServer, &QTcpServer::newConnection, this, &ControlServer::onNewConnection);

    QVector<quint16> candidates;
    candidates.append(m_options.preferredPort);
    if (m_options.allowFallback) {
        for (quint16 p = m_options.fallbackFirst; p <= m_options.fallbackLast; ++p) {
            if (p != m_options.preferredPort) candidates.append(p);
        }
    }
    bool bound = false;
    for (quint16 p : candidates) {
        if (m_tcpServer->listen(QHostAddress::AnyIPv4, p)) {
            m_port = m_tcpServer->serverPort();  // p==0 时取内核分配的临时端口
            bound = true;
            break;
        }
    }
    if (!bound) {
        if (error) *error = QStringLiteral("控制端口 47821 及回退端口均被占用");
        delete m_tcpServer;
        m_tcpServer = nullptr;
        m_port = 0;
        return false;
    }
    qCInfo(lcControl) << "控制服务器监听 TCP" << m_port;

    m_heartbeatTimer = new QTimer(this);
    m_heartbeatTimer->setInterval(1000);
    connect(m_heartbeatTimer, &QTimer::timeout, this, &ControlServer::onHeartbeatTick);
    m_heartbeatTimer->start();
    emit portChanged(m_port);
    return true;
}

void ControlServer::stop() {
    if (m_heartbeatTimer) {
        m_heartbeatTimer->stop();
        m_heartbeatTimer->deleteLater();
        m_heartbeatTimer = nullptr;
    }
    const auto sessionsCopy = m_sessions;
    for (ControlSession* s : sessionsCopy) {
        if (s) s->closeSession(0, QStringLiteral("服务器停止"));
    }
    m_sessions.clear();
    if (m_tcpServer) {
        m_tcpServer->close();
        m_tcpServer->deleteLater();
        m_tcpServer = nullptr;
    }
    m_port = 0;
}

void ControlServer::onNewConnection() {
    while (m_tcpServer && m_tcpServer->hasPendingConnections()) {
        QTcpSocket* socket = m_tcpServer->nextPendingConnection();
        if (!socket) break;
        const QString ip = socket->peerAddress().toString();
        if (!isPrivateAddress(socket->peerAddress())) {
            qCWarning(lcControl) << "拒绝非内网来源" << ip;
            socket->disconnectFromHost();
            socket->deleteLater();
            continue;
        }
        if (isBanned(ip)) {
            socket->disconnectFromHost();
            socket->deleteLater();
            continue;
        }
        if (!m_host) {
            socket->disconnectFromHost();
            socket->deleteLater();
            emit logMessage(QStringLiteral("控制服务器未配置宿主，丢弃连接"));
            continue;
        }
        if (m_sessions.size() >= m_options.maxSessions) {
            socket->disconnectFromHost();
            socket->deleteLater();
            emit logMessage(QStringLiteral("会话数已达上限，拒绝 %1").arg(ip));
            continue;
        }
        auto* session = new ControlSession(socket, this, this);
        m_sessions.append(session);
        connect(session, &ControlSession::closed, this, [this, session]() {
            // 必须先通知宿主再销毁会话：SessionOrchestrator 要按这个对象摘除
            // StreamSender / 成员并销毁空出的编码组。此前只 emit sessionClosed
            // 而无人连接该信号，旧 sender 永不停止（多路发送 + 队列无限堆积）。
            if (m_host) m_host->onSessionClosed(session);
            emit sessionClosed(session->sessionId());
            removeSession(session);
        });
        emit sessionAccepted(session);
        qCInfo(lcControl) << "接受控制连接" << ip << "sessionId=" << session->sessionId();

        // 每 IP HELLO 限流
        PeerState& peer = m_peers[ip];
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        if (now - peer.windowStartMs > 60000) {
            peer.windowStartMs = now;
            peer.hellos = 0;
        }
        ++peer.hellos;
        if (peer.hellos > 10) {
            socket->disconnectFromHost();
        }
    }
}

void ControlServer::removeSession(ControlSession* session) {
    m_sessions.removeAll(session);
    if (session) session->deleteLater();
}

void ControlServer::onHeartbeatTick() {
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const auto sessionsCopy = m_sessions;
    for (ControlSession* s : sessionsCopy) {
        if (!s) continue;
        if (s->phase() <= ControlSession::Phase::AuthPending) {
            // 人工确认弹窗有自己的超时（consentTimeoutMs），期间不计入握手超时，
            // 否则 10s 就会把仍在等待用户点击的会话掐断。
            if (s->phase() == ControlSession::Phase::ConsentPending) continue;
            if (now - s->createdAtMs() > m_options.handshakeTimeoutMs) {
                s->closeSession(proto::ErrPairingTimeout, QStringLiteral("握手超时"));
            }
            continue;
        }
        const int idle = s->secondsSinceLastPacket();
        if (idle >= 10 && m_host) {
            m_host->onSessionHeartbeat(s, 2);
        } else if (idle >= 6 && m_host) {
            m_host->onSessionHeartbeat(s, 1);
        }
        if (idle >= 30) {
            s->closeSession(0, QStringLiteral("心跳超时"));
        }
    }
    // 清理过期 resume token / cache
    for (auto it = m_resumeTokens.begin(); it != m_resumeTokens.end();) {
        if (it.value().expiresMs < now) it = m_resumeTokens.erase(it);
        else ++it;
    }
    for (auto it = m_resumeCache.begin(); it != m_resumeCache.end();) {
        if (it.value().expiresMs < now) it = m_resumeCache.erase(it);
        else ++it;
    }
    // 清理封禁记录
    for (auto it = m_peers.begin(); it != m_peers.end();) {
        if (it.value().banUntilMs > 0 && it.value().banUntilMs < now &&
            now - it.value().windowStartMs > 120000) {
            it = m_peers.erase(it);
        } else {
            ++it;
        }
    }
}

quint32 ControlServer::allocateSessionId() { return ++m_sessionIdCounter; }

quint32 ControlServer::allocateSessionTag() {
    // sessionTag 在进程生命周期内单调递增（架构 §15）；从 1 开始
    return ++m_sessionTagCounter;
}

void ControlServer::noteAuthFailure(const QString& ip) {
    PeerState& peer = m_peers[ip];
    ++peer.failures;
    if (peer.failures >= 5) {
        peer.banUntilMs = QDateTime::currentMSecsSinceEpoch() + 30000;
        peer.failures = 0;
        emit peerBanned(ip, 30);
        emit logMessage(QStringLiteral("认证失败 5 次，封禁 %1 30 秒").arg(ip));
    }
}

bool ControlServer::isBanned(const QString& ip) const {
    auto it = m_peers.constFind(ip);
    if (it == m_peers.constEnd()) return false;
    return it.value().banUntilMs > QDateTime::currentMSecsSinceEpoch();
}

int ControlServer::noteDecryptFailure(const QByteArray& deviceId) {
    if (deviceId.isEmpty()) return 0;
    return ++m_decryptFailStreak[deviceId];
}

void ControlServer::clearDecryptFailures(const QByteArray& deviceId) {
    if (deviceId.isEmpty()) return;
    m_decryptFailStreak.remove(deviceId);
}

void ControlServer::revokeResumeTokens(const QByteArray& deviceId) {
    if (deviceId.isEmpty()) return;
    int removed = 0;
    for (auto it = m_resumeTokens.begin(); it != m_resumeTokens.end();) {
        if (it.value().deviceId != deviceId) {
            ++it;
            continue;
        }
        const QByteArray token = it.key();
        // 幂等缓存以 token||nonceC3 为键：token 作废时其缓存必须一起清掉
        for (auto cit = m_resumeCache.begin(); cit != m_resumeCache.end();) {
            if (cit.key().startsWith(token)) cit = m_resumeCache.erase(cit);
            else ++cit;
        }
        it = m_resumeTokens.erase(it);
        ++removed;
    }
    if (removed > 0) {
        qCInfo(lcControl) << "已撤销 resume token" << removed << "个 device="
                          << deviceId.left(4).toHex();
    }
    // forget 语义下同时清掉解密失败连续计数：否则上一轮残留的 7 次会让
    // 重新配对后的一次误伤直接触发 8 次兜底 forget。
    m_decryptFailStreak.remove(deviceId);
}

QVector<ControlSession*> ControlServer::sessions() const { return m_sessions; }

int ControlServer::closeOtherSessionsForDevice(const QString& deviceIdHex, ControlSession* keep) {
    int closed = 0;
    const QVector<ControlSession*> list = m_sessions;   // 复制，避免关闭过程中修改容器
    for (ControlSession* s : list) {
        if (!s || s == keep) continue;
        if (s->deviceIdHex() != deviceIdHex) continue;
        // 只接管"已经在串流"的旧会话。若旧会话还在配对/认证阶段，关闭它会让 TV
        // 的配对流程永远走不完（TV 重连会新开一条连接，形成"关了又重配"的死循环）。
        if (s->phase() < ControlSession::Phase::Streaming) continue;
        s->closeSession(proto::ErrInvalidState, QStringLiteral("同设备新会话接管"));
        ++closed;
    }
    if (closed > 0) {
        qCInfo(lcControl) << "关闭同设备旧会话数" << closed
                          << "保留 sessionId=" << (keep ? keep->sessionId() : 0);
    }
    return closed;
}

int ControlServer::concurrentHandshakes() const {
    int n = 0;
    for (ControlSession* s : m_sessions) {
        if (s && s->phase() < ControlSession::Phase::Authenticated) ++n;
    }
    return n;
}

void ControlServer::broadcastLayoutUpdate(const ScreenTarget& target) {
    for (ControlSession* s : m_sessions) {
        if (s && s->isStreaming() && s->layoutTarget() == target.id) {
            s->sendLayoutUpdate(target);
        }
    }
}

void ControlServer::broadcastInputState(bool active, const QString& deviceName) {
    for (ControlSession* s : m_sessions) {
        if (s) s->setInputPaused(!active && s->deviceName() == deviceName);
    }
}

}  // namespace lsc
