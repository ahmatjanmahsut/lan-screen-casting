#pragma once
// TCP 控制服务器（47821，冲突回退 47825-47830）
//
// 协议 §4/§7/§13 的落地：
//   - 16B 定长头 + TLV；单消息 ≤1MiB；握手 10s 超时；
//   - HELLO/HELLO_ACK 明文（只含随机 ID/公钥/nonce/策略/签名/指纹）；
//   - PAIR_CONFIRM/PAIR_RESULT/AUTH_REQ 用 PSK 派生的配对密钥加密，HMAC 覆盖整条 body；
//   - AUTH_OK 起全部 AES-256-GCM；控制双向各自独立 key/salt/seq；
//   - 每 IP HELLO 限流、认证失败 5 次封禁 30s；
//   - 心跳 6s/10s 降级、30s 关闭（交由 IControlHost 决策）。

#include "core/Types.h"
#include "net/ControlHost.h"
#include "protocol/Protocol.h"
#include "security/Crypto.h"

#include <QByteArray>
#include <QDateTime>
#include <QHash>
#include <QHostAddress>
#include <QObject>
#include <QSet>
#include <QString>
#include <QTcpServer>
#include <QTimer>
#include <QVector>

class QTcpSocket;

namespace lsc {

class ControlServer;

struct ControlServerOptions {
    quint16 preferredPort = proto::kControlPort;
    quint16 fallbackFirst = 47825;
    quint16 fallbackLast = 47830;
    bool allowFallback = true;
    int maxSessions = 8;
    int maxConcurrentHandshakes = 8;
    int handshakeTimeoutMs = 60000;   // 首次配对需等用户在两端确认，10s 过短
    int consentTimeoutMs = 60000;
    QByteArray serverId;   // 16B
    QString alias;
};

class ControlSession : public QObject {
    Q_OBJECT
public:
    enum class Phase {
        Handshaking,
        ConsentPending,
        Pairing,
        AuthPending,
        Authenticated,
        Streaming,
        Closing,
        Closed
    };

    ControlSession(QTcpSocket* socket, ControlServer* server, QObject* parent = nullptr);
    ~ControlSession() override;

    quint32 sessionId() const { return m_sessionId; }
    QString deviceIdHex() const { return QString::fromLatin1(m_deviceId.toHex()); }
    ControlServer* server() const { return m_server; }
    QByteArray deviceId() const { return m_deviceId; }
    QHostAddress peerAddress() const;
    quint16 mediaPort() const { return m_mediaPort; }
    quint32 sessionTag() const { return m_sessionTag; }
    crypto::SessionKeyMaterial keys() const { return m_sessionKeys; }
    StreamConfig config() const { return m_config; }
    bool isStreaming() const { return m_phase == Phase::Streaming; }
    InputGrant inputGrant() const { return m_inputGrant; }
    bool clipboardEnabled() const { return m_clipboard; }
    Phase phase() const { return m_phase; }
    QString deviceName() const { return m_deviceName; }
    /// 本会话协商出的协议版本（1=V1 / 2=V2；HELLO proto_min/proto_max 交集，契约 §1）
    quint16 protoVersion() const { return m_protoVersion; }
    /// TV 能力位（HELLO 或 PAIR_CONFIRM 中最近一次声明，协议 §12）
    quint64 clientCaps() const { return m_clientCaps; }
    /// TV 显示模式（HELLO 0x002B，可选；旧端为 0）：屏幕最高 宽x高@刷新率
    quint16 displayWidth() const { return m_displayWidth; }
    quint16 displayHeight() const { return m_displayHeight; }
    quint16 displayHz() const { return m_displayHz; }
    int secondsSinceLastPacket() const;
    qint64 createdAtMs() const { return m_createdAtMs; }

    void setStreaming(bool on);
    void setInputPaused(bool paused) { m_inputPaused = paused; }
    void setLayoutTarget(const QString& targetId) { m_targetId = targetId; }
    QString layoutTarget() const { return m_targetId; }

