#include "Widgets.h"

#include "Icons.h"

#include <QButtonGroup>
#include <QEasingCurve>
#include <QEnterEvent>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPaintEvent>
#include <QPushButton>
#include <QStyle>
#include <QVariantAnimation>
#include <QVBoxLayout>

namespace lsc {
namespace {

void watchTheme(QWidget* widget) {
    QObject::connect(ThemeSignals::instance(), &ThemeSignals::changed, widget,
                     [widget]() { widget->update(); });
}

QString pillText(PillLabel::State state) {
    switch (state) {
        case PillLabel::State::Connected: return QStringLiteral("已连接");
        case PillLabel::State::PendingConfirm: return QStringLiteral("待确认");
        case PillLabel::State::WaitingPc: return QStringLiteral("等待电脑确认");
        case PillLabel::State::RepinRequired: return QStringLiteral("需重新配对");
        case PillLabel::State::Failed: return QStringLiteral("失败");
        case PillLabel::State::Offline: return QStringLiteral("离线");
        case PillLabel::State::Scanning: return QStringLiteral("扫描中");
    }
    return QString();
}

Token pillColor(PillLabel::State state) {
    switch (state) {
        case PillLabel::State::Connected: return Token::Ok;
        case PillLabel::State::PendingConfirm: return Token::Warn;
        case PillLabel::State::WaitingPc: return Token::Warn;
        case PillLabel::State::RepinRequired: return Token::Warn;
        case PillLabel::State::Failed: return Token::Error;
        case PillLabel::State::Offline: return Token::TextSecondary;
        case PillLabel::State::Scanning: return Token::AccentText;
    }
    return Token::TextSecondary;
}

QColor pillBackground(PillLabel::State state) {
    switch (state) {
        case PillLabel::State::Connected: return Theme::withAlpha(Token::Ok, 0.15);
        case PillLabel::State::PendingConfirm:
        case PillLabel::State::WaitingPc:
        case PillLabel::State::RepinRequired: return Theme::withAlpha(Token::Warn, 0.15);
        case PillLabel::State::Failed: return Theme::withAlpha(Token::Error, 0.15);
        case PillLabel::State::Offline: return Theme::withAlpha(Token::TextTertiary, 0.12);
        case PillLabel::State::Scanning: return Theme::withAlpha(Token::Accent, 0.15);
    }
    return Theme::withAlpha(Token::TextTertiary, 0.12);
}

// C16 自绘插画：显示器轮廓 + 3 段同心弧 + 底部 40dp 基线（§6.16）。
class EmptyIllustration : public QWidget {
public:
    explicit EmptyIllustration(QWidget* parent = nullptr) : QWidget(parent) {
        setFixedSize(Theme::Metrics::EmptyIllustrationW, Theme::Metrics::EmptyIllustrationH);
        watchTheme(this);
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        const qreal sx = width() / 200.0;
        const qreal sy = height() / 160.0;
        p.scale(sx, sy);

        QPen outline(Theme::color(Token::TextTertiary));
        outline.setWidthF(2.0);
        p.setPen(outline);
        p.setBrush(Qt::NoBrush);
        p.drawRoundedRect(QRectF(30, 26, 140, 92), 16, 16);

        p.drawLine(QPointF(100, 118), QPointF(100, 132));
        p.drawLine(QPointF(74, 136), QPointF(126, 136));

        const QColor arcBase = Theme::color(Token::AccentText);
        const int radii[3] = {20, 32, 44};
        const qreal alphas[3] = {1.0, 0.6, 0.3};
        for (int i = 0; i < 3; ++i) {
            QPen arc(arcBase);
            arc.setWidthF(2.0);
            arc.setCapStyle(Qt::RoundCap);
            QColor c = arcBase;
            c.setAlphaF(alphas[i]);
            arc.setColor(c);
            p.setPen(arc);
            const QRectF box(100 - radii[i], 72 - radii[i], radii[i] * 2.0, radii[i] * 2.0);
            p.drawArc(box, 205 * 16, 130 * 16);
        }

        p.setPen(QPen(Theme::withAlpha(Token::TextTertiary, 0.35), 2.0));
        p.drawLine(QPointF(80, 150), QPointF(120, 150));
    }
};

}  // namespace

// ---------------------------------------------------------------- PageWidget
PageWidget::PageWidget(QWidget* parent) : QWidget(parent) { watchTheme(this); }

void PageWidget::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.fillRect(rect(), Theme::color(Token::BgBase));
}

