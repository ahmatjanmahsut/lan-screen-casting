#include "MainWindow.h"

#include "CardList.h"
#include "Dialogs.h"
#include "Fingerprint.h"
#include "Icons.h"
#include "PlatformSettings.h"
#include "Theme.h"
#include "Widgets.h"

#include "capture/CaptureEngine.h"
#include "core/DeviceRegistry.h"
#include "core/LayoutModel.h"
#include "core/SessionOrchestrator.h"
#include "net/ControlServer.h"
#include "net/DiscoveryResponder.h"
#include "protocol/Protocol.h"
#include "update/UpdateChecker.h"
#include "update/UpdateDownloader.h"

#include <QAbstractButton>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QCoreApplication>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialog>
#include <QDir>
#include <QEnterEvent>
#include <QFileInfo>
#include <QFontMetrics>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QListWidgetItem>
#include <QPaintEvent>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSettings>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QStringList>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>

namespace lsc {
namespace {

void watchTheme(QWidget* widget) {
    QObject::connect(ThemeSignals::instance(), &ThemeSignals::changed, widget,
                     [widget]() { widget->update(); });
}

QPushButton* makeButton(const QString& text, const char* objectName, QWidget* parent = nullptr) {
    auto* button = new QPushButton(text, parent);
    button->setObjectName(QString::fromLatin1(objectName));
    button->setFont(Theme::font(TypeToken::Button, 600));
    button->setMinimumHeight(Theme::Metrics::ButtonHeight);
    button->setCursor(Qt::PointingHandCursor);
    return button;
}

QString sourceStateText(SourceState state) {
    switch (state) {
        case SourceState::Starting: return QStringLiteral("启动中");
        case SourceState::Active: return QStringLiteral("运行中");
        case SourceState::Suspended: return QStringLiteral("挂起");
        case SourceState::Fallback: return QStringLiteral("降级");
        case SourceState::Lost: return QStringLiteral("丢失");
    }
    return QStringLiteral("未知");
}

Token sourceStateToken(SourceState state) {
    switch (state) {
        case SourceState::Starting: return Token::AccentText;
        case SourceState::Active: return Token::Ok;
        case SourceState::Suspended: return Token::Warn;
        case SourceState::Fallback: return Token::Warn;
        case SourceState::Lost: return Token::Error;
    }
    return Token::TextSecondary;
}

int resolutionIndex(const StreamConfig& config) {
    if (config.width >= 1920) return 0;
    if (config.width >= 1280) return 1;
    return 2;
}

int fpsIndex(quint8 fps) { return fps >= 60 ? 0 : 1; }

QScrollArea* makeScrollArea(QWidget* content, QWidget* parent) {
    auto* scroll = new QScrollArea(parent);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setWidget(content);
    if (scroll->viewport()) scroll->viewport()->setAutoFillBackground(false);
    return scroll;
}

}  // namespace

// ---------------------------------------------------------------- 侧边栏
class NavButton : public QAbstractButton {
public:
    NavButton(const QString& icon, const QString& text, QWidget* parent)
        : QAbstractButton(parent), m_icon(icon), m_text(text) {
        setFixedHeight(Theme::Metrics::RailItemHeight);
        setCursor(Qt::PointingHandCursor);
        setFocusPolicy(Qt::StrongFocus);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        setToolTip(text);
        watchTheme(this);
    }

    void setSelected(bool selected) {
        if (m_selected == selected) return;
        m_selected = selected;
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        const QRectF box = QRectF(rect()).adjusted(0, 0, 0, 0);
        if (m_selected || m_hover) {
            p.setPen(Qt::NoPen);
            p.setBrush(m_selected ? Theme::color(Token::BgElevated2)
                                  : Theme::withAlpha(Token::BgElevated2, 0.6));
            p.drawRoundedRect(box.adjusted(0, 1, 0, -1), Theme::Metrics::RadiusInput,
                              Theme::Metrics::RadiusInput);
        }
        if (m_selected) {
            p.setPen(Qt::NoPen);
            p.setBrush(Theme::color(Token::Accent));
            p.drawRoundedRect(QRectF(0, (height() - Theme::Metrics::RailAccentHeight) / 2.0,
                                     Theme::Metrics::RailAccentWidth,
                                     Theme::Metrics::RailAccentHeight),
                              1.5, 1.5);
        }

        const int iconSize = Theme::Metrics::IconSizeSmall;
        Icon::paint(p, m_icon,
                    QRectF(Theme::Metrics::RailIconInset, (height() - iconSize) / 2.0, iconSize,
                           iconSize),
                    Theme::color(m_selected ? Token::AccentText : Token::TextSecondary));

        QFont textFont = Theme::font(TypeToken::Body, m_selected ? 600 : 400);
        textFont.setPointSizeF(Theme::Metrics::RailLabelPt);
        p.setFont(textFont);
        p.setPen(Theme::color(m_selected ? Token::TextPrimary : Token::TextSecondary));
        p.drawText(QRectF(Theme::Metrics::RailLabelInset, 0,
                          width() - Theme::Metrics::RailLabelInset - 8, height()),
                   Qt::AlignVCenter | Qt::AlignLeft, m_text);

        if (hasFocus()) {
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(Theme::color(Token::FocusRing), 2));
            p.drawRoundedRect(box.adjusted(1, 1, -1, -1), Theme::Metrics::RadiusInput,
                              Theme::Metrics::RadiusInput);
        }
    }

    void enterEvent(QEnterEvent* event) override {
        m_hover = true;
        update();
        QAbstractButton::enterEvent(event);
    }

    void leaveEvent(QEvent* event) override {
        m_hover = false;
        update();
        QAbstractButton::leaveEvent(event);
    }

private:
    QString m_icon;
    QString m_text;
    bool m_selected = false;
    bool m_hover = false;
};

class NavRail : public QWidget {
public:
    explicit NavRail(QWidget* parent = nullptr) : QWidget(parent) {
        setFixedWidth(Theme::Metrics::RailWidth);
        m_layout = new QVBoxLayout(this);
        m_layout->setContentsMargins(8, 12, 8, 12);
        m_layout->setSpacing(Theme::Metrics::RailItemSpacing);
        m_layout->addStretch(1);
        watchTheme(this);
    }

    void addItem(const QString& icon, const QString& text) {
        auto* button = new NavButton(icon, text, this);
        const int index = m_buttons.size();
        m_buttons.append(button);
        m_layout->insertWidget(m_layout->count() - 1, button);
        QObject::connect(button, &QAbstractButton::clicked, this, [this, index]() {
            setCurrent(index);
            if (onSelected) onSelected(index);
        });
    }

    void setCurrent(int index) {
        if (index < 0 || index >= m_buttons.size()) return;
        m_current = index;
        for (int i = 0; i < m_buttons.size(); ++i) {
            m_buttons.at(i)->setSelected(i == index);
        }
    }

    std::function<void(int)> onSelected;

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.fillRect(rect(), Theme::color(Token::BgElevated));
        p.setPen(QPen(Theme::color(Token::Separator), 1));
        p.drawLine(width() - 1, 0, width() - 1, height());
    }

private:
    QVBoxLayout* m_layout = nullptr;
    QVector<NavButton*> m_buttons;
    int m_current = -1;
};

