#include "MainWindow.h"

#include "CardList.h"
#include "CastOptionsDialog.h"
#include "DevicePanelDialog.h"
#include "Dialogs.h"
#include "Fingerprint.h"
#include "Icons.h"
#include "PlatformSettings.h"
#include "Theme.h"
#include "Widgets.h"

#include "capture/CaptureEngine.h"
#include "core/DeviceRegistry.h"
#include "core/SessionOrchestrator.h"
#include "core/WindowsVirtualDisplayProvider.h"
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

int fpsIndex(quint8 fps) { return fps >= 60 ? 0 : 1; }

/** StreamConfig 宽度 → 画质页分辨率分段（1080p/720p/540p）索引 */
int qualityResolutionIndex(const StreamConfig& config) {
    if (config.width >= 1920) return 0;
    if (config.width >= 1280) return 1;
    return 2;
}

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
        const QRectF box = QRectF(rect());
        // 选中 / 悬停：内缩的圆角胶囊（不再铺满整条侧栏），选中用主色浅底 + 左侧高亮条。
        const QRectF pill = box.adjusted(Theme::Metrics::RailSelectedInset, 1,
                                         -Theme::Metrics::RailSelectedInset, -1);
        if (m_selected || m_hover) {
            p.setPen(Qt::NoPen);
            p.setBrush(m_selected ? Theme::color(Token::AccentSoft)
                                  : Theme::withAlpha(Token::TextTertiary, 0.10));
            p.drawRoundedRect(pill, Theme::Metrics::RadiusInput, Theme::Metrics::RadiusInput);
        }
        if (m_selected) {
            p.setPen(Qt::NoPen);
            p.setBrush(Theme::color(Token::Accent));
            p.drawRoundedRect(QRectF(pill.left(), (height() - Theme::Metrics::RailAccentHeight) / 2.0,
                                     Theme::Metrics::RailAccentWidth,
                                     Theme::Metrics::RailAccentHeight),
                              1.5, 1.5);
        }

        const int iconSize = Theme::Metrics::RailIconSize;
        Icon::paint(p, m_icon,
                    QRectF(Theme::Metrics::RailIconInset, (height() - iconSize) / 2.0, iconSize,
                           iconSize),
                    Theme::color(m_selected ? Token::Accent : Token::TextSecondary));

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
            p.drawRoundedRect(pill.adjusted(1, 0, -1, 0), Theme::Metrics::RadiusInput,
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
        // 侧栏用 BgRail（与内容区 BgBase 拉开一层），右侧 1px 分隔线保留。
        p.fillRect(rect(), Theme::color(Token::BgRail));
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
    m_rail->addItem(QStringLiteral("layout"), QStringLiteral("副屏"));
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
    m_stack->addWidget(buildSecondaryPage());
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

    // 副屏页构建完成后异步触发一轮接收端扫描（不阻塞构造期；CastDiscovery 全异步）。
    QTimer::singleShot(200, this, [this]() {
        if (m_orchestrator && m_orchestrator->castDiscovery()) scanCastDevices();
    });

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
                [this](const QString&, SourceState, const QString&) { refreshDiagnostics(); });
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
        connect(m_orchestrator, &SessionOrchestrator::secondaryDisplayChanged, this,
                [this]() { refreshSecondary(); });
        connect(m_orchestrator, &SessionOrchestrator::dlnaCastStateChanged, this,
                [this](bool active, const QString& detail) {
                    m_dlnaCastingDeviceId = active ? m_dlnaCastingDeviceId : QString();
                    if (active) {
                        setStatusText(QStringLiteral("DLNA 投送已开始：%1").arg(detail));
                    } else {
                        setStatusText(detail.isEmpty() ? QStringLiteral("DLNA 投送已停止")
                                                       : detail);
                    }
                    refreshCastList();
                    updateSecondaryActions();
                });
        if (m_orchestrator->castDiscovery()) {
            connect(m_orchestrator->castDiscovery(), &CastDiscovery::devicesChanged, this,
                    &MainWindow::refreshCastList);
            connect(m_orchestrator->castDiscovery(), &CastDiscovery::scanningChanged, this,
                    [this](bool scanning) {
                        if (m_scanCastBtn) {
                            m_scanCastBtn->setEnabled(!scanning && !m_secondaryBusy);
                            m_scanCastBtn->setText(scanning ? QStringLiteral("扫描中…")
                                                            : QStringLiteral("扫描设备"));
                        }
                    });
            // 发现日志经由 orchestrator 的 logMessage 转发，无需重复连接。
        }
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
    layout->addStretch(1);

    // 右上角状态簇：采集后端收进图标 Tooltip，只留一行状态文字（释放顶部空间）。
    // 采集后端标识（DXGI / GDI），RDP 会话回退 GDI 时用户可一眼看到
    auto* statusCluster = new QWidget(bar);
    auto* clusterLayout = new QHBoxLayout(statusCluster);
    clusterLayout->setContentsMargins(0, 0, 0, 0);
    clusterLayout->setSpacing(Theme::space(2));
    m_backendIcon = new IconView(QStringLiteral("diagnostics"), Theme::Metrics::StatusIconSize,
                                 Token::TextTertiary, statusCluster);
    m_backendIcon->setToolTip(QStringLiteral("采集后端：—"));
    clusterLayout->addWidget(m_backendIcon, 0, Qt::AlignVCenter);

    m_statusText = new QLabel(QStringLiteral("就绪"), statusCluster);
    m_statusText->setObjectName(QStringLiteral("Caption"));
    m_statusText->setFont(Theme::font(TypeToken::Caption));
    m_statusText->setMaximumWidth(Theme::Metrics::StatusTextMaxWidth);
    clusterLayout->addWidget(m_statusText, 0, Qt::AlignVCenter);
    layout->addWidget(statusCluster, 0);

    connect(m_discoverable, &QCheckBox::toggled, this, [this](bool on) {
        if (m_discoverSwitch) {
            QSignalBlocker blocker(m_discoverSwitch);
            m_discoverSwitch->setChecked(on);
        }
        emit discoverableToggled(on);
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
    // 单击/回车已配对设备 → 弹设备二级菜单（投屏开关、显示模式、音频、画质、设备管理）。
    connect(m_deviceList, &QListWidget::itemClicked, this,
            [this](QListWidgetItem*) { openDevicePanel(); });
    connect(m_deviceList, &QListWidget::itemActivated, this,
            [this](QListWidgetItem*) { openDevicePanel(); });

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

    // ---- 卡片：局域网设备（扫描到的 Android / DLNA 客户端）+ 副屏开关 ----
    // 放在页面最上面：首页就是"看到设备 → 点设备 → 选参数 → 投送"。
    auto* castCard = makeCard(body);
    auto* castLayout = static_cast<QVBoxLayout*>(castCard->layout());
    castLayout->addWidget(makeLabel(QStringLiteral("局域网设备"), QStringLiteral("SectionTitle"),
                                    TypeToken::Section, 600, castCard));
    auto* castDesc = makeLabel(
        QStringLiteral("扫描局域网内的接收端：LanScreen TV App（Android 电视）与 DLNA 电视。"
                       "点击设备选择投送参数（主屏/副屏、分辨率、码率、音频）。"),
        QStringLiteral("Caption"), TypeToken::Caption, 400, castCard);
    castDesc->setWordWrap(true);
    castLayout->addWidget(castDesc);

    // 副屏开关：默认关闭，只有用户主动打开才启用虚拟显示器（投送副屏的前提）。
    auto* vddRow = new QWidget(castCard);
    auto* vddLayout = new QHBoxLayout(vddRow);
    vddLayout->setContentsMargins(0, 0, 0, 0);
    vddLayout->setSpacing(Theme::Metrics::InlineGap);
    vddLayout->addWidget(makeLabel(QStringLiteral("副屏（虚拟显示器）"), QStringLiteral("Value"),
                                   TypeToken::Body, 600, vddRow));
    vddLayout->addStretch(1);
    m_vddSwitch = new ToggleSwitch(vddRow);
    m_vddSwitch->setChecked(false);
    vddLayout->addWidget(m_vddSwitch);
    castLayout->addWidget(vddRow);
    connect(m_vddSwitch, &QAbstractButton::toggled, this, [this](bool on) {
        if (m_syncingVddSwitch || m_secondaryBusy) return;
        if (on) applySecondaryDisplay();
        else releaseSecondaryDisplay();
    });

    m_secondaryStatusLabel = makeLabel(QStringLiteral("—"), QStringLiteral("Caption"),
                                       TypeToken::Body, 600, castCard);
    m_secondaryStatusLabel->setWordWrap(true);
    castLayout->addWidget(m_secondaryStatusLabel);

    m_castStack = new QStackedWidget(castCard);
    m_castList = new QListWidget(m_castStack);
    m_castList->setObjectName(QStringLiteral("CardList"));
    m_castList->setSelectionMode(QAbstractItemView::SingleSelection);
    m_castList->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_castList->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_castList->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    m_castList->setFrameShape(QFrame::NoFrame);
    m_castList->setUniformItemSizes(true);
    m_castList->setMouseTracking(true);
    m_castList->setItemDelegate(
        m_castDelegate = new CardListDelegate(CardListMode::Device, m_castList));
    m_castList->setMaximumHeight(int(Theme::Metrics::RowHeight * 4.5));

    m_castEmpty = new EmptyState(
        QStringLiteral("没有发现可投送的设备"),
        QStringLiteral("点击「扫描设备」搜索局域网内的 Android 电视 / DLNA 接收端。"),
        QStringLiteral("扫描设备"), m_castStack);
    m_castEmpty->onAction = [this]() { scanCastDevices(); };

    m_castStack->addWidget(m_castList);
    m_castStack->addWidget(m_castEmpty);
    castLayout->addWidget(m_castStack);

    auto* castActions = new QWidget(castCard);
    auto* castActionLayout = new QHBoxLayout(castActions);
    castActionLayout->setContentsMargins(0, 0, 0, 0);
    castActionLayout->setSpacing(Theme::Metrics::InlineGap);
    m_castBtn = makeButton(QStringLiteral("投送参数…"), "Primary", castActions);
    m_stopDlnaBtn = makeButton(QStringLiteral("停止 DLNA 投送"), "Danger", castActions);
    m_scanCastBtn = makeButton(QStringLiteral("扫描设备"), "Secondary", castActions);
    castActionLayout->addWidget(m_castBtn);
    castActionLayout->addWidget(m_stopDlnaBtn);
    castActionLayout->addStretch(1);
    castActionLayout->addWidget(m_scanCastBtn);
    castLayout->addWidget(castActions);

    m_castHint = makeLabel(
        QStringLiteral("提示：点击列表里的设备即可选择投送参数；投送主屏不需要开启副屏，"
                       "投送副屏需要先打开上面的副屏开关。"),
        QStringLiteral("Muted"), TypeToken::Caption, 400, castCard);
    m_castHint->setWordWrap(true);
    castLayout->addWidget(m_castHint);

    connect(m_scanCastBtn, &QPushButton::clicked, this, &MainWindow::scanCastDevices);
    connect(m_castBtn, &QPushButton::clicked, this, &MainWindow::openCastOptions);
    connect(m_stopDlnaBtn, &QPushButton::clicked, this, &MainWindow::stopDlnaCast);
    connect(m_castList, &QListWidget::itemSelectionChanged, this,
            &MainWindow::updateSecondaryActions);
    connect(m_castList, &QListWidget::itemClicked, this,
            [this](QListWidgetItem*) { openCastOptions(); });
    connect(m_castList, &QListWidget::itemActivated, this,
            [this](QListWidgetItem*) { openCastOptions(); });

    layout->insertWidget(0, castCard);

    return buildPage(QStringLiteral("设备"),
                     QStringLiteral("扫描到的 Android / DLNA 客户端与已配对的电视"),
                     makeScrollArea(body, nullptr), refresh);
}

// ---------------------------------------------------------------- W2 副屏
// UU 风格副屏页：虚拟副屏（OS 级虚拟显示器，输出档位 / 旋转 / 系统设置入口）。
// 信息架构：卡片标题 + 一行精简说明，详细解释收进「?」Tooltip；
// 副屏未开启时输出档位与旋转整体置灰（渐进式披露），不展示无效选项。
QWidget* MainWindow::buildSecondaryPage() {
    auto* content = new QWidget;
    auto* layout = new QVBoxLayout(content);
    layout->setContentsMargins(0, 0, 0, 0);
    // 卡片四周已自带投影外边距，容器间距只补一点。
    layout->setSpacing(Theme::space(1));

    auto* vddCard = makeCard(content);
    auto* cardLayout = static_cast<QVBoxLayout*>(vddCard->layout());

    // 标题行：标题 + 「?」提示（长说明进 Tooltip，界面只留一行精简文案）。
    auto* titleRow = new QWidget(vddCard);
    auto* titleLayout = new QHBoxLayout(titleRow);
    titleLayout->setContentsMargins(0, 0, 0, 0);
    titleLayout->setSpacing(Theme::space(2));
    titleLayout->addWidget(makeLabel(QStringLiteral("虚拟副屏"), QStringLiteral("SectionTitle"),
                                     TypeToken::Section, 600, titleRow));
    titleLayout->addWidget(
        makeHelpIcon(QStringLiteral("虚拟显示器作为第二屏：开关在首页「局域网设备」卡片里，"
                                    "默认关闭，只有你主动打开才会启用，关闭软件时同步关闭。\n"
                                    "位置与布局方向请在系统显示设置里拖动虚拟屏。"),
                     titleRow),
        0, Qt::AlignVCenter);
    titleLayout->addStretch(1);
    cardLayout->addWidget(titleRow);

    auto* desc = makeLabel(
        QStringLiteral("调整输出档位与旋转；位置与布局在系统显示设置里拖动。"),
        QStringLiteral("Caption"), TypeToken::Caption, 400, vddCard);
    desc->setWordWrap(true);
    cardLayout->addWidget(desc);

    // 行：左标签（正文字号，与右侧选项组垂直居中）+ 右选项组。
    auto addRow = [vddCard, cardLayout](const QString& text, QWidget* control) {
        auto* row = new QWidget(vddCard);
        auto* rowLayout = new QHBoxLayout(row);
        rowLayout->setContentsMargins(0, 0, 0, 0);
        rowLayout->setSpacing(Theme::Metrics::InlineGap);
        auto* label = makeLabel(text, QStringLiteral("SettingTitle"), TypeToken::Body, 400, row);
        label->setFixedWidth(Theme::Metrics::SettingLabelWidth);
        rowLayout->addWidget(label, 0, Qt::AlignVCenter);
        rowLayout->addStretch(1);
        rowLayout->addWidget(control, 0, Qt::AlignVCenter);
        cardLayout->addWidget(row);
    };

    m_vddResolutionSeg = new SegmentedControl(
        {QStringLiteral("自动"), QStringLiteral("1920×1080"), QStringLiteral("1280×720"),
         QStringLiteral("2560×1440"), QStringLiteral("3840×2160")},
        vddCard);
    m_vddResolutionSeg->setToolTip(QStringLiteral("自动 = 跟随电视端上报的最高分辨率"));
    addRow(QStringLiteral("输出档位"), m_vddResolutionSeg);

    m_vddRotationSeg = new SegmentedControl(
        {QStringLiteral("0°"), QStringLiteral("90°"), QStringLiteral("180°"),
         QStringLiteral("270°")},
        vddCard);
    addRow(QStringLiteral("旋转"), m_vddRotationSeg);

    // 记住上次选择（QSettings），与设置页主题持久化同一命名空间。
    // V2 键：档位表加了「自动（跟随电视）」与 4K，旧键索引含义不同，弃用。
    QSettings settings;
    const int savedResolution =
        qBound(0, settings.value(QStringLiteral("ui/secondaryResolutionV2"), 0).toInt(), 4);
    const int savedRotation =
        qBound(0, settings.value(QStringLiteral("ui/secondaryRotation"), 0).toInt(), 3);
    m_vddResolutionSeg->setCurrent(savedResolution);
    m_vddRotationSeg->setCurrent(savedRotation);
    m_vddResolutionSeg->onChanged = [this](int index) {
        QSettings s;
        s.setValue(QStringLiteral("ui/secondaryResolutionV2"), index);
    };
    m_vddRotationSeg->onChanged = [this](int index) {
        QSettings s;
        s.setValue(QStringLiteral("ui/secondaryRotation"), index);
    };

    // 渐进式披露：副屏未开启时两个选项组置灰，并显示一行原因。
    m_secondaryHint = makeLabel(
        QStringLiteral("副屏未开启：先在首页「局域网设备」卡片里打开开关，这里的档位与旋转才会生效。"),
        QStringLiteral("Muted"), TypeToken::Caption, 400, vddCard);
    m_secondaryHint->setWordWrap(true);
    cardLayout->addWidget(m_secondaryHint);

    auto* actions = new QWidget(vddCard);
    auto* actionLayout = new QHBoxLayout(actions);
    actionLayout->setContentsMargins(0, 0, 0, 0);
    actionLayout->setSpacing(Theme::Metrics::InlineGap);
    // 区域视觉终点：实心主按钮（原纯文字/次按钮样式容易被忽略）。
    auto* systemSettingsBtn =
        makeButton(QStringLiteral("打开系统显示设置…"), "Primary", actions);
    actionLayout->addStretch(1);
    actionLayout->addWidget(systemSettingsBtn);
    cardLayout->addWidget(actions);

    connect(systemSettingsBtn, &QPushButton::clicked, this,
            &MainWindow::openSystemDisplaySettings);

    return buildPage(QStringLiteral("副屏"),
                     QStringLiteral("虚拟副屏的输出档位与旋转（开关在首页「局域网设备」卡片里）"),
                     makeScrollArea(content, nullptr));
}

// ---------------------------------------------------------------- W3 画质
QWidget* MainWindow::buildQualityPage() {
    auto* content = new QWidget;
    auto* layout = new QVBoxLayout(content);
    layout->setContentsMargins(0, 0, 0, 0);
    // 卡片自带投影外边距（上下各 CardShadowMargin），容器间距只补 4dp。
    layout->setSpacing(Theme::space(1));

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
        QStringLiteral("画质作为「副屏默认」作用域保存：影响之后发起的副屏投送与 DLNA 实时流。"),
        QStringLiteral("Muted"), TypeToken::Caption, 400, content);
    m_qualityHint->setWordWrap(true);
    layout->addWidget(m_qualityHint);
    layout->addStretch(1);

    auto* apply = makeButton(QStringLiteral("应用画质设置"), "Primary");
    connect(apply, &QPushButton::clicked, this, &MainWindow::applyQuality);

    return buildPage(QStringLiteral("画质"), QStringLiteral("编码、分辨率、帧率与码率"), 
                     makeScrollArea(content, nullptr), apply);
}