// ---------------------------------------------------------------- IconView
IconView::IconView(const QString& name, int size, Token token, QWidget* parent)
    : QWidget(parent), m_name(name), m_size(size), m_token(token) {
    setFixedSize(m_size, m_size);
    watchTheme(this);
}

void IconView::setIcon(const QString& name) {
    m_name = name;
    update();
}

void IconView::setToken(Token token) {
    m_token = token;
    update();
}

void IconView::paintEvent(QPaintEvent*) {
    QPainter p(this);
    Icon::paint(p, m_name, QRectF(0, 0, m_size, m_size), Theme::color(m_token));
}

// ---------------------------------------------------------------- PillLabel
PillLabel::PillLabel(State state, QWidget* parent) : QWidget(parent), m_state(state) {
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    watchTheme(this);
}

void PillLabel::setState(State state) {
    m_state = state;
    updateGeometry();
    update();
}

QSize PillLabel::sizeHint() const {
    const QFontMetrics fm(Theme::font(TypeToken::Pill, 600));
    const int width = fm.horizontalAdvance(pillText(m_state)) +
                      2 * Theme::Metrics::PillPaddingH;
    return QSize(width, Theme::Metrics::PillHeight);
}

void PillLabel::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    const QRectF box = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    p.setPen(Qt::NoPen);
    p.setBrush(pillBackground(m_state));
    p.drawRoundedRect(box, box.height() / 2.0, box.height() / 2.0);
    p.setPen(Theme::color(pillColor(m_state)));
    p.setFont(Theme::font(TypeToken::Pill, 600));
    p.drawText(box, Qt::AlignCenter, pillText(m_state));
}

// ---------------------------------------------------------------- ToggleSwitch
ToggleSwitch::ToggleSwitch(QWidget* parent) : QAbstractButton(parent) {
    setCheckable(true);
    setCursor(Qt::PointingHandCursor);
    setFocusPolicy(Qt::StrongFocus);
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);

    m_animation = new QVariantAnimation(this);
    m_animation->setDuration(Theme::Metrics::MotionQuick);
    m_animation->setEasingCurve(QEasingCurve::OutCubic);
    QObject::connect(m_animation, &QVariantAnimation::valueChanged, this,
                     [this](const QVariant& value) {
                         m_offset = value.toReal();
                         update();
                     });
    QObject::connect(this, &QAbstractButton::toggled, this,
                     [this](bool on) { animateTo(on); });
    watchTheme(this);
}

QSize ToggleSwitch::sizeHint() const {
    return QSize(Theme::Metrics::SwitchWidth, Theme::Metrics::SwitchHeight);
}

void ToggleSwitch::animateTo(bool on) {
    m_animation->stop();
    m_animation->setStartValue(m_offset);
    m_animation->setEndValue(on ? 1.0 : 0.0);
    m_animation->start();
}

void ToggleSwitch::enterEvent(QEnterEvent* event) {
    m_hover = true;
    update();
    QAbstractButton::enterEvent(event);
}

void ToggleSwitch::leaveEvent(QEvent* event) {
    m_hover = false;
    update();
    QAbstractButton::leaveEvent(event);
}

void ToggleSwitch::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    const qreal trackW = Theme::Metrics::SwitchWidth;
    const qreal trackH = Theme::Metrics::SwitchHeight;
    const QRectF track((width() - trackW) / 2.0, (height() - trackH) / 2.0, trackW, trackH);
    const bool on = isChecked();

    // 悬停：轨道描边提亮到 accent_text（审计缺口 4，此前 m_hover 被 Q_UNUSED 丢弃）。
    // 只改描边色，不改尺寸与填充——hover 是快速颜色变化，不是缩放。
    p.setPen(QPen(m_hover ? Theme::color(Token::AccentText) : Theme::color(Token::Outline),
                  m_hover ? 1.5 : 1.0));
    p.setBrush(on ? Theme::color(Token::Accent)
                  : Theme::color(Token::BgElevated2));
    p.drawRoundedRect(track.adjusted(0.5, 0.5, -0.5, -0.5), trackH / 2.0, trackH / 2.0);

    const qreal thumb = Theme::Metrics::SwitchThumb;
    const qreal travel = trackW - 2.0 * 2.0 - thumb;
    const QRectF knob(track.left() + 2.0 + travel * m_offset, track.top() + 2.0, thumb, thumb);
    p.setPen(QPen(Theme::color(Token::Outline), 1.0));
    p.setBrush(on ? Theme::onAccent() : Theme::color(Token::BgElevated));
    p.drawEllipse(knob);

    if (hasFocus()) {
        p.setPen(QPen(Theme::color(Token::FocusRing), 2.0));
        p.setBrush(Qt::NoBrush);
        p.drawRoundedRect(track.adjusted(-3, -3, 3, 3), trackH / 2.0 + 3.0,
                          trackH / 2.0 + 3.0);
    }
}

