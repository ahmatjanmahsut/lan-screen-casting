#include "net/CastDiscovery.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>

#include <QElapsedTimer>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QJsonValue>
#include <QLoggingCategory>
#include <QNetworkAccessManager>
#include <QNetworkDatagram>
#include <QNetworkInterface>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRandomGenerator>
#include <QTimer>
#include <QUdpSocket>
#include <QUrl>
#include <QXmlStreamReader>

#include <algorithm>
#include <mutex>

Q_LOGGING_CATEGORY(lcCastDiscovery, "lsc.net.cast")

namespace lsc {
namespace {

constexpr int kMaxJsonBytes = 16 * 1024;
constexpr int kMaxSsdpBytes = 16 * 1024;
constexpr int kMaxUpnpXmlBytes = 512 * 1024;
constexpr int kMaxMdnsBytes = 9000;

bool ensureWinsock() {
    static std::once_flag once;
    static bool ok = false;
    std::call_once(once, []() {
        WSADATA data{};
        ok = WSAStartup(MAKEWORD(2, 2), &data) == 0;
    });
    return ok;
}

QString randomNonceHex() {
    QByteArray bytes(16, Qt::Uninitialized);
    for (int i = 0; i < 4; ++i) {
        const quint32 v = QRandomGenerator::global()->generate();
        bytes[i * 4] = char(v & 0xFF);
        bytes[i * 4 + 1] = char((v >> 8) & 0xFF);
        bytes[i * 4 + 2] = char((v >> 16) & 0xFF);
        bytes[i * 4 + 3] = char((v >> 24) & 0xFF);
    }
    return QString::fromLatin1(bytes.toHex());
}

bool isHex32(const QString& s) {
    if (s.size() != 32) return false;
    for (const QChar c : s) {
        const ushort u = c.unicode();
        const bool hex = (u >= '0' && u <= '9') || (u >= 'a' && u <= 'f') || (u >= 'A' && u <= 'F');
        if (!hex) return false;
    }
    return true;
}

bool parseJsonObject(const QByteArray& data, QJsonObject* out) {
    if (!out || data.isEmpty() || data.size() > kMaxJsonBytes) return false;
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(data, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) return false;
    *out = doc.object();
    return true;
}

QString stripIpv4Mapped(const QString& ip) {
    if (ip.startsWith(QStringLiteral("::ffff:"))) return ip.mid(7);
    return ip;
}

void appendU16BE(QByteArray& out, quint16 v) {
    out.append(char((v >> 8) & 0xFF));
    out.append(char(v & 0xFF));
}

void appendU32BE(QByteArray& out, quint32 v) {
    out.append(char((v >> 24) & 0xFF));
    out.append(char((v >> 16) & 0xFF));
    out.append(char((v >> 8) & 0xFF));
    out.append(char(v & 0xFF));
}

quint16 readU16BE(const QByteArray& data, int pos) {
    return quint16((quint8(data.at(pos)) << 8) | quint8(data.at(pos + 1)));
}

quint32 readU32BE(const QByteArray& data, int pos) {
    return (quint32(quint8(data.at(pos))) << 24) |
           (quint32(quint8(data.at(pos + 1))) << 16) |
           (quint32(quint8(data.at(pos + 2))) << 8) |
           quint32(quint8(data.at(pos + 3)));
}

bool writeDnsName(QByteArray& out, const QString& name) {
    QString n = name;
    while (n.endsWith(QLatin1Char('.'))) n.chop(1);
    if (n.isEmpty()) {
        out.append(char(0));
        return true;
    }
    const QStringList labels = n.split(QLatin1Char('.'), Qt::SkipEmptyParts);
    if (labels.isEmpty()) return false;
    for (const QString& label : labels) {
        const QByteArray utf8 = label.toUtf8();
        if (utf8.isEmpty() || utf8.size() > 63) return false;
        out.append(char(utf8.size()));
        out.append(utf8);
    }
    out.append(char(0));
    return true;
}

bool readDnsName(const QByteArray& data, int& pos, QString* name, int depth = 0) {
    if (depth > 16) return false;
    QStringList labels;
    int p = pos;
    bool jumped = false;
    int guard = 0;
    while (p < data.size()) {
        if (++guard > 128) return false;
        const quint8 len = quint8(data.at(p));
        if (len == 0) {
            ++p;
            break;
        }
        if ((len & 0xC0) == 0xC0) {
            if (p + 1 >= data.size()) return false;
            const int offset = ((len & 0x3F) << 8) | quint8(data.at(p + 1));
            p += 2;
            if (!jumped) {
                pos = p;
                jumped = true;
            }
            if (offset >= data.size()) return false;
            p = offset;
            if (++depth > 16) return false;
            continue;
        }
        if (len & 0xC0) return false;
        if (p + 1 + len > data.size()) return false;
        labels.append(QString::fromUtf8(data.constData() + p + 1, len));
        p += 1 + len;
    }
    if (!jumped) pos = p;
    if (name) *name = labels.join(QLatin1Char('.'));
    return true;
}

QByteArray buildMdnsQuery(quint16 id, const QString& service, bool unicastResponse) {
    QByteArray out;
    appendU16BE(out, id);
    appendU16BE(out, 0);  // flags: standard query
    appendU16BE(out, 1);  // QDCOUNT
    appendU16BE(out, 0);  // ANCOUNT
    appendU16BE(out, 0);  // NSCOUNT
    appendU16BE(out, 0);  // ARCOUNT
    if (!writeDnsName(out, service)) return {};
    appendU16BE(out, 12);  // QTYPE=PTR
    appendU16BE(out, quint16(1 | (unicastResponse ? 0x8000 : 0)));  // QCLASS=IN (+QU)
    return out;
}

QString normalizeDnsName(const QString& name) {
    QString s = name.trimmed();
    while (s.endsWith(QLatin1Char('.'))) s.chop(1);
    return s.toLower();
}

bool isKnownMdnsService(const QString& svc) {
    return svc == QLatin1String("_airplay._tcp.local") ||
           svc == QLatin1String("_raop._tcp.local") ||
           svc == QLatin1String("_leboremote._tcp.local");
}

QString inferServiceFromInstance(const QString& instanceNorm) {
    static const char* const kServices[] = {"_airplay._tcp.local", "_raop._tcp.local",
                                            "_leboremote._tcp.local"};
    for (const char* s : kServices) {
        const QString svc = QString::fromLatin1(s);
        if (instanceNorm.endsWith(QStringLiteral(".") + svc)) return svc;
    }
    return {};
}

QString displayNameForInstance(const QString& rawInstance, const QString& service) {
    QString s = rawInstance.trimmed();
    while (s.endsWith(QLatin1Char('.'))) s.chop(1);
    if (!service.isEmpty()) {
        const QString suffix = QStringLiteral(".") + service;
        if (s.size() > suffix.size() &&
            s.right(suffix.size()).compare(suffix, Qt::CaseInsensitive) == 0) {
            s.chop(suffix.size());
            return s.trimmed();
        }
    }
    const int dot = s.indexOf(QLatin1Char('.'));
    if (dot > 0) s = s.left(dot);
    return s.trimmed();
}

QString localNameOf(const QXmlStreamReader& xml) {
    QString n = xml.name().toString();
    const int colon = n.indexOf(QLatin1Char(':'));
    if (colon >= 0) n = n.mid(colon + 1);
    return n;
}

}  // namespace

CastDiscovery::CastDiscovery(QObject* parent) : QObject(parent) {}

CastDiscovery::~CastDiscovery() {
    m_scanning = false;
    ++m_scanGeneration;
    cleanupScan();
    cleanupTriggerSocket();
}

void CastDiscovery::cleanupTriggerSocket() {
    ++m_triggerGeneration;
    if (!m_triggerSocket) return;
    m_triggerSocket->disconnect();
    m_triggerSocket->close();
    m_triggerSocket->deleteLater();
    m_triggerSocket = nullptr;
}

QNetworkAccessManager* CastDiscovery::networkManager() {
    if (!m_nam) m_nam = new QNetworkAccessManager(this);
    return m_nam;
}

// ---------------------------------------------------------------- 静态工具
QString CastDiscovery::localIpv4For(const QString& peerHost) {
    const QHostAddress peer(peerHost);
    if (ensureWinsock() && peer.protocol() == QAbstractSocket::IPv4Protocol) {
        const SOCKET s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (s != INVALID_SOCKET) {
            sockaddr_in addr{};
            addr.sin_family = AF_INET;
            addr.sin_port = htons(kCastReceiverPort);
            addr.sin_addr.s_addr = htonl(peer.toIPv4Address());
            if (::connect(s, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == 0) {
                sockaddr_in local{};
                int len = sizeof(local);
                if (getsockname(s, reinterpret_cast<sockaddr*>(&local), &len) == 0) {
                    const quint32 ip = ntohl(local.sin_addr.s_addr);
                    if (ip != 0 && (ip >> 24) != 127) {
                        ::closesocket(s);
                        return QHostAddress(ip).toString();
                    }
                }
            }
            ::closesocket(s);
        }
    }
    for (const QNetworkInterface& iface : QNetworkInterface::allInterfaces()) {
        if (!(iface.flags() & QNetworkInterface::IsUp)) continue;
        if (iface.flags() & QNetworkInterface::IsLoopBack) continue;
        for (const QNetworkAddressEntry& entry : iface.addressEntries()) {
            const QHostAddress a = entry.ip();
            if (a.protocol() == QAbstractSocket::IPv4Protocol && !a.isLoopback()) {
                return a.toString();
            }
        }
    }
    return QStringLiteral("127.0.0.1");
}

QByteArray CastDiscovery::buildTvProbe(const QString& nonceHex) {
    QJsonObject o;
    o.insert(QStringLiteral("lsc"), QStringLiteral("tv-probe"));
    o.insert(QStringLiteral("v"), 1);
    o.insert(QStringLiteral("nonce"), nonceHex);
    return QJsonDocument(o).toJson(QJsonDocument::Compact);
}

QByteArray CastDiscovery::buildTvCast(const QString& nonceHex, const QString& host, quint16 port,
                                      const QString& name, const QString& idHex) {
    QJsonObject o;
    o.insert(QStringLiteral("lsc"), QStringLiteral("tv-cast"));
    o.insert(QStringLiteral("v"), 1);
    o.insert(QStringLiteral("nonce"), nonceHex);
    o.insert(QStringLiteral("host"), host);
    o.insert(QStringLiteral("port"), int(port));
    o.insert(QStringLiteral("name"), name);
    o.insert(QStringLiteral("id"), idHex);
    return QJsonDocument(o).toJson(QJsonDocument::Compact);
}

bool CastDiscovery::parseLanScreenTvInfo(const QByteArray& json, LanScreenTvInfo* out) {
    QJsonObject o;
    if (!parseJsonObject(json, &o)) return false;
    if (o.value(QStringLiteral("lsc")).toString() != QLatin1String("tv-info")) return false;
    if (o.value(QStringLiteral("v")).toInt(-1) != 1) return false;
    const QJsonValue nonceVal = o.value(QStringLiteral("nonce"));
    if (!nonceVal.isString() || nonceVal.toString().isEmpty()) return false;
    const QJsonValue deviceVal = o.value(QStringLiteral("deviceId"));
    if (!deviceVal.isString() || !isHex32(deviceVal.toString())) return false;

    LanScreenTvInfo info;
    info.nonce = nonceVal.toString();
    info.deviceId = deviceVal.toString();
    auto optString = [&o](const char* key, QString* dest) -> bool {
        const QJsonValue v = o.value(QLatin1String(key));
        if (v.isUndefined() || v.isNull()) {
            dest->clear();
            return true;
        }
        if (!v.isString()) return false;
        *dest = v.toString();
        return true;
    };
    if (!optString("name", &info.name) || !optString("model", &info.model) ||
        !optString("appVersion", &info.appVersion)) {
        return false;
    }
    const QJsonValue portVal = o.value(QStringLiteral("receiverPort"));
    if (!portVal.isUndefined() && !portVal.isNull()) {
        if (!portVal.isDouble()) return false;
        const double d = portVal.toDouble();
        if (d < 1 || d > 65535 || d != double(int(d))) return false;
        info.receiverPort = quint16(int(d));
    }
    info.valid = true;
    if (out) *out = info;
    return true;
}

bool CastDiscovery::parseTvCastAck(const QByteArray& json, TvCastAck* out) {
    QJsonObject o;
    if (!parseJsonObject(json, &o)) return false;
    if (o.value(QStringLiteral("lsc")).toString() != QLatin1String("tv-cast-ack")) return false;
    if (o.value(QStringLiteral("v")).toInt(-1) != 1) return false;
    const QJsonValue nonceVal = o.value(QStringLiteral("nonce"));
    if (!nonceVal.isString()) return false;
    const QJsonValue okVal = o.value(QStringLiteral("ok"));
    if (!okVal.isBool()) return false;
    TvCastAck ack;
    ack.nonce = nonceVal.toString();
    ack.ok = okVal.toBool();
    const QJsonValue errVal = o.value(QStringLiteral("error"));
    if (!errVal.isUndefined() && !errVal.isNull()) {
        if (!errVal.isString()) return false;
        ack.error = errVal.toString();
    }
    ack.valid = true;
    if (out) *out = ack;
    return true;
}

QByteArray CastDiscovery::buildSsdpMsearch(const QString& st, int mxSeconds) {
    const QString service = st.isEmpty()
                                ? QStringLiteral("urn:schemas-upnp-org:device:MediaRenderer:1")
                                : st;
    QByteArray out;
    out += "M-SEARCH * HTTP/1.1\r\n";
    out += "HOST: 239.255.255.250:1900\r\n";
    out += "MAN: \"ssdp:discover\"\r\n";
    out += "MX: " + QByteArray::number(std::max(1, mxSeconds)) + "\r\n";
    out += "ST: " + service.toUtf8() + "\r\n";
    out += "\r\n";
    return out;
}

bool CastDiscovery::parseSsdpResponse(const QByteArray& data, SsdpResponse* out) {
    if (data.isEmpty() || data.size() > kMaxSsdpBytes) return false;
    const QList<QByteArray> lines = data.split('\n');
    if (lines.isEmpty()) return false;
    const QByteArray first = lines.at(0).trimmed();
    if (!first.startsWith("HTTP/1.")) return false;
    const QList<QByteArray> parts = first.split(' ');
    if (parts.size() < 2) return false;
    bool ok = false;
    const int status = parts.at(1).toInt(&ok);
    if (!ok) return false;

    SsdpResponse resp;
    resp.statusCode = status;
    for (int i = 1; i < lines.size(); ++i) {
        QByteArray line = lines.at(i);
        if (line.endsWith('\r')) line.chop(1);
        line = line.trimmed();
        if (line.isEmpty()) continue;
        const int colon = line.indexOf(':');
        if (colon <= 0) continue;
        const QByteArray key = line.left(colon).trimmed().toUpper();
        const QString value = QString::fromUtf8(line.mid(colon + 1).trimmed());
        if (key == "LOCATION") resp.location = value;
        else if (key == "ST") resp.st = value;
        else if (key == "USN") resp.usn = value;
        else if (key == "SERVER") resp.server = value;
    }
    if (status != 200 || resp.location.isEmpty()) return false;
    resp.valid = true;
    if (out) *out = resp;
    return true;
}

bool CastDiscovery::parseUpnpDescription(const QByteArray& xml, const QString& locationUrl,
                                         UpnpDeviceInfo* out) {
    if (xml.isEmpty() || xml.size() > kMaxUpnpXmlBytes) return false;
    QXmlStreamReader reader(xml);
    UpnpDeviceInfo info;
    bool foundDevice = false;
    bool inService = false;
    QString curServiceType;
    QString curControlUrl;

    auto resolveUrl = [&locationUrl](const QString& raw) {
        const QString t = raw.trimmed();
        if (t.isEmpty()) return QString();
        const QUrl base(locationUrl);
        if (base.isValid()) return base.resolved(QUrl(t)).toString();
        return QUrl(t).toString();
    };

    while (!reader.atEnd()) {
        reader.readNext();
        if (reader.isStartElement()) {
            const QString name = localNameOf(reader);
            if (name == QLatin1String("device")) {
                foundDevice = true;
            } else if (name == QLatin1String("service")) {
                inService = true;
                curServiceType.clear();
                curControlUrl.clear();
            } else if (name == QLatin1String("friendlyName")) {
                if (info.friendlyName.isEmpty())
                    info.friendlyName = reader.readElementText().trimmed();
            } else if (name == QLatin1String("modelName")) {
                if (info.modelName.isEmpty())
                    info.modelName = reader.readElementText().trimmed();
            } else if (name == QLatin1String("UDN")) {
                if (info.udn.isEmpty()) info.udn = reader.readElementText().trimmed();
            } else if (name == QLatin1String("deviceType")) {
                if (info.deviceType.isEmpty())
                    info.deviceType = reader.readElementText().trimmed();
            } else if (inService && name == QLatin1String("serviceType")) {
                curServiceType = reader.readElementText().trimmed();
            } else if (inService && name == QLatin1String("controlURL")) {
                curControlUrl = reader.readElementText().trimmed();
            }
        } else if (reader.isEndElement()) {
            const QString name = localNameOf(reader);
            if (name == QLatin1String("service") && inService) {
                inService = false;
                if (info.avTransportControlUrl.isEmpty() && !curControlUrl.isEmpty() &&
                    curServiceType.contains(QStringLiteral("AVTransport"), Qt::CaseInsensitive)) {
                    info.avTransportControlUrl = resolveUrl(curControlUrl);
                    info.avTransportServiceType = curServiceType;
                }
            }
        }
    }
    if (reader.hasError() || !foundDevice) return false;
    info.valid = true;
    if (out) *out = info;
    return true;
}

// ---------------------------------------------------------------- 扫描生命周期
void CastDiscovery::cleanupScan() {
    if (m_finishTimer) m_finishTimer->stop();
    if (m_repeatTimer) m_repeatTimer->stop();
    const QVector<QNetworkReply*> replies = m_pendingReplies;
    m_pendingReplies.clear();
    for (QNetworkReply* r : replies) {
        if (!r) continue;
        disconnect(r, nullptr, this, nullptr);
        r->abort();
        r->deleteLater();
    }
    m_pendingLocations.clear();
    m_fetchedLocations.clear();
    auto dropSocket = [](QUdpSocket*& s) {
        if (!s) return;
        s->disconnect();
        s->close();
        s->deleteLater();
        s = nullptr;
    };
    dropSocket(m_tvSocket);
    dropSocket(m_ssdpSocket);
    dropSocket(m_mdnsSocket);
}

void CastDiscovery::finishScan() {
    if (!m_scanning) return;
    m_scanning = false;
    ++m_scanGeneration;
    cleanupScan();
    emit logMessage(QStringLiteral("副屏扫描完成，共发现 %1 个设备").arg(m_devices.size()));
    emit scanningChanged(false);
    emit scanFinished();
}

void CastDiscovery::stop() {
    if (!m_scanning) return;
    m_scanning = false;
    ++m_scanGeneration;
    cleanupScan();
    emit logMessage(QStringLiteral("副屏扫描已停止"));
    emit scanningChanged(false);
    emit scanFinished();
}

void CastDiscovery::scan(int timeoutMs) {
    if (m_scanning) stop();
    cleanupScan();
    ++m_scanGeneration;
    const bool hadDevices = !m_devices.isEmpty();
    m_devices.clear();
    if (hadDevices) emit devicesChanged();

    m_scanNonce = randomNonceHex();
    m_mdnsInstances.clear();
    m_mdnsHostIp.clear();
    m_mdnsQueryId = quint16(QRandomGenerator::global()->generate() & 0xFFFF);
    m_scanning = true;
    emit scanningChanged(true);
    emit logMessage(QStringLiteral("开始扫描副屏接收端（超时 %1ms）").arg(timeoutMs));

    // A. LanScreen TV 接收服务（UDP 47825 广播探测，单播收集回复）
    m_tvSocket = new QUdpSocket(this);
    if (m_tvSocket->bind(QHostAddress::AnyIPv4, 0)) {
        connect(m_tvSocket, &QUdpSocket::readyRead, this, &CastDiscovery::onTvReadyRead);
    } else {
        emit logMessage(QStringLiteral("TV 发现套接字绑定失败：%1").arg(m_tvSocket->errorString()));
        m_tvSocket->deleteLater();
        m_tvSocket = nullptr;
    }

    // B. DLNA SSDP
    m_ssdpSocket = new QUdpSocket(this);
    if (m_ssdpSocket->bind(QHostAddress::AnyIPv4, 0)) {
        connect(m_ssdpSocket, &QUdpSocket::readyRead, this, &CastDiscovery::onSsdpReadyRead);
    } else {
        emit logMessage(QStringLiteral("SSDP 套接字绑定失败：%1").arg(m_ssdpSocket->errorString()));
        m_ssdpSocket->deleteLater();
        m_ssdpSocket = nullptr;
    }

    // C. mDNS：优先共享绑定 5353 + 组播；被占用时退回临时端口单播查询（QU 位）
    m_mdnsSocket = new QUdpSocket(this);
    m_mdnsBoundStandard =
        m_mdnsSocket->bind(QHostAddress::AnyIPv4, kMdnsPort,
                           QUdpSocket::ShareAddress | QUdpSocket::ReuseAddressHint);
    if (!m_mdnsBoundStandard) {
        emit logMessage(QStringLiteral("mDNS 5353 共享绑定失败（%1），改用临时端口单播查询")
                            .arg(m_mdnsSocket->errorString()));
        if (!m_mdnsSocket->bind(QHostAddress::AnyIPv4, 0)) {
            emit logMessage(QStringLiteral("mDNS 临时端口绑定失败：%1")
                                .arg(m_mdnsSocket->errorString()));
            m_mdnsSocket->deleteLater();
            m_mdnsSocket = nullptr;
        }
    }
    if (m_mdnsSocket) {
        if (m_mdnsBoundStandard) {
            const QHostAddress group(QStringLiteral("224.0.0.251"));
            int joinedCount = 0;
            QStringList failedIfaces;
            for (const QNetworkInterface& iface : QNetworkInterface::allInterfaces()) {
                if (!(iface.flags() & QNetworkInterface::IsUp)) continue;
                if (iface.flags() & QNetworkInterface::IsLoopBack) continue;
                // 多网卡主机：逐网卡 join（不因个别网卡失败就放弃其它网卡）
                if (m_mdnsSocket->joinMulticastGroup(group, iface)) {
                    ++joinedCount;
                } else {
                    failedIfaces.append(iface.name());
                }
            }
            // 再尝试默认接口一次兜底（部分网卡未报告 CanMulticast 或逐一 join 失败）
            if (m_mdnsSocket->joinMulticastGroup(group)) ++joinedCount;
            if (joinedCount == 0) {
                emit logMessage(QStringLiteral("mDNS 组播加入失败（%1），仅能收到单播回复")
                                    .arg(failedIfaces.join(QStringLiteral(","))));
            } else if (!failedIfaces.isEmpty()) {
                emit logMessage(QStringLiteral("mDNS 组播部分网卡加入失败：%1")
                                    .arg(failedIfaces.join(QStringLiteral(","))));
            }
        }
        connect(m_mdnsSocket, &QUdpSocket::readyRead, this, &CastDiscovery::onMdnsReadyRead);
    }

    if (!m_finishTimer) {
        m_finishTimer = new QTimer(this);
        m_finishTimer->setSingleShot(true);
        connect(m_finishTimer, &QTimer::timeout, this, &CastDiscovery::finishScan);
    }
    if (!m_repeatTimer) {
        m_repeatTimer = new QTimer(this);
        m_repeatTimer->setSingleShot(true);
        connect(m_repeatTimer, &QTimer::timeout, this, [this]() {
            if (!m_scanning) return;
            sendProbes();
            sendMdnsQueries();
        });
    }
    sendProbes();
    sendMdnsQueries();
    if (timeoutMs > 800) m_repeatTimer->start(800);
    m_finishTimer->start(std::max(50, timeoutMs));
}

void CastDiscovery::sendProbes() {
    if (!m_scanning) return;
    if (m_tvSocket) {
        const QByteArray probe = buildTvProbe(m_scanNonce);
        QVector<QHostAddress> targets;
        auto addTarget = [&targets](const QHostAddress& a) {
            if (a.isNull()) return;
            for (const QHostAddress& t : targets) {
                if (t == a) return;
            }
            targets.append(a);
        };
        addTarget(QHostAddress(QHostAddress::Broadcast));
        for (const QNetworkInterface& iface : QNetworkInterface::allInterfaces()) {
            if (!(iface.flags() & QNetworkInterface::IsUp)) continue;
            if (iface.flags() & QNetworkInterface::IsLoopBack) continue;
            for (const QNetworkAddressEntry& entry : iface.addressEntries()) {
                if (entry.ip().protocol() != QAbstractSocket::IPv4Protocol) continue;
                addTarget(entry.broadcast());
            }
        }
        for (const QHostAddress& addr : targets) {
            m_tvSocket->writeDatagram(probe, addr, kCastReceiverPort);
        }
    }
    if (m_ssdpSocket) {
        const QByteArray msearch = buildSsdpMsearch();
        m_ssdpSocket->writeDatagram(msearch, QHostAddress(QStringLiteral("239.255.255.250")),
                                    kSsdpPort);
    }
}

void CastDiscovery::sendMdnsQueries() {
    if (!m_scanning || !m_mdnsSocket) return;
    const QString services[] = {QStringLiteral("_airplay._tcp.local"),
                                QStringLiteral("_raop._tcp.local"),
                                QStringLiteral("_leboremote._tcp.local")};
    const bool unicast = !m_mdnsBoundStandard;
    const QHostAddress group(QStringLiteral("224.0.0.251"));
    for (const QString& svc : services) {
        const QByteArray query = buildMdnsQuery(m_mdnsQueryId, svc, unicast);
        if (query.isEmpty()) continue;
        if (unicast) {
            m_mdnsSocket->writeDatagram(query, group, kMdnsPort);
            continue;
        }
        // 多网卡主机：每个有 IPv4 的网卡分别发一次组播查询，各网段设备都能收到
        bool sentPerIface = false;
        for (const QNetworkInterface& iface : QNetworkInterface::allInterfaces()) {
            if (!(iface.flags() & QNetworkInterface::IsUp)) continue;
            if (iface.flags() & QNetworkInterface::IsLoopBack) continue;
            bool hasIpv4 = false;
            for (const QNetworkAddressEntry& entry : iface.addressEntries()) {
                if (entry.ip().protocol() == QAbstractSocket::IPv4Protocol) {
                    hasIpv4 = true;
                    break;
                }
            }
            if (!hasIpv4) continue;
            QNetworkDatagram datagram(query, group, kMdnsPort);
            datagram.setInterfaceIndex(uint(iface.index()));
            if (m_mdnsSocket->writeDatagram(datagram) >= 0) sentPerIface = true;
        }
        if (!sentPerIface) m_mdnsSocket->writeDatagram(query, group, kMdnsPort);
    }
}

// ---------------------------------------------------------------- 三路响应处理
void CastDiscovery::onTvReadyRead() {
    while (m_tvSocket && m_tvSocket->hasPendingDatagrams()) {
        QByteArray datagram;
        datagram.resize(int(m_tvSocket->pendingDatagramSize()));
        QHostAddress from;
        quint16 fromPort = 0;
        m_tvSocket->readDatagram(datagram.data(), datagram.size(), &from, &fromPort);
        Q_UNUSED(fromPort)
        if (datagram.size() > kMaxJsonBytes) continue;
        LanScreenTvInfo info;
        if (!parseLanScreenTvInfo(datagram, &info)) continue;
        if (!m_scanNonce.isEmpty() &&
            info.nonce.compare(m_scanNonce, Qt::CaseInsensitive) != 0) {
            continue;
        }
        CastDevice d;
        d.kind = CastKind::LanScreenTv;
        d.id = info.deviceId;
        d.name = info.name.isEmpty() ? (info.model.isEmpty() ? from.toString() : info.model)
                                     : info.name;
        d.model = info.model;
        d.host = stripIpv4Mapped(from.toString());
        d.port = info.receiverPort != 0 ? info.receiverPort : kCastReceiverPort;
        d.detail = QStringLiteral("LanScreen TV · %1").arg(d.host);
        if (!d.model.isEmpty()) d.detail += QStringLiteral(" · %1").arg(d.model);
        d.castable = true;
        if (upsertDevice(d)) {
            emit logMessage(QStringLiteral("发现 LanScreen TV：%1（%2:%3）")
                                .arg(d.name, d.host)
                                .arg(d.port));
        }
    }
}

void CastDiscovery::onSsdpReadyRead() {
    while (m_ssdpSocket && m_ssdpSocket->hasPendingDatagrams()) {
        QByteArray datagram;
        datagram.resize(int(m_ssdpSocket->pendingDatagramSize()));
        QHostAddress from;
        quint16 fromPort = 0;
        m_ssdpSocket->readDatagram(datagram.data(), datagram.size(), &from, &fromPort);
        Q_UNUSED(fromPort)
        if (datagram.size() > kMaxSsdpBytes) continue;
        SsdpResponse resp;
        if (!parseSsdpResponse(datagram, &resp)) continue;
        if (m_fetchedLocations.contains(resp.location) ||
            m_pendingLocations.contains(resp.location)) {
            continue;
        }
        // 不在发起请求前标记 fetched：获取失败后下一轮 M-SEARCH 回复可重试
        fetchDescription(resp.location, stripIpv4Mapped(from.toString()));
    }
}

void CastDiscovery::fetchDescription(const QString& locationUrl, const QString& fallbackHost) {
    const QUrl loc(locationUrl);
    const QHostAddress locAddr(loc.host());
    if (!loc.isValid() || loc.scheme() != QLatin1String("http") ||
        locAddr.protocol() != QAbstractSocket::IPv4Protocol || locAddr.isLoopback()) {
        // 只允许 GET 局域网 IPv4 的 http 描述地址（防 SSRF / 本机探测）
        emit logMessage(QStringLiteral("忽略可疑 DLNA 描述地址：%1").arg(locationUrl));
        return;
    }
    const quint64 gen = m_scanGeneration;
    m_pendingLocations.insert(locationUrl);
    QNetworkRequest req{QUrl(locationUrl)};
    req.setTransferTimeout(1800);
    QNetworkReply* reply = networkManager()->get(req);
    m_pendingReplies.append(reply);
    connect(reply, &QNetworkReply::readyRead, this, [this, reply, gen]() {
        if (gen != m_scanGeneration) return;
        if (reply->bytesAvailable() > kMaxUpnpXmlBytes) reply->abort();
    });
    connect(reply, &QNetworkReply::finished, this,
            [this, reply, locationUrl, fallbackHost, gen]() {
                m_pendingReplies.removeAll(reply);
                const QNetworkReply::NetworkError netErr = reply->error();
                const QString errStr = reply->errorString();
                const QByteArray xml = reply->readAll();
                reply->deleteLater();
                if (gen != m_scanGeneration || !m_scanning) return;
                m_pendingLocations.remove(locationUrl);
                if (netErr != QNetworkReply::NoError) {
                    emit logMessage(QStringLiteral("DLNA 设备描述获取失败（%1）：%2")
                                        .arg(locationUrl, errStr));
                    return;
                }
                if (xml.size() > kMaxUpnpXmlBytes) {
                    emit logMessage(QStringLiteral("DLNA 设备描述过大，忽略：%1").arg(locationUrl));
                    return;
                }
                UpnpDeviceInfo info;
                if (!parseUpnpDescription(xml, locationUrl, &info)) {
                    emit logMessage(QStringLiteral("DLNA 设备描述解析失败：%1").arg(locationUrl));
                    return;
                }
                const QUrl url(locationUrl);
                QString host = url.host();
                if (host.isEmpty()) host = fallbackHost;
                CastDevice d;
                d.kind = CastKind::DlnaRenderer;
                d.id = info.udn.isEmpty() ? locationUrl : info.udn;
                d.name = info.friendlyName.isEmpty() ? host : info.friendlyName;
                d.model = info.modelName;
                d.host = host;
                d.port = quint16(url.port(80));
                d.locationUrl = locationUrl;
                d.controlUrl = info.avTransportControlUrl;
                d.serviceType = info.avTransportServiceType;
                d.castable = !d.controlUrl.isEmpty() && !d.serviceType.isEmpty();
                if (!d.castable) {
                    d.unsupportedReason = QStringLiteral("设备未提供 AVTransport 控制服务");
                }
                d.detail = QStringLiteral("DLNA · %1").arg(host.isEmpty() ? locationUrl : host);
                if (!d.model.isEmpty()) d.detail += QStringLiteral(" · %1").arg(d.model);
                m_fetchedLocations.insert(locationUrl);
                if (upsertDevice(d)) {
                    emit logMessage(QStringLiteral("发现 DLNA 设备：%1（%2:%3）%4")
                                        .arg(d.name, d.host)
                                        .arg(d.port)
                                        .arg(d.castable ? QString()
                                                        : QStringLiteral(" [不可投送]")));
                }
            });
}

void CastDiscovery::onMdnsReadyRead() {
    while (m_mdnsSocket && m_mdnsSocket->hasPendingDatagrams()) {
        QByteArray datagram;
        datagram.resize(int(m_mdnsSocket->pendingDatagramSize()));
        QHostAddress from;
        quint16 fromPort = 0;
        m_mdnsSocket->readDatagram(datagram.data(), datagram.size(), &from, &fromPort);
        Q_UNUSED(fromPort)
        if (datagram.size() > kMaxMdnsBytes) continue;
        handleMdnsPacket(datagram, from);
    }
}

void CastDiscovery::handleMdnsPacket(const QByteArray& data, const QHostAddress& from) {
    if (data.size() < 12) return;
    const quint16 id = readU16BE(data, 0);
    // mDNS 组播应答 ID=0；单播应答应回显本查询 ID；其它流量（其它进程查询/应答）忽略
    if (id != 0 && id != m_mdnsQueryId) return;
    const quint16 flags = readU16BE(data, 2);
    if (!(flags & 0x8000)) return;  // 只处理响应
    const quint16 qd = readU16BE(data, 4);
    const quint16 an = readU16BE(data, 6);
    const quint16 ns = readU16BE(data, 8);
    const quint16 ar = readU16BE(data, 10);
    int pos = 12;
    for (int i = 0; i < qd; ++i) {
        QString qname;
        if (!readDnsName(data, pos, &qname)) return;
        if (pos + 4 > data.size()) return;
        pos += 4;
    }
    const int total = int(an) + int(ns) + int(ar);
    if (total < 0 || total > 512) return;
    const QString fromIp = stripIpv4Mapped(from.toString());
    bool changed = false;

    for (int i = 0; i < total; ++i) {
        QString ownerRaw;
        if (!readDnsName(data, pos, &ownerRaw)) return;
        if (pos + 10 > data.size()) return;
        const quint16 type = readU16BE(data, pos);
        const quint16 rdlen = readU16BE(data, pos + 8);
        pos += 10;
        const int rdataStart = pos;
        if (rdataStart + int(rdlen) > data.size()) return;
        const int rdataEnd = rdataStart + int(rdlen);
        const QString owner = normalizeDnsName(ownerRaw);
        if (owner.isEmpty()) {
            pos = rdataEnd;
            continue;
        }
        if (type == 12) {  // PTR
            int p = rdataStart;
            QString target;
            if (readDnsName(data, p, &target) && p <= rdataEnd) {
                const QString svc = owner;
                if (isKnownMdnsService(svc)) {
                    const QString instKey = normalizeDnsName(target);
                    if (!instKey.isEmpty()) {
                        MdnsInstance& st = m_mdnsInstances[instKey];
                        if (st.instance.isEmpty()) st.instance = instKey;
                        st.service = svc;
                        if (st.displayName.isEmpty())
                            st.displayName = displayNameForInstance(target, svc);
                        if (st.fallbackHost.isEmpty()) st.fallbackHost = fromIp;
                        changed = true;
                    }
                }
            }
        } else if (type == 33) {  // SRV
            if (rdlen >= 7) {
                const quint16 port = readU16BE(data, rdataStart + 4);
                int p = rdataStart + 6;
                QString target;
                if (readDnsName(data, p, &target) && p <= rdataEnd) {
                    MdnsInstance& st = m_mdnsInstances[owner];
                    if (st.instance.isEmpty()) st.instance = owner;
                    if (st.service.isEmpty()) st.service = inferServiceFromInstance(owner);
                    if (st.displayName.isEmpty() && !st.service.isEmpty())
                        st.displayName = displayNameForInstance(ownerRaw, st.service);
                    st.target = normalizeDnsName(target);
                    st.port = port;
                    if (st.fallbackHost.isEmpty()) st.fallbackHost = fromIp;
                    changed = true;
                }
            }
        } else if (type == 16) {  // TXT
            MdnsInstance& st = m_mdnsInstances[owner];
            if (st.instance.isEmpty()) st.instance = owner;
            if (st.service.isEmpty()) st.service = inferServiceFromInstance(owner);
            if (st.displayName.isEmpty() && !st.service.isEmpty())
                st.displayName = displayNameForInstance(ownerRaw, st.service);
            int p = rdataStart;
            int entries = 0;
            while (p < rdataEnd && entries < 64) {
                const quint8 len = quint8(data.at(p++));
                if (p + int(len) > rdataEnd) break;
                const QString entry = QString::fromUtf8(data.constData() + p, len);
                p += len;
                ++entries;
                const int eq = entry.indexOf(QLatin1Char('='));
                if (eq > 0) st.txt.insert(entry.left(eq).trimmed().toLower(), entry.mid(eq + 1));
            }
            if (st.fallbackHost.isEmpty()) st.fallbackHost = fromIp;
            changed = true;
        } else if (type == 1) {  // A
            if (rdlen == 4) {
                const quint32 ip = (quint32(quint8(data.at(rdataStart))) << 24) |
                                   (quint32(quint8(data.at(rdataStart + 1))) << 16) |
                                   (quint32(quint8(data.at(rdataStart + 2))) << 8) |
                                   quint32(quint8(data.at(rdataStart + 3)));
                const QString ipStr = QHostAddress(ip).toString();
                m_mdnsHostIp.insert(owner, ipStr);
                for (auto it = m_mdnsInstances.begin(); it != m_mdnsInstances.end(); ++it) {
                    if (!it.value().target.isEmpty() && it.value().target == owner)
                        it.value().ip = ipStr;
                }
                changed = true;
            }
        }
        pos = rdataEnd;
    }
    if (changed) rebuildMdnsDevices();
}

void CastDiscovery::rebuildMdnsDevices() {
    bool changed = false;
    for (auto it = m_mdnsInstances.constBegin(); it != m_mdnsInstances.constEnd(); ++it) {
        const MdnsInstance& st = it.value();
        if (!isKnownMdnsService(st.service)) continue;
        QString host = st.ip;
        if (host.isEmpty() && !st.target.isEmpty()) host = m_mdnsHostIp.value(st.target);
        if (host.isEmpty()) host = st.fallbackHost;
        QString model = st.txt.value(QStringLiteral("model"));
        if (model.isEmpty()) model = st.txt.value(QStringLiteral("am"));
        if (model.isEmpty()) model = st.txt.value(QStringLiteral("md"));
        if (model.isEmpty()) model = st.txt.value(QStringLiteral("ty"));

        const bool isMulti = st.service.contains(QStringLiteral("_leboremote"));
        const QString typeLabel = isMulti ? QStringLiteral("多屏互动") : QStringLiteral("AirPlay");
        CastDevice d;
        d.kind = isMulti ? CastKind::MultiScreen : CastKind::AirPlay;
        d.id = st.instance.isEmpty() ? it.key() : st.instance;
        d.name = st.displayName.isEmpty() ? d.id : st.displayName;
        d.model = model;
        d.host = host;
        d.port = st.port;
        d.detail = typeLabel;
        if (!host.isEmpty()) d.detail += QStringLiteral(" · %1").arg(host);
        if (!model.isEmpty()) d.detail += QStringLiteral(" · %1").arg(model);
        d.castable = false;
        d.unsupportedReason = QStringLiteral("本期仅支持 LanScreen TV App 与 DLNA 实时流投送");
        if (upsertDevice(d, false)) {
            changed = true;
            emit logMessage(QStringLiteral("发现 %1 设备：%2（%3）")
                                .arg(typeLabel, d.name, d.host));
        }
    }
    if (changed) emit devicesChanged();
}

bool CastDiscovery::upsertDevice(const CastDevice& device, bool emitOnChange) {
    auto same = [](const CastDevice& a, const CastDevice& b) {
        return a.kind == b.kind && a.id.compare(b.id, Qt::CaseInsensitive) == 0 &&
               a.name == b.name && a.model == b.model && a.host == b.host &&
               a.port == b.port && a.detail == b.detail && a.locationUrl == b.locationUrl &&
               a.controlUrl == b.controlUrl && a.serviceType == b.serviceType &&
               a.castable == b.castable && a.unsupportedReason == b.unsupportedReason;
    };
    for (CastDevice& existing : m_devices) {
        if (existing.kind == device.kind &&
            existing.id.compare(device.id, Qt::CaseInsensitive) == 0) {
            if (same(existing, device)) return false;
            existing = device;
            if (emitOnChange) emit devicesChanged();
            return true;
        }
    }
    m_devices.append(device);
    if (emitOnChange) emit devicesChanged();
    return true;
}

// ---------------------------------------------------------------- 触发 TV 投送
bool CastDiscovery::triggerLanScreenTv(const CastDevice& receiver, const QString& pcHost,
                                       quint16 pcPort, const QString& pcName,
                                       const QString& pcIdHex, QString* error) {
    auto fail = [error](const QString& text) {
        if (error) *error = text;
        return false;
    };
    if (receiver.kind != CastKind::LanScreenTv) {
        return fail(QStringLiteral("不是 LanScreen TV 接收端"));
    }
    if (receiver.host.isEmpty()) return fail(QStringLiteral("接收端地址为空"));
    const QHostAddress host(receiver.host);
    if (host.protocol() != QAbstractSocket::IPv4Protocol) {
        return fail(QStringLiteral("接收端地址不是 IPv4：%1").arg(receiver.host));
    }
    const quint16 port = receiver.port != 0 ? receiver.port : kCastReceiverPort;
    const QString nonce = randomNonceHex();
    const QByteArray payload = buildTvCast(nonce, pcHost, pcPort, pcName, pcIdHex);

    cleanupTriggerSocket();
    const quint64 gen = m_triggerGeneration;
    auto* sock = new QUdpSocket(this);
    if (!sock->bind(QHostAddress::AnyIPv4, 0)) {
        const QString err = sock->errorString();
        sock->deleteLater();
        return fail(QStringLiteral("触发套接字绑定失败：%1").arg(err));
    }
    const qint64 sent = sock->writeDatagram(payload, host, port);
    if (sent != payload.size()) {
        const QString err = sock->errorString();
        sock->deleteLater();
        return fail(QStringLiteral("发送 tv-cast 失败：%1").arg(err));
    }
    m_triggerSocket = sock;
    const QString receiverHost = receiver.host;

    // 非阻塞收集 tv-cast-ack（≤600ms）：250ms 补发一次，超时只记录不阻塞 UI。
    connect(sock, &QUdpSocket::readyRead, this, [this, sock, gen, nonce, receiverHost]() {
        if (gen != m_triggerGeneration || m_triggerSocket != sock) return;
        while (sock->hasPendingDatagrams()) {
            QByteArray datagram;
            datagram.resize(int(sock->pendingDatagramSize()));
            QHostAddress from;
            quint16 fromPort = 0;
            sock->readDatagram(datagram.data(), datagram.size(), &from, &fromPort);
            if (datagram.size() > kMaxJsonBytes) continue;
            if (stripIpv4Mapped(from.toString()) != receiverHost) continue;
            TvCastAck ack;
            if (!parseTvCastAck(datagram, &ack)) continue;
            if (ack.nonce.compare(nonce, Qt::CaseInsensitive) != 0) continue;
            if (ack.ok) {
                emit logMessage(QStringLiteral("电视已确认投送请求（%1）").arg(receiverHost));
            } else {
                emit logMessage(QStringLiteral("电视拒绝投送请求（%1）：%2")
                                    .arg(receiverHost,
                                         ack.error.isEmpty() ? QStringLiteral("未知原因")
                                                             : ack.error));
            }
            cleanupTriggerSocket();
            return;
        }
    });
    QTimer::singleShot(250, this, [this, sock, gen, payload, host, port]() {
        if (gen != m_triggerGeneration || m_triggerSocket != sock) return;
        sock->writeDatagram(payload, host, port);
    });
    QTimer::singleShot(600, this, [this, sock, gen, receiverHost, port]() {
        if (gen != m_triggerGeneration || m_triggerSocket != sock) return;
        emit logMessage(QStringLiteral("tv-cast 已发送到 %1:%2，未收到 ACK（继续）")
                            .arg(receiverHost)
                            .arg(port));
        cleanupTriggerSocket();
    });
    if (error) error->clear();
    return true;
}

}  // namespace lsc
