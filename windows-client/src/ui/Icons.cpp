#include "Icons.h"

#include "Theme.h"

#include <QPainter>
#include <QPainterPath>
#include <QPolygonF>
#include <QRectF>

#include <cmath>
#include <initializer_list>

namespace lsc {
namespace Icon {
namespace {

QPainterPath polyline(std::initializer_list<QPointF> points) {
    QPainterPath path;
    bool first = true;
    for (const QPointF& p : points) {
        if (first) {
            path.moveTo(p);
            first = false;
        } else {
            path.lineTo(p);
        }
    }
    return path;
}

QPainterPath triangle(qreal x1, qreal y1, qreal x2, qreal y2, qreal x3, qreal y3) {
    QPainterPath path;
    path.moveTo(x1, y1);
    path.lineTo(x2, y2);
    path.lineTo(x3, y3);
    path.closeSubpath();
    return path;
}

}  // namespace

void paint(QPainter& painter, const QString& name, const QRectF& box, const QColor& color,
           qreal stroke) {
    if (!painter.isActive() || box.width() <= 0.0) return;

    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.translate(box.topLeft());
    const qreal scale = box.width() / 24.0;
    painter.scale(scale, scale);

    QPen pen(color);
    pen.setWidthF(stroke);
    pen.setCapStyle(Qt::RoundCap);
    pen.setJoinStyle(Qt::RoundJoin);
    painter.setPen(pen);
    painter.setBrush(Qt::NoBrush);

    const QColor fill = color;

    if (name == QStringLiteral("device_tv")) {
        painter.drawRoundedRect(QRectF(3, 5, 18, 12), 2, 2);
        painter.drawLine(QPointF(9, 21), QPointF(15, 21));
        painter.drawLine(QPointF(12, 17), QPointF(12, 21));
    } else if (name == QStringLiteral("device_pc")) {
        painter.drawRoundedRect(QRectF(3, 4, 18, 12), 2, 2);
        painter.drawLine(QPointF(12, 16), QPointF(12, 20));
        painter.drawLine(QPointF(8, 20), QPointF(16, 20));
    } else if (name == QStringLiteral("device_phone")) {
        painter.drawRoundedRect(QRectF(8, 3, 8, 18), 2.5, 2.5);
        painter.drawPoint(QPointF(12, 18));
    } else if (name == QStringLiteral("device_tablet")) {
        painter.drawRoundedRect(QRectF(5, 4, 14, 16), 2, 2);
        painter.drawPoint(QPointF(12, 18));
    } else if (name == QStringLiteral("nav_devices")) {
        painter.drawRoundedRect(QRectF(2, 4, 12, 9), 1.5, 1.5);
        painter.drawLine(QPointF(6, 16), QPointF(10, 16));
        painter.drawLine(QPointF(8, 13), QPointF(8, 16));
        painter.drawRoundedRect(QRectF(15, 8, 7, 12), 1.8, 1.8);
        painter.drawPoint(QPointF(18.5, 18));
    } else if (name == QStringLiteral("layout")) {
        painter.drawRoundedRect(QRectF(3, 3, 7, 7), 1.8, 1.8);
        painter.drawRoundedRect(QRectF(14, 3, 7, 7), 1.8, 1.8);
        painter.drawRoundedRect(QRectF(3, 14, 7, 7), 1.8, 1.8);
        painter.drawRoundedRect(QRectF(14, 14, 7, 7), 1.8, 1.8);
    } else if (name == QStringLiteral("quality")) {
        painter.drawLine(QPointF(3, 6), QPointF(21, 6));
        painter.drawLine(QPointF(3, 12), QPointF(21, 12));
        painter.drawLine(QPointF(3, 18), QPointF(21, 18));
        painter.setBrush(fill);
        painter.setPen(Qt::NoPen);
        painter.drawEllipse(QPointF(16, 6), 2.2, 2.2);
        painter.drawEllipse(QPointF(8, 12), 2.2, 2.2);
        painter.drawEllipse(QPointF(17, 18), 2.2, 2.2);
    } else if (name == QStringLiteral("diagnostics")) {
        painter.drawRoundedRect(QRectF(3, 4, 18, 13), 2, 2);
        painter.drawPath(polyline({QPointF(5.5, 11), QPointF(8.5, 11), QPointF(10.5, 8),
                                  QPointF(12.5, 14), QPointF(14.5, 11), QPointF(18.5, 11)}));
        painter.drawLine(QPointF(12, 17), QPointF(12, 20));
        painter.drawLine(QPointF(8, 20), QPointF(16, 20));
    } else if (name == QStringLiteral("nav_settings")) {
        painter.drawEllipse(QPointF(12, 12), 5, 5);
        for (int i = 0; i < 8; ++i) {
            const qreal angle = (3.14159265358979323846 / 4.0) * i;
            const qreal x1 = 12 + std::cos(angle) * 7.0;
            const qreal y1 = 12 + std::sin(angle) * 7.0;
            const qreal x2 = 12 + std::cos(angle) * 9.2;
            const qreal y2 = 12 + std::sin(angle) * 9.2;
            painter.drawLine(QPointF(x1, y1), QPointF(x2, y2));
        }
    } else if (name == QStringLiteral("nav_playback")) {
        painter.drawEllipse(QPointF(12, 12), 9, 9);
        painter.setBrush(fill);
        painter.setPen(Qt::NoPen);
        painter.drawPath(triangle(10, 8, 17, 12, 10, 16));
    } else if (name == QStringLiteral("scan")) {
        painter.drawArc(QRectF(9, 9, 6, 6), 200 * 16, 140 * 16);
        painter.drawArc(QRectF(6, 6, 12, 12), 200 * 16, 140 * 16);
        painter.drawArc(QRectF(3, 3, 18, 18), 200 * 16, 140 * 16);
        painter.setBrush(fill);
        painter.setPen(Qt::NoPen);
        painter.drawEllipse(QPointF(12, 12), 1.6, 1.6);
        painter.setPen(pen);
        painter.drawLine(QPointF(12, 12), QPointF(19, 5));
    } else if (name == QStringLiteral("refresh")) {
        painter.drawArc(QRectF(4, 4, 16, 16), 40 * 16, 280 * 16);
        painter.drawPath(polyline({QPointF(13, 3), QPointF(18, 5), QPointF(17, 10)}));
    } else if (name == QStringLiteral("close") || name == QStringLiteral("window_close")) {
        painter.drawLine(QPointF(6, 6), QPointF(18, 18));
        painter.drawLine(QPointF(18, 6), QPointF(6, 18));
    } else if (name == QStringLiteral("check")) {
        painter.drawPath(polyline({QPointF(4, 12), QPointF(9, 17), QPointF(20, 6)}));
    } else if (name == QStringLiteral("chevron_right")) {
        painter.drawPath(polyline({QPointF(9, 5), QPointF(16, 12), QPointF(9, 19)}));
    } else if (name == QStringLiteral("back")) {
        painter.drawLine(QPointF(19, 12), QPointF(5, 12));
        painter.drawPath(polyline({QPointF(11, 6), QPointF(5, 12), QPointF(11, 18)}));
    } else if (name == QStringLiteral("window_min")) {
        painter.drawLine(QPointF(6, 12), QPointF(18, 12));
    } else if (name == QStringLiteral("window_max")) {
        painter.drawRoundedRect(QRectF(6, 6, 12, 12), 1.5, 1.5);
    } else if (name == QStringLiteral("window_restore")) {
        painter.drawRoundedRect(QRectF(5, 9, 10, 10), 1.5, 1.5);
        painter.drawRoundedRect(QRectF(9, 5, 10, 10), 1.5, 1.5);
    } else if (name == QStringLiteral("warn")) {
        painter.drawPath(triangle(12, 3.2, 21.5, 20, 2.5, 20));
        painter.drawLine(QPointF(12, 9), QPointF(12, 14.5));
        painter.setBrush(fill);
        painter.setPen(Qt::NoPen);
        painter.drawEllipse(QPointF(12, 17.2), 1.0, 1.0);
    } else if (name == QStringLiteral("error")) {
        painter.drawEllipse(QPointF(12, 12), 9, 9);
        painter.drawLine(QPointF(12, 7), QPointF(12, 13));
        painter.setBrush(fill);
        painter.setPen(Qt::NoPen);
        painter.drawEllipse(QPointF(12, 16.2), 1.0, 1.0);
    } else if (name == QStringLiteral("info")) {
        painter.drawEllipse(QPointF(12, 12), 9, 9);
        painter.drawLine(QPointF(12, 11), QPointF(12, 17));
        painter.setBrush(fill);
        painter.setPen(Qt::NoPen);
        painter.drawEllipse(QPointF(12, 7.6), 1.0, 1.0);
    } else if (name == QStringLiteral("delete")) {
        painter.drawLine(QPointF(4, 7), QPointF(20, 7));
        painter.drawLine(QPointF(9, 4), QPointF(15, 4));
        painter.drawRoundedRect(QRectF(6, 7, 12, 13), 2, 2);
        painter.drawLine(QPointF(10, 11), QPointF(10, 17));
        painter.drawLine(QPointF(14, 11), QPointF(14, 17));
    } else if (name == QStringLiteral("copy")) {
        painter.drawRoundedRect(QRectF(4, 4, 12, 12), 2, 2);
        painter.drawRoundedRect(QRectF(8, 8, 12, 12), 2, 2);
    } else if (name == QStringLiteral("power")) {
        painter.drawArc(QRectF(4, 5, 16, 16), 55 * 16, 250 * 16);
        painter.drawLine(QPointF(12, 3), QPointF(12, 11));
    } else if (name == QStringLiteral("more")) {
        painter.setBrush(fill);
        painter.setPen(Qt::NoPen);
        painter.drawEllipse(QPointF(6, 12), 1.6, 1.6);
        painter.drawEllipse(QPointF(12, 12), 1.6, 1.6);
        painter.drawEllipse(QPointF(18, 12), 1.6, 1.6);
    } else if (name == QStringLiteral("volume")) {
        painter.drawPath(polyline({QPointF(4, 9), QPointF(8, 9), QPointF(13, 5), QPointF(13, 19),
                                   QPointF(8, 15), QPointF(4, 15), QPointF(4, 9)}));
        painter.drawArc(QRectF(13, 7, 6, 10), -55 * 16, 110 * 16);
        painter.drawArc(QRectF(13, 4, 10, 16), -55 * 16, 110 * 16);
    } else if (name == QStringLiteral("keyboard")) {
        painter.drawRoundedRect(QRectF(2, 6, 20, 12), 2, 2);
        painter.drawLine(QPointF(6, 15), QPointF(18, 15));
        painter.drawLine(QPointF(6, 10), QPointF(6, 10));
        painter.drawLine(QPointF(10, 10), QPointF(10, 10));
        painter.drawLine(QPointF(14, 10), QPointF(14, 10));
        painter.drawLine(QPointF(18, 10), QPointF(18, 10));
    } else if (name == QStringLiteral("mouse")) {
        painter.drawRoundedRect(QRectF(7, 2, 10, 20), 5, 5);
        painter.drawLine(QPointF(12, 2), QPointF(12, 9));
    } else if (name == QStringLiteral("app_logo")) {
        painter.setPen(Qt::NoPen);
        painter.setBrush(color);
        painter.drawRoundedRect(QRectF(2, 2, 20, 20), 6, 6);
        painter.setBrush(Theme::onAccent());
        painter.drawPath(triangle(9.5, 7.5, 17.5, 12, 9.5, 16.5));
    } else {
        // 未知语义名：画一个中性圆点，避免空白。
        painter.drawEllipse(QPointF(12, 12), 6, 6);
    }

    painter.restore();
}

QPixmap pixmap(const QString& name, int size, const QColor& color, qreal dpr) {
    const int px = qMax(1, int(qRound(size * dpr)));
    QPixmap pm(px, px);
    pm.setDevicePixelRatio(dpr);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    paint(p, name, QRectF(0, 0, size, size), color);
    return pm;
}

QString forDevice(const QString& modelOrName) {
    const QString text = modelOrName.toLower();
    if (text.contains(QStringLiteral("tv")) || text.contains(QStringLiteral("television")) ||
        text.contains(QStringLiteral("电视"))) {
        return QStringLiteral("device_tv");
    }
    if (text.contains(QStringLiteral("tablet")) || text.contains(QStringLiteral("平板"))) {
        return QStringLiteral("device_tablet");
    }
    if (text.contains(QStringLiteral("phone")) || text.contains(QStringLiteral("手机"))) {
        return QStringLiteral("device_phone");
    }
    return QStringLiteral("device_pc");
}

}  // namespace Icon
}  // namespace lsc
