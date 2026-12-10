#include "CardList.h"

#include "Icons.h"

#include <QFontMetrics>
#include <QModelIndex>
#include <QPainter>
#include <QPainterPath>
#include <QStyle>
#include <QStyleOptionViewItem>

namespace lsc {

CardListDelegate::CardListDelegate(CardListMode mode, QObject* parent)
    : QStyledItemDelegate(parent), m_mode(mode) {}

void CardListDelegate::paint(QPainter* painter, const QStyleOptionViewItem& option,
                             const QModelIndex& index) const {
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);

    const int gap = Theme::Metrics::RowGap;
    const QRectF card =
        QRectF(option.rect).adjusted(1, 0, -1, -qreal(gap));
    const bool selected = option.state & QStyle::State_Selected;
    const bool hovered = option.state & QStyle::State_MouseOver;

    // 选中态与悬停态必须可区分（审计缺口 3）：选中 = BgElevated2 + 2dp accent 描边 + 左侧竖条；
    // 悬停 = 仅底色提亮一级，不加描边。两者不再共用同一底色。
    QPainterPath shape;
    shape.addRoundedRect(card, Theme::Metrics::RadiusInput, Theme::Metrics::RadiusInput);
    painter->setPen(Qt::NoPen);
    painter->setBrush(selected ? Theme::color(Token::BgElevated2)
                               : hovered ? Theme::color(Token::BgElevated2).lighter(108)
                                         : Theme::color(Token::BgElevated));
    painter->drawPath(shape);

    painter->setBrush(Qt::NoBrush);
    if (selected) {
        painter->setPen(QPen(Theme::color(Token::Accent), 2));
    } else {
        painter->setPen(QPen(Theme::color(Token::Separator), 1));
    }
    painter->drawPath(shape);

    // 选中指示：左侧 3dp accent 竖条，与侧栏 NavButton 的选中语言一致（§6.4）
    if (selected) {
        const qreal barW = Theme::Metrics::RailAccentWidth;
        const qreal barH = Theme::Metrics::RailAccentHeight;
        const QRectF bar(card.left() + 1, card.center().y() - barH / 2.0, barW, barH);
        painter->setPen(Qt::NoPen);
        painter->setBrush(Theme::color(Token::Accent));
        painter->drawRoundedRect(bar, barW / 2.0, barW / 2.0);
    }

    // 左侧 40dp 圆形图标底
    const qreal avatar = Theme::Metrics::DeviceAvatar;
    const QRectF avatarBox(card.left() + 16, card.center().y() - avatar / 2.0, avatar, avatar);
    painter->setPen(Qt::NoPen);
    painter->setBrush(Theme::color(Token::BgElevated2));
    painter->drawEllipse(avatarBox);
    const QString iconName = index.data(RoleIcon).toString();
    Icon::paint(*painter,
                iconName.isEmpty() ? QStringLiteral("device_pc") : iconName,
                avatarBox.adjusted(9, 9, -9, -9), Theme::color(Token::TextPrimary), 1.8);

