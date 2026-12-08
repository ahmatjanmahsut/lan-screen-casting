#pragma once
// 发现服务：UDP 47820 PROBE/ANNOUNCE/BYE + 自实现 mDNS responder(_lanscreen._tcp)
//
// 语义（协议 §8）：
//   - ANNOUNCE 只包含 server_id / alias / proto / tcp_port / 指纹 / consent，
//     绝不发主机名、型号、caps、设备名；
//   - “允许被发现”关闭时停止 ANNOUNCE 与 mDNS，但控制端口仍监听（可手动 IP）；
//   - mDNS TTL 120s；启动时连发 3 次公告，关闭时发 TTL=0 的 goodbye；
//   - 47820 被占用时启动失败并在 UI 报错（不符合架构时不做静默降级）。

#include "protocol/Protocol.h"

#include <QByteArray>
#include <QHostAddress>
#include <QObject>
#include <QString>
#include <QVector>

class QUdpSocket;
class QTimer;

namespace lsc {

class DiscoveryResponder : public QObject {
    Q_OBJECT
public:
    struct Config {
        QByteArray serverId;      // 16B
        QString alias;
        quint16 tcpPort = proto::kControlPort;
        QByteArray identityPub;   // 65B，用于指纹
        quint8 consent = 1;
        bool discoverable = true;
        bool enableMdns = true;
        quint16 discoveryPort = proto::kDiscoveryPort;
        quint16 mdnsPort = 5353;  // 仅测试时可改（避免与本机其它 mDNS 监听冲突）
    };

    explicit DiscoveryResponder(QObject* parent = nullptr);
    ~DiscoveryResponder() override;

    bool start(const Config& config, QString* error);
    void stop();

    void setDiscoverable(bool on);
    bool isDiscoverable() const { return m_config.discoverable; }
    quint16 discoveryPort() const { return m_discoveryPort; }
    bool mdnsActive() const { return m_mdnsSocket != nullptr; }

    void announceNow();
    void sendBye();

    QString fingerprint() const;

signals:
    void probeReceived(const QHostAddress& from, quint32 requestId);
    void errorOccurred(const QString& text);
    void discoverabilityChanged(bool on);

private slots:
    void onDiscoveryReadyRead();
    void onMdnsReadyRead();
    void announceTick();

private:
    QByteArray buildDiscoveryMessage(quint8 type, quint32 requestId) const;
    // port=0 时回落到发现端口（广播公告）；回复 PROBE 时必须用发送方源端口。
    void sendAnnounce(const QHostAddress& to, quint32 requestId, quint16 port = 0);
    bool startMdns(QString* error);
    void stopMdns();
    void joinMulticast();
    QByteArray buildMdnsResponse(const QString& questionName, quint16 questionType, bool unicast,
                                 quint16 queryId, bool includeQuestion) const;
    QString instanceName() const;
    QString hostName() const;
    QVector<QHostAddress> localAddresses() const;
    void sendMdnsPacket(const QByteArray& packet, const QHostAddress& to, quint16 port);

    Config m_config;
    quint16 m_discoveryPort = 0;
    QUdpSocket* m_discoverySocket = nullptr;
    QUdpSocket* m_mdnsSocket = nullptr;
    QTimer* m_announceTimer = nullptr;
    int m_announceCount = 0;
};

}  // namespace lsc