    void sendControl(proto::MsgType type, const QByteArray& body, quint8 flags = 0,
                     quint16 status = 0);
    void sendError(quint16 code, const QString& text);
    void sendLayoutUpdate(const ScreenTarget& target);
    void sendPong(quint32 t0us, quint32 t1us);
    void closeSession(quint16 code, const QString& text);

signals:
    void closed(ControlSession* session);

private slots:
    void onReadyRead();
    void onDisconnected();
    void runConsent();

private:
    void processBuffer();
    void handleFrame(const QByteArray& rawHeader, proto::ControlFrame& frame);
    void handlePlainMessage(proto::ControlFrame& frame);
    void handleEncryptedMessage(proto::ControlFrame& frame);
    bool handleHello(const QByteArray& body);
    bool handlePairConfirm(const QByteArray& body);
    bool handleAuthReq(const QByteArray& body);
    bool handleResumeReq(const QByteArray& body);
    void enterStreaming(const StreamConfig& config);
    bool acceptSequence(quint32 seq);
    QByteArray sealControl(proto::MsgType type, const QByteArray& body, quint8 flags, quint16 status);
    void sendPlainControl(proto::MsgType type, const QByteArray& body, quint16 status = 0);
    bool openBody(proto::ControlFrame& frame, const QByteArray& rawHeader, QByteArray* plain,
                  const QByteArray& key32, const QByteArray& salt4, quint32 seq, bool checkReplay);

    ControlServer* m_server = nullptr;
    QTcpSocket* m_socket = nullptr;
    QByteArray m_readBuffer;
    Phase m_phase = Phase::Handshaking;
    Phase m_nextPhase = Phase::Pairing;  // 人工确认通过后进入的相位（Pairing / AuthPending）
    quint16 m_protoVersion = 1;          // 本会话协商版本（min(client.protoMax, kProtocolVersionMax)）
    qint64 m_createdAtMs = 0;
    qint64 m_lastPacketMs = 0;

    // 人工确认：对话框必须在 readyRead 调用栈之外运行，否则嵌套事件循环期间
    // 服务端 socket 收不到 TV 发来的加密 PAIR_CONFIRM/AUTH_REQ。
    DeviceInfo m_consentDevice;
    QString m_consentFingerprint;
    QString m_consentCode;
    bool m_consentInFlight = false;  // 正在执行弹窗（期间禁止销毁本对象）
    QByteArray m_pendingPairBody;    // 确认期间到达的 PAIR_CONFIRM（已解密明文）
    QByteArray m_pendingAuthBody;    // 确认期间到达的 AUTH_REQ（已解密明文）

    QByteArray m_serverId;
    crypto::EcdsaKey m_identity;
    crypto::EcdhKey m_eph;
    QByteArray m_nonceS;
    QByteArray m_nonceC;
    QByteArray m_nonceC2;
    QByteArray m_transcript;
    QByteArray m_pairingSecret;
    QByteArray m_psk;
    crypto::PairKeyMaterial m_pairKeys;
    crypto::SessionKeyMaterial m_sessionKeys;
    std::shared_ptr<crypto::AesGcm> m_aesC2S;
    std::shared_ptr<crypto::AesGcm> m_aesS2C;
    quint32 m_outSeq = 0;
    quint32 m_highestInSeq = 0;
    QSet<quint32> m_seenSeqs;
    quint32 m_sessionId = 0;
    quint32 m_sessionTag = 0;
    QByteArray m_resumeToken;
    bool m_pskEstablished = false;
    /// 本会话内解密失败计数：用于判定"是否首次失败"（psk_mismatch 一次性恢复）。
    /// 跨会话的连续失败次数由 ControlServer::m_decryptFailStreak 维护。
    int m_decryptFailures = 0;

    QByteArray m_deviceId;
    QString m_deviceName;
    QString m_model;
    QByteArray m_clientIdentityPub;
    quint16 m_mediaPort = proto::kVideoPort;
    quint64 m_clientCaps = 0;
    quint16 m_displayWidth = 0;
    quint16 m_displayHeight = 0;
    quint16 m_displayHz = 0;
    ConsentDecision m_consent;
    InputGrant m_inputGrant = InputGrant::Remote;
    bool m_clipboard = false;
    bool m_inputPaused = false;
    StreamConfig m_config;
    QString m_targetId;
    quint32 m_inputDropped = 0;
};

class ControlServer : public QObject {
    Q_OBJECT
public:
    explicit ControlServer(QObject* parent = nullptr);
    ~ControlServer() override;

