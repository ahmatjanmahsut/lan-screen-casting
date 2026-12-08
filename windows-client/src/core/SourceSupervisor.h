#pragma once
// 源生命周期监督器（架构 §11 SourceSupervisor）
//
// 状态：STARTING / ACTIVE / SUSPENDED / FALLBACK / LOST。
// 触发：
//   - 窗口源最小化/关闭（v1 窗口采集不在本次实现范围，接口保留）；
//   - WM_DISPLAYCHANGE / DXGI ACCESS_LOST（由 CaptureEngine 上报）；
//   - 区域越界 → 钳制；无法钳制 → 回退主屏镜像 或 LOST。
// 变化通过 LAYOUT_UPDATE 的 source_state 通知 TV。

#include "capture/CaptureTypes.h"
#include "core/LayoutModel.h"
#include "core/Types.h"

#include <QObject>
#include <QString>
#include <QVector>

namespace lsc {

class SourceSupervisor : public QObject {
    Q_OBJECT
public:
    explicit SourceSupervisor(LayoutModel* layout, QObject* parent = nullptr);

    SourceState state(const QString& targetId) const;

    // 显示器拓扑变化：重绑 monitorPath，缺失则按策略回退/失效
    void onDisplayTopologyChanged(const QVector<MonitorInfo>& monitors);

    // 采集线程上报（monitorPath 对应一个或多个 Target）
    void onCaptureState(const QString& monitorPath, SourceState state, const QString& reason);

    // 窗口源事件（v1 窗口采集未实现，保留契约）
    void onWindowClosed(const QString& targetId);
    void onWindowMinimized(const QString& targetId);

    void setFallbackPolicy(const QString& targetId, bool mirrorPrimary);

    // 供静默恢复：把 Target 标回 ACTIVE
    void markActive(const QString& targetId);

signals:
    void sourceStateChanged(const QString& targetId, lsc::SourceState state, const QString& reason);
    void fallbackApplied(const QString& targetId, quint32 displayId, const QString& monitorPath);
    void sourceLost(const QString& targetId);

private:
    void updateState(ScreenTarget* target, SourceState state, const QString& reason);
    QString primaryMonitorPath(const QVector<MonitorInfo>& monitors) const;

    LayoutModel* m_layout = nullptr;
    QVector<MonitorInfo> m_lastMonitors;
};

}  // namespace lsc
