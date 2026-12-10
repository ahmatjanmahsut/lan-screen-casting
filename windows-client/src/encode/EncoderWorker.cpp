#include "EncoderWorker.h"
#include "protocol/Protocol.h"

#include <QDateTime>
#include <QLoggingCategory>
#include <QMutexLocker>

#include <algorithm>

Q_LOGGING_CATEGORY(lcWorker, "lsc.encode.worker")

namespace lsc {

EncoderWorker::EncoderWorker(const EncoderConfig& config, EncoderBackend preferred,
                             EncoderManager* manager, QObject* parent)
    : QThread(parent),
      m_config(config),
      m_preferred(preferred),
      m_manager(manager),
      m_keyframePolicy(config.keyframeIntervalMs) {
    m_bitrateKbps = config.bitrateKbps;
}

EncoderWorker::~EncoderWorker() { stopWorker(); }

void EncoderWorker::enqueue(const CapturedFrame& frame) {
    QMutexLocker lock(&m_mutex);
    if (!m_running) return;
    if (m_frames.size() >= 3) {
        m_frames.dequeue();
        ++m_dropped;
    }
    m_frames.enqueue(frame);
    m_wait.wakeOne();
}

void EncoderWorker::setBitrate(quint32 kbps) {
    QMutexLocker lock(&m_mutex);
    m_bitrateKbps = kbps;
    m_wait.wakeOne();
}

void EncoderWorker::setKeyframeIntervalMs(quint16 ms) {
    QMutexLocker lock(&m_mutex);
    m_keyframePolicy.setIntervalMs(ms);
}

void EncoderWorker::requestKeyframe() {
    QMutexLocker lock(&m_mutex);
    m_keyframeRequested = true;
    m_wait.wakeOne();
}

void EncoderWorker::requestKeyframeBurst(int count) {
    QMutexLocker lock(&m_mutex);
    m_keyframePolicy.requestBurst(QDateTime::currentMSecsSinceEpoch(), count);
    // 突发第一帧立刻生效（不等下一帧才响应），后续由 KeyframePolicy 按间隔节奏补齐
    m_keyframeRequested = true;
    m_wait.wakeOne();
}

void EncoderWorker::stopWorker() {
    {
        QMutexLocker lock(&m_mutex);
        m_running = false;
        m_wait.wakeAll();
    }
    if (isRunning()) wait(3000);
}

bool EncoderWorker::isOpened() const {
    QMutexLocker lock(&m_mutex);
    return m_encoder != nullptr;
}

DevicePtr EncoderWorker::device() const {
    QMutexLocker lock(&m_mutex);
    return m_device;
}

EncoderInfo EncoderWorker::info() const {
    QMutexLocker lock(&m_mutex);
    return m_info;
}

EncoderCapacity EncoderWorker::capacity() const {
    QMutexLocker lock(&m_mutex);
    return m_capacity;
}

QString EncoderWorker::lastError() const {
    QMutexLocker lock(&m_mutex);
    return m_error;
}

QByteArray EncoderWorker::configData() const {
    QMutexLocker lock(&m_mutex);
    return m_encoder ? m_encoder->configData() : QByteArray();
}

quint64 EncoderWorker::droppedFrames() const {
    QMutexLocker lock(&m_mutex);
    return m_dropped;
}

void EncoderWorker::run() {
    const HRESULT comHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    Q_UNUSED(comHr)

    while (true) {
        CapturedFrame frame;
        bool haveFrame = false;
        bool keyframe = false;
        bool burstDue = false;
        bool timeDriven = false;
        qint64 nowMs = 0;
        qint64 sinceLastIdrMs = 0;
        quint32 bitrate = 0;
        {
            QMutexLocker lock(&m_mutex);
            if (!m_running) break;
            if (!m_frames.isEmpty()) {
                frame = m_frames.dequeue();
                haveFrame = true;
            }
            keyframe = m_keyframeRequested && m_keyframePolicy.canForceIdr();
            // 只有真的消费到一帧才清除请求：否则"编码器还没建/采集还没出帧"时
            // STREAM_START 触发的关键帧请求会被空转吞掉，首帧就可能是 P 帧（黑屏）
            if (haveFrame) m_keyframeRequested = false;
            bitrate = m_bitrateKbps;
            if (haveFrame) {
                // 关键帧决策基于墙钟：静止画面 fps 降到 2 时也要能按时间恢复 IDR
                nowMs = QDateTime::currentMSecsSinceEpoch();
                burstDue = m_keyframePolicy.burstDue(nowMs);
                if (!keyframe && !burstDue && m_keyframePolicy.timeDue(nowMs)) {
                    timeDriven = true;
                    sinceLastIdrMs = std::max<qint64>(0, m_keyframePolicy.msSinceLastIdr(nowMs));
                }
            }
            if (!haveFrame) {
                m_wait.wait(&m_mutex, 10);
            }
        }
        if (!haveFrame) {
            if (m_encoder) m_encoder->pump();
            continue;
        }

        // 采集后端切换（DXGI↔GDI）会带来不同的 D3D11 device；零拷贝要求编码器与帧同设备，
        // 因此设备变化时关闭旧编码器并用新设备重建（强制关键帧，TV 可立即恢复）。
        if (m_encoder && frame.device) {
            DevicePtr current;
            {
                QMutexLocker lock(&m_mutex);
                current = m_device;
            }
            if (current && current.get() != frame.device.get()) {
                qCInfo(lcWorker) << "采集设备已更换，重建编码器";
                m_encoder->close();
                m_encoder.reset();
                {
                    QMutexLocker lock(&m_mutex);
                    m_device.reset();
                }
                keyframe = true;
                timeDriven = false;  // 重建编码器本身就强制 IDR，不再按“时间驱动”记账
            }
        }

        if (!m_encoder) {
            if (!frame.device) {
                continue;
            }
            {
                QMutexLocker lock(&m_mutex);
                m_device = frame.device;
            }
            m_encoder = m_manager->createEncoder(m_config, frame.device.get(), m_preferred);
            if (!m_encoder) {
                m_error = m_manager->lastError();
                emit openFailed(proto::ErrEncoderFailed, m_error);
                break;
            }
            m_encoder->setOutput([this](const EncodedPacket& p) { emit encoded(p); });
            m_info = m_encoder->info();
            m_capacity = m_encoder->capacity();
            emit opened(m_info, m_capacity);
            qCInfo(lcWorker) << "编码器就绪" << m_info.backend << m_config.width << "x"
                             << m_config.height << "@" << m_config.fps;
            // 新编码器第一帧必须是 IDR：否则 TV 在收到下一个 GOP 前一直黑屏
            keyframe = true;
            timeDriven = false;
        }

        if (bitrate != 0 && m_encoder) m_encoder->setBitrate(bitrate);
        // 首帧冗余 / 时间驱动：两者都只看墙钟，与帧数 GOP 无关
        if (burstDue || timeDriven) keyframe = true;
        if (keyframe && m_encoder) {
            m_encoder->requestKeyframe();
            // 日志最多 1s 一条：请求本身每次都生效，避免恢复期刷屏
            if (nowMs - m_lastKeyframeLogMs >= 1000) {
                m_lastKeyframeLogMs = nowMs;
                if (timeDriven) {
                    qCInfo(lcWorker).noquote()
                        << QStringLiteral("lsc.tx: 时间驱动 IDR（距上次 %1ms）")
                               .arg(sinceLastIdrMs);
                } else if (burstDue) {
                    qCInfo(lcWorker).noquote()
                        << QStringLiteral("lsc.tx: 首帧冗余 IDR encoder=%1").arg(m_info.backend);
                } else {
                    qCInfo(lcWorker).noquote()
                        << QStringLiteral("lsc.tx: 强制关键帧 encoder=%1 size=%2x%3")
                               .arg(m_info.backend)
                               .arg(m_config.width)
                               .arg(m_config.height);
                }
            }
        }
        const bool submittedAsIdr = keyframe;
        m_encoder->submit(frame, keyframe);
        {
            QMutexLocker lock(&m_mutex);
            if (submittedAsIdr) {
                // 记录真正发出的 IDR：驱动时间驱动的下一次到期与突发剩余计数
                m_keyframePolicy.onIdr(nowMs);
            } else {
                m_keyframePolicy.onFrame();
            }
        }
        m_encoder->pump();
    }

    if (m_encoder) m_encoder->close();
    m_encoder.reset();
}

}  // namespace lsc