// ---------------------------------------------------------------- SegmentedControl
SegmentedControl::SegmentedControl(const QStringList& options, QWidget* parent)
    : QWidget(parent) {
    setObjectName(QStringLiteral("SegmentBar"));
    setAttribute(Qt::WA_StyledBackground, true);
    setFixedHeight(Theme::Metrics::SegmentHeight);
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    watchTheme(this);

    auto* layout = new QHBoxLayout(this);
    layout->setContentsMargins(2, 2, 2, 2);
    layout->setSpacing(2);

    auto* group = new QButtonGroup(this);
    group->setExclusive(true);
    for (int i = 0; i < options.size(); ++i) {
        auto* button = new QPushButton(options.at(i), this);
        button->setObjectName(QStringLiteral("Segment"));
        button->setCheckable(true);
        button->setFixedHeight(Theme::Metrics::SegmentItemHeight);
        button->setCursor(Qt::PointingHandCursor);
        button->setFont(Theme::font(TypeToken::Button, 600));
        group->addButton(button, i);
        layout->addWidget(button);
        m_buttons.append(button);
    }
    if (!m_buttons.isEmpty()) m_buttons.first()->setChecked(true);

    QObject::connect(group, &QButtonGroup::idClicked, this, [this](int id) {
        if (id == m_current) return;
        m_current = id;
        if (onChanged) onChanged(id);
    });
}

void SegmentedControl::setCurrent(int index) {
    if (index < 0 || index >= m_buttons.size()) return;
    m_current = index;
    m_buttons.at(index)->setChecked(true);
}

int SegmentedControl::current() const { return m_current; }

// ---------------------------------------------------------------- Stepper
Stepper::Stepper(int minimum, int maximum, int step, int value, QWidget* parent)
    : QWidget(parent), m_minimum(minimum), m_maximum(maximum), m_step(step) {
    auto* layout = new QHBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);

    m_minus = new QPushButton(QStringLiteral("−"), this);
    m_minus->setObjectName(QStringLiteral("StepperButton"));
    m_minus->setFixedSize(Theme::Metrics::StepperButtonSize,
                          Theme::Metrics::StepperButtonSize);
    m_minus->setFont(Theme::font(TypeToken::Button, 600));
    m_minus->setCursor(Qt::PointingHandCursor);

    m_valueLabel = new QLabel(this);
    m_valueLabel->setObjectName(QStringLiteral("StepperValue"));
    m_valueLabel->setFont(Theme::font(TypeToken::Body, 600));
    m_valueLabel->setAlignment(Qt::AlignCenter);
    m_valueLabel->setMinimumWidth(Theme::Metrics::StepperValueWidth);

    m_plus = new QPushButton(QStringLiteral("+"), this);
    m_plus->setObjectName(QStringLiteral("StepperButton"));
    m_plus->setFixedSize(Theme::Metrics::StepperButtonSize,
                         Theme::Metrics::StepperButtonSize);
    m_plus->setFont(Theme::font(TypeToken::Button, 600));
    m_plus->setCursor(Qt::PointingHandCursor);

    layout->addWidget(m_minus);
    layout->addWidget(m_valueLabel);
    layout->addWidget(m_plus);

    QObject::connect(m_minus, &QPushButton::clicked, this, [this]() {
        setValue(m_value - m_step);
        if (onChanged) onChanged(m_value);
    });
    QObject::connect(m_plus, &QPushButton::clicked, this, [this]() {
        setValue(m_value + m_step);
        if (onChanged) onChanged(m_value);
    });

    m_value = qBound(m_minimum, value, m_maximum);
    updateState();
    watchTheme(this);
}

void Stepper::setValue(int value) {
    const int clamped = qBound(m_minimum, value, m_maximum);
    if (clamped == m_value) return;
    m_value = clamped;
    updateState();
}

void Stepper::updateState() {
    m_valueLabel->setText(QString::number(m_value));
    m_minus->setEnabled(m_value > m_minimum);
    m_plus->setEnabled(m_value < m_maximum);
}

