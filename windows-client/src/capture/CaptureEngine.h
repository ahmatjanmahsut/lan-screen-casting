#pragma once
// 采集引擎：多显示器枚举、按显示器启动/停止 DXGI 采集、拓扑变化处理。
//
// 说明：Windows 端以“每显示器一个 DxgiDisplaySource（独立线程 + 独立 D3D11 设备）”
// 的方式实现，属于架构 §5 采集层的落地；显示器拓扑变化（WM_DISPLAYCHANGE）
// 由 AppShell 调用 refreshTopology()，再通过 SourceSupervisor 驱动回退策略。

#include "capture/CaptureTypes.h"
#include "capture/DxgiDisplaySource.h"
#include "core/Types.h"

#include <QHash>
#include <QObject>
#include <QString>
#include <QVector>

#include <functional>
#include <memory>

namespace lsc {

class CaptureEngine : public QObject {
    Q_OBJECT
public:
    explicit CaptureEngine(QObject* parent = nullptr);
    ~CaptureEngine() override;

    // 枚举全部适配器上的输出，按全局序号生成 displayId。
    static QVector<MonitorInfo> enumerateMonitors(QString* error = nullptr);

    // 采集键：优先使用 Config::sourceKey，否则 monitorPath/displayId。
    static QString sourceKeyFor(const DxgiDisplaySource::Config& cfg);

    bool startMonitor(const DxgiDisplaySource::Config& cfg);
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

private:
    QVector<MonitorInfo> m_monitors;
    QHash<QString, std::shared_ptr<DxgiDisplaySource>> m_sources;
    std::function<void(const CapturedFrame&)> m_sink;
};

}  // namespace lsc