// ---------------------------------------------------------------- 构造
MainWindow::MainWindow(SessionOrchestrator* orchestrator, DeviceRegistry* registry,
                       QWidget* parent)
    : WindowChrome(parent), m_orchestrator(orchestrator), m_registry(registry) {
    setWindowTitle(QStringLiteral("LanScreen — Windows 串流服务端"));
    resize(1120, 760);

    auto* root = new QWidget;
    auto* rootLayout = new QHBoxLayout(root);
    rootLayout->setContentsMargins(0, 0, 0, 0);
    rootLayout->setSpacing(0);

    m_rail = new NavRail(root);
    m_rail->addItem(QStringLiteral("nav_devices"), QStringLiteral("设备"));
    m_rail->addItem(QStringLiteral("layout"), QStringLiteral("布局"));
    m_rail->addItem(QStringLiteral("quality"), QStringLiteral("画质"));
    m_rail->addItem(QStringLiteral("diagnostics"), QStringLiteral("诊断"));
    m_rail->addItem(QStringLiteral("nav_settings"), QStringLiteral("设置"));
    rootLayout->addWidget(m_rail);

    auto* right = new QWidget(root);
    auto* rightLayout = new QVBoxLayout(right);
    rightLayout->setContentsMargins(0, 0, 0, 0);
    rightLayout->setSpacing(0);
    rightLayout->addWidget(buildToolbar(right));

    m_stack = new QStackedWidget(right);
    m_stack->addWidget(buildDevicesPage());
    m_stack->addWidget(buildLayoutPage());
    m_stack->addWidget(buildQualityPage());
    m_stack->addWidget(buildDiagnosticsPage());
    m_stack->addWidget(buildSettingsPage());
    rightLayout->addWidget(m_stack, 1);
    rootLayout->addWidget(right, 1);

    m_rail->onSelected = [this](int index) { m_stack->setCurrentIndex(index); };
    m_rail->setCurrent(0);
    m_stack->setCurrentIndex(0);

    setContentWidget(root);
    Theme::apply(this);
    refreshAll();

    if (m_orchestrator) {
        connect(m_orchestrator, &SessionOrchestrator::devicesChanged, this, [this]() {
            refreshDevices();
            refreshSettingsState();
        });
        connect(m_orchestrator, &SessionOrchestrator::logMessage, this, &MainWindow::appendLog);
        connect(m_orchestrator, &SessionOrchestrator::capacityChanged, this,
                [this](const EncoderCapacity&) { refreshDiagnostics(); });
        connect(m_orchestrator, &SessionOrchestrator::sessionStateChanged, this,
                [this](quint32, SessionState, const QString& detail) {
                    refreshDiagnostics();
                    if (!detail.isEmpty()) setStatusText(detail);
                });
        connect(m_orchestrator, &SessionOrchestrator::sourceStateChanged, this,
                [this](const QString&, SourceState, const QString&) { refreshTargets(); });
        connect(m_orchestrator, &SessionOrchestrator::displayModeChanged, this,
                [this](const QString& deviceId, bool extend, bool ok, const QString& detail) {
                    Q_UNUSED(deviceId);
                    m_switchingMode = false;
                    updateDeviceActions();
                    refreshDisplayMode();
                    if (ok) {
                        m_modeHint->setText(
                            extend ? QStringLiteral("已切换到扩展模式：副屏现在是第二显示器，"
                                                    "可把窗口拖到副屏。")
                                   : QStringLiteral("已切换到复制模式：主屏画面正在镜像到副屏。"));
                        setStatusText(extend ? QStringLiteral("已切换到扩展模式")
                                             : QStringLiteral("已切换到复制模式"));
                    } else {
                        m_modeHint->setText(
                            QStringLiteral("切换失败：%1，已保持原模式。").arg(detail));
                        MessageDialog::present(
                            this, QStringLiteral("显示模式切换失败"),
                            QStringLiteral("%1\n\n已保持原显示模式，电视端串流不受影响。")
                                .arg(detail),
                            Token::Warn);
                    }
                });
        if (m_orchestrator->capture()) {
            connect(m_orchestrator->capture(), &CaptureEngine::backendChanged, this,
                    [this](const QString&, const QString&) { updateCaptureBackend(); });
        }
    }
    if (m_registry) {
        connect(m_registry, &DeviceRegistry::changed, this, [this]() {
            refreshDevices();
            refreshSettingsState();
        });
    }
}

// ---------------------------------------------------------------- 工具栏（C20）
QWidget* MainWindow::buildToolbar(QWidget* parent) {
    auto* bar = new QWidget(parent);
    bar->setObjectName(QStringLiteral("Toolbar"));
    bar->setAttribute(Qt::WA_StyledBackground, true);
    bar->setFixedHeight(Theme::Metrics::ToolbarHeight);

    auto* layout = new QHBoxLayout(bar);
    layout->setContentsMargins(24, 0, 24, 0);
    layout->setSpacing(Theme::space(4));

    m_discoverable = new QCheckBox(QStringLiteral("允许被发现"), bar);
    m_discoverable->setFont(Theme::font(TypeToken::Body));
    m_discoverable->setChecked(true);
    layout->addWidget(m_discoverable);

    m_pauseInput = new QCheckBox(QStringLiteral("暂停接受输入"), bar);
    m_pauseInput->setFont(Theme::font(TypeToken::Body));
    layout->addWidget(m_pauseInput);
    layout->addStretch(1);

    // 采集后端标识（DXGI / GDI），RDP 会话回退 GDI 时用户可一眼看到
    m_backendLabel = new QLabel(QStringLiteral("采集：—"), bar);
    m_backendLabel->setObjectName(QStringLiteral("Caption"));
    m_backendLabel->setFont(Theme::font(TypeToken::Caption));
    layout->addWidget(m_backendLabel, 0);

    m_statusText = new QLabel(QStringLiteral("就绪"), bar);
    m_statusText->setObjectName(QStringLiteral("Caption"));
    m_statusText->setFont(Theme::font(TypeToken::Caption));
    m_statusText->setMaximumWidth(Theme::Metrics::StatusTextMaxWidth);
    layout->addWidget(m_statusText, 0);

    connect(m_discoverable, &QCheckBox::toggled, this, [this](bool on) {
        if (m_discoverSwitch) {
            QSignalBlocker blocker(m_discoverSwitch);
            m_discoverSwitch->setChecked(on);
        }
        emit discoverableToggled(on);
    });
    connect(m_pauseInput, &QCheckBox::toggled, this, [this](bool paused) {
        if (m_pauseSwitch) {
            QSignalBlocker blocker(m_pauseSwitch);
            m_pauseSwitch->setChecked(paused);
        }
        emit inputPauseToggled(paused);
    });
    return bar;
}

// ---------------------------------------------------------------- 页面骨架（C01/C02）
QWidget* MainWindow::buildPage(const QString& title, const QString& subtitle, QWidget* body,
                               QWidget* actions) {
    auto* page = new PageWidget;
    auto* outer = new QHBoxLayout(page);
    outer->setContentsMargins(Theme::Metrics::PageMarginH, Theme::Metrics::PageMarginV,
                              Theme::Metrics::PageMarginH, Theme::Metrics::PageMarginV);
    outer->setSpacing(0);
    outer->addStretch(1);

    // 内容列最大 720dp 居中（§8：最大化时卡片不再无限拉伸）。
    auto* column = new QWidget(page);
    column->setMaximumWidth(Theme::Metrics::ContentMaxWidth);
    column->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    auto* layout = new QVBoxLayout(column);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    auto* header = new QWidget(column);
    auto* headerLayout = new QHBoxLayout(header);
    headerLayout->setContentsMargins(0, 0, 0, 0);
    headerLayout->setSpacing(Theme::space(4));

    auto* titles = new QVBoxLayout();
    titles->setContentsMargins(0, 0, 0, 0);
    titles->setSpacing(Theme::space(2));
    titles->addWidget(makeLabel(title, QStringLiteral("PageTitle"), TypeToken::PageTitle, 600));
    titles->addWidget(makeLabel(subtitle, QStringLiteral("PageSubtitle"), TypeToken::Caption));
    headerLayout->addLayout(titles, 1);
    if (actions) headerLayout->addWidget(actions, 0, Qt::AlignVCenter);

    layout->addWidget(header);
    layout->addSpacing(Theme::Metrics::ContentTop);
    layout->addWidget(body, 1);

    outer->addWidget(column, 100);
    outer->addStretch(1);
    return page;
}

