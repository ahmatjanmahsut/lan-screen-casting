#pragma once
// 托盘控制器（W01）：常驻“允许被发现”“正在投屏”状态、
// 开机自启开关（HKCU Run）、显示主窗口/退出。

#include "core/Types.h"

#include <QObject>
#include <QString>

class QAction;
class QSystemTrayIcon;
class QWidget;

namespace lsc {

class SessionOrchestrator;

class TrayController : public QObject {
    Q_OBJECT
public:
    TrayController(SessionOrchestrator* orchestrator, QWidget* window, QObject* parent = nullptr);
    ~TrayController() override;

    bool isAvailable() const;
    void show();
    void setDiscoverable(bool on);
    void setStreamingActive(bool active, const QString& deviceName);
    // 采集后端提示，如 "采集：GDI（RDP 会话）"
    void setCaptureBackend(const QString& summary);

signals:
    void showWindowRequested();
    void discoverableToggled(bool on);
    void quitRequested();

private:
    void buildMenu();
    void updateTooltip();

    SessionOrchestrator* m_orchestrator = nullptr;
    QWidget* m_window = nullptr;
    QSystemTrayIcon* m_tray = nullptr;
    QAction* m_discover = nullptr;
    QAction* m_status = nullptr;
    QAction* m_captureStatus = nullptr;
    QAction* m_autoStart = nullptr;
    QAction* m_show = nullptr;
    QAction* m_quit = nullptr;
    bool m_streamingActive = false;
    QString m_streamingDeviceName;
    QString m_captureSummary = QStringLiteral("采集：—");
};

}  // namespace lsc
