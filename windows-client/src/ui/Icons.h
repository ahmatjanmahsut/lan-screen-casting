#pragma once
// Material Symbols 语义图标的轻量矢量实现（C23）。
// 以 24×24 画布、2dp 描边绘制，颜色由调用方从 Theme 语义色传入；
// 不引入位图，也不写死色值。语义名与 docs/ui-design-spec.md §6.23 一致。

#include <QColor>
#include <QPixmap>
#include <QString>

class QPainter;
class QRectF;

namespace lsc {
namespace Icon {

void paint(QPainter& painter, const QString& name, const QRectF& box, const QColor& color,
           qreal stroke = 2.0);
QPixmap pixmap(const QString& name, int size, const QColor& color, qreal dpr = 1.0);
QString forDevice(const QString& modelOrName);

}  // namespace Icon
}  // namespace lsc