// ---------------------------------------------------------------- W1 设备
QWidget* MainWindow::buildDevicesPage() {
    auto* body = new QWidget;
    auto* layout = new QVBoxLayout(body);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(Theme::space(3));

    m_deviceStack = new QStackedWidget(body);
    m_deviceList = new QListWidget(m_deviceStack);
    m_deviceList->setObjectName(QStringLiteral("CardList"));
    m_deviceList->setSelectionMode(QAbstractItemView::SingleSelection);
    m_deviceList->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_deviceList->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_deviceList->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    m_deviceList->setFrameShape(QFrame::NoFrame);
    m_deviceList->setUniformItemSizes(true);
    m_deviceList->setMouseTracking(true);
    m_deviceList->setItemDelegate(
        m_deviceDelegate = new CardListDelegate(CardListMode::Device, m_deviceList));

    m_deviceEmpty = new EmptyState(
        QStringLiteral("还没有已配对的电视"),
        QStringLiteral("在电视端选择这台电脑发起连接，确认配对后会出现在这里。"),
        QStringLiteral("刷新设备"), m_deviceStack);
    m_deviceEmpty->onAction = [this]() { refreshDevices(); };

    m_deviceStack->addWidget(m_deviceList);
    m_deviceStack->addWidget(m_deviceEmpty);
    layout->addWidget(m_deviceStack, 1);

    auto* actions = new QHBoxLayout();
    actions->setContentsMargins(0, 0, 0, 0);
    actions->setSpacing(Theme::Metrics::InlineGap);
    m_trustBtn = makeButton(QStringLiteral("信任"), "Secondary", body);
    m_blockBtn = makeButton(QStringLiteral("阻止"), "Secondary", body);
    m_autoAllowBtn = makeButton(QStringLiteral("切换“始终允许”"), "Secondary", body);
    m_forgetBtn = makeButton(QStringLiteral("移除并忘记"), "Danger", body);
    actions->addWidget(m_trustBtn);
    actions->addWidget(m_blockBtn);
    actions->addWidget(m_autoAllowBtn);
    actions->addStretch(1);
    actions->addWidget(m_forgetBtn);
    layout->addLayout(actions);

    // 显示模式行（C09 分段控件）：选中已匹配设备后可选择「复制」或「扩展」。
    // 复制 = 主屏画面完整同步镜像到副屏；扩展 = 副屏作为第二显示器，
    // 有独立显示区域，可拖放窗口。
    auto* modeRow = new QWidget(body);
    auto* modeLayout = new QHBoxLayout(modeRow);
    modeLayout->setContentsMargins(0, 0, 0, 0);
    modeLayout->setSpacing(Theme::Metrics::InlineGap);
    auto* modeTitle = makeLabel(QStringLiteral("显示模式"), QStringLiteral("SectionTitle"),
                                TypeToken::Body, 600, modeRow);
    modeLayout->addWidget(modeTitle);
    modeLayout->addStretch(1);
    m_modeSeg = new SegmentedControl({QStringLiteral("复制"), QStringLiteral("扩展")}, modeRow);
    modeLayout->addWidget(m_modeSeg);
    layout->addWidget(modeRow);

    m_modeHint = makeLabel(QStringLiteral("选中设备后选择：复制将主屏画面镜像到副屏；"
                                         "扩展把副屏作为第二显示器（需虚拟显示驱动）。"),
                           QStringLiteral("Muted"), TypeToken::Caption, 400, body);
    m_modeHint->setWordWrap(true);
    layout->addWidget(m_modeHint);

    m_modeSeg->onChanged = [this](int index) { applyDisplayMode(index); };

    connect(m_deviceList, &QListWidget::itemSelectionChanged, this,
            &MainWindow::updateDeviceActions);

    auto* refresh = makeButton(QStringLiteral("刷新"), "Secondary");
    connect(refresh, &QPushButton::clicked, this, &MainWindow::refreshDevices);

    connect(m_trustBtn, &QPushButton::clicked, this, [this]() {
        const QString id = selectedDeviceId();
        if (id.isEmpty() || !m_registry) return;
        m_registry->setTrusted(id, true);
        refreshDevices();
    });
    connect(m_blockBtn, &QPushButton::clicked, this, [this]() {
        const QString id = selectedDeviceId();
        if (id.isEmpty() || !m_registry) return;
        m_registry->setBlocked(id, true);
        refreshDevices();
    });
    connect(m_autoAllowBtn, &QPushButton::clicked, this, [this]() {
        const QString id = selectedDeviceId();
        if (id.isEmpty() || !m_registry) return;
        if (const DeviceRecord* record = m_registry->find(id)) {
            m_registry->setAutoAllow(id, !record->autoAllow);
        }
        refreshDevices();
    });
    connect(m_forgetBtn, &QPushButton::clicked, this, [this]() {
        const QString id = selectedDeviceId();
        if (id.isEmpty() || !m_orchestrator) return;
        QString name = id;
        if (m_registry) {
            if (const DeviceRecord* record = m_registry->find(id); record && !record->name.isEmpty()) {
                name = record->name;
            }
        }
        DangerConfirmDialog dialog(
            this, QStringLiteral("移除并忘记？"),
            QStringLiteral("「%1」将被移除；下次连接需要重新配对。").arg(name),
            QStringLiteral("移除并忘记"));
        if (dialog.exec() == QDialog::Accepted) {
            m_orchestrator->forgetDevice(id);
            refreshDevices();
            refreshSettingsState();
        }
    });

    return buildPage(QStringLiteral("设备"), QStringLiteral("已配对与最近连接的电视"), body,
                     refresh);
}

// ---------------------------------------------------------------- W2 布局
QWidget* MainWindow::buildLayoutPage() {
    auto* body = new QWidget;
    auto* layout = new QVBoxLayout(body);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(Theme::space(3));

    m_targetStack = new QStackedWidget(body);
    m_targetList = new QListWidget(m_targetStack);
    m_targetList->setObjectName(QStringLiteral("CardList"));
    m_targetList->setSelectionMode(QAbstractItemView::SingleSelection);
    m_targetList->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_targetList->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_targetList->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    m_targetList->setFrameShape(QFrame::NoFrame);
    m_targetList->setUniformItemSizes(true);
    m_targetList->setMouseTracking(true);
    m_targetList->setItemDelegate(
        m_targetDelegate = new CardListDelegate(CardListMode::Target, m_targetList));

    m_targetEmpty = new EmptyState(
        QStringLiteral("还没有屏幕目标"),
        QStringLiteral("为电视创建一路画面：选择主屏镜像，设置布局与画质。"),
        QStringLiteral("新增主屏镜像目标"), m_targetStack);
    m_targetEmpty->onAction = [this]() { addMirrorTarget(); };

    m_targetStack->addWidget(m_targetList);
    m_targetStack->addWidget(m_targetEmpty);
    layout->addWidget(m_targetStack, 1);

    auto* actions = new QHBoxLayout();
    actions->setContentsMargins(0, 0, 0, 0);
    actions->setSpacing(Theme::Metrics::InlineGap);
    auto* add = makeButton(QStringLiteral("新增主屏镜像目标"), "Primary", body);
    m_rotateBtn = makeButton(QStringLiteral("旋转 +90°"), "Secondary", body);
    m_deleteTargetBtn = makeButton(QStringLiteral("删除目标"), "Danger", body);
    actions->addWidget(add);
    actions->addWidget(m_rotateBtn);
    actions->addStretch(1);
    actions->addWidget(m_deleteTargetBtn);
    layout->addLayout(actions);

    connect(add, &QPushButton::clicked, this, &MainWindow::addMirrorTarget);
    connect(m_rotateBtn, &QPushButton::clicked, this, &MainWindow::rotateSelectedTarget);
    connect(m_deleteTargetBtn, &QPushButton::clicked, this, &MainWindow::deleteSelectedTarget);
    connect(m_targetList, &QListWidget::itemSelectionChanged, this, [this]() {
        const bool has = !selectedTargetId().isEmpty();
        if (m_rotateBtn) m_rotateBtn->setEnabled(has);
        if (m_deleteTargetBtn) m_deleteTargetBtn->setEnabled(has);
        refreshQualityFromSelection();
    });

    auto* refresh = makeButton(QStringLiteral("刷新"), "Secondary");
    connect(refresh, &QPushButton::clicked, this, &MainWindow::refreshTargets);

    return buildPage(QStringLiteral("布局"), QStringLiteral("为每台电视定义画面区域与旋转"), body,
                     refresh);
}

