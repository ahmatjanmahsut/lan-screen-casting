#include "ScreenTargetManager.h"

#include <QLoggingCategory>

Q_LOGGING_CATEGORY(lcTarget, "lsc.core.target")

namespace lsc {

ScreenTargetManager::ScreenTargetManager(CaptureEngine* capture, LayoutModel* layout,
                                         QObject* parent)
    : QObject(parent), m_capture(capture), m_layout(layout) {}

bool ScreenTargetManager::resolveCaptureConfig(const ScreenTarget& target,
                                               DxgiDisplaySource::Config* out,
                                               QString* error) const {
    const QVector<MonitorInfo> monitors = CaptureEngine::enumerateMonitors();
    const MonitorInfo* monitor = nullptr;
    for (const MonitorInfo& m : monitors) {
        if ((!target.monitorPath.isEmpty() && m.deviceName == target.monitorPath) ||
            (target.monitorPath.isEmpty() && m.id == target.displayId)) {
            monitor = &m;
            break;
        }
    }
    if (!monitor) {
        // 显示器消失：交由 SourceSupervisor 回退，这里直接失败
        if (error) *error = QStringLiteral("目标显示器不存在（%1）").arg(target.monitorPath);
        return false;
    }

    int outW = std::max(16, int(target.config.width) & ~1);
    int outH = std::max(16, int(target.config.height) & ~1);
    // 上限约束（v1.7 起最高 3840x2160，与 VDD option.txt 最高档位一致）
    if (outW > 3840) {
        outH = outH * 3840 / outW;
        outW = 3840;
    }
    if (outH > 2160) {
        outW = outW * 2160 / outH;
        outH = 2160;
    }

    QRect relRect;
    if (target.sourceKind == SourceKind::Region && !target.sourceRect.isEmpty()) {
        relRect = target.sourceRect.translated(-monitor->geometry.topLeft());
        relRect &= QRect(0, 0, monitor->geometry.width(), monitor->geometry.height());
        if (relRect.isEmpty()) {
            if (error) *error = QStringLiteral("区域源越界");
            return false;
        }
    }

    out->displayId = monitor->id;
    out->monitorPath = monitor->deviceName;
    out->sourceRect = relRect;  // 空 = 全屏
    out->outWidth = outW;
    out->outHeight = outH;
    out->fps = std::max(1, std::min(120, int(target.config.fps)));
    out->drawCursor = true;
    out->sourceKey = captureKey(relRect, monitor->deviceName, outW, outH, out->fps, monitor->id);
    return true;
}

QString ScreenTargetManager::captureKey(const QRect& relativeSourceRect,
                                        const QString& monitorPath, int width, int height, int fps,
                                        quint32 displayId) {
    return QStringLiteral("%1|%2x%3@%4|%5,%6,%7,%8")
        .arg(monitorPath.isEmpty() ? QString::number(displayId) : monitorPath)
        .arg(width)
        .arg(height)
        .arg(fps)
        .arg(relativeSourceRect.x())
        .arg(relativeSourceRect.y())
        .arg(relativeSourceRect.width())
        .arg(relativeSourceRect.height());
}

QString ScreenTargetManager::captureKey(const DxgiDisplaySource::Config& cfg) {
    return captureKey(cfg.sourceRect, cfg.monitorPath, cfg.outWidth, cfg.outHeight, cfg.fps,
                      cfg.displayId);
}

bool ScreenTargetManager::startTarget(const ScreenTarget& target, QString* error) {
    if (!m_capture) return false;
    DxgiDisplaySource::Config cfg;
    if (!resolveCaptureConfig(target, &cfg, error)) return false;
    cfg.sourceKey = captureKey(cfg);
    if (m_capture->isRunning(cfg.sourceKey)) {
        return true;  // 同源同参数已在采集（StreamGroup 共享）
    }
    const bool ok = m_capture->startMonitor(cfg);
    if (!ok && error) *error = QStringLiteral("采集启动失败");
    qCInfo(lcTarget) << "启动 Target" << target.id << "显示器" << cfg.monitorPath << cfg.outWidth
                     << "x" << cfg.outHeight << "@" << cfg.fps;
    return ok;
}

void ScreenTargetManager::stopTarget(const QString& targetId) {
    const ScreenTarget* t = m_layout ? m_layout->find(targetId) : nullptr;
    if (!t || !m_capture) return;
    m_capture->stopMonitorPath(t->monitorPath);
}

bool ScreenTargetManager::isRunning(const QString& monitorPath) const {
    return m_capture && m_capture->isRunning(monitorPath);
}

void ScreenTargetManager::setVirtualDisplayProvider(
    std::shared_ptr<IVirtualDisplayProvider> provider) {
    m_virtualDisplay = std::move(provider);
}

QString ScreenTargetManager::virtualDisplayStatus() const {
    if (!m_virtualDisplay) {
        return QStringLiteral("未安装虚拟显示驱动（Phase 2 可选，不属于 v1 默认构建）");
    }
    if (!m_virtualDisplay->isAvailable()) {
        return QStringLiteral("虚拟显示驱动不可用：%1").arg(m_virtualDisplay->unavailableReason());
    }
    return QStringLiteral("虚拟显示驱动可用");
}

bool ScreenTargetManager::virtualDisplayAvailable(QString* status) const {
    if (status) *status = virtualDisplayStatus();
    return m_virtualDisplay && m_virtualDisplay->isAvailable();
}

bool ScreenTargetManager::createVirtualDisplayTarget(ScreenTarget* target, QString* error) {
    if (!target) return false;
    if (!m_virtualDisplay || !m_virtualDisplay->isAvailable()) {
        if (error) *error = virtualDisplayStatus();
        return false;
    }
    quint32 displayId = 0;
    if (!m_virtualDisplay->create(target->alias, QSize(int(target->config.width),
                                                       int(target->config.height)),
                                  &displayId, error)) {
        return false;
    }
    target->sourceKind = SourceKind::Virtual;
    target->displayId = displayId;
    // 采集绑定靠 monitorPath（设备名），拓扑变化后也能重绑
    const QString path = m_virtualDisplay->lastMonitorPath();
    if (!path.isEmpty()) target->monitorPath = path;
    target->sourceRect = QRect();  // 虚拟屏满屏采集
    return true;
}

}  // namespace lsc
