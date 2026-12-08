#pragma once
// 单显示器 DXGI Desktop Duplication 采集源
//
// 设计要点（对应架构 §9/§10）：
//   - 每个显示器独立线程 + 独立 D3D11 设备，避免跨适配器共享纹理；
//   - ACCESS_LOST / 显示器拓扑变化时自动重建 duplication；
//   - 采集线程只做 GPU 处理，帧以 shared_ptr 传递，不在主线程做拷贝；
//   - 桌面无更新时跳过编码（静止画面自动降帧）。

#include "capture/CaptureTypes.h"
#include "core/Types.h"

#include <QObject>
#include <QRect>
#include <QString>

#include <functional>
#include <memory>

namespace lsc {

class DxgiWorker;
class FramePipeline;

class DxgiDisplaySource : public QObject {
    Q_OBJECT
public:
    struct Config {
        quint32 displayId = 0;
        QString monitorPath;   // \\.\DISPLAYx
        QString sourceKey;     // 采集键（同一显示器可有不同尺寸/区域的采集源）
        QRect sourceRect;      // 空 = 整个显示器（相对该输出左上角）
        int outWidth = 1920;
        int outHeight = 1080;
        int fps = 60;
        bool drawCursor = true;
    };

    explicit DxgiDisplaySource(const Config& config, QObject* parent = nullptr);
    ~DxgiDisplaySource() override;

    void start();
    void stop();
    bool isRunning() const;

    void setSourceRect(const QRect& rect);
    void setOutputSize(int width, int height);
    void setFps(int fps);
    void setCursorEnabled(bool enabled);

    // 采集设备（编码器需与采集共用一个 D3D11 device 才能零拷贝）
    DevicePtr device() const;
    MonitorInfo monitor() const;
    SourceState state() const;
    Config config() const;

    // 线程安全的帧回调：在采集线程直接调用，避免 Qt 事件队列堆积。
    void setFrameCallback(std::function<void(const CapturedFrame&)> cb);

signals:
    void stateChanged(lsc::SourceState state, const QString& reason);
    void captureError(quint16 code, const QString& text);
    void frameDropped(quint64 frameId);
    void statsUpdated(quint32 captureUs, quint32 processUs);

    // DXGI 无法继续采集，请求上层切换到回退后端（GDI）。
    // reasonCode 为 HRESULT（高位置位）或 capture_reason::FrameTimeout。
    // 只在采集线程发出一次；发出后线程自行退出，调用方应 stop() 并换后端。
    void fallbackRequired(quint32 reasonCode, const QString& reason);

private:
    Config m_config;
    QScopedPointer<DxgiWorker> m_worker;
    std::function<void(const CapturedFrame&)> m_frameCallback;
    friend class DxgiWorker;
};

}  // namespace lsc