// ---------------------------------------------------------------- W3 画质
QWidget* MainWindow::buildQualityPage() {
    auto* content = new QWidget;
    auto* layout = new QVBoxLayout(content);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(Theme::Metrics::CardGap);

    auto* scopeRow = new QWidget(content);
    auto* scopeLayout = new QHBoxLayout(scopeRow);
    scopeLayout->setContentsMargins(0, 0, 0, 0);
    scopeLayout->setSpacing(Theme::Metrics::InlineGap);
    scopeLayout->addWidget(makeLabel(QStringLiteral("作用范围"),
                                     QStringLiteral("SectionTitle"), TypeToken::Body, 600,
                                     scopeRow));
    scopeLayout->addStretch(1);
    m_scopeSeg = new SegmentedControl(
        {QStringLiteral("选中目标"), QStringLiteral("新会话默认")}, scopeRow);
    scopeLayout->addWidget(m_scopeSeg);
    layout->addWidget(scopeRow);

    auto addCard = [this, content, layout](const QString& title, const QString& description,
                                           QWidget* control) {
        auto* card = makeCard(content);
        auto* cardLayout = static_cast<QVBoxLayout*>(card->layout());
        cardLayout->addWidget(
            makeLabel(title, QStringLiteral("SectionTitle"), TypeToken::Section, 600, card));
        auto* desc = makeLabel(description, QStringLiteral("Caption"), TypeToken::Caption, 400,
                               card);
        desc->setWordWrap(true);
        cardLayout->addWidget(desc);
        cardLayout->addWidget(control, 0, Qt::AlignLeft);
        layout->addWidget(card);
    };

    m_codecSeg = new SegmentedControl(
        {QStringLiteral("自动"), QStringLiteral("H.264"), QStringLiteral("H.265")}, content);
    addCard(QStringLiteral("编码格式"),
            QStringLiteral("自动由服务端在 H.264 / H.265 之间选择（受硬件编码能力约束）。"),
            m_codecSeg);

    m_resolutionSeg = new SegmentedControl(
        {QStringLiteral("1080p"), QStringLiteral("720p"), QStringLiteral("540p")}, content);
    addCard(QStringLiteral("分辨率"), QStringLiteral("流画面的输出分辨率。"), m_resolutionSeg);

    m_fpsSeg = new SegmentedControl({QStringLiteral("60 fps"), QStringLiteral("30 fps")},
                                    content);
    addCard(QStringLiteral("帧率"), QStringLiteral("高帧率更流畅，占用更多带宽。"), m_fpsSeg);

    m_bitrateStepper = new Stepper(2, 20, 1, 16, content);
    addCard(QStringLiteral("码率（Mbps）"), QStringLiteral("范围 2–20，步长 1。"),
            m_bitrateStepper);

    m_qualityHint = makeLabel(
        QStringLiteral("「选中目标」立即写入该目标的配置；「新会话默认」用于之后新增的目标。"),
        QStringLiteral("Muted"), TypeToken::Caption, 400, content);
    m_qualityHint->setWordWrap(true);
    layout->addWidget(m_qualityHint);
    layout->addStretch(1);

    auto* apply = makeButton(QStringLiteral("应用到选中目标"), "Primary");
    connect(apply, &QPushButton::clicked, this, &MainWindow::applyQuality);

    return buildPage(QStringLiteral("画质"), QStringLiteral("编码、分辨率、帧率与码率"), 
                     makeScrollArea(content, nullptr), apply);
}

// ---------------------------------------------------------------- W4 诊断
QWidget* MainWindow::buildDiagnosticsPage() {
    auto* body = new QWidget;
    auto* layout = new QVBoxLayout(body);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(Theme::Metrics::CardGap);

    auto* diagCard = makeCard(body);
    auto* diagLayout = static_cast<QVBoxLayout*>(diagCard->layout());
    diagLayout->addWidget(
        makeLabel(QStringLiteral("诊断信息"), QStringLiteral("SectionTitle"), TypeToken::Section,
                  600, diagCard));
    m_diagnostics = new QPlainTextEdit(diagCard);
    m_diagnostics->setObjectName(QStringLiteral("Mono"));
    m_diagnostics->setReadOnly(true);
    m_diagnostics->setFont(Theme::monoFont(TypeToken::Body));
    m_diagnostics->setMinimumHeight(Theme::Metrics::DiagnosticsTextMinHeight);
    diagLayout->addWidget(m_diagnostics, 1);

    auto* logCard = makeCard(body);
    auto* logLayout = static_cast<QVBoxLayout*>(logCard->layout());
    logLayout->addWidget(
        makeLabel(QStringLiteral("运行日志"), QStringLiteral("SectionTitle"), TypeToken::Section,
                  600, logCard));
    m_log = new QPlainTextEdit(logCard);
    m_log->setObjectName(QStringLiteral("Mono"));
    m_log->setReadOnly(true);
    m_log->setMaximumBlockCount(2000);
    m_log->setFont(Theme::monoFont(TypeToken::Body));
    m_log->setMinimumHeight(Theme::Metrics::LogTextMinHeight);
    logLayout->addWidget(m_log, 1);

    layout->addWidget(diagCard, 3);
    layout->addWidget(logCard, 2);

    auto* actions = new QWidget;
    auto* actionLayout = new QHBoxLayout(actions);
    actionLayout->setContentsMargins(0, 0, 0, 0);
    actionLayout->setSpacing(Theme::Metrics::InlineGap);
    auto* refresh = makeButton(QStringLiteral("刷新"), "Secondary", actions);
    auto* copy = makeButton(QStringLiteral("复制电脑指纹"), "Primary", actions);
    actionLayout->addWidget(refresh);
    actionLayout->addWidget(copy);
    connect(refresh, &QPushButton::clicked, this, &MainWindow::refreshDiagnostics);
    connect(copy, &QPushButton::clicked, this, &MainWindow::copyPcFingerprint);

    return buildPage(QStringLiteral("诊断"), QStringLiteral("运行状态、电脑指纹与日志"), body,
                     actions);
}

// ---------------------------------------------------------------- W5 设置
QWidget* MainWindow::buildSettingsGroup(const QString& title, const QVector<QWidget*>& rows,
                                        QWidget* parent) {
    auto* group = new QWidget(parent);
    auto* layout = new QVBoxLayout(group);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(Theme::space(2));
    layout->addWidget(
        makeLabel(title, QStringLiteral("Caption"), TypeToken::Caption, 600, group));

    auto* card = new QFrame(group);
    card->setObjectName(QStringLiteral("Card"));
    auto* cardLayout = new QVBoxLayout(card);
    cardLayout->setContentsMargins(0, 4, 0, 4);
    cardLayout->setSpacing(0);
    for (int i = 0; i < rows.size(); ++i) {
        if (i > 0) cardLayout->addWidget(makeDivider(card));
        cardLayout->addWidget(rows.at(i));
    }
    layout->addWidget(card);
    return group;
}