    void setHost(IControlHost* host) { m_host = host; }
    void setIdentity(const QByteArray& serverId, const crypto::EcdsaKey& identity);
    bool start(const ControlServerOptions& options, QString* error);
    void stop();

    quint16 port() const { return m_port; }
    bool isListening() const { return m_port != 0; }
    QVector<ControlSession*> sessions() const;
    /// 关闭同一设备的其它会话（新会话认证后接管，避免多路推流与 KEYFRAME_REQ 风暴）
    int closeOtherSessionsForDevice(const QString& deviceIdHex, ControlSession* keep);
    int sessionCount() const { return sessions().size(); }
    QString serverIdHex() const { return QString::fromLatin1(m_serverId.toHex()); }
    QByteArray serverId() const { return m_serverId; }
    crypto::EcdsaKey identity() const { return m_identity; }
    IControlHost* host() const { return m_host; }
    const ControlServerOptions& options() const { return m_options; }

    quint32 allocateSessionId();
    quint32 allocateSessionTag();
    void noteAuthFailure(const QString& ip);
    bool isBanned(const QString& ip) const;

    // ---- 解密失败自愈（跨会话按设备计连续次数）----
    /// 记录一次解密失败并返回该设备连续失败次数；成功解密时调用 clearDecryptFailures。
    int noteDecryptFailure(const QByteArray& deviceId);
    void clearDecryptFailures(const QByteArray& deviceId);
    /// 清除该设备(deviceId 16B)的全部 resume token/幂等缓存。
    /// 用途：forget 配对后必须堵住 30s 内旧 PSK 仍可 RESUME 的窗口。
    void revokeResumeTokens(const QByteArray& deviceId);

    void broadcastLayoutUpdate(const ScreenTarget& target);
    void broadcastInputState(bool active, const QString& deviceName);

signals:
    void sessionAccepted(ControlSession* session);
    void sessionAuthenticated(ControlSession* session);
    void sessionClosed(quint32 sessionId);
    void logMessage(const QString& text);
    void peerBanned(const QString& ip, int seconds);
    void portChanged(quint16 port);

private slots:
    void onNewConnection();
    void onHeartbeatTick();

private:
    friend class ControlSession;
    void removeSession(ControlSession* session);
    int concurrentHandshakes() const;

    QTcpServer* m_tcpServer = nullptr;
    QTimer* m_heartbeatTimer = nullptr;
    IControlHost* m_host = nullptr;
    ControlServerOptions m_options;
    QByteArray m_serverId;
    crypto::EcdsaKey m_identity;
    quint16 m_port = 0;
    QVector<ControlSession*> m_sessions;
    quint32 m_sessionIdCounter = 0;
    quint32 m_sessionTagCounter = 0;

    struct PeerState {
        qint64 windowStartMs = 0;
        int hellos = 0;
        int failures = 0;
        qint64 banUntilMs = 0;
    };
    mutable QHash<QString, PeerState> m_peers;

    // resume token（30s 会话保持期）与 5s 幂等缓存
    struct ResumeEntry {
        QByteArray deviceId;
        QByteArray psk;
        quint32 sessionId = 0;
        qint64 expiresMs = 0;
    };
    struct ResumeCacheEntry {
        quint32 sessionId = 0;
        quint32 sessionTag = 0;
        QByteArray nonceS2;
        qint64 expiresMs = 0;
    };
    QHash<QByteArray, ResumeEntry> m_resumeTokens;
    QHash<QByteArray, ResumeCacheEntry> m_resumeCache;
    // deviceId → 连续解密失败次数（跨会话累计；每次成功解密清零）
    QHash<QByteArray, int> m_decryptFailStreak;
    friend class ControlSession;
};

}  // namespace lsc
