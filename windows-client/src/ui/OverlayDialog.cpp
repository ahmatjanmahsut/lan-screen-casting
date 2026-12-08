#include "OverlayDialog.h"

#include "Theme.h"

#include <QAbstractAnimation>
#include <QEasingCurve>
#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QPaintEvent>
#include <QPainter>
#include <QPropertyAnimation>
#include <QScreen>
#include <QShowEvent>
#include <QVBoxLayout>

namespace lsc {

OverlayDialog::OverlayDialog(QWidget* parent, int cardWidth, int cardMinHeight)
    : QDialog(parent), m_cardWidth(cardWidth), m_cardMinHeight(cardMinHeight) {
    setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint);
    setAttribute(Qt::WA_TranslucentBackground, true);
    setModal(true);
    setObjectName(QStringLiteral("DialogRoot"));

    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(24, 24, 24, 24);
    outer->setSpacing(0);
    outer->addStretch(1);

    auto* row = new QHBoxLayout();
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(0);
    row->addStretch(1);

    m_card = new QFrame(this);
    m_card->setObjectName(QStringLiteral("DialogCard"));
    m_card->setFixedWidth(m_cardWidth);
    m_card->setMinimumHeight(m_cardMinHeight);
    m_cardLayout = new QVBoxLayout(m_card);
    m_cardLayout->setContentsMargins(Theme::Metrics::DialogPadding,
                                     Theme::Metrics::DialogPadding,
                                     Theme::Metrics::DialogPadding,
                                     Theme::Metrics::DialogPadding);
    m_cardLayout->setSpacing(Theme::space(4));
    row->addWidget(m_card, 0, Qt::AlignCenter);
    row->addStretch(1);

    outer->addLayout(row);
    outer->addStretch(1);

    Theme::apply(this);
    QObject::connect(ThemeSignals::instance(), &ThemeSignals::changed, this,
                     [this]() { update(); });
}

void OverlayDialog::showEvent(QShowEvent* event) {
    QDialog::showEvent(event);
    if (QWidget* anchor = parentWidget() ? parentWidget()->window() : nullptr) {
        setGeometry(anchor->frameGeometry());
    } else {
        adjustSize();
        const QSize minimumSize(cardWidth() + 48, cardMinHeight() + 48);
        resize(size().expandedTo(minimumSize));
        if (QScreen* screen = QGuiApplication::primaryScreen()) {
            const QRect available = screen->availableGeometry();
            move(available.center() - rect().center());
        }
    }
    setWindowOpacity(0.0);
    auto* animation = new QPropertyAnimation(this, "windowOpacity", this);
    animation->setDuration(Theme::Metrics::MotionStandard);
    animation->setStartValue(0.0);
    animation->setEndValue(1.0);
    animation->setEasingCurve(QEasingCurve::OutCubic);
    animation->start(QAbstractAnimation::DeleteWhenStopped);
}

void OverlayDialog::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.fillRect(rect(), Theme::color(Token::Scrim));
}

}  // namespace lsc