QWidget* MainWindow::buildSettingsPage() {
    auto* content = new QWidget;
    auto* layout = new QVBoxLayout(content);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(Theme::Metrics::SectionGap);

    // 通用
    m_themeSeg = new SegmentedControl(
        {QStringLiteral("深色"), QStringLiteral("浅色"), QStringLiteral("跟随系统")}, content);
    m_themeSeg->setCurrent(static_cast<int>(Theme::mode()));
    m_themeSeg->onChanged = [](int index) {
        const ThemeMode mode = static_cast<ThemeMode>(index);
        Theme::setMode(mode);
        QSettings settings;
        settings.setValue(QStringLiteral("ui/theme"), Theme::modeKey(mode));
    };
    auto* themeRow = new SettingRow(QStringLiteral("主题"),
                                    QStringLiteral("深色为默认；跟随系统会实时切换。"),
                                    m_themeSeg);

    m_autoStartSwitch = new ToggleSwitch;
    m_autoStartSwitch->setChecked(platform::autoStartEnabled());
    auto* autoStartRow = new SettingRow(
        QStringLiteral("开机自启"), QStringLiteral("登录 Windows 后自动在托盘启动。"),
        m_autoStartSwitch);
    autoStartRow->setActivator([this]() { m_autoStartSwitch->toggle(); });
    connect(m_autoStartSwitch, &QAbstractButton::toggled, this,
            [](bool on) { platform::setAutoStart(on); });

    m_startMinSwitch = new ToggleSwitch;
    m_startMinSwitch->setChecked(
        QSettings().value(QStringLiteral("ui/startMinimized"), false).toBool());
    auto* startMinRow = new SettingRow(
        QStringLiteral("启动时最小化到托盘"),
        QStringLiteral("启动后不显示主窗口，仅保留托盘图标。"), m_startMinSwitch);
    startMinRow->setActivator([this]() { m_startMinSwitch->toggle(); });
    connect(m_startMinSwitch, &QAbstractButton::toggled, this, [](bool on) {
        QSettings settings;
        settings.setValue(QStringLiteral("ui/startMinimized"), on);
    });

    // 网络
    m_discoverSwitch = new ToggleSwitch;
    m_discoverSwitch->setChecked(m_orchestrator ? m_orchestrator->isDiscoverable() : true);
    auto* discoverRow = new SettingRow(
        QStringLiteral("允许被发现"),
        QStringLiteral("向局域网电视广播本机；关闭后电视无法主动发现这台电脑。"),
        m_discoverSwitch);
    discoverRow->setActivator([this]() { m_discoverSwitch->toggle(); });
    connect(m_discoverSwitch, &QAbstractButton::toggled, this, [this](bool on) {
        if (m_discoverable) {
            QSignalBlocker blocker(m_discoverable);
            m_discoverable->setChecked(on);
        }
        emit discoverableToggled(on);
    });

    m_pauseSwitch = new ToggleSwitch;
    m_pauseSwitch->setChecked(m_orchestrator && m_orchestrator->inputPaused());
    auto* pauseRow = new SettingRow(
        QStringLiteral("暂停接受输入"),
        QStringLiteral("仍可投屏，但忽略电视端的键鼠/遥控器输入。"), m_pauseSwitch);
    pauseRow->setActivator([this]() { m_pauseSwitch->toggle(); });
    connect(m_pauseSwitch, &QAbstractButton::toggled, this, [this](bool paused) {
        if (m_pauseInput) {
            QSignalBlocker blocker(m_pauseInput);
            m_pauseInput->setChecked(paused);
        }
        emit inputPauseToggled(paused);
    });

    m_portValue = makeLabel(QStringLiteral("—"), QStringLiteral("Caption"), TypeToken::Caption);
    auto* portsRow = new SettingRow(
        QStringLiteral("端口"), QStringLiteral("实际绑定值（端口冲突时自动回退）。"), m_portValue);

    // 配对
    m_pairedCount = makeLabel(QStringLiteral("0 台"), QStringLiteral("Value"), TypeToken::Body, 600);
    auto* pairedRow = new SettingRow(
        QStringLiteral("已配对设备"), QStringLiteral("信任并保存了密钥的电视数量。"),
        m_pairedCount);

    auto* manage = makeButton(QStringLiteral("打开"), "Text");
    manage->setMinimumHeight(Theme::Metrics::TextButtonHeight);
    auto* manageRow = new SettingRow(
        QStringLiteral("管理设备"), QStringLiteral("在设备页查看信任状态或移除设备。"), manage);
    connect(manage, &QPushButton::clicked, this, [this]() {
        if (m_stack && m_rail) {
            m_stack->setCurrentIndex(0);
            m_rail->setCurrent(0);
        }
    });

    auto* clearRow = new SettingRow(
        QStringLiteral("清除所有配对"), QStringLiteral("删除全部已配对设备与密钥。"), nullptr);
    clearRow->setDanger(true);
    clearRow->setActivator([this]() { clearAllPairings(); });

    // 关于
#ifdef LSC_APP_VERSION
    const QString appVersion = QStringLiteral(LSC_APP_VERSION);
#else
    const QString appVersion = QStringLiteral("1.2.0");
#endif
    auto* versionValue =
        makeLabel(appVersion, QStringLiteral("Value"), TypeToken::Body, 600);
    auto* versionRow =
        new SettingRow(QStringLiteral("版本"), QStringLiteral("Windows 客户端版本。"),
                       versionValue);

    // 在线更新：状态文字 + 手动检查（启动时另有一次静默检查，见 AppShell）
    auto* updateWidget = new QWidget;
    auto* updateLayout = new QHBoxLayout(updateWidget);
    updateLayout->setContentsMargins(0, 0, 0, 0);
    updateLayout->setSpacing(Theme::Metrics::InlineGap);
    m_updateStatus = makeLabel(QStringLiteral("未检查"), QStringLiteral("Caption"),
                               TypeToken::Caption, 400, updateWidget);
    m_updateStatus->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    m_updateBtn = makeButton(QStringLiteral("检查更新"), "Text", updateWidget);
    m_updateBtn->setMinimumHeight(Theme::Metrics::TextButtonHeight);
    updateLayout->addWidget(m_updateStatus);
    updateLayout->addWidget(m_updateBtn);
    connect(m_updateBtn, &QPushButton::clicked, this, [this]() { checkForUpdates(false); });
    auto* updateRow = new SettingRow(
        QStringLiteral("检查更新"), QStringLiteral("从 GitHub Releases 获取最新 Windows 安装包。"),
        updateWidget);
    auto* protocolValue =
        makeLabel(QStringLiteral("v1"), QStringLiteral("Value"), TypeToken::Body, 600);
    auto* protocolRow =
        new SettingRow(QStringLiteral("协议版本"), QStringLiteral("与电视端一致的控制/媒体协议。"),
                       protocolValue);

    auto* fingerprintWidget = new QWidget;
    auto* fingerprintLayout = new QVBoxLayout(fingerprintWidget);
    fingerprintLayout->setContentsMargins(0, 0, 0, 0);
    fingerprintLayout->setSpacing(Theme::space(1));
    m_pcFingerprintLabel = new QLabel(Fingerprint::twoLines(pcFingerprint()),
                                     fingerprintWidget);
    m_pcFingerprintLabel->setFont(Theme::monoFont(TypeToken::Fingerprint));
    m_pcFingerprintLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_pcFingerprintLabel->setAlignment(Qt::AlignRight);
    fingerprintLayout->addWidget(m_pcFingerprintLabel);
    auto* copy = makeButton(QStringLiteral("复制"), "Text", fingerprintWidget);
    copy->setMinimumHeight(Theme::Metrics::TextButtonHeight);
    fingerprintLayout->addWidget(copy, 0, Qt::AlignRight);
    connect(copy, &QPushButton::clicked, this, &MainWindow::copyPcFingerprint);
    auto* fingerprintRow = new SettingRow(
        QStringLiteral("电脑指纹"),
        QStringLiteral("FP-FULL：64 位 SHA-256，配对时与电视端核对。"), fingerprintWidget);

    auto* license = makeButton(QStringLiteral("查看"), "Text");
    license->setMinimumHeight(Theme::Metrics::TextButtonHeight);
    auto* licenseRow = new SettingRow(
        QStringLiteral("开源许可"), QStringLiteral("查看随安装包分发的许可文件。"), license);
    connect(license, &QPushButton::clicked, this, &MainWindow::openLicense);

    layout->addWidget(buildSettingsGroup(
        QStringLiteral("通用"), {themeRow, autoStartRow, startMinRow}, content));
    layout->addWidget(buildSettingsGroup(
        QStringLiteral("网络"), {discoverRow, pauseRow, portsRow}, content));
    layout->addWidget(buildSettingsGroup(
        QStringLiteral("配对"), {pairedRow, manageRow, clearRow}, content));
    layout->addWidget(buildSettingsGroup(
        QStringLiteral("关于"), {versionRow, updateRow, protocolRow, fingerprintRow, licenseRow},
        content));
    layout->addStretch(1);

    return buildPage(QStringLiteral("设置"), QStringLiteral("偏好、网络与配对管理"),
                     makeScrollArea(content, nullptr));
}

// ---------------------------------------------------------------- 刷新
void MainWindow::refreshAll() {
    refreshDevices();
    refreshTargets();
    refreshDiagnostics();
    refreshSettingsState();
    refreshQualityFromSelection();
    refreshDisplayMode();
    updateCaptureBackend();
}

void MainWindow::updateCaptureBackend() {
    if (!m_backendLabel) return;
    CaptureEngine* engine = m_orchestrator ? m_orchestrator->capture() : nullptr;
    const QString summary = engine ? engine->backendSummary() : QStringLiteral("采集：—");
    m_backendLabel->setText(summary);
    m_backendLabel->setToolTip(
        QStringLiteral("当前采集后端：%1").arg(engine ? engine->currentBackend()
                                                      : QStringLiteral("NONE")));
}

