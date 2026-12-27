#include "DeviceRegistry.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLoggingCategory>

#include <algorithm>

Q_LOGGING_CATEGORY(lcRegistry, "lsc.core.registry")

namespace lsc {

const char* deviceStateName(DeviceState state) {
    switch (state) {
        case DeviceState::Trusted: return "trusted";
        case DeviceState::Blocked: return "blocked";
        case DeviceState::PendingApproval: return "pending";
        case DeviceState::Unknown:
        default: return "unknown";
    }
}

namespace {
DeviceState stateFromString(const QString& s) {
    if (s == QLatin1String("trusted")) return DeviceState::Trusted;
    if (s == QLatin1String("blocked")) return DeviceState::Blocked;
    if (s == QLatin1String("pending")) return DeviceState::PendingApproval;
    return DeviceState::Unknown;
}
}  // namespace

DeviceRegistry::DeviceRegistry(QObject* parent) : QObject(parent) {}

bool DeviceRegistry::load(const QString& path, QString* error) {
    m_path = path;
    QDir().mkpath(QFileInfo(path).absolutePath());
    m_devices.clear();
    QFile f(path);
    if (!f.exists()) return true;
    if (!f.open(QIODevice::ReadOnly)) {
        if (error) *error = QStringLiteral("无法读取 devices.json");
        return false;
    }
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    f.close();
    if (!doc.isArray()) {
        if (error) *error = QStringLiteral("devices.json 格式非法");
        return false;
    }
    for (const QJsonValue& v : doc.array()) {
        const QJsonObject o = v.toObject();
        DeviceRecord r;
        r.id = o.value(QStringLiteral("id")).toString();
        r.name = o.value(QStringLiteral("name")).toString();
        r.model = o.value(QStringLiteral("model")).toString();
        r.ip = o.value(QStringLiteral("ip")).toString();
        r.identityPubHex = o.value(QStringLiteral("identity_pub")).toString();
        r.lastSeenMs = qint64(o.value(QStringLiteral("last_seen_ms")).toDouble());
        r.state = stateFromString(o.value(QStringLiteral("state")).toString());
        r.autoAllow = o.value(QStringLiteral("auto_allow")).toBool(false);
        r.caps = quint64(o.value(QStringLiteral("caps")).toDouble());
        r.displayWidth = quint16(o.value(QStringLiteral("display_w")).toInt());
        r.displayHeight = quint16(o.value(QStringLiteral("display_h")).toInt());
        r.displayHz = quint16(o.value(QStringLiteral("display_hz")).toInt());
        r.lastTargetId = o.value(QStringLiteral("last_target")).toString();
        if (o.contains(QStringLiteral("extend_mode"))) {
            const QString v = o.value(QStringLiteral("extend_mode")).toString();
            if (v == QLatin1String("extend")) r.extendMode = true;
            else if (v == QLatin1String("mirror")) r.extendMode = false;
            // 其它取值视为未设置（数据损坏时不崩，走默认）
        }
        if (!r.id.isEmpty()) m_devices.append(r);
    }
    sortDevices();
    return true;
}

bool DeviceRegistry::save(QString* error) const {
    QJsonArray arr;
    for (const DeviceRecord& r : m_devices) {
        QJsonObject o;
        o.insert(QStringLiteral("id"), r.id);
        o.insert(QStringLiteral("name"), r.name);
        o.insert(QStringLiteral("model"), r.model);
        o.insert(QStringLiteral("ip"), r.ip);
        o.insert(QStringLiteral("identity_pub"), r.identityPubHex);
        o.insert(QStringLiteral("last_seen_ms"), double(r.lastSeenMs));
        o.insert(QStringLiteral("state"), QString::fromLatin1(deviceStateName(r.state)));
        o.insert(QStringLiteral("auto_allow"), r.autoAllow);
        o.insert(QStringLiteral("caps"), double(r.caps));
        o.insert(QStringLiteral("display_w"), int(r.displayWidth));
        o.insert(QStringLiteral("display_h"), int(r.displayHeight));
        o.insert(QStringLiteral("display_hz"), int(r.displayHz));
        o.insert(QStringLiteral("last_target"), r.lastTargetId);
        o.insert(QStringLiteral("extend_mode"),
                 r.extendMode.has_value() ? (*r.extendMode ? QStringLiteral("extend")
                                                           : QStringLiteral("mirror"))
                                          : QStringLiteral("auto"));
        arr.append(o);
    }
    if (!m_path.isEmpty()) {
        QDir().mkpath(QFileInfo(m_path).absolutePath());
        QFile f(m_path);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            if (error) *error = QStringLiteral("无法写入 devices.json");
            return false;
        }
        f.write(QJsonDocument(arr).toJson(QJsonDocument::Indented));
        f.flush();
        f.close();
    }
    return true;
}

