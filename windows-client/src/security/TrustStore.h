#pragma once
// 信任库：DPAPI(CurrentUser) 加密的 secrets.dat
//
// 存储：身份私钥（BCRYPT_ECCPRIVATE_BLOB）、server_id、每台已配对设备的 PSK。
// 威胁边界（架构 §19）：DPAPI 只防其他用户/离线读取，不防同一用户下的恶意进程。
// devices.json 不存任何秘密，只存别名/公钥/信任状态。

#include <QByteArray>
#include <QHash>
#include <QString>
#include <QStringList>

namespace lsc {

class TrustStore {
public:
    TrustStore() = default;

    bool open(const QString& path, QString* error = nullptr);
    void close();

    QByteArray identityPrivateBlob() const { return m_identityBlob; }
    bool setIdentityPrivateBlob(const QByteArray& blob);

    QByteArray serverId() const { return m_serverId; }
    bool setServerId(const QByteArray& id16);

    QByteArray psk(const QString& deviceIdHex) const;
    bool setPsk(const QString& deviceIdHex, const QByteArray& psk);
    bool removePsk(const QString& deviceIdHex);
    /** 清除全部配对 PSK（保留本机身份密钥）。用于"配对不跨重启保留"策略。 */
    void clearAllPsks();
    QStringList pairedDevices() const;

    QString path() const { return m_path; }
    bool isOpen() const { return m_open; }

private:
    bool load(QString* error);
    bool save(QString* error) const;

    QString m_path;
    bool m_open = false;
    QByteArray m_identityBlob;
    QByteArray m_serverId;
    QHash<QString, QByteArray> m_psks;
};

}  // namespace lsc