void MainWindow::refreshDevices() {
    if (!m_deviceList || !m_registry) return;
    const QString keep = selectedDeviceId();
    {
        QSignalBlocker blocker(m_deviceList);
        m_deviceList->clear();
        const QVector<DeviceRecord> devices = m_registry->devices();
        for (const DeviceRecord& device : devices) {
            auto* item = new QListWidgetItem(m_deviceList);
            item->setFlags(Qt::ItemIsSelectable | Qt::ItemIsEnabled);
            item->setData(RoleId, device.id);
            item->setData(RoleTitle,
                          device.name.isEmpty() ? QStringLiteral("(未命名)") : device.name);
            QString subtitle = device.ip.isEmpty() ? QStringLiteral("—") : device.ip;
            if (!device.identityPub().isEmpty()) {
                subtitle += QStringLiteral(" · ") + Fingerprint::compact(device.identityPub());
            }
            if (!device.model.isEmpty()) subtitle += QStringLiteral(" · ") + device.model;
            subtitle += device.autoAllow ? QStringLiteral(" · 始终允许")
                                         : QStringLiteral(" · 每次确认");
            item->setData(RoleSubtitle, subtitle);
            item->setData(RoleIcon, Icon::forDevice(device.model + QLatin1Char(' ') + device.name));

            QString pill;
            Token pillToken = Token::TextSecondary;
            if (device.blocked()) {
                pill = QStringLiteral("已阻止");
                pillToken = Token::Error;
            } else if (device.trusted()) {
                pill = QStringLiteral("已连接");
                pillToken = Token::Ok;
            } else if (device.state == DeviceState::PendingApproval) {
                pill = QStringLiteral("待确认");
                pillToken = Token::Warn;
            } else {
                pill = QStringLiteral("离线");
                pillToken = Token::TextSecondary;
            }
            item->setData(RolePillText, pill);
            item->setData(RolePillToken, static_cast<int>(pillToken));
        }
        if (!keep.isEmpty()) {
            for (int row = 0; row < m_deviceList->count(); ++row) {
                if (m_deviceList->item(row)->data(RoleId).toString() == keep) {
                    m_deviceList->setCurrentRow(row);
                    break;
                }
            }
        }
        if (m_deviceStack) {
            m_deviceStack->setCurrentWidget(m_deviceList->count() > 0
                                                ? static_cast<QWidget*>(m_deviceList)
                                                : static_cast<QWidget*>(m_deviceEmpty));
        }
    }
    updateDeviceActions();
}

void MainWindow::refreshTargets() {
    if (!m_targetList || !m_orchestrator) return;
    LayoutModel* model = m_orchestrator->layout();
    const QString keep = selectedTargetId();
    {
        QSignalBlocker blocker(m_targetList);
        m_targetList->clear();
        const QVector<ScreenTarget> targets = model ? model->targets() : QVector<ScreenTarget>();
        for (const ScreenTarget& target : targets) {
            auto* item = new QListWidgetItem(m_targetList);
            item->setFlags(Qt::ItemIsSelectable | Qt::ItemIsEnabled);
            item->setData(RoleId, target.id);
            item->setData(RoleTitle,
                          target.alias.isEmpty() ? QStringLiteral("未命名目标") : target.alias);
            const QString codec = toString(target.config.codec);
            QString subtitle = target.monitorPath.isEmpty() ? QStringLiteral("—")
                                                            : target.monitorPath;
            subtitle += QStringLiteral(" · %1×%2@%3 %4")
                            .arg(target.config.width)
                            .arg(target.config.height)
                            .arg(target.config.fps)
                            .arg(codec);
            subtitle += QStringLiteral(" · 布局 %1,%2 %3×%4")
                            .arg(target.layout.x)
                            .arg(target.layout.y)
                            .arg(target.layout.w)
                            .arg(target.layout.h);
            subtitle += QStringLiteral(" · 旋转 %1°").arg(target.layout.rotation);
            item->setData(RoleSubtitle, subtitle);
            item->setData(RoleIcon, QStringLiteral("layout"));
            item->setData(RoleStatusText, sourceStateText(target.sourceState));
            item->setData(RoleStatusToken,
                          static_cast<int>(sourceStateToken(target.sourceState)));
        }
        if (!keep.isEmpty()) {
            for (int row = 0; row < m_targetList->count(); ++row) {
                if (m_targetList->item(row)->data(RoleId).toString() == keep) {
                    m_targetList->setCurrentRow(row);
                    break;
                }
            }
        }
        if (m_targetStack) {
            m_targetStack->setCurrentWidget(m_targetList->count() > 0
                                                ? static_cast<QWidget*>(m_targetList)
                                                : static_cast<QWidget*>(m_targetEmpty));
        }
    }
    const bool hasSelection = !selectedTargetId().isEmpty();
    if (m_rotateBtn) m_rotateBtn->setEnabled(hasSelection);
    if (m_deleteTargetBtn) m_deleteTargetBtn->setEnabled(hasSelection);
}

void MainWindow::refreshDiagnostics() {
    if (!m_diagnostics || !m_orchestrator) return;
    QString text = m_orchestrator->diagnosticSummary();
    if (m_orchestrator->capture()) {
        const CaptureEngine* engine = m_orchestrator->capture();
        text += QStringLiteral("\n采集后端：%1").arg(engine->currentBackend());
    }
    text += QStringLiteral("\n\n电脑指纹（FP-FULL）：\n") + Fingerprint::twoLines(pcFingerprint());
    text += QStringLiteral("\n\n活动会话：\n");
    const QStringList sessions = m_orchestrator->activeSessionSummary();
    text += sessions.isEmpty() ? QStringLiteral("  (无)") : sessions.join(QLatin1Char('\n'));
    m_diagnostics->setPlainText(text);
}

void MainWindow::refreshSettingsState() {
    if (m_orchestrator) {
        const quint16 controlPort =
            m_orchestrator->control() ? m_orchestrator->control()->port() : 0;
        const quint16 feedbackPort = m_orchestrator->feedbackPort();
        const quint16 discoveryPort =
            m_orchestrator->discovery() ? m_orchestrator->discovery()->discoveryPort() : 0;
        if (m_portValue) {
            m_portValue->setText(QStringLiteral("控制 %1 · 反馈 %2 · 发现 %3")
                                     .arg(controlPort)
                                     .arg(feedbackPort)
                                     .arg(discoveryPort));
        }
        if (m_discoverSwitch) {
            QSignalBlocker blocker(m_discoverSwitch);
            m_discoverSwitch->setChecked(m_orchestrator->isDiscoverable());
        }
        if (m_pauseSwitch) {
            QSignalBlocker blocker(m_pauseSwitch);
            m_pauseSwitch->setChecked(m_orchestrator->inputPaused());
        }
    }
    if (m_pairedCount && m_registry) {
        const QVector<DeviceRecord> devices = m_registry->devices();
        const int paired = int(std::count_if(devices.cbegin(), devices.cend(),
                                             [](const DeviceRecord& record) {
                                                 return record.trusted();
                                             }));
        m_pairedCount->setText(QStringLiteral("%1 台").arg(paired));
    }
    if (m_pcFingerprintLabel) {
        m_pcFingerprintLabel->setText(Fingerprint::twoLines(pcFingerprint()));
    }
}

void MainWindow::refreshQualityFromSelection() {
    if (!m_codecSeg || !m_resolutionSeg || !m_fpsSeg || !m_bitrateStepper) return;
    StreamConfig config = m_defaultConfig;
    const QString id = selectedTargetId();
    if (!id.isEmpty() && m_orchestrator && m_orchestrator->layout()) {
        if (const ScreenTarget* target = m_orchestrator->layout()->find(id)) {
            config = target->config;
        }
    }
    m_codecSeg->setCurrent(static_cast<int>(config.codec));
    m_resolutionSeg->setCurrent(resolutionIndex(config));
    m_fpsSeg->setCurrent(fpsIndex(config.fps));
    m_bitrateStepper->setValue(qBound(2, int(config.bitrateKbps / 1000), 20));
}

void MainWindow::updateDeviceActions() {
    const bool hasSelection = !selectedDeviceId().isEmpty();
    if (m_trustBtn) m_trustBtn->setEnabled(hasSelection);
    if (m_blockBtn) m_blockBtn->setEnabled(hasSelection);
    if (m_autoAllowBtn) m_autoAllowBtn->setEnabled(hasSelection);
    if (m_forgetBtn) m_forgetBtn->setEnabled(hasSelection);
    refreshDisplayMode();
}

