#include "AppShell.h"

#include "app/TrayController.h"
#include "capture/CaptureEngine.h"
#include "core/SessionOrchestrator.h"
#include "ui/Dialogs.h"
#include "ui/Theme.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dbghelp.h>

#include <QApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QLocalServer>
#include <QLocalSocket>
#include <QLoggingCategory>
#include <QMutex>
#include <QMutexLocker>
#include <QProcessEnvironment>
#include <QSettings>
#include <QStandardPaths>
#include <QSysInfo>
#include <QTimer>

#include <cstdio>

namespace lsc {
namespace {

QMutex g_logMutex;
QFile* g_logFile = nullptr;
QString g_logPath;
QString g_crashDir;

QString levelName(QtMsgType type) {
    switch (type) {
        case QtDebugMsg: return QStringLiteral("DEBUG");
        case QtInfoMsg: return QStringLiteral("INFO");
        case QtWarningMsg: return QStringLiteral("WARN");
        case QtCriticalMsg: return QStringLiteral("ERROR");
        case QtFatalMsg: return QStringLiteral("FATAL");
    }
    return QStringLiteral("LOG");
}

void rotateIfNeeded() {
    if (!g_logFile || !g_logFile->isOpen()) return;
    if (g_logFile->size() < 5 * 1024 * 1024) return;
    const QString path = g_logFile->fileName();
    g_logFile->close();
    const QString old = path + QStringLiteral(".1");
    QFile::remove(old);
    QFile::rename(path, old);
    g_logFile->setFileName(path);
    g_logFile->open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text);
}

void messageHandler(QtMsgType type, const QMessageLogContext& context, const QString& msg) {
    const QString line = QStringLiteral("%1 [%2] %3%4\n")
                             .arg(QDateTime::currentDateTime().toString(Qt::ISODateWithMs))
                             .arg(levelName(type))
                             .arg(msg)
                             .arg(context.file ? QStringLiteral(" (%1:%2)")
                                                     .arg(QString::fromUtf8(context.file))
                                                     .arg(context.line)
                                               : QString());
    {
        QMutexLocker lock(&g_logMutex);
        fwrite(line.toUtf8().constData(), 1, size_t(line.toUtf8().size()), stderr);
        if (g_logFile && g_logFile->isOpen()) {
            g_logFile->write(line.toUtf8());
            g_logFile->flush();
            rotateIfNeeded();
        }
    }
    if (type == QtFatalMsg) abort();
}

LONG WINAPI crashHandler(EXCEPTION_POINTERS* info) {
    if (g_crashDir.isEmpty()) return EXCEPTION_EXECUTE_HANDLER;
    QDir().mkpath(g_crashDir);
    const QString path = QDir(g_crashDir).filePath(
        QStringLiteral("crash-%1.dmp")
            .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss"))));
    HANDLE file = CreateFileW(reinterpret_cast<LPCWSTR>(path.utf16()), GENERIC_WRITE, 0, nullptr,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file != INVALID_HANDLE_VALUE) {
        MINIDUMP_EXCEPTION_INFORMATION infoEx{};
        infoEx.ThreadId = GetCurrentThreadId();
        infoEx.ExceptionPointers = info;
        infoEx.ClientPointers = FALSE;
        MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), file,
                          MiniDumpWithThreadInfo, &infoEx, nullptr, nullptr);
        CloseHandle(file);
    }
    return EXCEPTION_EXECUTE_HANDLER;
}

}  // namespace

AppShell::AppShell(QObject* parent) : QObject(parent) {}

AppShell::~AppShell() {
    saveSettings();
    if (m_orchestrator) m_orchestrator->shutdown();
    {
        QMutexLocker lock(&g_logMutex);
        if (g_logFile) {
            g_logFile->close();
            delete g_logFile;
            g_logFile = nullptr;
        }
    }
}

bool AppShell::acquireSingleInstance() {
    const QString name = QStringLiteral("LanScreen-WindowsClient-%1")
                             .arg(QProcessEnvironment::systemEnvironment().value(
                                 QStringLiteral("USERNAME"), QStringLiteral("user")));
    QLocalSocket probe;
    probe.connectToServer(name, QIODevice::WriteOnly);
    if (probe.waitForConnected(300)) {
        probe.write("show");
        probe.flush();
        probe.waitForBytesWritten(300);
        probe.disconnectFromServer();
        return false;
    }
    m_localServer = new QLocalServer(this);
    QLocalServer::removeServer(name);  // 清理残留
    if (!m_localServer->listen(name)) {
        qWarning() << "单实例服务器监听失败:" << m_localServer->errorString();
    }
    connect(m_localServer, &QLocalServer::newConnection, this, [this]() {
        while (m_localServer->hasPendingConnections()) {
            QLocalSocket* socket = m_localServer->nextPendingConnection();
            connect(socket, &QLocalSocket::readyRead, this, [this, socket]() {
                socket->readAll();
                showWindow();
            });
            connect(socket, &QLocalSocket::disconnected, socket, &QLocalSocket::deleteLater);
        }
    });
    return true;
}

