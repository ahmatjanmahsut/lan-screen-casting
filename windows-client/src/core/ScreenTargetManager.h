#pragma once
// 多附属屏幕管理 —— 应用级 ScreenTarget 与（预留）虚拟显示驱动
//
// 重要边界（架构 §3、§9 明确要求，且与 workflow.ts:194 的表述冲突，以架构为准）：
//   v1 的“附属屏幕”是应用级 ScreenTarget：镜像某块物理显示器 / 窗口 / 屏幕区域，
//   拥有独立布局与画质，不需要安装驱动，也不改变 Windows 桌面几何。
//   OS 级扩展显示器需要 IddCx 间接显示驱动并签名，属于 Phase 2 可选组件，
//   不纳入默认构建；这里只保留 IVirtualDisplayProvider 抽象，默认实现返回“不可用”。
//
// 因此本文件负责：
//   1) ScreenTarget → DxgiDisplaySource::Config 的解析（含 Region 裁剪与拓扑重绑）；
//   2) 采集源的启动/停止；
//   3) 虚拟显示驱动扩展点（可选注入，未注入时明确报告不可用）。

#include "capture/CaptureEngine.h"
#include "capture/DxgiDisplaySource.h"
#include "core/LayoutModel.h"
#include "core/Types.h"

#include <QObject>
#include <QSize>
#include <QString>

#include <memory>

namespace lsc {

class IVirtualDisplayProvider {
public:
    virtual ~IVirtualDisplayProvider() = default;
    virtual bool isAvailable() const = 0;
    virtual QString unavailableReason() const = 0;
    // 创建一块 OS 级扩展显示器；成功返回其 DXGI 输出序号
    virtual bool create(const QString& label, const QSize& size, quint32* displayId,
                        QString* error) = 0;
    virtual void destroy(quint32 displayId) = 0;
    // 最近一次 create() 得到的显示器设备名（\\.\DISPLAYxx），用于采集绑定
    virtual QString lastMonitorPath() const { return {}; }
};

class ScreenTargetManager : public QObject {
    Q_OBJECT
public:
    ScreenTargetManager(CaptureEngine* capture, LayoutModel* layout, QObject* parent = nullptr);

    // ScreenTarget → 采集配置。sourceRect 输出为“相对该输出左上角”的坐标。
    bool resolveCaptureConfig(const ScreenTarget& target, DxgiDisplaySource::Config* out,
                              QString* error) const;

    bool startTarget(const ScreenTarget& target, QString* error);
    void stopTarget(const QString& targetId);
    bool isRunning(const QString& monitorPath) const;

    void setVirtualDisplayProvider(std::shared_ptr<IVirtualDisplayProvider> provider);
    QString virtualDisplayStatus() const;
    // 虚拟显示驱动是否可用（未注入或驱动缺失时为 false）；status 可取人类可读原因
    bool virtualDisplayAvailable(QString* status = nullptr) const;
    bool createVirtualDisplayTarget(ScreenTarget* target, QString* error);

    static QVector<MonitorInfo> enumerateMonitors() { return CaptureEngine::enumerateMonitors(); }

    // 采集键：显示器 + 输出尺寸 + 帧率 + 区域；同显示器不同画质可各自采集（架构允许多 Target）
    static QString captureKey(const QRect& relativeSourceRect, const QString& monitorPath,
                              int width, int height, int fps, quint32 displayId);
    static QString captureKey(const DxgiDisplaySource::Config& cfg);

private:
    CaptureEngine* m_capture = nullptr;
    LayoutModel* m_layout = nullptr;
    std::shared_ptr<IVirtualDisplayProvider> m_virtualDisplay;
};

}  // namespace lsc