void MainWindow::refreshDisplayMode() {
    if (!m_modeSeg || !m_modeHint) return;
    const QString id = selectedDeviceId();
    if (id.isEmpty() || !m_orchestrator) {
        m_modeSeg->setEnabled(false);
        m_modeHint->setText(QStringLiteral("选中设备后选择：复制将主屏画面镜像到副屏；"
                                           "扩展把副屏作为第二显示器（需虚拟显示驱动）。"));
        return;
    }
    if (m_switchingMode) return;  // 切换进行中：保持进度文案与禁用状态
    const bool extend = m_orchestrator->displayMode(id) ==
                        SessionOrchestrator::DisplayMode::Extend;
    m_modeSeg->setEnabled(true);
    m_modeSeg->setCurrent(extend ? 1 : 0);
    const bool streaming = m_orchestrator->isDeviceStreaming(id);
    const QString modeText = extend ? QStringLiteral("扩展") : QStringLiteral("复制");
    m_modeHint->setText(streaming
                            ? QStringLiteral("当前模式：%1（正在串流，点击另一项即时切换，"
                                             "画面会短暂中断后恢复）。")
                                  .arg(modeText)
                            : QStringLiteral("当前模式：%1（下次串流时生效；正在串流时点击"
                                             "另一项可即时切换）。").arg(modeText));
}

void MainWindow::applyDisplayMode(int index) {
    if (!m_orchestrator || m_switchingMode) return;
    const QString id = selectedDeviceId();
    if (id.isEmpty()) {
        setStatusText(QStringLiteral("请先选择一个已匹配的设备"));
        refreshDisplayMode();
        return;
    }
    const auto mode = index == 1 ? SessionOrchestrator::DisplayMode::Extend
                                 : SessionOrchestrator::DisplayMode::Mirror;
    if (m_orchestrator->displayMode(id) == mode) return;  // 同模式点击：无操作

    // 设备未串流：只记偏好，立即生效于下次串流
    if (!m_orchestrator->isDeviceStreaming(id)) {
        m_orchestrator->setDeviceMode(id, mode);
        refreshDisplayMode();
        setStatusText(index == 1 ? QStringLiteral("已设为扩展模式（下次串流时生效）")
                                 : QStringLiteral("已设为复制模式（下次串流时生效）"));
        return;
    }

    // 正在串流：即时切换。切换期间禁用选择器与按钮，避免重复触发
    m_switchingMode = true;
    m_modeSeg->setEnabled(false);
    if (m_trustBtn) m_trustBtn->setEnabled(false);
    if (m_blockBtn) m_blockBtn->setEnabled(false);
    if (m_autoAllowBtn) m_autoAllowBtn->setEnabled(false);
    if (m_forgetBtn) m_forgetBtn->setEnabled(false);
    m_modeHint->setText(QStringLiteral("正在切换显示模式…（画面会短暂中断，稍候自动恢复）"));
    setStatusText(QStringLiteral("正在切换显示模式…"));
    QString error;
    const bool ok = m_orchestrator->applyDisplayMode(id, mode, &error);
    if (ok) {
        // 成功提示与按钮恢复已由 displayModeChanged 处理器完成，不再刷新覆盖
        return;
    }
    // 失败：恢复按钮、保持切换前的模式高亮，并给出失败文案
    m_modeHint->setText(QStringLiteral("切换失败：%1，已保持原模式。").arg(error));
    MessageDialog::present(this, QStringLiteral("显示模式切换失败"),
                           QStringLiteral("%1\n\n已保持原显示模式，电视端串流不受影响。")
                               .arg(error),
                           Token::Warn);
    refreshDisplayMode();
}

// ---------------------------------------------------------------- 动作
void MainWindow::addMirrorTarget() {
    if (!m_orchestrator || !m_orchestrator->layout()) return;
    const QVector<MonitorInfo> monitors = CaptureEngine::enumerateMonitors();
    if (monitors.isEmpty()) {
        MessageDialog::present(this, QStringLiteral("布局"),
                               QStringLiteral("未发现可采集的显示器。请确认桌面会话已登录。"),
                               Token::Warn);
        return;
    }
    MonitorInfo primary = monitors.first();
    for (const MonitorInfo& monitor : monitors) {
        if (monitor.primary) primary = monitor;
    }
    DeviceInfo synthetic;
    synthetic.id = QStringLiteral("local-preview");
    synthetic.name = QStringLiteral("本机预览");
    StreamConfig config = m_defaultConfig;
    config.width = quint16(primary.geometry.width());
    config.height = quint16(primary.geometry.height());
    m_orchestrator->layout()->addTarget(synthetic, primary, config);
    refreshTargets();
}

void MainWindow::rotateSelectedTarget() {
    const QString id = selectedTargetId();
    if (id.isEmpty() || !m_orchestrator || !m_orchestrator->layout()) return;
    const ScreenTarget* target = m_orchestrator->layout()->find(id);
    if (!target) return;
    LayoutRect rect = target->layout;
    rect.rotation = quint16((int(rect.rotation) + 90) % 360);
    m_orchestrator->layout()->setRect(id, rect);
    refreshTargets();
}

void MainWindow::deleteSelectedTarget() {
    const QString id = selectedTargetId();
    if (id.isEmpty() || !m_orchestrator || !m_orchestrator->layout()) return;
    m_orchestrator->layout()->removeTarget(id);
    refreshTargets();
}

void MainWindow::applyQuality() {
    if (!m_codecSeg || !m_resolutionSeg || !m_fpsSeg || !m_bitrateStepper || !m_scopeSeg) {
        return;
    }
    StreamConfig config = m_defaultConfig;
    config.codec = static_cast<Codec>(m_codecSeg->current());
    switch (m_resolutionSeg->current()) {
        case 0: config.width = 1920; config.height = 1080; break;
        case 1: config.width = 1280; config.height = 720; break;
        default: config.width = 960; config.height = 540; break;
    }
    config.fps = m_fpsSeg->current() == 0 ? 60 : 30;
    config.bitrateKbps = quint32(m_bitrateStepper->value() * 1000);

    const bool targetScope = m_scopeSeg->current() == 0;
    const QString id = selectedTargetId();
    if (!targetScope) {
        m_defaultConfig = config;
        setStatusText(QStringLiteral("已保存为新会话默认画质"));
        return;
    }
    if (id.isEmpty() || !m_orchestrator || !m_orchestrator->layout()) {
        setStatusText(QStringLiteral("请先在「布局」页选择一个目标"));
        return;
    }
    LayoutModel* model = m_orchestrator->layout();
    const ScreenTarget* found = model->find(id);
    if (!found) return;
    const ScreenTarget target = *found;
    model->setConfig(id, config);
    LayoutRect rect = target.layout;
    rect.w = config.width;
    rect.h = config.height;
    model->setRect(id, rect);
    refreshTargets();
    setStatusText(QStringLiteral("画质已应用到「%1」")
                      .arg(target.alias.isEmpty() ? target.id : target.alias));
}

void MainWindow::clearAllPairings() {
    if (!m_registry) return;
    const QVector<DeviceRecord> devices = m_registry->devices();
    if (devices.isEmpty()) {
        setStatusText(QStringLiteral("当前没有已配对设备"));
        return;
    }
    DangerConfirmDialog dialog(
        this, QStringLiteral("清空所有配对？"),
        QStringLiteral("将删除 %1 台已配对设备与密钥；下次连接需要重新配对。")
            .arg(devices.size()),
        QStringLiteral("清空"));
    if (dialog.exec() != QDialog::Accepted) return;
    if (m_orchestrator) {
        for (const DeviceRecord& device : devices) m_orchestrator->forgetDevice(device.id);
    }
    refreshDevices();
    refreshSettingsState();
    setStatusText(QStringLiteral("已清空所有配对"));
}

void MainWindow::copyPcFingerprint() {
    QApplication::clipboard()->setText(Fingerprint::raw(pcFingerprint()));
    setStatusText(QStringLiteral("电脑指纹已复制（64 位无分隔符）"));
}

void MainWindow::openLicense() {
    const QString appDir = QCoreApplication::applicationDirPath();
    const QStringList candidates{
        QDir(appDir).filePath(QStringLiteral("LICENSE")),
        QDir(appDir).filePath(QStringLiteral("../LICENSE")),
        QDir(appDir).filePath(QStringLiteral("../../LICENSE")),
    };
    for (const QString& path : candidates) {
        if (QFileInfo::exists(path)) {
            QDesktopServices::openUrl(QUrl::fromLocalFile(path));
            setStatusText(QStringLiteral("已打开许可文件"));
            return;
        }
    }
    setStatusText(QStringLiteral("安装目录中未找到许可文件"));
}

