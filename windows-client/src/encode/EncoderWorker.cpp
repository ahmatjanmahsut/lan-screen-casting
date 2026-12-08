#include "EncoderWorker.h"
#include "protocol/Protocol.h"

#include <QLoggingCategory>
#include <QMutexLocker>

Q_LOGGING_CATEGORY(lcWorker, "lsc.encode.worker")

namespace lsc {

EncoderWorker::EncoderWorker(const EncoderConfig& config, EncoderBackend preferred,
                             EncoderManager* manager, QObject* parent)
    : QThread(parent), m_config(config), m_preferred(preferred), m_manager(manager) {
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

void EncoderWorker::requestKeyframe() {
    QMutexLocker lock(&m_mutex);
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
        quint32 bitrate = 0;
        {
            QMutexLocker lock(&m_mutex);
            if (!m_running) break;
            if (!m_frames.isEmpty()) {
                frame = m_frames.dequeue();
                haveFrame = true;
            }
            keyframe = m_keyframeRequested;
            m_keyframeRequested = false;
            bitrate = m_bitrateKbps;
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
        }

        if (bitrate != 0 && m_encoder) m_encoder->setBitrate(bitrate);
        if (keyframe) m_encoder->requestKeyframe();
        m_encoder->submit(frame, keyframe);
        m_encoder->pump();
    }

    if (m_encoder) m_encoder->close();
    m_encoder.reset();
}

}  // namespace lsc
