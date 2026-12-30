#include "FeedbackReceiver.h"

#include <QDateTime>
#include <QDebug>
#include <QLoggingCategory>
#include <QMutexLocker>
#include <QUdpSocket>
#include <QWaitCondition>

Q_LOGGING_CATEGORY(lcFeedback, "lsc.net.feedback")

namespace lsc {

FeedbackReceiver::FeedbackReceiver(QObject* parent) : QThread(parent) {}

FeedbackReceiver::~FeedbackReceiver() { stopReceiver(); }

bool FeedbackReceiver::startReceiver(quint16 preferredPort, QString* error) {
    if (isRunning()) return true;
    m_preferredPort = preferredPort;
    m_running = true;
    m_port = 0;
    start();

    // 等待绑定结果（最多 1.5s）
    for (int i = 0; i < 30; ++i) {
        {
            QMutexLocker lock(&m_mutex);
            if (m_port != 0) return true;
        }
        QThread::msleep(50);
    }
    stopReceiver();
    if (error) *error = QStringLiteral("反馈端口绑定失败（47824 及 47825-47830 均被占用）");
    return false;
}

void FeedbackReceiver::stopReceiver() {
    {
        QMutexLocker lock(&m_mutex);
        m_running = false;
    }
    if (isRunning()) wait(2000);
}

void FeedbackReceiver::registerSession(quint32 sessionTag, const crypto::SessionKeyMaterial& keys) {
    QMutexLocker lock(&m_mutex);
    SessionEntry e;
    e.hmacKey = keys.ctrlKeyC2S;
    m_sessions.insert(sessionTag, e);
}

void FeedbackReceiver::unregisterSession(quint32 sessionTag) {
    QMutexLocker lock(&m_mutex);
    m_sessions.remove(sessionTag);
}

void FeedbackReceiver::handleDatagram(const QByteArray& datagram) {
    if (datagram.size() > proto::kFeedbackDatagramMax) return;
    proto::FeedbackPacket pkt;
    if (!proto::parseFeedbackPacket(datagram, &pkt)) return;
    if (pkt.bitmap.size() > 480) return;

    SessionEntry entry;
    {
        QMutexLocker lock(&m_mutex);
        auto it = m_sessions.find(pkt.sessionTag);
        if (it == m_sessions.end()) return;
        entry = it.value();
        // 同一 feedbackSeq 100ms 内幂等
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        if (pkt.feedbackSeq == entry.lastSeq && now - entry.lastSeqMs < 100) return;
        it.value().lastSeq = pkt.feedbackSeq;
        it.value().lastSeqMs = now;
    }

    // 尾部 8B HMAC
    if (datagram.size() < 8) return;
    const QByteArray mac = datagram.right(8);
    const QByteArray expected = crypto::hmacSha256(entry.hmacKey, datagram.left(datagram.size() - 8)).left(8);
    if (!crypto::constantTimeEquals(mac, expected)) {
        qCWarning(lcFeedback) << "反馈包 HMAC 校验失败";
        return;
    }

    switch (pkt.type) {
        case proto::FeedbackPacket::Nack:
            emit nackReceived(pkt.sessionTag, pkt.frameId, pkt.bitmap);
            break;
        case proto::FeedbackPacket::KeyframeReq: {
            // 同一会话 1s 内合并重复请求（TV 端 100ms 重发 3 次 + TCP 回退）：
            // 一次 IDR 就足够恢复，合并掉重复可避免连续 IDR 造成码率抖动。
            // 合并判定放在 HMAC 校验之后，伪造包无法吞掉合法请求。
            const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
            bool merged = false;
            {
                QMutexLocker lock(&m_mutex);
                auto it = m_sessions.find(pkt.sessionTag);
                if (it == m_sessions.end()) return;
                const qint64 lastMs = it.value().lastKeyframeReqMs;
                if (lastMs != 0 && nowMs - lastMs < kKeyframeMergeMs) {
                    ++it.value().mergedKeyframeReqs;
                    merged = true;
                } else {
                    it.value().lastKeyframeReqMs = nowMs;
                }
            }
            if (merged) {
                qCDebug(lcFeedback) << "KEYFRAME_REQ 在合并窗口内，忽略重复请求 sessionTag="
                                    << pkt.sessionTag;
                break;
            }
            emit keyframeRequested(pkt.sessionTag, quint8(pkt.reason));
            break;
        }
        case proto::FeedbackPacket::StatsFast:
            // V2：18B payload 在 bitmap 区（HMAC 已校验、≤480B 检查已通过）；
            // V1 的空载荷（bitmapLen=0）同样经此路径，由上层按 payload.size()<18 忽略。
            emit statsFastReceived(pkt.sessionTag, pkt.frameId, pkt.bitmap);
            break;
        default:
            break;
    }
}

void FeedbackReceiver::run() {
    QUdpSocket socket;
    bool bound = false;
    QVector<quint16> candidates;
    candidates.append(m_preferredPort);
    for (quint16 p = 47825; p <= 47830; ++p) {
        if (p != m_preferredPort) candidates.append(p);
    }
    for (quint16 p : candidates) {
        if (socket.bind(QHostAddress::AnyIPv4, p, QUdpSocket::DontShareAddress)) {
            bound = true;
            {
                QMutexLocker lock(&m_mutex);
                m_port = p;
            }
            qCInfo(lcFeedback) << "反馈通道已绑定 UDP" << p;
            break;
        }
    }
    if (!bound) {
        {
            QMutexLocker lock(&m_mutex);
            m_running = false;
        }
        emit receiveError(QStringLiteral("反馈端口绑定失败"));
        return;
    }

    while (true) {
        {
            QMutexLocker lock(&m_mutex);
            if (!m_running) break;
        }
        if (!socket.waitForReadyRead(100)) continue;
        while (socket.hasPendingDatagrams()) {
            QByteArray datagram;
            datagram.resize(int(socket.pendingDatagramSize()));
            socket.readDatagram(datagram.data(), datagram.size());
            handleDatagram(datagram);
        }
    }
    socket.close();
}

}  // namespace lsc
