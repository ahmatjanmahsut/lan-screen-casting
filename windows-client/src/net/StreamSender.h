#pragma once
// UDP 视频发送器（架构 §5 传输层 / W13）
//
// 职责：
//   - 1160B 分片 + 24B 头（协议 §9）；
//   - 每包 AES-256-GCM（videoKey + videoSalt + packetSeq，音视频独立）；
//   - 步进发送：token bucket 速率 = 码率 × 1.05，桶容量 = 20ms 字节数，
//     把一帧的分片摊到帧间隔内发完，不突发打爆 WiFi 发送缓冲；
//   - 1s / 4MB 环形重传缓存，NACK 位图重发对应分片（置 RETRANSMIT）；
//   - IDR 插队：关键帧分片进优先队列（P 帧严格按序），发送中允许 2 倍速率
//     （仅 IDR，且 ≤ 4MB/s）；
//   - 每 StreamGroup 一个编码器、每会话一个 Sender 的 fan-out 由编排层完成。
//
// 独立线程 + 自有 QUdpSocket，避免阻塞 UI/控制线程。
//
// 关于「缓存已发分片」：分片头（含 RETRANSMIT 位）是 AEAD 的 AAD，
// 所以重传必须用同一 packetSeq + 置位后的头重新封装，缓存的密文字节无法复用；
// 缓存里保存「明文分片 + 头 + 封装后尺寸」用于重封，字节账按真实占用记。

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
        quint64 retransmits = 0;      // 已重发的分片数（累计）
        quint64 nackRequests = 0;     // 收到的 NACK 位图请求数（累计）
        quint64 nackMissed = 0;       // NACK 请求的分片已不在缓存（累计）
        quint64 droppedOld = 0;       // 重传缓存超龄/超限淘汰的分片数（累计；这些包已发出）
        quint64 droppedQueued = 0;    // 已分配 packetSeq 但**从未发出**就被队列裁剪的分片（累计）
        quint64 nackThrottled = 0;    // 因重传预算被丢弃的 NACK 分片（累计）
        quint64 droppedFrames = 0;
        quint64 configPackets = 0;
        quint64 keyframes = 0;     // 已分片的 KEYFRAME 帧数（lsc.tx 诊断）
        quint64 sendErrors = 0;    // sendto 失败次数（前 3 次打印错误码）
        quint32 currentKbps = 0;
        quint32 queueMs = 0;       // 当前发送队列头部积压时长（ms）
    };

    explicit StreamSender(const Config& config, QObject* parent = nullptr);
    ~StreamSender() override;

    void enqueue(const EncodedPacket& packet);
    /** KEYFRAME_REQ 触发：重发缓存的 CONFIG 参数集（TV 丢首个 CONFIG 后的根治路径） */
    void resendConfig(const QByteArray& configData);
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
        QByteArray plaintext;   // 明文分片（重封用，见文件头说明）
        proto::MediaHeader header;
        qint64 timestampMs = 0;
        int cost = 0;           // 该条目的真实字节账（明文 + 封装后数据报）
    };
    struct QueuedDatagram {
        QByteArray bytes;
        qint64 enqueuedMs = 0;
        bool idr = false;       // 关键帧分片（非重传）→ 触发 2 倍速率
        bool config = false;    // CONFIG 参数集分片：绝不参与 IDR 合并/队列裁剪
        quint32 frameId = 0;    // 所属帧（整帧丢弃/IDR 合并用）
        quint32 seq = 0;        // packetSeq（丢弃时同步清缓存，避免 NACK 复活）
    };

    QByteArray buildDatagram(const proto::MediaHeader& header, const QByteArray& payload,
                             bool retransmit, bool* ok);
    /** UDP 发送 + 失败计数（前 3 次打印错误码）；调用方需持有 m_mutex。 */
    bool writeDatagram(QUdpSocket& socket, const QByteArray& bytes);
    void fragmentAndSeal(const EncodedPacket& packet);
    void processNacks();
    void pruneCache();
    /** 丢弃一个从未发出的排队分片：清缓存 + 计数（调用方需持有 m_mutex）。 */
    void dropQueuedDatagram(const QueuedDatagram& q);
    /** 清掉某一 packetSeq 的重传缓存（该包已被队列裁剪，NACK 不应再复活它）。 */
    void eraseCachedSeq(quint32 seq);
    void refillTokens();
    /** 当前生效速率（B/s）：码率 × 1.05；有 IDR 待发时翻倍且 ≤ 4MB/s。 */
    double effectiveRateBytesPerSec() const;
    /** 桶容量：20ms 的字节数（至少一个数据报，避免极低码率下饿死）。 */
    double tokenCapacityBytes() const;
    /** 队列头部最老的积压时长（ms），空队列返回 0。 */
    quint32 queueDelayMs(qint64 nowMs) const;
    bool queuesEmpty() const { return m_urgent.empty() && m_pending.empty(); }

    Config m_config;
    mutable QMutex m_mutex;
    std::deque<EncodedPacket> m_frames;
    std::deque<QueuedDatagram> m_urgent;   // IDR 分片 + 重传（插队），FIFO
    std::deque<QueuedDatagram> m_pending;  // P 帧分片，严格按序
    std::deque<QPair<quint32, QByteArray>> m_nacks;
    QHash<quint32, CachedPacket> m_cache;
    std::deque<quint32> m_cacheOrder;      // 环形：按入缓存顺序淘汰
    qint64 m_cacheBytes = 0;
    int m_idrQueued = 0;                   // 优先队列中待发的 IDR 分片数
    quint32 m_packetSeq = 0;
    quint32 m_bitrateKbps = 0;
    double m_tokens = 0;
    qint64 m_lastRefillMs = 0;
    qint64 m_lastPruneMs = 0;
    // NACK 重传预算：每 250ms 只允许用码率的 25% 重传，避免 NACK 风暴把链路打满
    qint64 m_lastRetransRefillMs = -1;
    double m_retransTokens = 0;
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