void AppShell::installLogging() {
    QLoggingCategory::setFilterRules(QStringLiteral("lsc.*.debug=false"));
    g_logPath = QDir(m_dataDir).filePath(QStringLiteral("logs/lanscreen.log"));
    QDir().mkpath(QDir(m_dataDir).filePath(QStringLiteral("logs")));
    g_logFile = new QFile(g_logPath);
    g_logFile->open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text);
    qInstallMessageHandler(messageHandler);
    qInfo() << "==== LanScreen Windows 客户端启动 ====";
}

void AppShell::installCrashHandler() {
    g_crashDir = QDir(m_dataDir).filePath(QStringLiteral("crashes"));
    SetUnhandledExceptionFilter(crashHandler);
}

void AppShell::loadSettings() {
    QSettings s;
    Q_UNUSED(s)
}

void AppShell::saveSettings() {}

bool AppShell::initialize(QString* error) {
    const QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    m_dataDir = env.value(QStringLiteral("APPDATA"));
    if (m_dataDir.isEmpty()) {
        m_dataDir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    }
    m_dataDir = QDir(m_dataDir).filePath(QStringLiteral("LanScreen"));
    QDir().mkpath(m_dataDir);

    installLogging();
    installCrashHandler();

    // 主题：在 MainWindow::show() 之前应用（§2.6），避免启动闪烁。
    {
        QSettings themeSettings;
        const QString themeKey = themeSettings
                                     .value(QStringLiteral("ui/theme"), QStringLiteral("dark"))
                                     .toString();
        Theme::setMode(Theme::modeFromKey(themeKey));
        QApplication::setFont(Theme::font(TypeToken::Body));
    }

    if (!acquireSingleInstance()) {
        qInfo() << "已有实例在运行，已通知其显示窗口";
        return false;
    }
    qInfo() << "[init] 单实例就绪";

    QSettings settings;
    const QString aliasKey = QStringLiteral("alias");
    QString alias = settings.value(aliasKey).toString();
    if (alias.isEmpty() || alias == QLatin1String(".")) {
        const QByteArray unique = QSysInfo::machineUniqueId();
        const QString suffix = QString::fromLatin1(unique.left(3).toHex()).toUpper();
        alias = QStringLiteral("PC-%1").arg(suffix);
        settings.setValue(aliasKey, alias);
    }
    const bool discoverable = settings.value(QStringLiteral("discoverable"), true).toBool();

    m_registry = std::make_unique<DeviceRegistry>(this);
    QString registryError;
    if (!m_registry->load(QDir(m_dataDir).filePath(QStringLiteral("devices.json")),
                          &registryError)) {
        qWarning() << registryError;
    }

    m_trust = std::make_unique<TrustStore>();
    QString trustError;
    if (!m_trust->open(QDir(m_dataDir).filePath(QStringLiteral("secrets.dat")), &trustError)) {
        if (error) {
            *error = trustError + QStringLiteral(
                                      "\n请删除 %APPDATA%\\LanScreen\\secrets.dat 后重新配对。");
        }
        return false;
    }

    // 产品要求：配对不跨软件重启保留。每次启动清空客户端信息（设备表 + 全部 PSK），
    // 任何设备都需要重新走一次"人工确认 + 6 位码比对"。
    // 只清 PSK，保留本机身份密钥（server_id/identity），PC 指纹因此保持不变。
    {
        const QVector<DeviceRecord> stale = m_registry->devices();
        for (const DeviceRecord& d : stale) {
            m_registry->forget(d.id);
        }
        m_trust->clearAllPsks();
        if (!stale.isEmpty() && m_registry->save()) {
            qInfo().noquote() << QStringLiteral("启动清理：已清除 %1 个客户端配对记录（配对不跨重启）")
                                     .arg(stale.size());
        }
    }

    m_orchestrator = std::make_unique<SessionOrchestrator>(m_registry.get(), m_trust.get(), this);
    m_consentGate = std::make_unique<ConsentUiGate>(this);

    // 先初始化编排器（创建 LayoutModel/CaptureEngine 等），再创建主窗口：
    // MainWindow 构造时会读取 layout()/capture()，顺序不能反。
    QString initError;
    if (!m_orchestrator->init(QDir(m_dataDir).filePath(QStringLiteral("layout.json")), &initError)) {
        if (error) *error = initError;
        return false;
    }
    m_orchestrator->setConsentGate(m_consentGate.get());
    qInfo() << "[init] 编排器初始化完成";

    m_window = std::make_unique<MainWindow>(m_orchestrator.get(), m_registry.get());
    m_consentGate->setParentWidget(m_window.get());
    qInfo() << "[init] 主窗口已创建";

    QString networkError;
    if (!m_orchestrator->startNetwork(alias, discoverable, &networkError)) {
        // 端口冲突属于可恢复错误：提示用户，但保留 UI 与手动 IP 能力
        MessageDialog::present(
            m_window.get(), QStringLiteral("网络启动失败"),
            networkError + QStringLiteral(
                              "\n\n请检查端口占用：\n  netstat -ano | findstr 47820\n"
                              "（控制端口会尝试回退 47825-47830 并在发现通告中告知电视）"),
            Token::Warn);
        m_window->appendLog(QStringLiteral("网络启动失败：%1").arg(networkError));
    }

    m_window->setDiscoverableChecked(m_orchestrator->isDiscoverable());
    qInfo() << "[init] 网络阶段结束";

    m_tray = std::make_unique<TrayController>(m_orchestrator.get(), m_window.get(), this);
    connectSignals();
    qInfo() << "[init] 托盘与信号连接完成";

    qApp->installNativeEventFilter(this);

    const bool startMinimized =
        QCoreApplication::arguments().contains(QStringLiteral("--tray")) ||
        !m_tray->isAvailable() ||
        QSettings().value(QStringLiteral("ui/startMinimized"), false).toBool();
    if (!startMinimized) showWindow();

    // 启动后的一次性在线更新检查：延迟 5s，避开采集/网络初始化，不打断启动。
    // 失败静默；发现新版本时若窗口可见才弹确认框（窗口在托盘时只更新设置页状态）。
    QTimer::singleShot(5000, m_window.get(), [this]() {
        if (m_window) m_window->autoCheckForUpdates();
    });

    qInfo() << "初始化完成，数据目录" << m_dataDir << "别名" << alias;
    return true;
}