// ---------------------------------------------------------------- W4 诊断
QWidget* MainWindow::buildDiagnosticsPage() {
    auto* body = new QWidget;
    auto* layout = new QVBoxLayout(body);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(Theme::space(1));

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

    auto* card = new CardFrame(group);
    auto* cardLayout = new QVBoxLayout(card);
    // CardFrame 本体内缩 CardShadowMargin（投影占位），行自身的 16px 边距不变。
    const int shadow = Theme::Metrics::CardShadowMargin;
    cardLayout->setContentsMargins(shadow, shadow + 4, shadow, shadow + 4);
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
    // 分组卡片自带投影外边距，容器间距从 24 收到 12（视觉间距仍约 24）。
    layout->setSpacing(Theme::space(3));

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

    // 「暂停接受输入」开关已撤下：TV 端输入回传已移除（副屏只显示），
    // Windows 输入注入属 W16 未实现——保留开关只会误导用户以为键鼠能过去。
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
    const QString appVersion = QStringLiteral("1.8.0");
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
        QStringLiteral("网络"), {discoverRow, portsRow}, content));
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
    refreshSecondary();
    refreshCastList();
    refreshDiagnostics();
    refreshSettingsState();
    refreshQuality();
    refreshDisplayMode();
    updateCaptureBackend();
    updateSecondaryActions();
}

