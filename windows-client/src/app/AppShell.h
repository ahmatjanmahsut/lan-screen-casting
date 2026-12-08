#pragma once
// 应用外壳（W01）：单实例、日志轮转、minidump、托盘、主窗口、显示器拓扑事件。

#include "core/DeviceRegistry.h"
#include "security/TrustStore.h"
#include "ui/ConsentUiGate.h"
#include "ui/MainWindow.h"

#include <QAbstractNativeEventFilter>
#include <QObject>
#include <QString>

#include <memory>

class QLocalServer;
class QSystemTrayIcon;

namespace lsc {

class SessionOrchestrator;
class TrayController;

class AppShell : public QObject, public QAbstractNativeEventFilter {
    Q_OBJECT
public:
    explicit AppShell(QObject* parent = nullptr);
    ~AppShell() override;

    // 返回 false 表示应退出（已有实例或初始化失败）。error 为空表示正常退出。
    bool initialize(QString* error);
    void showWindow();

protected:
    bool nativeEventFilter(const QByteArray& eventType, void* message, qintptr* result) override;

private:
    bool acquireSingleInstance();
    void installLogging();
    void installCrashHandler();
    void connectSignals();
    void loadSettings();
    void saveSettings();

    QString m_dataDir;
    QLocalServer* m_localServer = nullptr;
    std::unique_ptr<SessionOrchestrator> m_orchestrator;
    std::unique_ptr<DeviceRegistry> m_registry;
    std::unique_ptr<TrustStore> m_trust;
    std::unique_ptr<ConsentUiGate> m_consentGate;
    std::unique_ptr<MainWindow> m_window;
    std::unique_ptr<TrayController> m_tray;
    bool m_quitRequested = false;
};

}  // namespace lsc