void MainWindow::setStatusText(const QString& text) {
    if (!m_statusText) return;
    m_statusText->setToolTip(text);
    const QFontMetrics metrics(m_statusText->font());
    m_statusText->setText(
        metrics.elidedText(text, Qt::ElideRight, Theme::Metrics::StatusTextMaxWidth - 20));
}

void MainWindow::appendLog(const QString& text) {
    if (m_log) {
        m_log->appendPlainText(QStringLiteral("[%1] %2")
                                   .arg(QDateTime::currentDateTime().toString(
                                       QStringLiteral("HH:mm:ss")))
                                   .arg(text));
    }
    setStatusText(text);
}

void MainWindow::setDiscoverableChecked(bool on) {
    if (m_discoverable) {
        QSignalBlocker blocker(m_discoverable);
        m_discoverable->setChecked(on);
    }
    if (m_discoverSwitch) {
        QSignalBlocker blocker(m_discoverSwitch);
        m_discoverSwitch->setChecked(on);
    }
    refreshSettingsState();
}

void MainWindow::setInputPausedChecked(bool on) {
    if (m_pauseInput) {
        QSignalBlocker blocker(m_pauseInput);
        m_pauseInput->setChecked(on);
    }
    if (m_pauseSwitch) {
        QSignalBlocker blocker(m_pauseSwitch);
        m_pauseSwitch->setChecked(on);
    }
    refreshSettingsState();
}

QString MainWindow::pcFingerprint() const {
    if (!m_orchestrator || !m_orchestrator->control()) return QStringLiteral("(未启动)");
    return proto::fingerprintHex(m_orchestrator->control()->identity().publicKey());
}

QString MainWindow::selectedDeviceId() const {
    if (!m_deviceList) return QString();
    if (QListWidgetItem* item = m_deviceList->currentItem()) {
        return item->data(RoleId).toString();
    }
    return QString();
}

QString MainWindow::selectedTargetId() const {
    if (!m_targetList) return QString();
    if (QListWidgetItem* item = m_targetList->currentItem()) {
        return item->data(RoleId).toString();
    }
    return QString();
}

// ---------------------------------------------------------------- 在线更新
// 流程：检查 → 发现新版本时确认 → 下载到临时目录 → 确认后启动安装包并退出。
// 启动时的自动检查（AppShell 里 QTimer::singleShot）走 silent 分支：失败不弹窗。
void MainWindow::setUpdateStatus(const QString& text) {
    if (m_updateStatus) m_updateStatus->setText(text);
}

void MainWindow::autoCheckForUpdates() { checkForUpdates(true); }

void MainWindow::checkForUpdates(bool silent) {
    if (m_updateBusy) return;
    m_updateBusy = true;
    m_updateSilent = silent;
    if (m_updateBtn) m_updateBtn->setEnabled(false);
    setUpdateStatus(QStringLiteral("正在检查…"));
    if (!m_updateChecker) {
        m_updateChecker = new UpdateChecker(this);
        connect(m_updateChecker, &UpdateChecker::finished, this,
                [this](const UpdateRelease& release) { onUpdateChecked(release); });
    }
    m_updateChecker->check();
}

void MainWindow::onUpdateChecked(const UpdateRelease& release) {
    m_updateBusy = false;
    if (m_updateBtn) m_updateBtn->setEnabled(true);
    const QString current = UpdateChecker::currentVersion();

    if (!release.found) {
        const QString reason = release.error.isEmpty() ? QStringLiteral("暂无可用安装包")
                                                       : release.error;
        // 没有 Release 时（GitHub 404）error 为空：只显示状态，不算失败。
        setUpdateStatus(release.error.isEmpty() ? QStringLiteral("暂无更新")
                                                : QStringLiteral("检查失败"));
        appendLog(QStringLiteral("更新检查：%1").arg(reason));
        if (!m_updateSilent && !release.error.isEmpty()) {
            MessageDialog::present(this, QStringLiteral("检查更新失败"), reason, Token::Warn);
        }
        return;
    }

    if (UpdateChecker::compareVersions(release.version, current) <= 0) {
        setUpdateStatus(QStringLiteral("已是最新"));
        if (!m_updateSilent) {
            MessageDialog::present(this, QStringLiteral("已是最新版本"),
                                   QStringLiteral("当前版本 %1 已是最新。").arg(current));
        }
        return;
    }

    setUpdateStatus(QStringLiteral("发现 %1").arg(release.version));
    appendLog(QStringLiteral("发现新版本 %1（当前 %2）").arg(release.version, current));

    // 启动时窗口可能在托盘（--tray/开机自启）：只更新设置页状态，不弹模态框打断用户。
    if (m_updateSilent && !isVisible()) return;

    const bool accepted = QuestionDialog::ask(
        this, QStringLiteral("发现新版本"),
        QStringLiteral("发现新版本 %1（当前 %2），是否下载并安装？")
            .arg(release.version, current),
        QStringLiteral("下载并安装"));
    if (accepted) beginUpdateDownload(release);
}

void MainWindow::beginUpdateDownload(const UpdateRelease& release) {
    if (!m_updateDownloader) {
        m_updateDownloader = new UpdateDownloader(this);
        connect(m_updateDownloader, &UpdateDownloader::downloadProgress, this,
                [this](qint64 received, qint64 total) {
                    if (total > 0) {
                        setUpdateStatus(QStringLiteral("下载中 %1%")
                                            .arg(static_cast<int>(received * 100 / total)));
                    } else {
                        setUpdateStatus(QStringLiteral("下载中 %1 MB")
                                            .arg(received / (1024.0 * 1024.0), 0, 'f', 1));
                    }
                });
        connect(m_updateDownloader, &UpdateDownloader::finished, this,
                [this](const QString& path) { onUpdateDownloaded(path); });
        connect(m_updateDownloader, &UpdateDownloader::failed, this,
                [this](const QString& reason) {
                    m_updateBusy = false;
                    if (m_updateBtn) m_updateBtn->setEnabled(true);
                    setUpdateStatus(QStringLiteral("下载失败"));
                    appendLog(QStringLiteral("更新下载失败：%1").arg(reason));
                    MessageDialog::present(this, QStringLiteral("下载失败"), reason, Token::Error);
                });
    }
    m_updateBusy = true;
    if (m_updateBtn) m_updateBtn->setEnabled(false);
    setUpdateStatus(QStringLiteral("准备下载…"));
    appendLog(QStringLiteral("开始下载更新 %1").arg(release.version));
    m_updateDownloader->start(QUrl(release.downloadUrl), release.assetSize);
}

void MainWindow::onUpdateDownloaded(const QString& path) {
    m_updateBusy = false;
    if (m_updateBtn) m_updateBtn->setEnabled(true);
    setUpdateStatus(QStringLiteral("下载完成"));
    appendLog(QStringLiteral("更新安装包已下载：%1").arg(path));

    const bool install =
        QuestionDialog::ask(this, QStringLiteral("下载完成"),
                            QStringLiteral("安装包已下载到\n%1\n\n立即安装（应用将退出）？")
                                .arg(path),
                            QStringLiteral("立即安装"));
    if (!install) {
        setUpdateStatus(QStringLiteral("已下载，未安装"));
        return;
    }

    // 安装程序带 requireAdministrator 清单：只有 ShellExecute（QDesktopServices）能弹 UAC；
    // CreateProcess（QProcess::startDetached）在非提权进程里会以 ERROR_ELEVATION_REQUIRED 失败。
    if (!QDesktopServices::openUrl(QUrl::fromLocalFile(path))) {
        setUpdateStatus(QStringLiteral("无法启动安装程序"));
        MessageDialog::present(this, QStringLiteral("无法启动安装程序"),
                               QStringLiteral("请手动运行：%1").arg(path), Token::Warn);
        return;
    }
    setUpdateStatus(QStringLiteral("安装程序已启动，正在退出…"));
    // 留一点时间让 ShellExecute 交棒，再正常退出（AppShell 析构会停采集/网络、落盘设置）。
    QTimer::singleShot(500, qApp, &QCoreApplication::quit);
}

}  // namespace lsc

