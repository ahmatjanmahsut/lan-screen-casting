#pragma once
// C21：卡片式数据行 delegate（替代裸表格控件）。
// 行高 72dp、圆角 12dp、间距 8dp；悬停 bg_elevated_2，选中 1dp accent 描边。

#include "Theme.h"

#include <QStyledItemDelegate>

namespace lsc {

enum CardRole {
    RoleTitle = Qt::UserRole + 1,
    RoleSubtitle,
    RoleId,
    RoleIcon,
    RolePillText,
    RolePillToken,
    RoleStatusText,
    RoleStatusToken
};

enum class CardListMode { Device, Target };

class CardListDelegate : public QStyledItemDelegate {
public:
    explicit CardListDelegate(CardListMode mode, QObject* parent = nullptr);

    void paint(QPainter* painter, const QStyleOptionViewItem& option,
               const QModelIndex& index) const override;
    QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override;

private:
    CardListMode m_mode = CardListMode::Device;
};

}  // namespace lsc
