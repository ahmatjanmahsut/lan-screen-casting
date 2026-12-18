#pragma once
// 副屏接收端发现与 PC 主动触发：
//   A. LanScreen TV App 接收服务：UDP 47825 广播 tv-probe → 单播 tv-info；
//      PC 发送 tv-cast（携带本机控制端口/别名/serverId）触发 TV 主动回连。
//   B. DLNA MediaRenderer：SSDP M-SEARCH（239.255.255.250:1900）+ 异步 GET
//      设备描述 XML，解析 AVTransport controlURL/serviceType。
//   C. AirPlay / 多屏互动：mDNS 查询 _airplay._tcp / _raop._tcp / _leboremote._tcp，
//      仅发现展示，本期不投送（castable=false + unsupportedReason）。
//
// 扫描全程异步（QUdpSocket + QNetworkAccessManager + QTimer），不阻塞 UI 事件循环；
// 同一时间只跑一轮，按 timeoutMs 收尾，逐条 devicesChanged()。

#include <QByteArray>
#include <QHash>
#include <QHostAddress>
#include <QObject>
#include <QSet>
#include <QString>
#include <QVector>

class QNetworkAccessManager;
class QNetworkReply;
class QTcpSocket;
class QTimer;
class QUdpSocket;

namespace lsc {

enum class CastKind { LanScreenTv = 0, DlnaRenderer = 1, AirPlay = 2, MultiScreen = 3 };

struct CastDevice {
    CastKind kind = CastKind::LanScreenTv;
    QString id;          // LanScreenTv: TV 32位hex deviceId；DLNA: UDN；AirPlay/MultiScreen: 实例标识
    QString name;
    QString model;
    QString host;
    quint16 port = 0;    // LanScreenTv 接收端口 47825；其它可为发现端口
    QString detail;      // 展示用副标题（类型+IP/型号）
    QString locationUrl; // DLNA description URL
    QString controlUrl;  // DLNA AVTransport controlURL（绝对 URL）
    QString serviceType; // AVTransport serviceType
    bool castable = false;
    QString unsupportedReason;
};

class CastDiscovery : public QObject {
    Q_OBJECT
public:
    static constexpr quint16 kCastReceiverPort = 47825;  // TV 接收服务发现/触发（UDP）
    static constexpr quint16 kSsdpPort = 1900;
    static constexpr quint16 kMdnsPort = 5353;
    static constexpr quint16 kDefaultControlPort = 47821;

    struct LanScreenTvInfo {
        QString nonce;
        QString name;
        QString model;
        QString deviceId;    // 32 位 hex
        QString appVersion;
        quint16 receiverPort = kCastReceiverPort;
        bool valid = false;
    };

    struct TvCastAck {
        QString nonce;
        bool ok = false;
        QString error;
        bool valid = false;
    };

    struct SsdpResponse {
        int statusCode = 0;
        QString location;
        QString st;
        QString usn;
        QString server;
        bool valid = false;
    };

    struct UpnpDeviceInfo {
        QString friendlyName;
        QString modelName;
        QString udn;
        QString deviceType;
        QString avTransportControlUrl;   // 已按 LOCATION 解析为绝对 URL
        QString avTransportServiceType;
        bool valid = false;
    };

    explicit CastDiscovery(QObject* parent = nullptr);
    ~CastDiscovery() override;

    /** 异步扫描：三路发现同时进行，timeoutMs 后收尾；可重复调用（会取消上一轮） */
    void scan(int timeoutMs = 2500);
    /** 停止扫描（取消套接字/定时器/在途 HTTP 请求） */
    void stop();
    bool isScanning() const { return m_scanning; }
    QVector<CastDevice> devices() const { return m_devices; }

    /**
     * 触发 LanScreen TV App 投送：向 receiver.host:receiver.port（缺省 47825）发送
     * tv-cast，返回是否发送成功（非阻塞，不阻塞 UI）；随后异步收集 tv-cast-ack
     * （≤600ms，250ms 补发一次）并通过 logMessage 报告确认/拒绝/超时。
     */
    bool triggerLanScreenTv(const CastDevice& receiver, const QString& pcHost, quint16 pcPort,
                            const QString& pcName, const QString& pcIdHex,
                            QString* error = nullptr);

    // ---- 静态工具（可单测） ----
    /** 选到达 peerHost 的本机 IPv4；取不到回退首个非回环 IPv4，再退回 127.0.0.1 */
    static QString localIpv4For(const QString& peerHost);
    static QByteArray buildTvProbe(const QString& nonceHex);
    static QByteArray buildTvCast(const QString& nonceHex, const QString& host, quint16 port,
                                  const QString& name, const QString& idHex);
    static bool parseLanScreenTvInfo(const QByteArray& json, LanScreenTvInfo* out);
    static bool parseTvCastAck(const QByteArray& json, TvCastAck* out);
    static QByteArray buildSsdpMsearch(
        const QString& st = QStringLiteral("urn:schemas-upnp-org:device:MediaRenderer:1"),
        int mxSeconds = 1);
    static bool parseSsdpResponse(const QByteArray& data, SsdpResponse* out);
    /** 解析 UPnP 设备描述 XML（localName 匹配，命名空间无关）；相对 controlURL 按 locationUrl 解析 */
    static bool parseUpnpDescription(const QByteArray& xml, const QString& locationUrl,
                                     UpnpDeviceInfo* out);

signals:
    void scanningChanged(bool scanning);
    void devicesChanged();
    void scanFinished();
    void logMessage(const QString& text);

private:
    struct MdnsInstance {
        QString instance;     // 规范化小写全名（作为 id）
        QString displayName;  // 展示名
        QString service;      // 规范化服务名
        QString target;
        quint16 port = 0;
        QString ip;
        QString fallbackHost;
        QHash<QString, QString> txt;
    };

    void cleanupScan();
    void finishScan();
    void sendProbes();
    void sendMdnsQueries();
    void onTvReadyRead();
    void onSsdpReadyRead();
    void onMdnsReadyRead();
    void fetchDescription(const QString& locationUrl, const QString& fallbackHost);
    void handleMdnsPacket(const QByteArray& data, const QHostAddress& from);
    void rebuildMdnsDevices();
    bool upsertDevice(const CastDevice& device);
    void cleanupTriggerSocket();
    QNetworkAccessManager* networkManager();

    bool m_scanning = false;
    quint64 m_scanGeneration = 0;
    QVector<CastDevice> m_devices;
    QUdpSocket* m_tvSocket = nullptr;
    QUdpSocket* m_ssdpSocket = nullptr;
    QUdpSocket* m_mdnsSocket = nullptr;
    QUdpSocket* m_triggerSocket = nullptr;
    quint64 m_triggerGeneration = 0;
    QTimer* m_finishTimer = nullptr;
    QTimer* m_repeatTimer = nullptr;
    QNetworkAccessManager* m_nam = nullptr;
    QVector<QNetworkReply*> m_pendingReplies;
    QSet<QString> m_fetchedLocations;
    QSet<QString> m_pendingLocations;
    QHash<QString, QString> m_locationSender;
    QString m_scanNonce;
    bool m_mdnsBoundStandard = false;
    quint16 m_mdnsQueryId = 0;
    QHash<QString, MdnsInstance> m_mdnsInstances;
    QHash<QString, QString> m_mdnsHostIp;
};

/** 兼容直接使用命名空间常量：LanScreen TV 接收服务端口（UDP 47825） */
inline constexpr quint16 kCastReceiverPort = CastDiscovery::kCastReceiverPort;

}  // namespace lsc
