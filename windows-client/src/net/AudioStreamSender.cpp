#include "net/AudioStreamSender.h"

#include <QElapsedTimer>
#include <QLoggingCategory>
#include <QMutexLocker>
#include <QUdpSocket>

#include <algorithm>
#include <chrono>

Q_LOGGING_CATEGORY(lcAudioSender, "lsc.audio.sender")

namespace lsc {
namespace {
constexpr size_t kMaxQueuedPackets = 10;      // 200ms @ 20ms/包
constexpr int kMaxOpusPayload = 1400;         // 加密前载荷上限（24B 头 + 16B tag 后 ≤1440）
}  // namespace

AudioStreamSender::AudioStreamSender(const Config& config, QObject* parent)
    : QThread(parent), m_config(config) {
    if (m_config.encrypt) {
        m_aes = std::make_unique<crypto::AesGcm>(m_config.keys.audioKey);
    }
}

AudioStreamSender::~AudioStreamSender() { stopSending(); }

quint64 AudioStreamSender::steadyNowUs() {
    using namespace std::chrono;
    return quint64(duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count());
}

void AudioStreamSender::enqueue(const QByteArray& opus) {
    if (opus.isEmpty() || opus.size() > kMaxOpusPayload) return;
    QMutexLocker lock(&m_mutex);
    if (!m_running) return;
    while (m_queue.size() >= kMaxQueuedPackets) {
        m_queue.pop_front();
        ++m_stats.dropped;
    }
    m_queue.push_back(opus);
    m_cond.wakeOne();
}

void AudioStreamSender::stopSending() {
    {
        QMutexLocker lock(&m_mutex);
        m_running = false;
        m_cond.wakeAll();
    }
    if (isRunning()) wait(2000);
}

AudioStreamSender::Stats AudioStreamSender::stats() const {
    QMutexLocker lock(&m_mutex);
    return m_stats;
}

void AudioStreamSender::run() {
    QUdpSocket socket;
    QElapsedTimer kbpsTimer;
    kbpsTimer.start();
    quint64 windowBytes = 0;

    for (;;) {
        QByteArray payload;
        {
            QMutexLocker lock(&m_mutex);
            while (m_queue.empty() && m_running) {
                m_cond.wait(&m_mutex, 100);
            }
            if (!m_running) break;
            payload = m_queue.front();
            m_queue.pop_front();
        }

        proto::MediaHeader header;
        header.payloadType = proto::PayloadType::Opus;
        header.sessionTag = m_config.sessionTag;
        header.packetSeq = ++m_packetSeq;
        header.frameId = ++m_frameId;
        header.fragIndex = 0;
        header.fragCount = 1;
        header.sendTsUs = quint32(steadyNowUs() & 0xFFFFFFFFu);
        header.flags = quint8(proto::kFlagMarker);

        QByteArray datagram;
        if (m_config.encrypt && m_aes && m_aes->isValid()) {
            header.flags = quint8(header.flags | proto::kFlagEncryptedMedia);
            const QByteArray headerBytes = header.encode();
            const QByteArray nonce = crypto::makeNonce(m_config.keys.audioSalt, header.packetSeq);
            bool sealed = false;
            const QByteArray body = m_aes->seal(nonce, headerBytes, payload, &sealed);
            if (!sealed) {
                QMutexLocker lock(&m_mutex);
                ++m_stats.dropped;
                continue;
            }
            datagram = proto::buildMediaDatagram(header, body);
        } else {
            datagram = proto::buildMediaDatagram(header, payload);
        }

        const qint64 sent = socket.writeDatagram(datagram, m_config.address, m_config.port);
        const qint64 nowMs = kbpsTimer.elapsed();
        {
            QMutexLocker lock(&m_mutex);
            if (sent >= 0) {
                ++m_stats.packets;
                m_stats.bytes += quint64(datagram.size());
                windowBytes += quint64(datagram.size());
            } else {
                ++m_stats.sendErrors;
                if (m_stats.sendErrors <= 3) {
                    qCWarning(lcAudioSender).noquote()
                        << QStringLiteral("lsc.audio: 发送失败 #%1 code=%2 (%3) bytes=%4 target=%5:%6")
                               .arg(m_stats.sendErrors)
                               .arg(int(socket.error()))
                               .arg(socket.errorString())
                               .arg(datagram.size())
                               .arg(m_config.address.toString())
                               .arg(m_config.port);
                }
            }
            if (nowMs >= 2000) {
                m_stats.currentKbps =
                    quint32(windowBytes * 8 / quint64(std::max<qint64>(1, nowMs)));
                windowBytes = 0;
                kbpsTimer.restart();
            }
        }
    }
    socket.close();
}

}  // namespace lsc