const DeviceRecord* DeviceRegistry::find(const QString& id) const {
    for (const DeviceRecord& r : m_devices) {
        if (r.id.compare(id, Qt::CaseInsensitive) == 0) return &r;
    }
    return nullptr;
}

DeviceRecord* DeviceRegistry::findMutable(const QString& id) {
    for (DeviceRecord& r : m_devices) {
        if (r.id.compare(id, Qt::CaseInsensitive) == 0) return &r;
    }
    return nullptr;
}

DeviceRecord& DeviceRegistry::upsert(const DeviceInfo& info, bool trusted, bool autoAllow) {
    DeviceRecord* existing = findMutable(info.id);
    if (!existing) {
        DeviceRecord r;
        r.id = info.id.toLower();
        m_devices.append(r);
        existing = &m_devices.last();
    }
    existing->name = info.name.isEmpty() ? existing->name : info.name;
    existing->model = info.model.isEmpty() ? existing->model : info.model;
    existing->ip = info.ip.isEmpty() ? existing->ip : info.ip;
    existing->identityPubHex = QString::fromLatin1(info.identityPub.toHex());
    existing->lastSeenMs = QDateTime::currentMSecsSinceEpoch();
    existing->caps = info.caps;
    existing->state = trusted ? DeviceState::Trusted
                              : (existing->state == DeviceState::Blocked ? DeviceState::Blocked
                                                                        : DeviceState::PendingApproval);
    existing->autoAllow = autoAllow;
    sortDevices();
    save(nullptr);
    emit changed();
    return *findMutable(info.id);
}

bool DeviceRegistry::setTrusted(const QString& id, bool trusted) {
    DeviceRecord* r = findMutable(id);
    if (!r) return false;
    r->state = trusted ? DeviceState::Trusted : DeviceState::Unknown;
    if (!trusted) r->autoAllow = false;
    save(nullptr);
    emit changed();
    return true;
}

bool DeviceRegistry::setBlocked(const QString& id, bool blocked) {
    DeviceRecord* r = findMutable(id);
    if (!r) return false;
    r->state = blocked ? DeviceState::Blocked : DeviceState::Unknown;
    if (blocked) r->autoAllow = false;
    save(nullptr);
    emit changed();
    return true;
}

bool DeviceRegistry::setAutoAllow(const QString& id, bool autoAllow) {
    DeviceRecord* r = findMutable(id);
    if (!r) return false;
    r->autoAllow = autoAllow;
    save(nullptr);
    emit changed();
    return true;
}

bool DeviceRegistry::setAlias(const QString& id, const QString& alias) {
    DeviceRecord* r = findMutable(id);
    if (!r) return false;
    r->name = alias;
    save(nullptr);
    emit changed();
    return true;
}

bool DeviceRegistry::setExtendMode(const QString& id, std::optional<bool> extendMode) {
    DeviceRecord* r = findMutable(id);
    if (!r) return false;
    r->extendMode = extendMode;
    save(nullptr);
    emit changed();
    return true;
}

bool DeviceRegistry::setDisplayMode(const QString& id, quint16 width, quint16 height, quint16 hz) {
    if (width == 0 || height == 0) return false;
    DeviceRecord* r = findMutable(id);
    if (!r) return false;
    if (r->displayWidth == width && r->displayHeight == height && r->displayHz == hz) return true;
    r->displayWidth = width;
    r->displayHeight = height;
    r->displayHz = hz;
    save(nullptr);
    emit changed();
    return true;
}

bool DeviceRegistry::forget(const QString& id) {
    for (int i = 0; i < m_devices.size(); ++i) {
        if (m_devices.at(i).id.compare(id, Qt::CaseInsensitive) == 0) {
            m_devices.removeAt(i);
            save(nullptr);
            emit changed();
            return true;
        }
    }
    return false;
}

void DeviceRegistry::touch(const QString& id, const QString& ip) {
    DeviceRecord* r = findMutable(id);
    if (!r) return;
    r->lastSeenMs = QDateTime::currentMSecsSinceEpoch();
    if (!ip.isEmpty()) r->ip = ip;
    save(nullptr);
}

void DeviceRegistry::sortDevices() {
    std::sort(m_devices.begin(), m_devices.end(), [](const DeviceRecord& a, const DeviceRecord& b) {
        return a.lastSeenMs > b.lastSeenMs;
    });
}

}  // namespace lsc