void AppShell::connectSignals() {
    connect(m_window.get(), &MainWindow::discoverableToggled, this, [this](bool on) {
        if (m_orchestrator) m_orchestrator->setDiscoverable(on);
        if (m_tray) m_tray->setDiscoverable(on);
    });
    connect(m_window.get(), &MainWindow::inputPauseToggled, this, [this](bool paused) {
        if (m_orchestrator) m_orchestrator->setInputPaused(paused);
        if (m_tray) m_tray->setInputPaused(paused);
    });
    if (m_tray) {
        connect(m_tray.get(), &TrayController::showWindowRequested, this, &AppShell::showWindow);
        connect(m_tray.get(), &TrayController::discoverableToggled, this, [this](bool on) {
            if (m_orchestrator) m_orchestrator->setDiscoverable(on);
            if (m_window) m_window->setDiscoverableChecked(on);
        });
        connect(m_tray.get(), &TrayController::inputPauseToggled, this, [this](bool paused) {
            if (m_orchestrator) m_orchestrator->setInputPaused(paused);
            if (m_window) m_window->setInputPausedChecked(paused);
        });
        connect(m_tray.get(), &TrayController::quitRequested, this, [this]() {
            m_quitRequested = true;
            saveSettings();
            if (m_orchestrator) m_orchestrator->shutdown();
            QCoreApplication::quit();
        });
    }
    if (m_orchestrator) {
        connect(m_orchestrator.get(), &SessionOrchestrator::inputIndicatorChanged, this,
                [this](bool active, const QString& device) {
                    if (m_tray) m_tray->setInputActive(active, device);
                });
        // 采集后端（DXGI/GDI）提示到托盘
        if (m_orchestrator->capture() && m_tray) {
            m_tray->setCaptureBackend(m_orchestrator->capture()->backendSummary());
            connect(m_orchestrator->capture(), &CaptureEngine::backendChanged, m_tray.get(),
                    [this](const QString&, const QString& summary) {
                        if (m_tray) m_tray->setCaptureBackend(summary);
                    });
        }
    }
}

void AppShell::showWindow() {
    if (!m_window) return;
    m_window->show();
    m_window->raise();
    m_window->activateWindow();
    m_window->refreshAll();
}

bool AppShell::nativeEventFilter(const QByteArray& eventType, void* message, qintptr* result) {
    Q_UNUSED(eventType)
    Q_UNUSED(result)
    MSG* msg = static_cast<MSG*>(message);
    if (!msg) return false;
    if (msg->message == WM_DISPLAYCHANGE || msg->message == WM_DPICHANGED) {
        if (m_orchestrator && m_orchestrator->capture()) {
            m_orchestrator->capture()->refreshTopology();
        }
        if (m_window) m_window->refreshAll();
    }
    return false;
}

}  // namespace lsc
