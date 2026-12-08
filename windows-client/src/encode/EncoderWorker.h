#pragma once
// 编码线程：每个 StreamGroup 一个实例（架构 §5 “每个 StreamGroup 一个编码线程”）
//
// - 编码器在收到第一帧时才打开（此时才能拿到采集线程的 D3D11 device）；
// - 帧队列上限 3，满时丢最旧（背压，架构 §5）；
// - 输出经信号直接 fan-out 到各会话的 StreamSender。

#include "capture/CaptureTypes.h"
#include "encode/EncoderManager.h"
#include "encode/IEncoder.h"

#include <QMutex>
#include <QQueue>
#include <QThread>
#include <QWaitCondition>

#include <memory>

namespace lsc {

class EncoderWorker : public QThread {
    Q_OBJECT
public:
    EncoderWorker(const EncoderConfig& config, EncoderBackend preferred,
                  EncoderManager* manager, QObject* parent = nullptr);
    ~EncoderWorker() override;

    void enqueue(const CapturedFrame& frame);
    void setBitrate(quint32 kbps);
    void requestKeyframe();
    void stopWorker();

    bool isOpened() const;
    DevicePtr device() const;
    EncoderInfo info() const;
    EncoderCapacity capacity() const;
    QString lastError() const;
    quint64 droppedFrames() const;

signals:
    void encoded(const EncodedPacket& packet);
    void opened(const EncoderInfo& info, const EncoderCapacity& capacity);
    void openFailed(quint16 errorCode, const QString& text);

protected:
    void run() override;

private:
    EncoderConfig m_config;
    EncoderBackend m_preferred;
    EncoderManager* m_manager = nullptr;
    mutable QMutex m_mutex;
    QWaitCondition m_wait;
    QQueue<CapturedFrame> m_frames;
    quint32 m_bitrateKbps = 16000;
    bool m_keyframeRequested = true;
    bool m_running = true;
    qint64 m_lastKeyframeLogMs = 0;   // lsc.tx 关键帧日志节流（请求本身不节流）
    DevicePtr m_device;
    std::unique_ptr<IEncoder> m_encoder;
    EncoderInfo m_info;
    EncoderCapacity m_capacity;
    QString m_error;
    quint64 m_dropped = 0;
};

}  // namespace lsc
