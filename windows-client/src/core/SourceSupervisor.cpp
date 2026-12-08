#include "SourceSupervisor.h"

#include <QLoggingCategory>

Q_LOGGING_CATEGORY(lcSource, "lsc.core.source")

namespace lsc {

SourceSupervisor::SourceSupervisor(LayoutModel* layout, QObject* parent)
    : QObject(parent), m_layout(layout) {}

SourceState SourceSupervisor::state(const QString& targetId) const {
    const ScreenTarget* t = m_layout ? m_layout->find(targetId) : nullptr;
    return t ? t->sourceState : SourceState::Lost;
}

QString SourceSupervisor::primaryMonitorPath(const QVector<MonitorInfo>& monitors) const {
    for (const MonitorInfo& m : monitors) {
        if (m.primary) return m.deviceName;
    }
    return monitors.isEmpty() ? QString() : monitors.first().deviceName;
}

void SourceSupervisor::updateState(ScreenTarget* target, SourceState state, const QString& reason) {
    if (!target) return;
    if (target->sourceState == state) return;
    target->sourceState = state;
    if (m_layout) m_layout->setSourceState(target->id, state);
    emit sourceStateChanged(target->id, state, reason);
}

void SourceSupervisor::onDisplayTopologyChanged(const QVector<MonitorInfo>& monitors) {
    m_lastMonitors = monitors;
    if (!m_layout) return;
    const QString primary = primaryMonitorPath(monitors);

    QVector<ScreenTarget> targets = m_layout->targets();
    for (ScreenTarget& t : targets) {
        ScreenTarget* mutableTarget = m_layout->findMutable(t.id);
        if (!mutableTarget) continue;
        bool found = false;
        MonitorInfo match;
        for (const MonitorInfo& m : monitors) {
            if ((!t.monitorPath.isEmpty() && m.deviceName == t.monitorPath) ||
                (t.monitorPath.isEmpty() && m.id == t.displayId)) {
                found = true;
                match = m;
                break;
            }
        }
        if (found) {
            mutableTarget->displayId = match.id;
            mutableTarget->monitorPath = match.deviceName;
            // 区域越界钳制
            if (t.sourceKind == SourceKind::Region && !t.sourceRect.isEmpty()) {
                QRect clamped = t.sourceRect & match.geometry;
                if (clamped.isEmpty()) {
                    if (t.fallbackToPrimary) {
                        mutableTarget->sourceKind = SourceKind::Mirror;
                        mutableTarget->sourceRect = match.geometry;
                        updateState(mutableTarget, SourceState::Fallback,
                                    QStringLiteral("区域越界，已回退该显示器镜像"));
                        emit fallbackApplied(t.id, match.id, match.deviceName);
                    } else {
                        updateState(mutableTarget, SourceState::Lost, QStringLiteral("区域越界"));
                        emit sourceLost(t.id);
                    }
                } else {
                    mutableTarget->sourceRect = clamped;
                    if (t.sourceState != SourceState::Active)
                        updateState(mutableTarget, SourceState::Active, QString());
                }
            } else if (t.sourceState == SourceState::Lost ||
                       t.sourceState == SourceState::Fallback) {
                updateState(mutableTarget, SourceState::Active, QString());
            }
            continue;
        }

        // 显示器消失
        if (t.fallbackToPrimary && !primary.isEmpty()) {
            MonitorInfo primaryInfo;
            for (const MonitorInfo& m : monitors) {
                if (m.deviceName == primary) {
                    primaryInfo = m;
                    break;
                }
            }
            mutableTarget->displayId = primaryInfo.id;
            mutableTarget->monitorPath = primaryInfo.deviceName;
            mutableTarget->sourceKind = SourceKind::Mirror;
            mutableTarget->sourceRect = primaryInfo.geometry;
            updateState(mutableTarget, SourceState::Fallback,
                        QStringLiteral("显示器已断开，已回退主屏"));
            emit fallbackApplied(t.id, primaryInfo.id, primaryInfo.deviceName);
            qCInfo(lcSource) << "Target" << t.id << "回退主屏" << primaryInfo.deviceName;
        } else {
            updateState(mutableTarget, SourceState::Lost, QStringLiteral("显示器已断开"));
            emit sourceLost(t.id);
        }
    }
}

void SourceSupervisor::onCaptureState(const QString& monitorPath, SourceState state,
                                      const QString& reason) {
    if (!m_layout) return;
    for (const ScreenTarget& t : m_layout->targets()) {
        if (t.monitorPath != monitorPath) continue;
        ScreenTarget* target = m_layout->findMutable(t.id);
        if (!target) continue;
        if (state == SourceState::Lost && target->fallbackToPrimary &&
            target->sourceState != SourceState::Fallback) {
            updateState(target, SourceState::Fallback, reason);
        } else {
            updateState(target, state, reason);
        }
    }
}

void SourceSupervisor::onWindowClosed(const QString& targetId) {
    if (!m_layout) return;
    ScreenTarget* t = m_layout->findMutable(targetId);
    if (!t) return;
    if (t->fallbackToPrimary) {
        updateState(t, SourceState::Fallback, QStringLiteral("窗口已关闭，已回退主屏镜像"));
    } else {
        updateState(t, SourceState::Lost, QStringLiteral("窗口已关闭"));
        emit sourceLost(targetId);
    }
}

void SourceSupervisor::onWindowMinimized(const QString& targetId) {
    if (!m_layout) return;
    ScreenTarget* t = m_layout->findMutable(targetId);
    if (t) updateState(t, SourceState::Suspended, QStringLiteral("窗口已最小化"));
}

void SourceSupervisor::setFallbackPolicy(const QString& targetId, bool mirrorPrimary) {
    if (!m_layout) return;
    ScreenTarget* t = m_layout->findMutable(targetId);
    if (t) t->fallbackToPrimary = mirrorPrimary;
}

void SourceSupervisor::markActive(const QString& targetId) {
    if (!m_layout) return;
    ScreenTarget* t = m_layout->findMutable(targetId);
    if (t) updateState(t, SourceState::Active, QString());
}

}  // namespace lsc
