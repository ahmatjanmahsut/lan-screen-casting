#include "DevicePanelDialog.h"

#include "Dialogs.h"
#include "Theme.h"
#include "Widgets.h"

#include "core/DeviceRegistry.h"
#include "core/SessionOrchestrator.h"

#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QSettings>
#include <QVBoxLayout>

namespace lsc {
namespace {

constexpr int kCardWidth = 560;
constexpr int kCardMinHeight = 520;

struct ResolutionTier {
    int width;
    int height;
};

constexpr ResolutionTier kResolutions[] = {{1920, 1080}, {1280, 720}, {2560, 1440}, {3840, 2160}};
constexpr quint32 kBitrates[] = {4000, 8000, 12000, 20000, 30000, 50000};
constexpr int kFpsOptions[] = {30, 60};

QWidget* makeRow(const QString& title, QWidget* control, QWidget* parent) {
    auto* row = new QWidget(parent);
    auto* layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(Theme::Metrics::InlineGap);
    layout->addWidget(makeLabel(title, QStringLiteral("Value"), TypeToken::Body, 600, row));
    layout->addStretch(1);
    layout->addWidget(control);
    return row;
}

QPushButton* makeActionButton(const QString& text, const char* objectName, QWidget* parent) {
    auto* button = new QPushButton(text, parent);
    button->setObjectName(QString::fromLatin1(objectName));
    button->setFont(Theme::font(TypeToken::Button, 600));
    button->setMinimumHeight(Theme::Metrics::ButtonHeight);
    button->setCursor(Qt::PointingHandCursor);
    return button;
}

}  // namespace

DevicePanelDialog::DevicePanelDialog(QWidget* parent, SessionOrchestrator* orchestrator,
                                     DeviceRegistry* registry, const QString& deviceId)
    : OverlayDialog(parent, kCardWidth, kCardMinHeight),
      m_orchestrator(orchestrator),
      m_registry(registry),
      m_deviceId(deviceId) {
    m_titleLabel = new QLabel(this);
    m_titleLabel->setObjectName(QStringLiteral("SectionTitle"));
    m_titleLabel->setFont(Theme::font(TypeToken::Section, 600));
    m_titleLabel->setWordWrap(true);
    cardLayout()->addWidget(m_titleLabel);

    m_statusLabel = new QLabel(this);
    m_statusLabel->setObjectName(QStringLiteral("Caption"));
    m_statusLabel->setFont(Theme::font(TypeToken::Body, 600));
    cardLayout()->addWidget(m_statusLabel);

    m_detailLabel = new QLabel(this);
    m_detailLabel->setObjectName(QStringLiteral("Muted"));
    m_detailLabel->setFont(Theme::font(TypeToken::Caption));
    m_detailLabel->setWordWrap(true);
    cardLayout()->addWidget(m_detailLabel);

    // ---- 投屏开关 ----
    m_castSwitch = new ToggleSwitch(this);
    cardLayout()->addWidget(makeRow(QStringLiteral("投屏"), m_castSwitch, this));
    m_castHint = new QLabel(this);
    m_castHint->setObjectName(QStringLiteral("Muted"));
    m_castHint->setFont(Theme::font(TypeToken::Caption));
    m_castHint->setWordWrap(true);
    cardLayout()->addWidget(m_castHint);
    connect(m_castSwitch, &QAbstractButton::toggled, this,
            [this](bool on) { onCastToggled(on); });

    // ---- 显示模式 ----
    m_modeSeg = new SegmentedControl({QStringLiteral("复制"), QStringLiteral("扩展")}, this);
    cardLayout()->addWidget(makeRow(QStringLiteral("显示模式"), m_modeSeg, this));
    m_modeSeg->onChanged = [this](int index) { onModeChanged(index); };

    // ---- 音频开关 ----
    m_audioSwitch = new ToggleSwitch(this);
    cardLayout()->addWidget(makeRow(QStringLiteral("推送系统音频"), m_audioSwitch, this));
    m_audioHint = new QLabel(this);
    m_audioHint->setObjectName(QStringLiteral("Muted"));
    m_audioHint->setFont(Theme::font(TypeToken::Caption));
    m_audioHint->setWordWrap(true);
    cardLayout()->addWidget(m_audioHint);
    connect(m_audioSwitch, &QAbstractButton::toggled, this,
            [this](bool on) { onAudioToggled(on); });

    // ---- 画质（下次起播生效）----
    cardLayout()->addWidget(makeLabel(QStringLiteral("画质（下次起播生效）"),
                                      QStringLiteral("Muted"), TypeToken::Caption, 600, this));
    QSettings settings;
    m_resolutionSeg = new SegmentedControl(
        {QStringLiteral("1920×1080"), QStringLiteral("1280×720"), QStringLiteral("2560×1440"),
         QStringLiteral("3840×2160")},
        this);
    m_resolutionSeg->setCurrent(
        qBound(0, settings.value(QStringLiteral("cast/resolution"), 0).toInt(), 3));
    cardLayout()->addWidget(makeRow(QStringLiteral("分辨率"), m_resolutionSeg, this));

    m_bitrateSeg = new SegmentedControl(
        {QStringLiteral("4 Mbps"), QStringLiteral("8 Mbps"), QStringLiteral("12 Mbps"),
         QStringLiteral("20 Mbps"), QStringLiteral("30 Mbps"), QStringLiteral("50 Mbps")},
        this);
    m_bitrateSeg->setCurrent(qBound(0, settings.value(QStringLiteral("cast/bitrate"), 2).toInt(), 5));
    cardLayout()->addWidget(makeRow(QStringLiteral("码率上限"), m_bitrateSeg, this));

    m_fpsSeg = new SegmentedControl({QStringLiteral("30 帧"), QStringLiteral("60 帧")}, this);
    m_fpsSeg->setCurrent(qBound(0, settings.value(QStringLiteral("cast/fps"), 0).toInt(), 1));
    cardLayout()->addWidget(makeRow(QStringLiteral("帧率"), m_fpsSeg, this));

    m_resolutionSeg->onChanged = [this](int) { applyQuality(); };
    m_bitrateSeg->onChanged = [this](int) { applyQuality(); };
    m_fpsSeg->onChanged = [this](int) { applyQuality(); };

    // ---- 设备管理 ----
    auto* manageRow = new QWidget(this);
    auto* manageLayout = new QHBoxLayout(manageRow);
    manageLayout->setContentsMargins(0, 0, 0, 0);
    manageLayout->setSpacing(Theme::Metrics::InlineGap);
    m_trustBtn = makeActionButton(QStringLiteral("信任"), "Secondary", manageRow);
    m_blockBtn = makeActionButton(QStringLiteral("阻止"), "Secondary", manageRow);
    m_autoAllowBtn = makeActionButton(QStringLiteral("始终允许"), "Secondary", manageRow);
    m_disconnectBtn = makeActionButton(QStringLiteral("断开连接"), "Secondary", manageRow);
    manageLayout->addWidget(m_trustBtn);
    manageLayout->addWidget(m_blockBtn);
    manageLayout->addWidget(m_autoAllowBtn);
    manageLayout->addStretch(1);
    manageLayout->addWidget(m_disconnectBtn);
    cardLayout()->addWidget(manageRow);

    connect(m_trustBtn, &QPushButton::clicked, this, &DevicePanelDialog::onTrust);
    connect(m_blockBtn, &QPushButton::clicked, this, &DevicePanelDialog::onBlock);
    connect(m_autoAllowBtn, &QPushButton::clicked, this, &DevicePanelDialog::onAutoAllow);
    connect(m_disconnectBtn, &QPushButton::clicked, this, &DevicePanelDialog::onDisconnect);

    cardLayout()->addStretch(1);

    auto* forgetBtn = makeActionButton(QStringLiteral("移除并忘记"), "Danger", this);
    auto* closeBtn = makeActionButton(QStringLiteral("关闭"), "Primary", this);
    auto* buttons = new QHBoxLayout();
    buttons->setContentsMargins(0, 0, 0, 0);
    buttons->setSpacing(Theme::Metrics::InlineGap);
    buttons->addWidget(forgetBtn);
    buttons->addStretch(1);
    buttons->addWidget(closeBtn);
    cardLayout()->addLayout(buttons);

    connect(forgetBtn, &QPushButton::clicked, this, &DevicePanelDialog::onForget);
    connect(closeBtn, &QPushButton::clicked, this, [this]() { accept(); });
    closeBtn->setDefault(true);
    closeBtn->setFocus();

    refresh();
}

void DevicePanelDialog::refresh() {
    const DeviceRecord* record = m_registry ? m_registry->find(m_deviceId) : nullptr;
    const bool online = m_orchestrator && m_orchestrator->isDeviceOnline(m_deviceId);
    const bool streaming = m_orchestrator && m_orchestrator->isDeviceStreaming(m_deviceId);
    const bool castEnabled = !m_orchestrator || m_orchestrator->deviceCastEnabled(m_deviceId);
    const bool audioEnabled = !m_orchestrator || m_orchestrator->deviceAudioEnabled(m_deviceId);
    const bool blocked = record && record->blocked();

    const QString name = record && !record->name.isEmpty() ? record->name
                                                           : QStringLiteral("(未命名设备)");
    m_titleLabel->setText(name);

    QString status;
    if (blocked) {
        status = QStringLiteral("已阻止");
    } else if (!castEnabled) {
        status = QStringLiteral("投屏已暂停");
    } else if (streaming) {
        status = QStringLiteral("投屏中");
    } else if (online) {
        status = QStringLiteral("已连接");
    } else if (record && record->state == DeviceState::PendingApproval) {
        status = QStringLiteral("待确认");
    } else if (record && record->trusted()) {
        status = QStringLiteral("已配对（当前离线）");
    } else {
        status = QStringLiteral("离线");
    }
    m_statusLabel->setText(status);

    QStringList detail;
    if (record && !record->ip.isEmpty()) detail << record->ip;
    if (record && !record->model.isEmpty()) detail << record->model;
    if (record) {
        detail << (record->autoAllow ? QStringLiteral("始终允许") : QStringLiteral("每次确认"));
    }
    m_detailLabel->setText(detail.join(QStringLiteral(" · ")));

    m_castHint->setText(castEnabled
                            ? QStringLiteral("开：允许该设备投屏；关闭后会停止投屏并拒绝它再次起播。")
                            : QStringLiteral("关：已停止投屏并拒绝该设备再次起播；重新打开后恢复。"));
    const bool audioAvailable = m_orchestrator && m_orchestrator->audioAvailable();
    if (!audioAvailable) {
        m_audioHint->setText(QStringLiteral("本机当前不支持音频推送（缺少 Opus 编码器）。"));
    } else {
        m_audioHint->setText(audioEnabled ? QStringLiteral("开：向该设备推送系统音频。")
                                          : QStringLiteral("关：不向该设备推送音频。"));
    }

    // 程序同步控件状态：ToggleSwitch 的滑块动画挂在 toggled 上，不能用 QSignalBlocker 静默，
    // 用同步标志忽略回调即可。
    m_syncing = true;
    if (m_castSwitch->isChecked() != castEnabled) m_castSwitch->setChecked(castEnabled);
    if (m_audioSwitch->isChecked() != audioEnabled) m_audioSwitch->setChecked(audioEnabled);
    if (m_orchestrator) {
        const auto mode = m_orchestrator->displayMode(m_deviceId);
        m_modeSeg->setCurrent(mode == SessionOrchestrator::DisplayMode::Extend ? 1 : 0);
    }
    m_syncing = false;

    m_audioSwitch->setEnabled(audioAvailable);
    m_disconnectBtn->setEnabled(online);
    m_trustBtn->setEnabled(!blocked);
    m_blockBtn->setEnabled(!blocked);
    if (record) {
        m_autoAllowBtn->setText(record->autoAllow ? QStringLiteral("改为每次确认")
                                                  : QStringLiteral("改为始终允许"));
    }
}

void DevicePanelDialog::onCastToggled(bool on) {
    if (m_syncing || !m_orchestrator) return;
    QString error;
    const bool ok = m_orchestrator->setDeviceCastEnabled(m_deviceId, on, &error);
    if (!ok) {
        MessageDialog::present(this, QStringLiteral("投屏开关操作失败"),
                               error.isEmpty() ? QStringLiteral("未知错误") : error, Token::Warn);
    } else if (!error.isEmpty()) {
        // 开关本身已生效，只是没能替用户触发电视端回连：作为提示而不是失败。
        MessageDialog::present(this, QStringLiteral("投屏开关已打开"), error, Token::AccentText);
    }
    refresh();
}

void DevicePanelDialog::onModeChanged(int index) {
    if (m_syncing || !m_orchestrator) return;
    const auto mode = index == 1 ? SessionOrchestrator::DisplayMode::Extend
                                 : SessionOrchestrator::DisplayMode::Mirror;
    QString error;
    bool ok = true;
    // 在线（有会话）时即时切换并重建采集/编码；离线只记偏好，下次串流生效。
    if (m_orchestrator->isDeviceOnline(m_deviceId)) {
        ok = m_orchestrator->applyDisplayMode(m_deviceId, mode, &error);
    } else {
        ok = m_orchestrator->setDeviceMode(m_deviceId, mode);
        if (!ok) error = QStringLiteral("无法保存显示模式偏好");
    }
    if (!ok) {
        MessageDialog::present(this, QStringLiteral("显示模式切换失败"),
                               error.isEmpty() ? QStringLiteral("未知错误") : error, Token::Warn);
    }
    refresh();
}

void DevicePanelDialog::onAudioToggled(bool on) {
    if (m_syncing || !m_orchestrator) return;
    QString error;
    if (!m_orchestrator->setDeviceAudioEnabled(m_deviceId, on, &error)) {
        MessageDialog::present(this, QStringLiteral("音频开关操作失败"),
                               error.isEmpty() ? QStringLiteral("未知错误") : error, Token::Warn);
    }
    applyQuality();
    refresh();
}

void DevicePanelDialog::applyQuality() {
    if (m_syncing || !m_orchestrator) return;
    const int res = qBound(0, m_resolutionSeg->current(), 3);
    const int bitrate = qBound(0, m_bitrateSeg->current(), 5);
    SessionOrchestrator::CastPreference preference;
    preference.valid = true;
    preference.width = quint16(kResolutions[res].width);
    preference.height = quint16(kResolutions[res].height);
    preference.maxBitrateKbps = kBitrates[bitrate];
    preference.audio = m_orchestrator->deviceAudioEnabled(m_deviceId);
    m_orchestrator->setCastPreference(m_deviceId, preference);

    QSettings settings;
    settings.setValue(QStringLiteral("cast/resolution"), res);
    settings.setValue(QStringLiteral("cast/bitrate"), bitrate);
    settings.setValue(QStringLiteral("cast/fps"), qBound(0, m_fpsSeg->current(), 1));
}

void DevicePanelDialog::onTrust() {
    if (!m_registry) return;
    m_registry->setTrusted(m_deviceId, true);
    refresh();
}

void DevicePanelDialog::onBlock() {
    if (!m_registry) return;
    m_registry->setBlocked(m_deviceId, true);
    refresh();
}

void DevicePanelDialog::onAutoAllow() {
    if (!m_registry) return;
    if (const DeviceRecord* record = m_registry->find(m_deviceId)) {
        m_registry->setAutoAllow(m_deviceId, !record->autoAllow);
    }
    refresh();
}

void DevicePanelDialog::onDisconnect() {
    if (!m_orchestrator) return;
    m_orchestrator->disconnectDevice(m_deviceId);
    refresh();
}

void DevicePanelDialog::onForget() {
    if (!m_orchestrator) return;
    QString name = m_deviceId;
    if (m_registry) {
        if (const DeviceRecord* record = m_registry->find(m_deviceId);
            record && !record->name.isEmpty()) {
            name = record->name;
        }
    }
    DangerConfirmDialog confirm(this, QStringLiteral("移除并忘记？"),
                               QStringLiteral("「%1」将被移除；下次连接需要重新配对。").arg(name),
                               QStringLiteral("移除并忘记"));
    if (confirm.exec() == QDialog::Accepted) {
        m_orchestrator->forgetDevice(m_deviceId);
        accept();
    }
}

}  // namespace lsc
