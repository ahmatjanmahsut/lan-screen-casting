#pragma once
// 音频 UDP 发送器（每会话一个）：单包一 Opus 帧，payloadType=Opus、MARKER=1、fragCount=1。
//
// 独立线程/独立 socket/独立 packetSeq 与 audioKey/audioSalt；不做 NACK 重传
// （单包丢失只影响 20ms 声音，重传反而增加延迟与带宽）。队列上限 10 包（200ms），
// 溢出丢最旧，绝不阻塞视频发送路径。

#include "core/Types.h"
#include "protocol/Protocol.h"
#include "security/Crypto.h"

#include <QByteArray>
#include <QHostAddress>
#include <QMutex>
#include <QThread>
#include <QWaitCondition>

#include <deque>
#include <memory>

class QUdpSocket;

namespace lsc {

class AudioStreamSender : public QThread {
    Q_OBJECT
public:
    struct Config {
        QHostAddress address;
        quint16 port = 0;
        quint32 sessionTag = 0;
        crypto::SessionKeyMaterial keys;
        quint32 bitrateKbps = 128;
        bool encrypt = true;
    };

    struct Stats {
        quint64 packets = 0;
        quint64 bytes = 0;
        quint64 dropped = 0;
        quint64 sendErrors = 0;
        quint32 currentKbps = 0;
    };

    explicit AudioStreamSender(const Config& config, QObject* parent = nullptr);
    ~AudioStreamSender() override;

    void enqueue(const QByteArray& opus);
    void stopSending();
    Stats stats() const;
    quint16 targetPort() const { return m_config.port; }

protected:
    void run() override;

private:
    static quint64 steadyNowUs();

    Config m_config;
    mutable QMutex m_mutex;
    QWaitCondition m_cond;
    std::deque<QByteArray> m_queue;
    bool m_running = true;
    quint32 m_packetSeq = 0;
    quint32 m_frameId = 0;
    Stats m_stats;
    std::unique_ptr<crypto::AesGcm> m_aes;
};

}  // namespace lsc