    // 右侧：设备行为胶囊 + chevron；目标行为状态点 + 文本
    qreal rightEdge = card.right() - 16;
    if (m_mode == CardListMode::Device) {
        const int chevronSize = Theme::Metrics::IconSizeSmall;
        Icon::paint(*painter, QStringLiteral("chevron_right"),
                    QRectF(rightEdge - chevronSize, card.center().y() - chevronSize / 2.0,
                           chevronSize, chevronSize),
                    Theme::color(Token::TextTertiary), 1.8);
        rightEdge -= chevronSize + Theme::Metrics::InlineGap;

        const QString pillText = index.data(RolePillText).toString();
        if (!pillText.isEmpty()) {
            const QFont pillFont = Theme::font(TypeToken::Pill, 600);
            const QFontMetrics fm(pillFont);
            const int pillW = fm.horizontalAdvance(pillText) +
                              2 * Theme::Metrics::PillPaddingH;
            const QRectF pill(rightEdge - pillW,
                              card.center().y() - Theme::Metrics::PillHeight / 2.0, pillW,
                              Theme::Metrics::PillHeight);
            const Token pillToken =
                static_cast<Token>(index.data(RolePillToken).toInt());
            painter->setPen(Qt::NoPen);
            const QColor bg = pillToken == Token::TextSecondary
                                  ? Theme::withAlpha(Token::TextTertiary, 0.12)
                                  : Theme::withAlpha(pillToken, 0.15);
            painter->setBrush(bg);
            painter->drawRoundedRect(pill, pill.height() / 2.0, pill.height() / 2.0);
            painter->setPen(Theme::color(pillToken));
            painter->setFont(pillFont);
            painter->drawText(pill, Qt::AlignCenter, pillText);
            rightEdge -= pillW + Theme::Metrics::InlineGap;
        }
    } else {
        const QString status = index.data(RoleStatusText).toString();
        if (!status.isEmpty()) {
            const QFont statusFont = Theme::font(TypeToken::Caption);
            const QFontMetrics fm(statusFont);
            const qreal textW = fm.horizontalAdvance(status);
            painter->setFont(statusFont);
            painter->setPen(Theme::color(Token::TextSecondary));
            painter->drawText(QRectF(rightEdge - textW, card.top(), textW, card.height()),
                              Qt::AlignVCenter | Qt::AlignRight, status);
            rightEdge -= textW + 6;

            const Token token = static_cast<Token>(index.data(RoleStatusToken).toInt());
            painter->setPen(Qt::NoPen);
            painter->setBrush(Theme::color(token));
            painter->drawEllipse(QPointF(rightEdge - 4, card.center().y()), 4, 4);
            rightEdge -= 8 + Theme::Metrics::InlineGap;
        }
    }

    // 主标题 / 副标题
    const qreal textLeft = avatarBox.right() + 12;
    const qreal textWidth = qMax(0.0, rightEdge - textLeft - 8);
    const QFont titleFont = Theme::font(TypeToken::Body, 600);
    const QFont subFont = Theme::font(TypeToken::Caption);
    const QFontMetrics titleFm(titleFont);
    const QFontMetrics subFm(subFont);
    const int titleH = titleFm.height();
    const int subH = subFm.height();
    const int spacing = 2;
    const qreal startY = card.center().y() - (titleH + spacing + subH) / 2.0;

    const QString title = index.data(RoleTitle).toString();
    painter->setFont(titleFont);
    painter->setPen(Theme::color(Token::TextPrimary));
    painter->drawText(QRectF(textLeft, startY, textWidth, titleH),
                      Qt::AlignVCenter | Qt::AlignLeft,
                      titleFm.elidedText(title, Qt::ElideRight, int(textWidth)));

    const QString subtitle = index.data(RoleSubtitle).toString();
    painter->setFont(subFont);
    painter->setPen(Theme::color(Token::TextSecondary));
    painter->drawText(QRectF(textLeft, startY + titleH + spacing, textWidth, subH),
                      Qt::AlignVCenter | Qt::AlignLeft,
                      subFm.elidedText(subtitle, Qt::ElideRight, int(textWidth)));

    // 焦点环：选中时不再抑制（审计缺口 3）——键盘用户选中行仍需可见焦点指示。
    // 选中行已有 2dp accent 描边，焦点环内缩 4dp 画在描边内侧，两者不重叠。
    if (option.state & QStyle::State_HasFocus) {
        painter->setBrush(Qt::NoBrush);
        painter->setPen(QPen(Theme::color(Token::FocusRing), 2));
        painter->drawRoundedRect(card.adjusted(4, 4, -4, -4), 8, 8);
    }

    painter->restore();
}

QSize CardListDelegate::sizeHint(const QStyleOptionViewItem&, const QModelIndex&) const {
    return QSize(0, Theme::Metrics::RowHeight + Theme::Metrics::RowGap);
}

}  // namespace lsc
