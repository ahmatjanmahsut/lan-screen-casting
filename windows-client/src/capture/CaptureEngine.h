#pragma once
// 采集引擎：多显示器枚举、按显示器启动采集、后端回退链与拓扑变化处理。
//
// 后端策略（架构 §5 采集层的回退链）：
//   1. 首选 DXGI Desktop Duplication（每显示器一个 DxgiDisplaySource：独立线程 + 独立设备）；
//   2. DuplicateOutput 返回 E_ACCESSDENIED/UNSUPPORTED、D3D11 设备丢失、或连续 3 帧超时
//      （桌面在更新但取不到帧）→ 切换 GDI（GdiDisplaySource，BitBlt → FramePipeline）；
//   3. 处于 GDI 时每 10 秒做一次轻量 DXGI 探测，可用则切回；探测失败最多每 10 秒一行日志。
//
// 后端状态通过 currentBackend()/backendSummary() 暴露给 MainWindow 状态栏与托盘。

#include "capture/CaptureTypes.h"
#include "capture/DxgiDisplaySource.h"
#include "capture/GdiDisplaySource.h"
#include "core/Types.h"

#include <QHash>
#include <QObject>
#include <QString>
#include <QVector>

#include <atomic>
#include <functional>
#include <memory>

namespace lsc {

class DxgiProbeThread;

class CaptureEngine : public QObject {
    Q_OBJECT
public:
    enum class Backend { None = 0, Dxgi = 1, Gdi = 2 };

    explicit CaptureEngine(QObject* parent = nullptr);
    ~CaptureEngine() override;

    // 枚举全部适配器上的输出，按全局序号生成 displayId。
    static QVector<MonitorInfo> enumerateMonitors(QString* error = nullptr);

    // 采集键：优先使用 Config::sourceKey，否则 monitorPath/displayId。
    static QString sourceKeyFor(const DxgiDisplaySource::Config& cfg);

    // 采集后端名："DXGI" / "GDI" / "NONE"。
    // 多显示器时只要存在 GDI 源即返回 "GDI"（最弱链路，状态栏不夸大质量）。
    QString currentBackend() const;
    // 状态栏/托盘用描述，如 "采集：GDI（RDP 会话）"。
    QString backendSummary() const;
    // 当前进程是否运行在远程桌面会话（RDP）。
    static bool isRemoteSession();
    Backend backendFor(const QString& sourceKey) const;

    bool startMonitor(const DxgiDisplaySource::Config& cfg);
    // 动态调整运行中采集源的输出尺寸/帧率（不重启采集线程；更新 entry->cfg 使后端回退也沿用新尺寸）
    bool updateSourceGeometry(const QString& sourceKey, int outWidth, int outHeight, int fps);
    void stopMonitor(const QString& sourceKey);
    void stopMonitorPath(const QString& monitorPath);  // 停止该显示器的所有采集源
    void stopAll();
    bool isRunning(const QString& sourceKey) const;

    // 采集线程直接回调（线程安全），避免跨线程事件队列堆积。
    void setFrameSink(std::function<void(const CapturedFrame&)> sink);

    // 重新枚举拓扑；若正在采集的显示器消失则发出 Lost。
    void refreshTopology();

    QVector<MonitorInfo> monitors() const { return m_monitors; }
    DxgiDisplaySource* source(const QString& sourceKey) const;

signals:
    void topologyChanged(const QVector<lsc::MonitorInfo>& monitors);
    void monitorStateChanged(const QString& monitorPath, lsc::SourceState state,
                             const QString& reason);
    void captureError(const QString& monitorPath, quint16 code, const QString& text);
    void frameCaptured(const lsc::CapturedFrame& frame);  // 仅用于诊断面板
    // 后端变化：backend 为 "DXGI"/"GDI"/"NONE"，summary 为可直接显示的文案。
    void backendChanged(const QString& backend, const QString& summary);

private:
    struct SourceEntry;

    void startDxgi(SourceEntry* entry);
    void switchToGdi(SourceEntry* entry, quint32 reasonCode, const QString& reason);
    void switchToDxgi(SourceEntry* entry);
    void teardownEntry(SourceEntry* entry);
    void scheduleDxgiProbe(const QString& sourceKey);
    void probeDxgiAsync(const QString& sourceKey);
    void onProbeResult(const QString& sourceKey, quint32 hresult);
    void emitBackendChanged();

    QVector<MonitorInfo> m_monitors;
    QHash<QString, SourceEntry*> m_entries;
    QHash<QString, DxgiProbeThread*> m_probes;
    std::function<void(const CapturedFrame&)> m_sink;
    QString m_lastBackend;
    QString m_lastSummary;
};

}  // namespace lsc