void MainWindow::updateCaptureBackend() {
    if (!m_backendIcon) return;
    CaptureEngine* engine = m_orchestrator ? m_orchestrator->capture() : nullptr;
    const QString summary = engine ? engine->backendSummary() : QStringLiteral("采集：—");
    m_backendIcon->setToolTip(QStringLiteral("%1\n当前采集后端：%2")
                                  .arg(summary, engine ? engine->currentBackend()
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
            const bool online =
                m_orchestrator && m_orchestrator->isDeviceOnline(device.id);
            const bool streaming =
                m_orchestrator && m_orchestrator->isDeviceStreaming(device.id);
            const bool castEnabled =
                !m_orchestrator || m_orchestrator->deviceCastEnabled(device.id);
            if (device.blocked()) {
                pill = QStringLiteral("已阻止");
                pillToken = Token::Error;
            } else if (!castEnabled) {
                pill = QStringLiteral("投屏已暂停");
                pillToken = Token::Warn;
            } else if (streaming) {
                pill = QStringLiteral("投屏中");
                pillToken = Token::Ok;
            } else if (online) {
                pill = QStringLiteral("已连接");
                pillToken = Token::Ok;
            } else if (device.state == DeviceState::PendingApproval) {
                pill = QStringLiteral("待确认");
                pillToken = Token::Warn;
            } else if (device.trusted()) {
                pill = QStringLiteral("已配对");
                pillToken = Token::TextSecondary;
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

void MainWindow::refreshSecondary() {
    if (m_secondaryStatusLabel && m_orchestrator) {
        const QString status = m_orchestrator->secondaryDisplayStatus();
        m_secondaryStatusLabel->setText(status.isEmpty() ? QStringLiteral("—") : status);
    }
    // 渐进式披露：副屏未开启时输出档位 / 旋转整体置灰，并显示原因行。
    const bool vddOn = m_orchestrator && m_orchestrator->secondaryDisplayEnabled();
    if (m_vddResolutionSeg) m_vddResolutionSeg->setEnabled(vddOn);
    if (m_vddRotationSeg) m_vddRotationSeg->setEnabled(vddOn);
    if (m_secondaryHint) m_secondaryHint->setVisible(!vddOn);
    if (m_vddSwitch && m_orchestrator) {
        const bool on = m_orchestrator->secondaryDisplayEnabled();
        if (m_vddSwitch->isChecked() != on) {
            // ToggleSwitch 的滑块动画挂在 toggled 上，不能用 QSignalBlocker 静默，
            // 否则滑块停在旧位置；用同步标志忽略回调即可。
            m_syncingVddSwitch = true;
            m_vddSwitch->setChecked(on);
            m_syncingVddSwitch = false;
        }
    }
    updateSecondaryActions();
}

void MainWindow::refreshCastList() {
    if (!m_castList || !m_orchestrator || !m_orchestrator->castDiscovery()) return;
    const QString keep = selectedCastId();
    const bool dlnaCasting = m_orchestrator->isDlnaCasting();
    {
        QSignalBlocker blocker(m_castList);
        m_castList->clear();
        const QVector<CastDevice> devices = m_orchestrator->castDiscovery()->devices();
        for (const CastDevice& device : devices) {
            // 首页只列可投送的客户端：Android（LanScreen TV App）与 DLNA 接收端；
            // AirPlay / 多屏互动本期仅发现、不可投送，不进首页列表。
            if (device.kind != CastKind::LanScreenTv && device.kind != CastKind::DlnaRenderer) {
                continue;
            }
            auto* item = new QListWidgetItem(m_castList);
            item->setFlags(Qt::ItemIsSelectable | Qt::ItemIsEnabled);
            item->setData(RoleId, device.id);
            item->setData(RoleTitle, device.name.isEmpty() ? QStringLiteral("(未命名设备)")
                                                           : device.name);
            // 副标题：发现详情 + 主机；不可投送时追加原因说明。
            QString subtitle = device.detail.isEmpty() ? QStringLiteral("—") : device.detail;
            if (!device.host.isEmpty() && !subtitle.contains(device.host)) {
                subtitle += QStringLiteral(" · ") + device.host;
            }
            if (!device.castable && !device.unsupportedReason.isEmpty()) {
                subtitle += QStringLiteral("（") + device.unsupportedReason +
                            QStringLiteral("，仅发现，暂不支持投送）");
            }
            item->setData(RoleSubtitle, subtitle);
            item->setData(RoleIcon, device.kind == CastKind::LanScreenTv ||
                                            device.kind == CastKind::DlnaRenderer
                                        ? QStringLiteral("device_tv")
                                        : QStringLiteral("device_pc"));

            // 类型 / 状态胶囊：优先显示投送中状态。
            QString pill;
            Token pillToken = Token::TextSecondary;
            if (dlnaCasting && device.id == m_dlnaCastingDeviceId) {
                pill = QStringLiteral("DLNA 投送中");
                pillToken = Token::Ok;
            } else if (!device.castable) {
                pill = QStringLiteral("仅发现");
                pillToken = Token::Warn;
            } else {
                switch (device.kind) {
                    case CastKind::LanScreenTv:
                        pill = QStringLiteral("TV App");
                        pillToken = Token::AccentText;
                        break;
                    case CastKind::DlnaRenderer:
                        pill = QStringLiteral("DLNA");
                        pillToken = Token::Ok;
                        break;
                    case CastKind::AirPlay:
                        pill = QStringLiteral("AirPlay");
                        pillToken = Token::Warn;
                        break;
                    case CastKind::MultiScreen:
                        pill = QStringLiteral("多屏互动");
                        pillToken = Token::Warn;
                        break;
                }
            }
            item->setData(RolePillText, pill);
            item->setData(RolePillToken, static_cast<int>(pillToken));
        }
        if (!keep.isEmpty()) {
            for (int row = 0; row < m_castList->count(); ++row) {
                if (m_castList->item(row)->data(RoleId).toString() == keep) {
                    m_castList->setCurrentRow(row);
                    break;
                }
            }
        }
        if (m_castStack) {
            m_castStack->setCurrentWidget(m_castList->count() > 0
                                              ? static_cast<QWidget*>(m_castList)
                                              : static_cast<QWidget*>(m_castEmpty));
        }
    }
    updateSecondaryActions();
}

void MainWindow::updateSecondaryActions() {
    // 扫描按钮：扫描中 / 副屏操作进行中时禁用（防抖）。
    const bool scanning = m_orchestrator && m_orchestrator->castDiscovery() &&
                          m_orchestrator->castDiscovery()->isScanning();
    if (m_scanCastBtn) {
        m_scanCastBtn->setEnabled(!scanning && !m_secondaryBusy);
        m_scanCastBtn->setText(scanning ? QStringLiteral("扫描中…") : QStringLiteral("扫描设备"));
    }
    if (m_castEmpty && m_castEmpty->findChild<QPushButton*>()) {
        m_castEmpty->findChild<QPushButton*>()->setEnabled(!scanning && !m_secondaryBusy);
    }
    // 投送按钮：仅可投送设备可点。
    if (m_castBtn) {
        const CastDevice device = selectedCastDevice();
        m_castBtn->setEnabled(!m_secondaryBusy && !device.id.isEmpty() && device.castable);
    }
    // 停止 DLNA：仅投送中可用。
    if (m_stopDlnaBtn) {
        const bool casting = m_orchestrator && m_orchestrator->isDlnaCasting();
        m_stopDlnaBtn->setEnabled(casting);
        m_stopDlnaBtn->setToolTip(casting ? QString()
                                          : QStringLiteral("当前没有进行中的 DLNA 投送"));
    }
    // 虚拟屏幕开关：配置操作进行中禁用；未安装驱动 / RDP 会话时禁用并提示原因。
    if (m_vddSwitch) {
        const bool available = m_orchestrator && m_orchestrator->secondaryDisplayAvailable();
        const bool rdp = WindowsVirtualDisplayProvider::isRemoteSession();
        m_vddSwitch->setEnabled(!m_secondaryBusy && available && !rdp);
        QString tip;
        if (!available) {
            tip = QStringLiteral("未安装虚拟显示驱动");
        } else if (rdp) {
            tip = QStringLiteral("远程桌面（RDP）会话中不可用，请在电脑本地登录后使用");
        }
        m_vddSwitch->setToolTip(tip);
    }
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

void MainWindow::refreshQuality() {
    if (!m_codecSeg || !m_resolutionSeg || !m_fpsSeg || !m_bitrateStepper) return;
    // 画质页不再依赖选中目标：直接反映「副屏默认」配置。
    m_codecSeg->setCurrent(static_cast<int>(m_defaultConfig.codec));
    m_resolutionSeg->setCurrent(qualityResolutionIndex(m_defaultConfig));
    m_fpsSeg->setCurrent(fpsIndex(m_defaultConfig.fps));
    m_bitrateStepper->setValue(qBound(2, int(m_defaultConfig.bitrateKbps / 1000), 20));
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

    const bool streaming = m_orchestrator->isDeviceStreaming(id);

    // 扩展模式要求副屏已经由用户在首页开关打开（投送/扩展模式都不再替用户开屏）。
    if (mode == SessionOrchestrator::DisplayMode::Extend &&
        !m_orchestrator->secondaryDisplayEnabled()) {
        m_modeHint->setText(QStringLiteral("扩展模式需要先在首页打开「副屏」开关。"));
        MessageDialog::present(this, QStringLiteral("无法切换到扩展模式"),
                               QStringLiteral("虚拟副屏未开启：请先在首页打开「副屏」开关，"
                                              "再选择扩展模式。\n\n已保持原显示模式。"),
                               Token::Warn);
        refreshDisplayMode();
        return;
    }

    // 设备未串流：只记偏好，立即生效于下次串流
    if (!streaming) {
        m_orchestrator->setDeviceMode(id, mode);
        if (mode == SessionOrchestrator::DisplayMode::Mirror) {
            m_orchestrator->autoReleaseSecondaryIfIdle();
            refreshSecondary();
        }
        refreshDisplayMode();
        setStatusText(mode == SessionOrchestrator::DisplayMode::Extend
                          ? QStringLiteral("已设为扩展模式，虚拟屏幕已开启（下次串流时生效）")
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
        // 成功提示与按钮恢复已由 displayModeChanged 处理器完成，不再刷新覆盖。
        // 切回复制后若已无扩展设备，applyDisplayMode 内部已自动关闭虚拟屏幕。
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

// ---------------------------------------------------------------- 副屏动作
void MainWindow::applySecondaryDisplay() {
    if (!m_orchestrator || m_secondaryBusy) return;
    m_secondaryBusy = true;
    updateSecondaryActions();
    QString error;
    // 用户主动打开首页的副屏开关：这是唯一的启用入口（投送/扩展模式都不会替用户开屏）。
    const bool ok = m_orchestrator->setSecondaryDisplayEnabled(true, &error, selectedVddSize(),
                                                              selectedVddRotation());
    m_secondaryBusy = false;
    if (ok) {
        refreshSecondary();
        // 状态文案写虚拟屏实际桌面尺寸（「只增不减」：所选档位小于当前桌面时不会缩小）
        const QSize actual = m_orchestrator->secondaryDisplayDesktopSize();
        const QSize want = selectedVddSize();
        const int actualW = (actual.isValid() && !actual.isEmpty()) ? actual.width()
                                                                     : want.width();
        const int actualH = (actual.isValid() && !actual.isEmpty()) ? actual.height()
                                                                     : want.height();
        QString text = QStringLiteral("副屏设置已应用（桌面 %1×%2 · %3°")
                           .arg(actualW)
                           .arg(actualH)
                           .arg(selectedVddRotation());
        if (actual.isValid() && !actual.isEmpty() && actual != want) {
            text += QStringLiteral("；所选输出档位 %1×%2 将按比例缩放")
                        .arg(want.width())
                        .arg(want.height());
        }
        text += QStringLiteral("）");
        setStatusText(text);
    } else {
        setStatusText(QStringLiteral("副屏启用失败"));
        refreshSecondary();  // 开关回弹到实际状态
        MessageDialog::present(this, QStringLiteral("副屏启用失败"),
                               error.isEmpty() ? QStringLiteral("虚拟副屏创建失败，请确认已安装"
                                                               "虚拟显示驱动。")
                                               : error,
                               Token::Warn);
    }
    updateSecondaryActions();
}

void MainWindow::releaseSecondaryDisplay() {
    if (!m_orchestrator || m_secondaryBusy) return;
    m_secondaryBusy = true;
    updateSecondaryActions();
    QString error;
    const bool ok = m_orchestrator->setSecondaryDisplayEnabled(false, &error);
    m_secondaryBusy = false;
    if (ok) {
        refreshSecondary();
        setStatusText(QStringLiteral("虚拟屏幕已关闭"));
    } else {
        // 常见拒绝：DLNA 投送中 / 有电视正使用虚拟副屏串流。
        setStatusText(QStringLiteral("停用副屏被拒绝"));
        refreshSecondary();  // 开关回弹到实际状态
        MessageDialog::present(this, QStringLiteral("停用副屏失败"),
                               error.isEmpty() ? QStringLiteral("当前有会话正在使用虚拟副屏，"
                                                               "请先停止投送。")
                                               : error,
                               Token::Warn);
    }
    updateSecondaryActions();
}

void MainWindow::openSystemDisplaySettings() {
    QDesktopServices::openUrl(QUrl(QStringLiteral("ms-settings:display")));
    setStatusText(QStringLiteral("已打开系统显示设置：位置/布局方向请在这里拖动虚拟屏"));
}

void MainWindow::scanCastDevices() {
    if (!m_orchestrator || !m_orchestrator->castDiscovery()) return;
    if (m_orchestrator->castDiscovery()->isScanning()) return;  // 扫描中防重复
    m_orchestrator->castDiscovery()->scan();
    updateSecondaryActions();
}

void MainWindow::openDevicePanel() {
    if (!m_orchestrator) return;
    const QString id = selectedDeviceId();
    if (id.isEmpty()) return;
    DevicePanelDialog dialog(this, m_orchestrator, m_registry, id);
    dialog.exec();
    // 面板里的动作可能改了投屏开关/显示模式/信任状态/画质偏好，整体刷新一次。
    refreshDevices();
    refreshDisplayMode();
    refreshSecondary();
    refreshDiagnostics();
    refreshSettingsState();
    updateDeviceActions();
}

void MainWindow::openCastOptions() {
    if (!m_orchestrator || m_secondaryBusy) return;
    const CastDevice device = selectedCastDevice();
    if (device.id.isEmpty()) {
        setStatusText(QStringLiteral("请先在列表中选择要投送的设备"));
        return;
    }
    if (!device.castable) {
        setStatusText(QStringLiteral("该设备暂不支持投送"));
        MessageDialog::present(this, QStringLiteral("暂不支持投送"),
                               device.unsupportedReason.isEmpty()
                                   ? QStringLiteral("该设备仅支持发现，暂不支持投送。")
                                   : device.unsupportedReason,
                               Token::Warn);
        return;
    }
    const QString detail =
        device.kind == CastKind::LanScreenTv
            ? QStringLiteral("LanScreen TV App（Android 电视）· %1").arg(device.host)
            : QStringLiteral("DLNA 接收端 · %1").arg(device.host);
    CastOptionsDialog dialog(this, device.name.isEmpty() ? device.host : device.name, detail,
                             m_orchestrator->secondaryDisplayEnabled());
    if (dialog.exec() != QDialog::Accepted) return;
    castWithOptions(device, dialog.options());
}

void MainWindow::castWithOptions(const CastDevice& device, const CastOptions& options) {
    if (!m_orchestrator || m_secondaryBusy) return;
    // 副屏只由首页开关启用：选了副屏但没开 → 明确提示，绝不替用户开屏。
    if (options.secondary && !m_orchestrator->secondaryDisplayEnabled()) {
        setStatusText(QStringLiteral("副屏未开启，无法投送副屏"));
        MessageDialog::present(this, QStringLiteral("副屏未开启"),
                               QStringLiteral("投送副屏需要先在首页打开「副屏」开关；"
                                              "也可以改选投送主屏。"),
                               Token::Warn);
        return;
    }
    const auto source = options.secondary ? SessionOrchestrator::CastSource::Secondary
                                          : SessionOrchestrator::CastSource::Primary;

    m_secondaryBusy = true;
    updateSecondaryActions();

    QString error;
    bool ok = false;
    if (device.kind == CastKind::LanScreenTv) {
        // TV App：PC 只触发电视回连并记下参数偏好（分辨率/码率/音频在 TV 回连协商时钳制）。
        SessionOrchestrator::CastPreference preference;
        preference.valid = true;
        preference.width = quint16(options.width);
        preference.height = quint16(options.height);
        preference.maxBitrateKbps = options.bitrateKbps;
        preference.audio = options.audio;
        m_orchestrator->setCastPreference(device.id, preference);
        ok = m_orchestrator->startLanScreenCast(device, source, &error);
        if (ok) {
            setStatusText(QStringLiteral("已通知电视 %1，等待电视连接（首次需在电视端确认配对）")
                              .arg(device.name.isEmpty() ? device.host : device.name));
        }
    } else if (device.kind == CastKind::DlnaRenderer) {
        StreamConfig config = m_defaultConfig;
        config.codec = Codec::H264;
        config.width = quint16(options.width);
        config.height = quint16(options.height);
        config.fps = quint8(options.fps);
        config.bitrateKbps = options.bitrateKbps;
        config.gopMs = 2000;
        config.quality = 3;
        config.audio = options.audio;
        // 副屏旋转 90/270 时桌面几何宽高与未旋转模式互换，编码尺寸必须同步转置；
        // 主屏不旋转，不需要处理。
        if (options.secondary &&
            WindowsVirtualDisplayProvider::rotationSwapsAxes(selectedVddRotation())) {
            std::swap(config.width, config.height);
        }
        ok = m_orchestrator->startDlnaCast(device, config, source, &error);
        if (ok) {
            m_dlnaCastingDeviceId = device.id;
            setStatusText(QStringLiteral("DLNA 投送已开始：%1 · %2 · 输出 %3x%4")
                              .arg(device.name.isEmpty() ? device.host : device.name,
                                   options.secondary ? QStringLiteral("副屏")
                                                     : QStringLiteral("主屏"))
                              .arg(config.width)
                              .arg(config.height));
        }
    } else {
        error = QStringLiteral("该设备类型暂不支持投送");
    }

    m_secondaryBusy = false;
    if (!ok && !error.isEmpty()) {
        MessageDialog::present(this, QStringLiteral("投送失败"), error, Token::Warn);
    }
    refreshSecondary();
    refreshCastList();
    updateSecondaryActions();
}

void MainWindow::stopDlnaCast() {
    if (!m_orchestrator) return;
    if (!m_orchestrator->isDlnaCasting()) {
        setStatusText(QStringLiteral("当前没有进行中的 DLNA 投送"));
        return;
    }
    m_orchestrator->stopDlnaCast();
    // dlnaCastStateChanged(false, …) 处理器负责状态文字、列表与按钮刷新。
    updateSecondaryActions();
}

void MainWindow::applyQuality() {
    if (!m_codecSeg || !m_resolutionSeg || !m_fpsSeg || !m_bitrateStepper) {
        return;
    }
    // 画质页是单一「副屏默认」作用域：写入 m_defaultConfig，影响之后发起的副屏投送。
    StreamConfig config = m_defaultConfig;
    config.codec = static_cast<Codec>(m_codecSeg->current());
    switch (m_resolutionSeg->current()) {
        case 0: config.width = 1920; config.height = 1080; break;
        case 1: config.width = 1280; config.height = 720; break;
        default: config.width = 960; config.height = 540; break;
    }
    config.fps = m_fpsSeg->current() == 0 ? 60 : 30;
    config.bitrateKbps = quint32(m_bitrateStepper->value() * 1000);
    m_defaultConfig = config;
    setStatusText(QStringLiteral("已保存为副屏默认画质"));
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

QString MainWindow::selectedCastId() const {
    if (!m_castList) return QString();
    if (QListWidgetItem* item = m_castList->currentItem()) {
        return item->data(RoleId).toString();
    }
    return QString();
}

CastDevice MainWindow::selectedCastDevice() const {
    if (!m_castList || !m_orchestrator || !m_orchestrator->castDiscovery()) return CastDevice();
    const QString id = selectedCastId();
    if (id.isEmpty()) return CastDevice();
    const QVector<CastDevice> devices = m_orchestrator->castDiscovery()->devices();
    for (const CastDevice& device : devices) {
        if (device.id == id) return device;
    }
    return CastDevice();
}

QSize MainWindow::selectedVddSize() const {
    switch (m_vddResolutionSeg ? m_vddResolutionSeg->current() : 0) {
        case 1: return QSize(1920, 1080);
        case 2: return QSize(1280, 720);
        case 3: return QSize(2560, 1440);
        case 4: return QSize(3840, 2160);
        default: return QSize();  // 自动：按 TV 上报的最高显示模式设置
    }
}

quint16 MainWindow::selectedVddRotation() const {
    switch (m_vddRotationSeg ? m_vddRotationSeg->current() : 0) {
        case 1: return 90;
        case 2: return 180;
        case 3: return 270;
        default: return 0;
    }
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

