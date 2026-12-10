#include "TrayController.h"
#include "core/SessionOrchestrator.h"
#include "ui/PlatformSettings.h"
#include "ui/Theme.h"

#include <QAction>
#include <QApplication>
#include <QCoreApplication>
#include <QDir>
#include <QMenu>
#include <QPainter>
#include <QPixmap>
#include <QSignalBlocker>
#include <QSystemTrayIcon>
#include <QWidget>

namespace lsc {
namespace {

QIcon buildIcon(bool active) {
    const int size = 32;
    QPixmap pm(size, size);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);
    p.setBrush(Theme::color(active ? Token::Ok : Token::Accent));
    p.drawRoundedRect(QRectF(2, 2, 28, 28), 7, 7);
    p.setPen(Theme::onAccent());
    QFont font = Theme::font(TypeToken::Body, 700);
    font.setPointSizeF(11.0);
    p.setFont(font);
    p.drawText(pm.rect(), Qt::AlignCenter, QStringLiteral("LS"));
    p.end();
    return QIcon(pm);
}
}  // namespace

TrayController::TrayController(SessionOrchestrator* orchestrator, QWidget* window, QObject* parent)
    : QObject(parent), m_orchestrator(orchestrator), m_window(window) {
    m_tray = new QSystemTrayIcon(buildIcon(false), this);
    buildMenu();
    updateTooltip();
    connect(m_tray, &QSystemTrayIcon::activated, this, [this](QSystemTrayIcon::ActivationReason reason) {
        if (reason == QSystemTrayIcon::Trigger || reason == QSystemTrayIcon::DoubleClick) {
            emit showWindowRequested();
        }
    });
    m_tray->show();
}

TrayController::~TrayController() {
    if (m_tray) m_tray->hide();
}

void TrayController::buildMenu() {
    auto* menu = new QMenu();
    // 菜单无 parent，不在 Theme::apply 的根节点覆盖范围内；显式套用主题样式表，
    // 否则勾选/悬停态完全由系统原生绘制，与主题色脱节（审计缺口 1）。
    menu->setStyleSheet(Theme::qss());
    // 主题切换时同步刷新菜单样式（Theme::refresh 只重刷已 apply 的根节点）。
    QObject::connect(ThemeSignals::instance(), &ThemeSignals::changed, menu,
                     [menu]() { menu->setStyleSheet(Theme::qss()); });

    m_status = menu->addAction(QStringLiteral("状态：未连接"));
    m_status->setEnabled(false);

    m_captureStatus = menu->addAction(m_captureSummary);
    m_captureStatus->setEnabled(false);

    menu->addSeparator();
    m_discover = menu->addAction(QStringLiteral("允许被发现"));
    m_discover->setCheckable(true);
    m_discover->setChecked(true);
    connect(m_discover, &QAction::toggled, this, [this](bool on) {
        if (m_orchestrator) m_orchestrator->setDiscoverable(on);
        emit discoverableToggled(on);
    });

    m_pause = menu->addAction(QStringLiteral("暂停接受输入"));
    m_pause->setCheckable(true);
    connect(m_pause, &QAction::toggled, this, [this](bool paused) {
        if (m_orchestrator) m_orchestrator->setInputPaused(paused);
        emit inputPauseToggled(paused);
    });

    m_autoStart = menu->addAction(QStringLiteral("开机自启"));
    m_autoStart->setCheckable(true);
    m_autoStart->setChecked(platform::autoStartEnabled());
    connect(m_autoStart, &QAction::toggled, this,
            [](bool on) { platform::setAutoStart(on); });

    menu->addSeparator();
    m_show = menu->addAction(QStringLiteral("显示主窗口"));
    connect(m_show, &QAction::triggered, this, [this]() { emit showWindowRequested(); });

    m_quit = menu->addAction(QStringLiteral("退出"));
    connect(m_quit, &QAction::triggered, this, [this]() { emit quitRequested(); });

    m_tray->setContextMenu(menu);
}

bool TrayController::isAvailable() const {
    return QSystemTrayIcon::isSystemTrayAvailable() && m_tray;
}

void TrayController::show() { if (m_tray) m_tray->show(); }

void TrayController::setDiscoverable(bool on) {
    if (!m_discover) return;
    QSignalBlocker blocker(m_discover);
    m_discover->setChecked(on);
}

void TrayController::setInputPaused(bool paused) {
    if (!m_pause) return;
    QSignalBlocker blocker(m_pause);
    m_pause->setChecked(paused);
}

void TrayController::setInputActive(bool active, const QString& deviceName) {
    m_inputActive = active;
    m_inputDeviceName = deviceName;
    if (!m_tray) return;
    m_tray->setIcon(buildIcon(active));
    if (m_status) {
        m_status->setText(active ? QStringLiteral("正在接受来自 %1 的输入").arg(deviceName)
                                 : QStringLiteral("状态：空闲"));
    }
    updateTooltip();
}

void TrayController::setCaptureBackend(const QString& summary) {
    m_captureSummary = summary;
    if (m_captureStatus) m_captureStatus->setText(summary);
    updateTooltip();
}

void TrayController::updateTooltip() {
    if (!m_tray) return;
    QString text = m_inputActive
                       ? QStringLiteral("LanScreen — 正在接受来自 %1 的输入").arg(m_inputDeviceName)
                       : QStringLiteral("LanScreen — 局域网副屏");
    if (!m_captureSummary.isEmpty()) text += QStringLiteral("｜") + m_captureSummary;
    m_tray->setToolTip(text);
}

}  // namespace lsc
