#pragma once
// UDP 反馈通道（47824）：NACK / KEYFRAME_REQ / STATS_FAST
//
// 协议 §10：20B 头 + bitmap + 8B HMAC(ctrlKeyC2S)，包长 ≤512B。
// 独立线程收包，按 sessionTag 分发；同 feedbackSeq 100ms 内幂等。

#include "core/Types.h"
#include "protocol/Protocol.h"
#include "security/Crypto.h"

#include <QHash>
#include <QMutex>
#include <QThread>

#include <functional>

class QUdpSocket;

namespace lsc {

class FeedbackReceiver : public QThread {
    Q_OBJECT
public:
    explicit FeedbackReceiver(QObject* parent = nullptr);
    ~FeedbackReceiver() override;

    // 绑定反馈端口：默认 47824，冲突时在 47825..47830 依次尝试（架构 §6）。
    bool startReceiver(quint16 preferredPort = proto::kFeedbackPort, QString* error = nullptr);
    void stopReceiver();
    quint16 port() const { return m_port; }

    // 会话注册：提供 HMAC 校验所需的 ctrlKeyC2S
    void registerSession(quint32 sessionTag, const crypto::SessionKeyMaterial& keys);
    void unregisterSession(quint32 sessionTag);

signals:
    void nackReceived(quint32 sessionTag, quint32 frameId, const QByteArray& bitmap);
    void keyframeRequested(quint32 sessionTag, quint8 reason);
    void statsFastReceived(quint32 sessionTag, quint32 frameId);
    void receiveError(const QString& text);

protected:
    void run() override;

private:
    struct SessionEntry {
        QByteArray hmacKey;
        quint32 lastSeq = 0;
        qint64 lastSeqMs = 0;
    };
    void handleDatagram(const QByteArray& datagram);

    mutable QMutex m_mutex;
    QHash<quint32, SessionEntry> m_sessions;
    quint16 m_port = 0;
    bool m_running = true;
    quint16 m_preferredPort = proto::kFeedbackPort;
};

}  // namespace lsc
