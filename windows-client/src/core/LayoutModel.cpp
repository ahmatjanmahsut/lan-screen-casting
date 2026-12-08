#include "LayoutModel.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLoggingCategory>
#include <QUuid>

#include <algorithm>

Q_LOGGING_CATEGORY(lcLayout, "lsc.core.layout")

namespace lsc {
namespace {
constexpr int kGapDip = 32;
constexpr int kMaxRowWidth = 7680;

QJsonObject rectToJson(const LayoutRect& r) {
    QJsonObject o;
    o.insert(QStringLiteral("x"), r.x);
    o.insert(QStringLiteral("y"), r.y);
    o.insert(QStringLiteral("w"), double(r.w));
    o.insert(QStringLiteral("h"), double(r.h));
    o.insert(QStringLiteral("scale"), int(r.scale));
    o.insert(QStringLiteral("rotation"), int(r.rotation));
    return o;
}

LayoutRect rectFromJson(const QJsonObject& o) {
    LayoutRect r;
    r.x = o.value(QStringLiteral("x")).toInt(0);
    r.y = o.value(QStringLiteral("y")).toInt(0);
    r.w = quint32(o.value(QStringLiteral("w")).toDouble(1920));
    r.h = quint32(o.value(QStringLiteral("h")).toDouble(1080));
    r.scale = ScaleMode(o.value(QStringLiteral("scale")).toInt(0));
    r.rotation = quint16(o.value(QStringLiteral("rotation")).toInt(0));
    return r;
}

QJsonObject configToJson(const StreamConfig& c) {
    QJsonObject o;
    o.insert(QStringLiteral("codec"), int(c.codec));
    o.insert(QStringLiteral("width"), int(c.width));
    o.insert(QStringLiteral("height"), int(c.height));
    o.insert(QStringLiteral("fps"), int(c.fps));
    o.insert(QStringLiteral("bitrate_kbps"), double(c.bitrateKbps));
    o.insert(QStringLiteral("gop_ms"), int(c.gopMs));
    o.insert(QStringLiteral("rc"), int(c.rc));
    o.insert(QStringLiteral("quality"), int(c.quality));
    o.insert(QStringLiteral("audio"), c.audio);
    return o;
}

StreamConfig configFromJson(const QJsonObject& o) {
    StreamConfig c;
    c.codec = Codec(o.value(QStringLiteral("codec")).toInt(0));
    c.width = quint16(o.value(QStringLiteral("width")).toInt(1920));
    c.height = quint16(o.value(QStringLiteral("height")).toInt(1080));
    c.fps = quint8(o.value(QStringLiteral("fps")).toInt(60));
    c.bitrateKbps = quint32(o.value(QStringLiteral("bitrate_kbps")).toDouble(16000));
    c.gopMs = quint16(o.value(QStringLiteral("gop_ms")).toInt(2000));
    c.rc = RateControl(o.value(QStringLiteral("rc")).toInt(0));
    c.quality = quint8(o.value(QStringLiteral("quality")).toInt(3));
    c.audio = o.value(QStringLiteral("audio")).toBool(false);
    return c;
}
}  // namespace

LayoutModel::LayoutModel(QObject* parent) : QObject(parent) {}

bool LayoutModel::load(const QString& path, QString* error) {
    m_path = path;
    m_targets.clear();
    QFile f(path);
    if (!f.exists()) return true;
    if (!f.open(QIODevice::ReadOnly)) {
        if (error) *error = QStringLiteral("无法读取 layout.json");
        return false;
    }
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    f.close();
    if (!doc.isObject()) {
        if (error) *error = QStringLiteral("layout.json 格式非法");
        return false;
    }
    for (const QJsonValue& v : doc.object().value(QStringLiteral("targets")).toArray()) {
        const QJsonObject o = v.toObject();
        ScreenTarget t;
        t.id = o.value(QStringLiteral("id")).toString();
        t.deviceId = o.value(QStringLiteral("device_id")).toString();
        t.alias = o.value(QStringLiteral("alias")).toString();
        t.sourceKind = SourceKind(o.value(QStringLiteral("source_kind")).toInt(0));
        t.displayId = quint32(o.value(QStringLiteral("display_id")).toInt(0));
        t.monitorPath = o.value(QStringLiteral("monitor_path")).toString();
        const QJsonArray sr = o.value(QStringLiteral("source_rect")).toArray();
        if (sr.size() == 4) {
            t.sourceRect = QRect(sr.at(0).toInt(), sr.at(1).toInt(), sr.at(2).toInt(), sr.at(3).toInt());
        }
        t.layout = rectFromJson(o.value(QStringLiteral("layout")).toObject());
        t.config = configFromJson(o.value(QStringLiteral("config")).toObject());
        t.inputGrant = InputGrant(o.value(QStringLiteral("input_grant")).toInt(1));
        t.sourceState = SourceState(o.value(QStringLiteral("source_state")).toInt(1));
        t.active = o.value(QStringLiteral("active")).toBool(false);
        if (!t.id.isEmpty()) m_targets.append(t);
    }
    return true;
}

bool LayoutModel::save(QString* error) const {
    if (m_path.isEmpty()) return false;
    QDir().mkpath(QFileInfo(m_path).absolutePath());
    QJsonArray arr;
    for (const ScreenTarget& t : m_targets) {
        QJsonObject o;
        o.insert(QStringLiteral("id"), t.id);
        o.insert(QStringLiteral("device_id"), t.deviceId);
        o.insert(QStringLiteral("alias"), t.alias);
        o.insert(QStringLiteral("source_kind"), int(t.sourceKind));
        o.insert(QStringLiteral("display_id"), double(t.displayId));
        o.insert(QStringLiteral("monitor_path"), t.monitorPath);
        QJsonArray sr;
        sr.append(t.sourceRect.x());
        sr.append(t.sourceRect.y());
        sr.append(t.sourceRect.width());
        sr.append(t.sourceRect.height());
        o.insert(QStringLiteral("source_rect"), sr);
        o.insert(QStringLiteral("layout"), rectToJson(t.layout));
        o.insert(QStringLiteral("config"), configToJson(t.config));
        o.insert(QStringLiteral("input_grant"), int(t.inputGrant));
        o.insert(QStringLiteral("source_state"), int(t.sourceState));
        o.insert(QStringLiteral("active"), t.active);
        arr.append(o);
    }
    QJsonObject root;
    root.insert(QStringLiteral("version"), 1);
    root.insert(QStringLiteral("targets"), arr);
    QFile f(m_path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (error) *error = QStringLiteral("无法写入 layout.json");
        return false;
    }
    f.write(QJsonDocument(root).toJson(QJsonDocument::Indented));
    f.flush();
    f.close();
    return true;
}

void LayoutModel::clear() {
    m_targets.clear();
    emit changed();
}

QString LayoutModel::addTarget(const DeviceInfo& device, const MonitorInfo& monitor,
                               const StreamConfig& config) {
    ScreenTarget t;
    t.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    t.deviceId = device.id;
    t.alias = device.name.isEmpty() ? QStringLiteral("TV") : device.name;
    t.sourceKind = SourceKind::Mirror;
    t.displayId = monitor.id;
    t.monitorPath = monitor.deviceName;
    t.sourceRect = monitor.geometry;
    t.config = config;
    t.config.width = quint16(config.width);
    t.config.height = quint16(config.height);
    t.layout.w = config.width;
    t.layout.h = config.height;
    t.layout.rotation = quint16(monitor.rotation);
    t.layout.scale = ScaleMode::Fit;
    t.inputGrant = InputGrant::Remote;
    t.sourceState = SourceState::Starting;
    t.active = false;
    placeNewTarget(&t);
    m_targets.append(t);
    save(nullptr);
    emit targetAdded(t.id);
    emit changed();
    qCInfo(lcLayout) << "新增 ScreenTarget" << t.id << t.layout.toRect();
    return t.id;
}

void LayoutModel::placeNewTarget(ScreenTarget* target) {
    const QRect bbox = boundingBox();
    if (bbox.isNull()) {
        target->layout.x = 0;
        target->layout.y = 0;
    } else {
        const int rightX = bbox.right() + 1 + kGapDip;
        if (rightX + int(target->layout.w) <= kMaxRowWidth) {
            target->layout.x = rightX;
            target->layout.y = bbox.top();
        } else {
            target->layout.x = 0;
            target->layout.y = bbox.bottom() + 1 + kGapDip;
        }
    }
}

bool LayoutModel::removeTarget(const QString& targetId) {
    for (int i = 0; i < m_targets.size(); ++i) {
        if (m_targets.at(i).id == targetId) {
            m_targets.removeAt(i);
            save(nullptr);
            emit targetRemoved(targetId);
            emit changed();
            return true;
        }
    }
    return false;
}

bool LayoutModel::setRect(const QString& targetId, const LayoutRect& rect) {
    ScreenTarget* t = findMutable(targetId);
    if (!t) return false;
    if (!isValidRotation(rect.rotation)) return false;
    t->layout = rect;
    save(nullptr);
    emit changed();
    return true;
}

bool LayoutModel::setConfig(const QString& targetId, const StreamConfig& config) {
    ScreenTarget* t = findMutable(targetId);
    if (!t) return false;
    t->config = config;
    save(nullptr);
    emit changed();
    return true;
}

bool LayoutModel::setInputGrant(const QString& targetId, InputGrant grant) {
    ScreenTarget* t = findMutable(targetId);
    if (!t) return false;
    t->inputGrant = grant;
    save(nullptr);
    emit changed();
    return true;
}

bool LayoutModel::setSourceMirror(const QString& targetId, quint32 displayId,
                                  const QString& monitorPath) {
    ScreenTarget* t = findMutable(targetId);
    if (!t) return false;
    t->sourceKind = SourceKind::Mirror;
    t->displayId = displayId;
    t->monitorPath = monitorPath;
    save(nullptr);
    emit changed();
    return true;
}

bool LayoutModel::setSourceRegion(const QString& targetId, const QRect& desktopRect) {
    ScreenTarget* t = findMutable(targetId);
    if (!t) return false;
    t->sourceKind = SourceKind::Region;
    t->sourceRect = desktopRect;
    save(nullptr);
    emit changed();
    return true;
}

bool LayoutModel::setSourceState(const QString& targetId, SourceState state) {
    ScreenTarget* t = findMutable(targetId);
    if (!t) return false;
    t->sourceState = state;
    emit changed();
    return true;
}

bool LayoutModel::setAlias(const QString& targetId, const QString& alias) {
    ScreenTarget* t = findMutable(targetId);
    if (!t) return false;
    t->alias = alias;
    save(nullptr);
    emit changed();
    return true;
}

bool LayoutModel::setActive(const QString& targetId, bool active) {
    ScreenTarget* t = findMutable(targetId);
    if (!t) return false;
    t->active = active;
    save(nullptr);
    emit changed();
    return true;
}

const ScreenTarget* LayoutModel::find(const QString& targetId) const {
    for (const ScreenTarget& t : m_targets) {
        if (t.id == targetId) return &t;
    }
    return nullptr;
}

ScreenTarget* LayoutModel::findMutable(const QString& targetId) {
    for (ScreenTarget& t : m_targets) {
        if (t.id == targetId) return &t;
    }
    return nullptr;
}

ScreenTarget* LayoutModel::findByDevice(const QString& deviceId) {
    for (ScreenTarget& t : m_targets) {
        if (t.deviceId.compare(deviceId, Qt::CaseInsensitive) == 0) return &t;
    }
    return nullptr;
}

QRect LayoutModel::boundingBox() const {
    QRect bbox;
    for (const ScreenTarget& t : m_targets) {
        bbox = bbox.united(t.layout.toRect());
    }
    return bbox;
}

bool LayoutModel::isValidRotation(quint16 rotation) {
    return rotation == 0 || rotation == 90 || rotation == 180 || rotation == 270;
}

QPointF LayoutModel::mapNormalized(const LayoutRect& layout, const QSize& sourceSize,
                                   const QPointF& uv) {
    // 顺时针旋转逆变换（协议 §11）
    QPointF p = uv;
    switch (layout.rotation) {
        case 90: p = QPointF(uv.y(), 1.0 - uv.x()); break;
        case 180: p = QPointF(1.0 - uv.x(), 1.0 - uv.y()); break;
        case 270: p = QPointF(1.0 - uv.y(), uv.x()); break;
        default: break;
    }
    return QPointF(p.x() * sourceSize.width(), p.y() * sourceSize.height());
}

QPoint LayoutModel::mapToSourcePoint(const LayoutRect& layout, const QRect& sourceRect,
                                     const QSize& sourceSize, const QPointF& tvNormalized) {
    // 1) 按 Fit/Fill/Stretch 反算到显示区域
    double aspectDisplay = double(layout.w) / double(std::max<quint32>(1, layout.h));
    double aspectSource = double(sourceSize.width()) / double(std::max(1, sourceSize.height()));
    double u = tvNormalized.x();
    double v = tvNormalized.y();
    if (layout.scale == ScaleMode::Fit) {
        if (aspectDisplay > aspectSource) {
            const double scale = aspectSource / aspectDisplay;
            v = (v - 0.5) / scale + 0.5;
        } else {
            const double scale = aspectDisplay / aspectSource;
            u = (u - 0.5) / scale + 0.5;
        }
    } else if (layout.scale == ScaleMode::Fill) {
        if (aspectDisplay > aspectSource) {
            const double scale = aspectDisplay / aspectSource;
            u = (u - 0.5) * scale + 0.5;
        } else {
            const double scale = aspectSource / aspectDisplay;
            v = (v - 0.5) * scale + 0.5;
        }
    }
    u = std::clamp(u, 0.0, 1.0);
    v = std::clamp(v, 0.0, 1.0);

    // 2) 旋转逆变换
    const QPointF px = mapNormalized(layout, sourceSize, QPointF(u, v));

    // 3) 加上 sourceRect 偏移
    return QPoint(sourceRect.x() + int(px.x()), sourceRect.y() + int(px.y()));
}

QString LayoutModel::groupKey(const ScreenTarget& target) {
    return QStringLiteral("%1|%2|%3|%4x%5@%6|%7k|%8|%9")
        .arg(int(target.sourceKind))
        .arg(target.monitorPath)
        .arg(target.sourceRect.x())
        .arg(target.config.width)
        .arg(target.config.height)
        .arg(target.config.fps)
        .arg(target.config.bitrateKbps)
        .arg(int(target.config.codec))
        .arg(int(target.config.quality));
}

}  // namespace lsc
