#include "TrustStore.h"
#include "Crypto.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLoggingCategory>

Q_LOGGING_CATEGORY(lcTrust, "lsc.security.trust")

namespace lsc {

bool TrustStore::open(const QString& path, QString* error) {
    m_path = path;
    QDir().mkpath(QFileInfo(path).absolutePath());
    if (!QFile::exists(path)) {
        m_open = true;
        return true;
    }
    return load(error);
}

void TrustStore::close() {
    if (m_open) save(nullptr);
    m_open = false;
    m_identityBlob.clear();
    m_psks.clear();
}

bool TrustStore::load(QString* error) {
    QFile f(m_path);
    if (!f.open(QIODevice::ReadOnly)) {
        if (error) *error = QStringLiteral("无法读取 secrets.dat");
        return false;
    }
    const QByteArray protectedBlob = f.readAll();
    f.close();
    const QByteArray plain = crypto::Dpapi::unprotect(protectedBlob, QByteArrayLiteral("LanScreen-Secrets-v1"));
    if (plain.isEmpty()) {
        if (error) *error = QStringLiteral("secrets.dat 解密失败（DPAPI 用户/机器不匹配）");
        return false;
    }
    const QJsonDocument doc = QJsonDocument::fromJson(plain);
    if (!doc.isObject()) {
        if (error) *error = QStringLiteral("secrets.dat 内容损坏");
        return false;
    }
    const QJsonObject obj = doc.object();
    m_identityBlob = QByteArray::fromBase64(obj.value(QStringLiteral("identity")).toString().toLatin1());
    m_serverId = QByteArray::fromHex(obj.value(QStringLiteral("server_id")).toString().toLatin1());
    m_psks.clear();
    const QJsonObject psks = obj.value(QStringLiteral("psks")).toObject();
    for (auto it = psks.begin(); it != psks.end(); ++it) {
        m_psks.insert(it.key(), QByteArray::fromBase64(it.value().toString().toLatin1()));
    }
    m_open = true;
    return true;
}

bool TrustStore::save(QString* error) const {
    QJsonObject obj;
    obj.insert(QStringLiteral("identity"), QString::fromLatin1(m_identityBlob.toBase64()));
    obj.insert(QStringLiteral("server_id"), QString::fromLatin1(m_serverId.toHex()));
    QJsonObject psks;
    for (auto it = m_psks.begin(); it != m_psks.end(); ++it) {
        psks.insert(it.key(), QString::fromLatin1(it.value().toBase64()));
    }
    obj.insert(QStringLiteral("psks"), psks);
    const QByteArray plain = QJsonDocument(obj).toJson(QJsonDocument::Compact);
    const QByteArray protectedBlob = crypto::Dpapi::protect(plain, QByteArrayLiteral("LanScreen-Secrets-v1"));
    if (protectedBlob.isEmpty()) {
        if (error) *error = QStringLiteral("DPAPI 加密失败");
        return false;
    }
    QFile f(m_path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (error) *error = QStringLiteral("无法写入 secrets.dat");
        return false;
    }
    f.write(protectedBlob);
    f.flush();
    f.close();
    return true;
}

bool TrustStore::setIdentityPrivateBlob(const QByteArray& blob) {
    m_identityBlob = blob;
    return m_open ? save(nullptr) : false;
}

bool TrustStore::setServerId(const QByteArray& id16) {
    if (id16.size() != 16) return false;
    m_serverId = id16;
    return m_open ? save(nullptr) : false;
}

QByteArray TrustStore::psk(const QString& deviceIdHex) const {
    return m_psks.value(deviceIdHex.toLower());
}

bool TrustStore::setPsk(const QString& deviceIdHex, const QByteArray& psk) {
    if (psk.size() != 32) return false;
    m_psks.insert(deviceIdHex.toLower(), psk);
    return m_open ? save(nullptr) : false;
}

bool TrustStore::removePsk(const QString& deviceIdHex) {
    m_psks.remove(deviceIdHex.toLower());
    return m_open ? save(nullptr) : false;
}

QStringList TrustStore::pairedDevices() const {
    return m_psks.keys();
}

void TrustStore::clearAllPsks() {
    m_psks.clear();
    if (m_open) save(nullptr);
}

}  // namespace lsc
