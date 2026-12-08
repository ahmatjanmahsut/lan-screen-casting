#include "StreamSender.h"
#include "encode/AnnexB.h"

#include <QDateTime>
#include <QElapsedTimer>
#include <QLoggingCategory>
#include <QMutexLocker>
#include <QThread>
#include <QUdpSocket>

#include <algorithm>

Q_LOGGING_CATEGORY(lcSender, "lsc.net.sender")

namespace lsc {
namespace {
constexpr int kMaxPendingFrames = 2;        // 帧级背压：最多积压 2 帧
constexpr qint64 kCacheWindowMs = 1000;     // 重传缓存 1s
constexpr qint64 kCacheMaxBytes = 16 * 1024 * 1024;  // 16MB
constexpr double kBurstBytes = 64 * 1024;
}  // namespace

StreamSender::StreamSender(const Config& config, QObject* parent)
    : QThread(parent), m_config(config), m_bitrateKbps(config.bitrateKbps) {
    if (m_config.encrypt) {
        m_aes = std::make_unique<crypto::AesGcm>(m_config.keys.videoKey);
    }
    m_tokens = kBurstBytes;
    m_lastRefillMs = -1;
}

StreamSender::~StreamSender() { stopSending(); }

void StreamSender::enqueue(const EncodedPacket& packet) {
    QMutexLocker lock(&m_mutex);
    if (m_frames.size() >= size_t(kMaxPendingFrames)) {
        m_frames.pop_front();
        ++m_stats.droppedFrames;
    }
    m_frames.push_back(packet);
    m_waitCondition.wakeOne();
}

void StreamSender::onNack(quint32 frameId, const QByteArray& bitmap) {
    QMutexLocker lock(&m_mutex);
    if (m_nacks.size() > 64) m_nacks.pop_front();
    m_nacks.push_back({frameId, bitmap});
    m_waitCondition.wakeOne();
}

void StreamSender::updateBitrate(quint32 kbps) {
    QMutexLocker lock(&m_mutex);
    m_bitrateKbps = std::max<quint32>(100, kbps);
    m_waitCondition.wakeOne();
}

void StreamSender::stopSending() {
    {
        QMutexLocker lock(&m_mutex);
        m_running = false;
        m_waitCondition.wakeAll();
    }
    if (isRunning()) wait(2000);
}

StreamSender::Stats StreamSender::stats() const {
    QMutexLocker lock(&m_mutex);
    return m_stats;
}

QByteArray StreamSender::buildDatagram(const proto::MediaHeader& inHeader,
                                       const QByteArray& payload, bool retransmit, bool* ok) {
    if (ok) *ok = false;
    proto::MediaHeader header = inHeader;
    if (retransmit) header.flags |= proto::kFlagRetransmit;
    QByteArray body = payload;
    if (m_config.encrypt && m_aes && m_aes->isValid()) {
        header.flags = quint8(header.flags | proto::kFlagEncryptedMedia);
        const QByteArray finalHeader = header.encode();
        const QByteArray nonce = crypto::makeNonce(m_config.keys.videoSalt, header.packetSeq);
        bool sealed = false;
        body = m_aes->seal(nonce, finalHeader, payload, &sealed);
        if (!sealed) {
            if (ok) *ok = false;
            return {};
        }
        if (ok) *ok = true;
        return proto::buildMediaDatagram(header, body);
    }
    if (ok) *ok = true;
    return proto::buildMediaDatagram(header, body);
}

// sendto 失败：计数并打印前 3 次的错误码（Qt 把底层 WSA 错误映射到 socket.error()）。
bool StreamSender::writeDatagram(QUdpSocket& socket, const QByteArray& bytes) {
    const qint64 sent = socket.writeDatagram(bytes, m_config.address, m_config.port);
    if (sent >= 0) return true;
    ++m_stats.sendErrors;
    if (m_stats.sendErrors <= 3) {
        qCWarning(lcSender).noquote()
            << QStringLiteral("lsc.tx: 发送失败 #%1 code=%2 (%3) bytes=%4 target=%5:%6")
                   .arg(m_stats.sendErrors)
                   .arg(int(socket.error()))
                   .arg(socket.errorString())
                   .arg(bytes.size())
                   .arg(m_config.address.toString())
                   .arg(m_config.port);
    }
    return false;
}

void StreamSender::fragmentAndSeal(const EncodedPacket& packet) {
    const QByteArray payload = packet.data;
    if (payload.isEmpty()) return;
    const proto::MediaFragmentPlan plan = proto::planFragments(int(payload.size()));
    if (plan.fragCount > 8192) {
        qCWarning(lcSender) << "帧过大，丢弃" << payload.size();
        return;
    }
    if (packet.keyframe) ++m_stats.keyframes;

    const quint32 frameId = quint32(packet.frameId);
    for (int i = 0; i < plan.fragCount; ++i) {
        const int offset = i * proto::kMediaPayloadMax;
        const QByteArray part = payload.mid(offset, proto::kMediaPayloadMax);
        proto::MediaHeader header;
        header.payloadType = m_config.payloadType;
        header.sessionTag = m_config.sessionTag;
        header.packetSeq = ++m_packetSeq;
        header.frameId = frameId;
        header.fragIndex = quint16(i);
        header.fragCount = quint16(plan.fragCount);
        header.sendTsUs = quint32(packet.ptsUs & 0xFFFFFFFF);
        header.flags = 0;
        if (packet.keyframe) header.flags |= proto::kFlagKeyframe;
        if (packet.configPacket) header.flags |= proto::kFlagConfig;
        if (i == plan.fragCount - 1) header.flags |= proto::kFlagMarker;

        bool ok = false;
        const QByteArray datagram = buildDatagram(header, part, false, &ok);
        if (!ok) {
            emit sendError(QStringLiteral("媒体包加密失败"));
            return;
        }

        QueuedDatagram q;
        q.bytes = datagram;
        q.timestampMs = QDateTime::currentMSecsSinceEpoch();
        m_pending.push_back(q);

        // 重传缓存
        CachedPacket cached;
        cached.plaintext = part;
        cached.header = header;
        cached.timestampMs = q.timestampMs;
        m_cache.insert(header.packetSeq, cached);
        m_cacheBytes += datagram.size() + part.size();

        // config 包连发 3 次（相同 packetSeq），保证不丢
        if (packet.configPacket) {
            for (int r = 0; r < 2; ++r) {
                QueuedDatagram dup = q;
                m_pending.push_back(dup);
                ++m_stats.configPackets;
            }
        }
    }
    ++m_stats.frames;
}

void StreamSender::processNacks() {
    while (!m_nacks.empty()) {
        const auto [frameId, bitmap] = m_nacks.front();
        m_nacks.pop_front();
        for (auto it = m_cache.begin(); it != m_cache.end(); ++it) {
            if (it.value().header.frameId != frameId) continue;
            const int frag = it.value().header.fragIndex;
            const int byteIndex = frag / 8;
            if (byteIndex >= bitmap.size()) continue;
            const bool missing = (quint8(bitmap.at(byteIndex)) & (1u << (frag % 8))) != 0;
            if (!missing) continue;
            bool ok = false;
            const QByteArray datagram = buildDatagram(it.value().header, it.value().plaintext, true, &ok);
            if (!ok) continue;
            QueuedDatagram q;
            q.bytes = datagram;
            q.timestampMs = QDateTime::currentMSecsSinceEpoch();
            m_pending.push_front(q);  // 重传优先
            ++m_stats.retransmits;
        }
    }
}

void StreamSender::pruneCache() {
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    for (auto it = m_cache.begin(); it != m_cache.end();) {
        if (now - it.value().timestampMs > kCacheWindowMs || m_cacheBytes > kCacheMaxBytes) {
            m_cacheBytes -= (it.value().plaintext.size() + proto::kMediaDatagramMax);
            it = m_cache.erase(it);
        } else {
            ++it;
        }
    }
}

void StreamSender::refillTokens() {
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (m_lastRefillMs < 0) {
        m_lastRefillMs = now;
        return;
    }
    const qint64 deltaMs = now - m_lastRefillMs;
    m_lastRefillMs = now;
    const double rate = double(m_bitrateKbps) * 1000.0 / 8.0;  // bytes/s
    m_tokens = std::min(kBurstBytes, m_tokens + rate * double(deltaMs) / 1000.0);
}

void StreamSender::run() {
    QUdpSocket socket;
    socket.setSocketOption(QAbstractSocket::LowDelayOption, 1);
    socket.setSocketOption(QAbstractSocket::SendBufferSizeSocketOption, 1024 * 1024);

    // STREAM_START 后 sender 才启动：启动即请求一个 IDR，保证新会话第一帧可解码
    // （attachSession 也会请求一次；这里保证 sender 自身启动路径也覆盖）
    emit keyframeRequested();

    bool first = true;
    for (;;) {
        bool empty = false;
        {
            QMutexLocker lock(&m_mutex);
            if (!m_running) break;

            if (first) {
                m_lastRefillMs = QDateTime::currentMSecsSinceEpoch();
                m_lastStatsMs = m_lastRefillMs;
                m_lastPruneMs = m_lastRefillMs;
                m_lastTxLogMs = m_lastRefillMs;
                first = false;
            }

            // 1) 取帧并分片
            while (!m_frames.empty()) {
                EncodedPacket p = m_frames.front();
                m_frames.pop_front();
                fragmentAndSeal(p);
            }
            // 2) 处理 NACK
            processNacks();
            // 3) 定期清理缓存
            const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
            if (nowMs - m_lastPruneMs > 500) {
                pruneCache();
                m_lastPruneMs = nowMs;
            }
            // 4) 令牌桶发送
            refillTokens();
            while (!m_pending.empty()) {
                const QueuedDatagram& head = m_pending.front();
                if (double(head.bytes.size()) > m_tokens) break;
                // 发送失败只计数/打日志；包照常出队（避免永久堵住发送队列）
                if (writeDatagram(socket, head.bytes)) {
                    m_stats.bytes += quint64(head.bytes.size());
                    ++m_stats.packets;
                }
                m_tokens -= double(head.bytes.size());
                m_pending.pop_front();
            }
            empty = m_pending.empty() && m_frames.empty() && m_nacks.empty();

            if (empty) {
                m_waitCondition.wait(&m_mutex, 4);
            }
        }
        // 统计在锁外发送/打印，避免槽函数回调 stats() 造成死锁
        quint32 kbps = 0;
        quint64 packets = 0;
        quint64 retrans = 0;
        QString txLine;
        {
            QMutexLocker lock(&m_mutex);
            const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
            if (nowMs - m_lastStatsMs >= 1000) {
                const quint64 delta = m_stats.bytes - m_lastStatsBytes;
                m_stats.currentKbps = quint32(delta * 8 / quint64(std::max<qint64>(1, nowMs - m_lastStatsMs)));
                m_lastStatsBytes = m_stats.bytes;
                m_lastStatsMs = nowMs;
                kbps = m_stats.currentKbps;
                packets = m_stats.packets;
                retrans = m_stats.retransmits;
            }
            // lsc.tx：每 2s 一行（frames/pkts/bytes/keyframe 为累计值，fps/kbps 为区间值）
            if (nowMs - m_lastTxLogMs >= 2000) {
                const qint64 elapsedMs = nowMs - m_lastTxLogMs;
                const quint64 framesDelta = m_stats.frames - m_lastTxFrames;
                const quint32 fps = elapsedMs > 0
                                        ? quint32((framesDelta * 1000) / quint64(elapsedMs))
                                        : 0;
                txLine = QStringLiteral(
                             "lsc.tx: frames=%1 pkts=%2 bytes=%3 fps=%4 kbps=%5 keyframe=%6")
                             .arg(m_stats.frames)
                             .arg(m_stats.packets)
                             .arg(m_stats.bytes)
                             .arg(fps)
                             .arg(m_stats.currentKbps)
                             .arg(m_stats.keyframes);
                m_lastTxFrames = m_stats.frames;
                m_lastTxLogMs = nowMs;
            }
        }
        if (!txLine.isEmpty()) qCInfo(lcSender).noquote() << txLine;
        if (kbps > 0 || packets > 0) emit statsUpdated(kbps, packets, retrans);
    }

    // 关闭前尽力清空发送队列
    {
        QMutexLocker lock(&m_mutex);
        for (const auto& q : m_pending) {
            writeDatagram(socket, q.bytes);
        }
        m_pending.clear();
    }
    socket.close();
}

}  // namespace lsc
