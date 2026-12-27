#pragma once
// 设备注册表：%APPDATA%/LanScreen/devices.json
//
// 状态：UNKNOWN / PENDING_APPROVAL / TRUSTED / BLOCKED。
// 保存 device_id、TV 身份公钥、别名、最后在线、autoAllow；
// TV 身份公钥变化必须重新配对（由 ControlSession 校验并回 0x100D）。
// 本文件不保存任何秘密（PSK 在 security/TrustStore）。

#include "core/Types.h"

#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QVector>

#include <optional>

namespace lsc {

enum class DeviceState : quint8 { Unknown, PendingApproval, Trusted, Blocked };

struct DeviceRecord {
    QString id;              // 16B device_id 十六进制
    QString name;
    QString model;
    QString ip;
    QString identityPubHex;  // 65B 身份公钥
    qint64 lastSeenMs = 0;
    DeviceState state = DeviceState::Unknown;
    bool autoAllow = false;
    quint64 caps = 0;
    // TV 上报的显示模式（HELLO 0x002B）：屏幕最高 宽x高@刷新率；0 = 旧端未上报
    quint16 displayWidth = 0;
    quint16 displayHeight = 0;
    quint16 displayHz = 0;
    QString lastTargetId;
    // 显示模式偏好：std::nullopt = 未设置（沿用默认「复制」）；
    // true = 扩展（OS 级虚拟第二屏），false = 复制（镜像主屏）。
    std::optional<bool> extendMode;

    bool trusted() const { return state == DeviceState::Trusted; }
    bool blocked() const { return state == DeviceState::Blocked; }
    QByteArray identityPub() const { return QByteArray::fromHex(identityPubHex.toLatin1()); }
};

class DeviceRegistry : public QObject {
    Q_OBJECT
public:
    explicit DeviceRegistry(QObject* parent = nullptr);

    bool load(const QString& path, QString* error = nullptr);
    bool save(QString* error = nullptr) const;
    QString path() const { return m_path; }

    QVector<DeviceRecord> devices() const { return m_devices; }
    const DeviceRecord* find(const QString& id) const;
    DeviceRecord* findMutable(const QString& id);

    // 配对确认后写入（identityPub 变化时视为新配对）
    DeviceRecord& upsert(const DeviceInfo& info, bool trusted, bool autoAllow);

    bool setTrusted(const QString& id, bool trusted);
    bool setBlocked(const QString& id, bool blocked);
    bool setAutoAllow(const QString& id, bool autoAllow);
    bool setAlias(const QString& id, const QString& alias);
    bool setExtendMode(const QString& id, std::optional<bool> extendMode);
    // 记录 TV 显示模式（HELLO 上报）；宽高任一为 0 视为无效，不落盘
    bool setDisplayMode(const QString& id, quint16 width, quint16 height, quint16 hz);
    bool forget(const QString& id);
    void touch(const QString& id, const QString& ip = {});

signals:
    void changed();

private:
    void sortDevices();
    QString m_path;
    QVector<DeviceRecord> m_devices;
};

const char* deviceStateName(DeviceState state);

}  // namespace lsc