// ---------------------------------------------------------------- EmptyState
EmptyState::EmptyState(const QString& title, const QString& hint, const QString& actionText,
                       QWidget* parent)
    : QWidget(parent) {
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(24, 24, 24, 24);
    layout->setSpacing(0);
    layout->addStretch(1);
    layout->addWidget(new EmptyIllustration(this), 0, Qt::AlignHCenter);
    layout->addSpacing(Theme::Metrics::EmptyTitleGap);

    auto* titleLabel = new QLabel(title, this);
    titleLabel->setObjectName(QStringLiteral("SectionTitle"));
    titleLabel->setFont(Theme::font(TypeToken::Section, 600));
    titleLabel->setAlignment(Qt::AlignCenter);
    layout->addWidget(titleLabel);

    layout->addSpacing(Theme::Metrics::EmptyHintGap);
    auto* hintLabel = new QLabel(hint, this);
    hintLabel->setObjectName(QStringLiteral("Muted"));
    hintLabel->setFont(Theme::font(TypeToken::Caption));
    hintLabel->setAlignment(Qt::AlignCenter);
    hintLabel->setWordWrap(true);
    hintLabel->setMaximumWidth(Theme::Metrics::EmptyHintMaxWidth);
    // 说明文案允许 2 行（§3.2）；显式给足两行高度，避免布局按单行裁剪。
    hintLabel->setMinimumHeight(hintLabel->fontMetrics().height() * 2 + 2);
    layout->addWidget(hintLabel, 0, Qt::AlignHCenter);

    if (!actionText.isEmpty()) {
        layout->addSpacing(Theme::Metrics::EmptyActionGap);
        m_action = new QPushButton(actionText, this);
        m_action->setObjectName(QStringLiteral("Primary"));
        m_action->setFont(Theme::font(TypeToken::Button, 600));
        m_action->setMinimumHeight(Theme::Metrics::ButtonHeight);
        m_action->setCursor(Qt::PointingHandCursor);
        QObject::connect(m_action, &QPushButton::clicked, this, [this]() {
            if (onAction) onAction();
        });
        layout->addWidget(m_action, 0, Qt::AlignHCenter);
    }
    layout->addStretch(1);
}

// ---------------------------------------------------------------- SettingRow
SettingRow::SettingRow(const QString& title, const QString& subtitle, QWidget* control,
                       QWidget* parent)
    : QWidget(parent), m_control(control) {
    setMinimumHeight(Theme::Metrics::SettingRowHeight);
    auto* layout = new QHBoxLayout(this);
    layout->setContentsMargins(16, 10, 16, 10);
    layout->setSpacing(12);

    auto* textColumn = new QVBoxLayout();
    textColumn->setContentsMargins(0, 0, 0, 0);
    textColumn->setSpacing(2);
    m_title = new QLabel(title, this);
    m_title->setObjectName(QStringLiteral("SettingTitle"));
    m_title->setFont(Theme::font(TypeToken::Body, 400));
    textColumn->addWidget(m_title);
    if (!subtitle.isEmpty()) {
        m_subtitle = new QLabel(subtitle, this);
        m_subtitle->setObjectName(QStringLiteral("Caption"));
        m_subtitle->setFont(Theme::font(TypeToken::Caption));
        m_subtitle->setWordWrap(true);
        textColumn->addWidget(m_subtitle);
    }
    layout->addLayout(textColumn, 1);
    if (control) {
        control->setParent(this);
        layout->addWidget(control, 0, Qt::AlignVCenter);
    }
    watchTheme(this);
}

void SettingRow::setDanger(bool danger) {
    m_danger = danger;
    m_title->setObjectName(danger ? QStringLiteral("Danger") : QStringLiteral("SettingTitle"));
    m_title->style()->unpolish(m_title);
    m_title->style()->polish(m_title);
    update();
}

void SettingRow::setActivator(std::function<void()> activator) {
    m_activate = std::move(activator);
    setCursor(m_activate ? Qt::PointingHandCursor : Qt::ArrowCursor);
    update();
}

void SettingRow::paintEvent(QPaintEvent*) {
    if (m_hover && m_activate) {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setPen(Qt::NoPen);
        p.setBrush(Theme::color(Token::BgElevated2));
        p.drawRoundedRect(QRectF(rect()).adjusted(6, 2, -6, -2),
                          Theme::Metrics::RadiusInput, Theme::Metrics::RadiusInput);
    }
}

