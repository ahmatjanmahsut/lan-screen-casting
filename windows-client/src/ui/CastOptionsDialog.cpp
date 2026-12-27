#include "CastOptionsDialog.h"

#include "Theme.h"
#include "Widgets.h"

#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QSettings>
#include <QVBoxLayout>

namespace lsc {
namespace {

constexpr int kCardWidth = 520;
constexpr int kCardMinHeight = 400;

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

}  // namespace

CastOptionsDialog::CastOptionsDialog(QWidget* parent, const QString& deviceName,
                                     const QString& deviceDetail, bool secondaryAvailable)
    : OverlayDialog(parent, kCardWidth, kCardMinHeight) {
    auto* titleLabel = new QLabel(
        deviceName.isEmpty() ? QStringLiteral("投送到设备") : QStringLiteral("投送到「%1」").arg(deviceName),
        this);
    titleLabel->setObjectName(QStringLiteral("SectionTitle"));
    titleLabel->setFont(Theme::font(TypeToken::Section, 600));
    titleLabel->setWordWrap(true);
    cardLayout()->addWidget(titleLabel);

    if (!deviceDetail.isEmpty()) {
        auto* detailLabel = new QLabel(deviceDetail, this);
        detailLabel->setObjectName(QStringLiteral("Caption"));
        detailLabel->setFont(Theme::font(TypeToken::Caption));
        detailLabel->setWordWrap(true);
        cardLayout()->addWidget(detailLabel);
    }

    // 上次的选择记住（QSettings，与副屏页/主题持久化同一命名空间）。
    QSettings settings;
    const int savedSource = qBound(0, settings.value(QStringLiteral("cast/source"), 0).toInt(), 1);
    const int savedResolution =
        qBound(0, settings.value(QStringLiteral("cast/resolution"), 0).toInt(), 3);
    const int savedBitrate = qBound(0, settings.value(QStringLiteral("cast/bitrate"), 2).toInt(), 5);
    const int savedFps = qBound(0, settings.value(QStringLiteral("cast/fps"), 0).toInt(), 1);
    const bool savedAudio = settings.value(QStringLiteral("cast/audio"), true).toBool();

    m_sourceSeg = new SegmentedControl({QStringLiteral("主屏"), QStringLiteral("副屏")}, this);
    m_sourceSeg->setCurrent(savedSource);
    cardLayout()->addWidget(makeRow(QStringLiteral("投送源"), m_sourceSeg, this));

    m_sourceHint = new QLabel(this);
    m_sourceHint->setObjectName(QStringLiteral("Muted"));
    m_sourceHint->setFont(Theme::font(TypeToken::Caption));
    m_sourceHint->setWordWrap(true);
    cardLayout()->addWidget(m_sourceHint);

    m_resolutionSeg = new SegmentedControl(
        {QStringLiteral("1920×1080"), QStringLiteral("1280×720"), QStringLiteral("2560×1440"),
         QStringLiteral("3840×2160")},
        this);
    m_resolutionSeg->setCurrent(savedResolution);
    cardLayout()->addWidget(makeRow(QStringLiteral("分辨率"), m_resolutionSeg, this));

    m_bitrateSeg = new SegmentedControl(
        {QStringLiteral("4 Mbps"), QStringLiteral("8 Mbps"), QStringLiteral("12 Mbps"),
         QStringLiteral("20 Mbps"), QStringLiteral("30 Mbps"), QStringLiteral("50 Mbps")},
        this);
    m_bitrateSeg->setCurrent(savedBitrate);
    cardLayout()->addWidget(makeRow(QStringLiteral("码率"), m_bitrateSeg, this));

    m_fpsSeg = new SegmentedControl({QStringLiteral("30 帧"), QStringLiteral("60 帧")}, this);
    m_fpsSeg->setCurrent(savedFps);
    cardLayout()->addWidget(makeRow(QStringLiteral("帧率"), m_fpsSeg, this));

    m_audioSwitch = new ToggleSwitch(this);
    m_audioSwitch->setChecked(savedAudio);
    cardLayout()->addWidget(makeRow(QStringLiteral("推送系统音频"), m_audioSwitch, this));

    const auto refreshHint = [this, secondaryAvailable]() {
        const bool secondary = m_sourceSeg->current() == 1;
        if (!secondary) {
            m_sourceHint->setText(QStringLiteral("主屏：镜像本机主显示器，不需要开启副屏。"));
        } else if (secondaryAvailable) {
            m_sourceHint->setText(QStringLiteral("副屏：采集首页开关开启的虚拟显示器。"));
        } else {
            m_sourceHint->setText(QStringLiteral(
                "副屏尚未开启：请先在首页打开「副屏」开关，否则无法投送副屏。"));
        }
    };
    m_sourceSeg->onChanged = [refreshHint](int) { refreshHint(); };
    refreshHint();

    cardLayout()->addStretch(1);

    auto* cancel = new QPushButton(QStringLiteral("取消"), this);
    cancel->setObjectName(QStringLiteral("Text"));
    cancel->setFont(Theme::font(TypeToken::Button, 600));
    cancel->setMinimumHeight(Theme::Metrics::ButtonHeight);
    cancel->setCursor(Qt::PointingHandCursor);

    auto* confirm = new QPushButton(QStringLiteral("开始投送"), this);
    confirm->setObjectName(QStringLiteral("Primary"));
    confirm->setFont(Theme::font(TypeToken::Button, 600));
    confirm->setMinimumHeight(Theme::Metrics::ButtonHeight);
    confirm->setCursor(Qt::PointingHandCursor);

    auto* buttons = new QHBoxLayout();
    buttons->setContentsMargins(0, 0, 0, 0);
    buttons->setSpacing(Theme::Metrics::InlineGap);
    buttons->addWidget(cancel);
    buttons->addStretch(1);
    buttons->addWidget(confirm);
    cardLayout()->addLayout(buttons);

    QObject::connect(cancel, &QPushButton::clicked, this, [this]() { reject(); });
    QObject::connect(confirm, &QPushButton::clicked, this, [this]() {
        QSettings s;
        s.setValue(QStringLiteral("cast/source"), m_sourceSeg->current());
        s.setValue(QStringLiteral("cast/resolution"), m_resolutionSeg->current());
        s.setValue(QStringLiteral("cast/bitrate"), m_bitrateSeg->current());
        s.setValue(QStringLiteral("cast/fps"), m_fpsSeg->current());
        s.setValue(QStringLiteral("cast/audio"), m_audioSwitch->isChecked());
        accept();
    });

    // 与其它对话框一致：默认焦点 = 取消（回车不会误触发投送）；Esc = 取消。
    cancel->setDefault(true);
    cancel->setAutoDefault(true);
    confirm->setAutoDefault(false);
    confirm->setDefault(false);
    cancel->setFocus();
}

CastOptions CastOptionsDialog::options() const {
    CastOptions options;
    options.secondary = m_sourceSeg && m_sourceSeg->current() == 1;
    const int res = m_resolutionSeg ? qBound(0, m_resolutionSeg->current(), 3) : 0;
    options.width = kResolutions[res].width;
    options.height = kResolutions[res].height;
    const int bitrate = m_bitrateSeg ? qBound(0, m_bitrateSeg->current(), 5) : 2;
    options.bitrateKbps = kBitrates[bitrate];
    const int fps = m_fpsSeg ? qBound(0, m_fpsSeg->current(), 1) : 0;
    options.fps = kFpsOptions[fps];
    options.audio = m_audioSwitch && m_audioSwitch->isChecked();
    return options;
}

}  // namespace lsc
