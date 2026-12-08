#pragma once
// UDP 视频发送器（架构 §5 传输层 / W13）
//
// 职责：
//   - 1160B 分片 + 24B 头（协议 §9）；
//   - 每包 AES-256-GCM（videoKey + videoSalt + packetSeq，音视频独立）；
//   - token bucket 帧级限速（按码率，4ms 粒度的发送线程）；
//   - 1s / 16MB 重传缓存，NACK 重发（置 RETRANSMIT）；
//   - 每 StreamGroup 一个编码器、每会话一个 Sender 的 fan-out 由编排层完成。
//
// 独立线程 + 自有 QUdpSocket，避免阻塞 UI/控制线程。

#include "core/Types.h"
#include "encode/IEncoder.h"
#include "protocol/Protocol.h"
#include "security/Crypto.h"

#include <QHash>
#include <QHostAddress>
#include <QMutex>
#include <QQueue>
#include <QThread>
#include <QWaitCondition>

#include <deque>
#include <memory>

class QUdpSocket;

namespace lsc {

class StreamSender : public QThread {
    Q_OBJECT
public:
    struct Config {
        QHostAddress address;
        quint16 port = proto::kVideoPort;
        quint32 sessionTag = 0;
        crypto::SessionKeyMaterial keys;
        quint32 bitrateKbps = 16000;
        proto::PayloadType payloadType = proto::PayloadType::H264;
        bool encrypt = true;
    };

    struct Stats {
        quint64 frames = 0;
        quint64 packets = 0;
        quint64 bytes = 0;
        quint64 retransmits = 0;
        quint64 droppedFrames = 0;
        quint64 configPackets = 0;
        quint64 keyframes = 0;     // 已分片的 KEYFRAME 帧数（lsc.tx 诊断）
        quint64 sendErrors = 0;    // sendto 失败次数（前 3 次打印错误码）
        quint32 currentKbps = 0;
    };

    explicit StreamSender(const Config& config, QObject* parent = nullptr);
    ~StreamSender() override;

    void enqueue(const EncodedPacket& packet);
    void onNack(quint32 frameId, const QByteArray& bitmap);
    void updateBitrate(quint32 kbps);
    void stopSending();
    quint32 sessionTag() const { return m_config.sessionTag; }
    Stats stats() const;

signals:
    void keyframeRequested();
    void statsUpdated(quint32 kbps, quint64 packets, quint64 retransmits);
    void sendError(const QString& text);

protected:
    void run() override;

private:
    struct CachedPacket {
        QByteArray plaintext;
        proto::MediaHeader header;
        qint64 timestampMs = 0;
    };
    struct QueuedDatagram {
        QByteArray bytes;
        qint64 timestampMs = 0;
    };

    QByteArray buildDatagram(const proto::MediaHeader& header, const QByteArray& payload,
                             bool retransmit, bool* ok);
    /** UDP 发送 + 失败计数（前 3 次打印错误码）；调用方需持有 m_mutex。 */
    bool writeDatagram(QUdpSocket& socket, const QByteArray& bytes);
    void fragmentAndSeal(const EncodedPacket& packet);
    void processNacks();
    void pruneCache();
    void refillTokens();

    Config m_config;
    mutable QMutex m_mutex;
    std::deque<EncodedPacket> m_frames;
    std::deque<QueuedDatagram> m_pending;
    std::deque<QPair<quint32, QByteArray>> m_nacks;
    QHash<quint32, CachedPacket> m_cache;
    qint64 m_cacheBytes = 0;
    quint32 m_packetSeq = 0;
    quint32 m_bitrateKbps = 0;
    double m_tokens = 0;
    qint64 m_lastRefillMs = 0;
    qint64 m_lastPruneMs = 0;
    qint64 m_lastStatsMs = 0;
    quint64 m_lastStatsBytes = 0;
    // lsc.tx 每 2s 统计
    qint64 m_lastTxLogMs = 0;
    quint64 m_lastTxFrames = 0;
    QWaitCondition m_waitCondition;
    bool m_running = true;
    bool m_stop = false;
    QString m_lastError;
    Stats m_stats;
    std::unique_ptr<crypto::AesGcm> m_aes;
};

}  // namespace lsc