void SettingRow::mouseReleaseEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton && m_activate &&
        rect().contains(event->position().toPoint())) {
        m_activate();
        event->accept();
        return;
    }
    QWidget::mouseReleaseEvent(event);
}

void SettingRow::enterEvent(QEnterEvent* event) {
    m_hover = true;
    update();
    QWidget::enterEvent(event);
}

void SettingRow::leaveEvent(QEvent* event) {
    m_hover = false;
    update();
    QWidget::leaveEvent(event);
}

// ---------------------------------------------------------------- ProgressStrip
ProgressStrip::ProgressStrip(QWidget* parent) : QWidget(parent) {
    setFixedHeight(Theme::Metrics::CodeBarHeight);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    watchTheme(this);
}

void ProgressStrip::setFraction(qreal fraction) {
    m_fraction = qBound(0.0, fraction, 1.0);
    update();
}

void ProgressStrip::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    const qreal radius = height() / 2.0;
    p.setPen(Qt::NoPen);
    p.setBrush(Theme::color(Token::BgElevated2));
    p.drawRoundedRect(QRectF(0, 0, width(), height()), radius, radius);
    if (m_fraction <= 0.0) return;
    p.setBrush(Theme::color(Token::Accent));
    p.drawRoundedRect(QRectF(0, 0, width() * m_fraction, height()), radius, radius);
}

// ---------------------------------------------------------------- CardFrame
CardFrame::CardFrame(QWidget* parent) : QFrame(parent) {
    // 不用 QSS 的 QFrame#Card：投影与圆角描边统一自绘，避免样式表与自绘叠两层。
    setObjectName(QStringLiteral("CardFrame"));
    watchTheme(this);
}

void CardFrame::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    const qreal margin = Theme::Metrics::CardShadowMargin;
    const QRectF body = QRectF(rect()).adjusted(margin, margin, -margin, -margin);
    const qreal radius = Theme::Metrics::RadiusCard;

    // 柔和投影：三层递减 alpha 的圆角矩形，向下偏移 1~3px（QPainter 无廉价模糊，用叠加近似）。
    static const qreal kShadowScale[3] = {0.55, 0.36, 0.18};
    for (int i = 0; i < 3; ++i) {
        QColor shadow = Theme::color(Token::Shadow);
        shadow.setAlphaF(qMin<qreal>(shadow.alphaF() * kShadowScale[i], 0.30));
        const qreal grow = i * 1.5;
        const qreal drop = 1.0 + i;
        p.setPen(Qt::NoPen);
        p.setBrush(shadow);
        p.drawRoundedRect(body.adjusted(-grow, -grow + drop, grow, grow + drop), radius + grow,
                          radius + grow);
    }

    p.setBrush(Theme::color(Token::BgElevated));
    p.setPen(QPen(Theme::color(Token::Outline), 1.0));
    p.drawRoundedRect(body.adjusted(0.5, 0.5, -0.5, -0.5), radius, radius);
}

// ---------------------------------------------------------------- 工厂
CardFrame* makeCard(QWidget* parent) {
    auto* card = new CardFrame(parent);
    auto* layout = new QVBoxLayout(card);
    // 卡片本体已内缩 CardShadowMargin，内容边距需叠加，否则视觉内边距会少一圈。
    const int pad = Theme::Metrics::CardPadding + Theme::Metrics::CardShadowMargin;
    layout->setContentsMargins(pad, pad, pad, pad);
    layout->setSpacing(Theme::Metrics::CardGap);
    return card;
}

QFrame* makeDivider(QWidget* parent) {
    auto* line = new QFrame(parent);
    line->setObjectName(QStringLiteral("Divider"));
    line->setFixedHeight(1);
    line->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    return line;
}

QLabel* makeLabel(const QString& text, const QString& objectName, TypeToken token,
                  int weight, QWidget* parent) {
    auto* label = new QLabel(text, parent);
    label->setObjectName(objectName);
    label->setFont(Theme::font(token, weight));
    return label;
}

IconView* makeHelpIcon(const QString& tip, QWidget* parent) {
    auto* icon = new IconView(QStringLiteral("info"), Theme::Metrics::HelpIconSize,
                              Token::TextTertiary, parent);
    icon->setToolTip(tip);
    icon->setCursor(Qt::WhatsThisCursor);
    return icon;
}

}  // namespace lsc
