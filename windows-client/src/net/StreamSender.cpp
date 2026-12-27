#include "StreamSender.h"
#include "encode/AnnexB.h"

#include <QDateTime>
#include <QElapsedTimer>
#include <QLoggingCategory>
#include <QMutexLocker>
#include <QThread>
#include <QUdpSocket>

#include <algorithm>
#include <cmath>

Q_LOGGING_CATEGORY(lcSender, "lsc.net.sender")

namespace lsc {
namespace {
constexpr int kMaxPendingFrames = 2;         // 帧级背压：最多积压 2 帧
constexpr qint64 kCacheWindowMs = 1000;      // 重传缓存 1s
constexpr qint64 kCacheMaxBytes = 4 * 1024 * 1024;  // 环形上限 4MB/会话
constexpr int kMaxFragIndex = 8192;          // 与 fragmentAndSeal 的 fragCount 上限一致

// 步进发送（pacing）：速率 = 码率 × 1.05，桶容量 = 20ms 的字节数。
// 一帧的分片因此摊到帧间隔内发完，不会一帧 200KB 一次性灌进 WiFi 发送缓冲。
constexpr double kRateHeadroom = 1.05;
constexpr double kIdrRateMultiplier = 2.0;   // 仅 IDR：临时 2 倍速率
// IDR 突发上限：必须高于高码率会话的基础速率，否则 4K60（50Mbps≈6.6MB/s）时
// 挂上 IDR 反而被限到 4MB/s。16MB/s≈128Mbps，覆盖 50Mbps×2 的突发。
constexpr double kIdrMaxBytesPerSec = 16.0 * 1024.0 * 1024.0;
constexpr double kBurstWindowSeconds = 0.020;  // burst 不超过 20ms
constexpr double kQueueWindowSeconds = 0.400;  // 发送队列积压上限 = 400ms 的码率
constexpr qint64 kRetransWindowMs = 250;       // 重传预算刷新周期
constexpr double kRetransBudgetRatio = 0.25;   // 每周期最多用 25% 码率做 NACK 重传
}  // namespace

StreamSender::StreamSender(const Config& config, QObject* parent)
    : QThread(parent), m_config(config), m_bitrateKbps(config.bitrateKbps) {
    if (m_config.encrypt) {
        m_aes = std::make_unique<crypto::AesGcm>(m_config.keys.videoKey);
    }
    m_bitrateKbps = std::max<quint32>(100, m_bitrateKbps);
    m_tokens = 0;  // 首个发送周期按 20ms 桶容量填满（见 run()）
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

void StreamSender::resendConfig(const QByteArray& configData) {
    if (configData.isEmpty()) return;
    EncodedPacket p;
    p.data = configData;
    p.config = configData;
    p.configPacket = true;
    p.keyframe = true;
    p.ptsUs = 0;
    p.frameId = 0;
    enqueue(p);   // fragmentAndSeal 对 configPacket 自带连发 3 次 + 优先队列
}

void StreamSender::updateBitrate(quint32 kbps) {
    QMutexLocker lock(&m_mutex);
    m_bitrateKbps = std::max<quint32>(100, kbps);
    // 速率下调时桶容量同步收缩，避免用旧的大容量瞬间灌一梭子
    m_tokens = std::min(m_tokens, tokenCapacityBytes());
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

void StreamSender::eraseCachedSeq(quint32 seq) {
    auto it = m_cache.find(seq);
    if (it == m_cache.end()) return;
    m_cacheBytes -= it.value().cost;
    m_cache.erase(it);
    if (m_cacheBytes < 0) m_cacheBytes = 0;
}

void StreamSender::dropQueuedDatagram(const QueuedDatagram& q) {
    // 从未发出的分片：它的 packetSeq 已经在 TV 眼里形成缺口，但这是**发送端主动丢弃**，
    // 不是网络丢包。计数后由 applyQos 从丢包率里剔除（否则 ABR 会一路误降到地板）。
    ++m_stats.droppedQueued;
    eraseCachedSeq(q.seq);
}

void StreamSender::fragmentAndSeal(const EncodedPacket& packet) {
    const QByteArray payload = packet.data;
    if (payload.isEmpty()) return;
    const proto::MediaFragmentPlan plan = proto::planFragments(int(payload.size()));
    if (plan.fragCount > kMaxFragIndex) {
        qCWarning(lcSender) << "帧过大，丢弃" << payload.size();
        return;
    }
    if (packet.keyframe) ++m_stats.keyframes;

    const quint32 frameId = quint32(packet.frameId);
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    // 关键帧分片走优先队列（插到 P 帧前面发）；P 帧保持严格按序。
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

        // CONFIG 包虽然 keyframe=true，但不是 IDR：它绝不能参与 IDR 合并，也享受不到
        // 2 倍速率。否则会话启动时"编码器自带的 frameId=0 CONFIG"会被紧跟着注入的
        // CONFIG（另一个 frameId）当成旧 IDR 删掉，TV 永远收不到参数集（1.3.7 真机回归）。
        const bool isIdr = packet.keyframe && !packet.configPacket;
        QueuedDatagram q;
        q.bytes = datagram;
        q.enqueuedMs = nowMs;
        q.idr = isIdr;
        q.config = packet.configPacket;
        q.frameId = frameId;
        q.seq = header.packetSeq;
        if (packet.keyframe) {
            // IDR 合并：队列里最多保留一个还没发出的 IDR。旧 IDR 的分片已被部分覆盖/必然
            // 凑不齐，继续排队只会和新 IDR 抢带宽（真机：ABR 掉到 800kbps 后 IDR 越堆越多，
            // TV 连一个关键帧都凑不齐，累计帧永久停在同一個值）。
            if (isIdr && m_idrQueued > 0) {
                // 注意：目的是合并**不同帧**的 IDR。同一帧的后续分片必须原样追加，
                // 否则会把刚排进去的前几片当成"旧 IDR"删掉（自测已捕获该回归）。
                bool sameFrameQueued = false;
                for (const QueuedDatagram& d : m_urgent) {
                    if (d.idr && d.frameId == frameId) {
                        sameFrameQueued = true;
                        break;
                    }
                }
                if (!sameFrameQueued) {
                    for (auto it = m_urgent.begin(); it != m_urgent.end();) {
                        if (it->idr) {
                            dropQueuedDatagram(*it);
                            it = m_urgent.erase(it);
                        } else {
                            ++it;
                        }
                    }
                    m_idrQueued = 0;
                }
            }
            m_urgent.push_back(q);
            if (isIdr) ++m_idrQueued;
        } else {
            m_pending.push_back(q);
        }

        // 队列上限按**时间**（400ms 的码率）而不是固定分片数：高码率下也能把积压压到
        // 亚秒级，避免 queueMs 滚到 10s、TV 一直解码陈旧帧。
        const double rateBytes = effectiveRateBytesPerSec();
        const size_t maxPend = std::max<size_t>(
            64, size_t(rateBytes * kQueueWindowSeconds / proto::kMediaDatagramMax));
        // 超限时丢**整帧**（从队首最老的帧开始），绝不把某一帧的分片拦腰截断：
        // 半帧到 TV 只会重组超时，而且已分配的 packetSeq 会让 TV 把本地主动丢弃
        // 统计成网络丢包 → ABR 误降码率（真机死循环根因）。
        while (m_pending.size() > maxPend && !m_pending.empty() &&
               m_pending.front().frameId != frameId) {
            const quint32 oldFrame = m_pending.front().frameId;
            while (!m_pending.empty() && m_pending.front().frameId == oldFrame) {
                dropQueuedDatagram(m_pending.front());
                m_pending.pop_front();
            }
            ++m_stats.droppedFrames;
        }
        // 优先队列（IDR + 重传）：只裁剪非 IDR 的重传分片；IDR 已由合并逻辑保证至多一个
        const size_t maxUrgent = std::max<size_t>(
            160, size_t(rateBytes * kQueueWindowSeconds * 1.5 / proto::kMediaDatagramMax));
        while (m_urgent.size() > maxUrgent && !m_urgent.empty() && !m_urgent.front().idr &&
               !m_urgent.front().config) {
            dropQueuedDatagram(m_urgent.front());
            m_urgent.pop_front();
        }

        // 重传缓存：明文分片 + 头（重封时置 RETRANSMIT），按真实占用记账
        CachedPacket cached;
        cached.plaintext = part;
        cached.header = header;
        cached.timestampMs = nowMs;
        cached.cost = datagram.size() + part.size();
        auto it = m_cache.find(header.packetSeq);
        if (it != m_cache.end()) {
            // 同一 packetSeq 重复入缓存（不应发生）：先退旧账，环形顺序不重复登记
            m_cacheBytes -= it.value().cost;
            it.value() = cached;
        } else {
            m_cache.insert(header.packetSeq, cached);
            m_cacheOrder.push_back(header.packetSeq);
        }
        m_cacheBytes += cached.cost;

        // config 包连发 3 次（相同 packetSeq），保证不丢
        if (packet.configPacket) {
            for (int r = 0; r < 2; ++r) {
                QueuedDatagram dup = q;
                m_urgent.push_back(dup);
                if (dup.idr) ++m_idrQueued;  // 只给关键帧计数，避免 2 倍速率卡死
                ++m_stats.configPackets;
            }
        }
    }
    ++m_stats.frames;
}

void StreamSender::processNacks() {
    // 重传预算：每 250ms 最多用 25% 码率。没有上限时一轮 NACK 位图就能塞进 1800+ 分片
    // （真机：2s 内 retrans 从 1960 涨到 3844），把 pacing 队列瞬间打满，反而制造更多丢包。
    const qint64 budgetNowMs = QDateTime::currentMSecsSinceEpoch();
    if (m_lastRetransRefillMs < 0 || budgetNowMs - m_lastRetransRefillMs >= kRetransWindowMs) {
        m_retransTokens = effectiveRateBytesPerSec() * kRetransBudgetRatio;
        m_lastRetransRefillMs = budgetNowMs;
    }
    while (!m_nacks.empty()) {
        const quint32 frameId = m_nacks.front().first;
        const QByteArray bitmap = m_nacks.front().second;  // 拷贝：出队后仍要用
        m_nacks.pop_front();
        ++m_stats.nackRequests;

        // 位图：bit i = 第 i 个分片缺失（最多 8192 片，与分片上限一致）
        const int maxFrags = std::min(int(bitmap.size()) * 8, kMaxFragIndex);
        int requested = 0;
        for (int i = 0; i < maxFrags; ++i) {
            if ((quint8(bitmap.at(i / 8)) & (1u << (i % 8))) != 0) ++requested;
        }
        if (requested == 0) continue;

        int resent = 0;
        for (auto it = m_cache.begin(); it != m_cache.end(); ++it) {
            CachedPacket& c = it.value();
            if (c.header.frameId != frameId) continue;
            const int frag = c.header.fragIndex;
            if (frag >= maxFrags) continue;
            if ((quint8(bitmap.at(frag / 8)) & (1u << (frag % 8))) == 0) continue;

            bool ok = false;
            const QByteArray datagram = buildDatagram(c.header, c.plaintext, true, &ok);
            if (!ok) continue;
            if (double(datagram.size()) > m_retransTokens) {
                // 预算耗尽：这批 NACK 剩下的分片放弃（TV 端超时后会重新请求关键帧），
                // 绝不允许重传把实时帧的发送预算吃光。
                ++m_stats.nackThrottled;
                continue;
            }
            m_retransTokens -= double(datagram.size());
            QueuedDatagram q;
            q.bytes = datagram;
            q.enqueuedMs = QDateTime::currentMSecsSinceEpoch();
            q.idr = false;  // 重传插队但不享受 IDR 的 2 倍速率
            q.frameId = c.header.frameId;
            q.seq = c.header.packetSeq;
            m_urgent.push_front(q);  // 重传最优先
            ++resent;
        }
        m_stats.retransmits += quint64(resent);
        // 请求了但缓存里已经没有（超龄/超 4MB 被淘汰）：接收端只能等下一个 IDR
        if (requested > resent) m_stats.nackMissed += quint64(requested - resent);
    }
}

void StreamSender::pruneCache() {
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    // 环形淘汰：先超龄（1s），再超容量；只从最老的开始丢。
    // 容量随码率放大（1.2s 的字节数，下限 4MB）：50Mbps 时 1s 就有 6.25MB，
    // 固定 4MB 会让 NACK 重传在 4K 高码率下大面积 nackMissed。
    const qint64 cacheCap = std::max<qint64>(
        kCacheMaxBytes, qint64(m_bitrateKbps) * 1000 / 8 * 6 / 5);
    while (!m_cacheOrder.empty()) {
        const quint32 seq = m_cacheOrder.front();
        auto it = m_cache.find(seq);
        if (it == m_cache.end()) {
            m_cacheOrder.pop_front();
            continue;
        }
        const bool expired = now - it.value().timestampMs > kCacheWindowMs;
        const bool overCap = m_cacheBytes > cacheCap;
        if (!expired && !overCap) break;
        m_cacheBytes -= it.value().cost;
        m_cache.erase(it);
        m_cacheOrder.pop_front();
        ++m_stats.droppedOld;
    }
    if (m_cacheBytes < 0) m_cacheBytes = 0;
}

// 当前生效速率：码率 × 1.05；有 IDR 分片待发时翻倍，但不超过 4MB/s。
double StreamSender::effectiveRateBytesPerSec() const {
    const double base = double(m_bitrateKbps) * 1000.0 / 8.0 * kRateHeadroom;
    if (m_idrQueued > 0) return std::min(base * kIdrRateMultiplier, kIdrMaxBytesPerSec);
    return base;
}

// 桶容量 = 20ms 的字节数（burst 不超过 20ms）。
// 下限一个数据报：码率极低（100kbps → 20ms 只有 250B）时否则永远凑不够一片。
double StreamSender::tokenCapacityBytes() const {
    const double cap = effectiveRateBytesPerSec() * kBurstWindowSeconds;
    return std::max<double>(double(proto::kMediaDatagramMax), cap);
}

quint32 StreamSender::queueDelayMs(qint64 nowMs) const {
    qint64 oldest = 0;
    if (!m_urgent.empty()) oldest = m_urgent.front().enqueuedMs;
    if (!m_pending.empty()) {
        const qint64 t = m_pending.front().enqueuedMs;
        if (oldest == 0 || t < oldest) oldest = t;
    }
    if (oldest == 0) return 0;
    return quint32(std::max<qint64>(0, nowMs - oldest));
}

void StreamSender::refillTokens() {
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (m_lastRefillMs < 0) {
        m_lastRefillMs = now;
        m_tokens = tokenCapacityBytes();
        return;
    }
    const qint64 deltaMs = std::max<qint64>(0, now - m_lastRefillMs);
    m_lastRefillMs = now;
    const double rate = effectiveRateBytesPerSec();  // bytes/s
    m_tokens = std::min(tokenCapacityBytes(), m_tokens + rate * double(deltaMs) / 1000.0);
}

void StreamSender::run() {
    QUdpSocket socket;
    socket.setSocketOption(QAbstractSocket::LowDelayOption, 1);
    // 4K60 高码率：1MB 发送缓冲在 IDR 突发时容易溢出丢包，放大到 4MB
    socket.setSocketOption(QAbstractSocket::SendBufferSizeSocketOption, 4 * 1024 * 1024);

    // STREAM_START 后 sender 才启动：启动即请求一个 IDR，保证新会话第一帧可解码
    // （attachSession 也会请求一次；这里保证 sender 自身启动路径也覆盖）
    emit keyframeRequested();

    bool first = true;
    for (;;) {
        bool blocked = false;
        double blockedNeed = 0;
        {
            QMutexLocker lock(&m_mutex);
            if (!m_running) break;

            const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
            if (first) {
                m_lastRefillMs = nowMs;
                m_tokens = tokenCapacityBytes();
                m_lastStatsMs = nowMs;
                m_lastPruneMs = nowMs;
                m_lastTxLogMs = nowMs;
                first = false;
            }

            // 1) 取帧并分片（关键帧进优先队列，P 帧按序）
            while (!m_frames.empty()) {
                EncodedPacket p = m_frames.front();
                m_frames.pop_front();
                fragmentAndSeal(p);
            }
            // 2) 处理 NACK（重封后插到队首）
            processNacks();
            // 3) 定期清理缓存（环形：1s / 4MB）
            if (nowMs - m_lastPruneMs > 250) {
                pruneCache();
                m_lastPruneMs = nowMs;
            }
            // 4) 步进发送：IDR/重传先走，P 帧按序；令牌不足则等下个周期
            refillTokens();
            for (;;) {
                std::deque<QueuedDatagram>* queue = nullptr;
                if (!m_urgent.empty()) {
                    queue = &m_urgent;
                } else if (!m_pending.empty()) {
                    queue = &m_pending;
                } else {
                    break;
                }
                const QueuedDatagram& head = queue->front();
                if (double(head.bytes.size()) > m_tokens) {
                    blocked = true;
                    blockedNeed = double(head.bytes.size());
                    break;
                }
                m_tokens -= double(head.bytes.size());
                if (head.idr && m_idrQueued > 0) --m_idrQueued;
                // 发送失败只计数/打日志；包照常出队（避免永久堵住发送队列）
                if (writeDatagram(socket, head.bytes)) {
                    m_stats.bytes += quint64(head.bytes.size());
                    ++m_stats.packets;
                }
                queue->pop_front();
            }
            m_stats.queueMs = queueDelayMs(nowMs);

            if (blocked) {
                // 等令牌攒够一个分片；最多 4ms 一次，避免忙等打满一个核
                const double deficit = blockedNeed - m_tokens;
                const double rate = std::max<double>(1.0, effectiveRateBytesPerSec());
                const int waitMs =
                    int(std::clamp(std::ceil(deficit / rate * 1000.0), 1.0, 4.0));
                m_waitCondition.wait(&m_mutex, waitMs);
            } else if (queuesEmpty() && m_frames.empty() && m_nacks.empty()) {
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
            // lsc.tx：每 2s 一行；frames/pkts/bytes/keyframe/retrans/nackReq/dropOld
            // 为累计值，fps/kbps 为区间值，queueMs 为当前队列头部积压时长。
            if (nowMs - m_lastTxLogMs >= 2000) {
                const qint64 elapsedMs = nowMs - m_lastTxLogMs;
                const quint64 framesDelta = m_stats.frames - m_lastTxFrames;
                const quint32 fps = elapsedMs > 0
                                        ? quint32((framesDelta * 1000) / quint64(elapsedMs))
                                        : 0;
                txLine = QStringLiteral(
                             "lsc.tx: frames=%1 pkts=%2 bytes=%3 fps=%4 kbps=%5 keyframe=%6 "
                             "retrans=%7 nackReq=%8 dropOld=%9 queueMs=%10 dropQ=%11 nackDrop=%12")
                             .arg(m_stats.frames)
                             .arg(m_stats.packets)
                             .arg(m_stats.bytes)
                             .arg(fps)
                             .arg(m_stats.currentKbps)
                             .arg(m_stats.keyframes)
                             .arg(m_stats.retransmits)
                             .arg(m_stats.nackRequests)
                             .arg(m_stats.droppedOld)
                             .arg(m_stats.queueMs)
                             .arg(m_stats.droppedQueued)
                             .arg(m_stats.nackThrottled);
                m_lastTxFrames = m_stats.frames;
                m_lastTxLogMs = nowMs;
            }
        }
        if (!txLine.isEmpty()) qCInfo(lcSender).noquote() << txLine;
        if (kbps > 0 || packets > 0) emit statsUpdated(kbps, packets, retrans);
    }

    // 关闭前尽力清空发送队列（IDR/重传优先，然后 P 帧）
    {
        QMutexLocker lock(&m_mutex);
        for (const auto& q : m_urgent) writeDatagram(socket, q.bytes);
        for (const auto& q : m_pending) writeDatagram(socket, q.bytes);
        m_urgent.clear();
        m_pending.clear();
        m_idrQueued = 0;
    }
    socket.close();
}

}  // namespace lsc
