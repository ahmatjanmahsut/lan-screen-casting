#pragma once
// 编码线程：每个 StreamGroup 一个实例（架构 §5 “每个 StreamGroup 一个编码线程”）
//
// - 编码器在收到第一帧时才打开（此时才能拿到采集线程的 D3D11 device）；
// - 帧队列上限 3，满时丢最旧（背压，架构 §5）；
// - 输出经信号直接 fan-out 到各会话的 StreamSender；
// - 关键帧调度（KeyframePolicy）：KEYFRAME_REQ 请求、会话开始后的首帧冗余突发、
//   以及按墙钟的时间驱动 IDR（与 fps 解耦，静止画面也能每秒恢复）。

#include "capture/CaptureTypes.h"
#include "encode/EncoderManager.h"
#include "encode/IEncoder.h"
#include "encode/KeyframePolicy.h"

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
    /** 时间驱动 IDR 间隔（低码率下 IDR 相对带宽更贵，ABR 会把它拉长到 2–3s） */
    void setKeyframeIntervalMs(quint16 ms);
    // 下一次编码帧强制 IDR（KEYFRAME_REQ / QoS / 会话加入）。
    void requestKeyframe();
    // 首帧冗余：会话开始后连续 count 个 IDR，相邻间隔 ≥ KeyframePolicy 的 burstSpacingMs。
    // count<0 用默认（3）。突发与 requestKeyframe 一样会立刻生效。
    void requestKeyframeBurst(int count = -1);
    void stopWorker();

    bool isOpened() const;
    DevicePtr device() const;
    EncoderInfo info() const;
    EncoderCapacity capacity() const;
    QString lastError() const;
    quint64 droppedFrames() const;
    /** 编码器最近提取的参数集（KEYFRAME_REQ 重发 CONFIG 用）；编码器未开/无参数集时为空 */
    QByteArray configData() const;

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
    KeyframePolicy m_keyframePolicy;   // 时间驱动 IDR + 首帧冗余（受 m_mutex 保护）
    qint64 m_lastKeyframeLogMs = 0;   // lsc.tx 关键帧日志节流（请求本身不节流）
    DevicePtr m_device;
    std::unique_ptr<IEncoder> m_encoder;
    EncoderInfo m_info;
    EncoderCapacity m_capacity;
    QString m_error;
    quint64 m_dropped = 0;
};

}  // namespace lsc
