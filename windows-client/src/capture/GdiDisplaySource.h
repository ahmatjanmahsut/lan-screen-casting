#pragma once
// 单显示器 GDI 采集源（DXGI Desktop Duplication 不可用时的回退后端）
//
// 适用场景：RDP 会话 / 受保护桌面 / 远程显示适配器下 DuplicateOutput 返回
// E_ACCESSDENIED 或长期取不到帧。实现要点：
//   - GetDC(NULL) 取屏幕 DC，BitBlt 到 32bpp 顶朝下 DIB（BGRA），支持指定区域；
//   - 固定帧率节流（fps 上限 60），不做变化检测（GDI 无法廉价判断脏区）；
//   - 光标由 DrawIconEx 直接合成进 DIB，然后在该采集线程内做标量 BGRA→NV12 转换；
//   - 输出 CapturedFrame 携带 CPU NV12（stride == width），texture 留空、cpuNv12=true，
//     编码器（FFmpeg/MF）直接消费该缓冲，跳过一次 GPU 颜色转换与上传/下载；
//   - device() 仍返回采集 D3D11 device（编码器硬件路径需要同设备/厂商检测）。
//
// 该源不依赖 DXGI 的复制接口；仅用 EnumDisplayMonitors 定位显示器几何。

#include "capture/CaptureTypes.h"
#include "core/Types.h"

#include <QObject>
#include <QRect>
#include <QScopedPointer>
#include <QString>

#include <functional>

namespace lsc {

class GdiWorker;

class GdiDisplaySource : public QObject {
    Q_OBJECT
public:
    struct Config {
        quint32 displayId = 0;
        QString monitorPath;   // \\.\DISPLAYx；空则按 displayId 选（0 = 主屏）
        QString sourceKey;     // 采集键，必须与上层 Target 的 captureKey 一致
        QRect sourceRect;      // 空 = 整个显示器（相对该输出左上角，与 DXGI 源语义一致）
        int outWidth = 1920;
        int outHeight = 1080;
        int fps = 30;
        bool drawCursor = true;
    };

    explicit GdiDisplaySource(const Config& config, QObject* parent = nullptr);
    ~GdiDisplaySource() override;

    void start();
    void stop();
    bool isRunning() const;

    void setSourceRect(const QRect& rect);
    void setOutputSize(int width, int height);
    void setFps(int fps);
    void setCursorEnabled(bool enabled);

    // 采集设备（与 DxgiDisplaySource 一样，编码器需与采集共用同一 D3D11 device）
    DevicePtr device() const;
    MonitorInfo monitor() const;
    SourceState state() const;
    Config config() const;

    // 线程安全的帧回调：在采集线程直接调用。
    void setFrameCallback(std::function<void(const CapturedFrame&)> cb);

signals:
    void stateChanged(lsc::SourceState state, const QString& reason);
    void captureError(quint16 code, const QString& text);
    void statsUpdated(quint32 captureUs, quint32 processUs);

private:
    Config m_config;
    QScopedPointer<GdiWorker> m_worker;
    std::function<void(const CapturedFrame&)> m_frameCallback;
    friend class GdiWorker;
};

}  // namespace lsc
