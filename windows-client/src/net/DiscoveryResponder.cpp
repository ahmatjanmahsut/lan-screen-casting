#include "DiscoveryResponder.h"
#include "security/Crypto.h"

#include <QDateTime>
#include <QDebug>
#include <QLoggingCategory>
#include <QNetworkInterface>
#include <QTimer>
#include <QUdpSocket>

Q_LOGGING_CATEGORY(lcDiscovery, "lsc.net.discovery")

namespace lsc {
namespace {

constexpr quint16 kMdnsPort = 5353;
constexpr quint16 kMdnsTtl = 120;
constexpr quint16 kDnsTypeA = 1;
constexpr quint16 kDnsTypePTR = 12;
constexpr quint16 kDnsTypeTXT = 16;
constexpr quint16 kDnsTypeSRV = 33;
constexpr quint16 kDnsClassIN = 1;

void writeU16(QByteArray& out, quint16 v) {
    out.append(char(v & 0xFF));
    out.append(char((v >> 8) & 0xFF));
}
void writeU32(QByteArray& out, quint32 v) {
    for (int i = 0; i < 4; ++i) out.append(char((v >> (8 * i)) & 0xFF));
}

void writeName(QByteArray& out, const QString& name) {
    if (name.isEmpty()) {
        out.append(char(0));
        return;
    }
    const QStringList labels = name.split(QLatin1Char('.'), Qt::SkipEmptyParts);
    for (const QString& label : labels) {
        const QByteArray utf8 = label.toUtf8();
        if (utf8.size() > 63) continue;
        out.append(char(utf8.size()));
        out.append(utf8);
    }
    out.append(char(0));
}

// 解析 DNS 名称（支持压缩指针）
bool readName(const QByteArray& data, int& pos, QString* name, int depth = 0) {
    if (depth > 8) return false;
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
                pos = p;  // 指针之后才是下一字段
                jumped = true;
            }
            p = offset;
            continue;
        }
        if (len & 0xC0) return false;  // 扩展标签类型不支持
        if (p + 1 + len > data.size()) return false;
        labels.append(QString::fromUtf8(data.mid(p + 1, len)));
        p += 1 + len;
    }
    if (!jumped) pos = p;
    *name = labels.join(QLatin1Char('.'));
    return true;
}

void writeRecord(QByteArray& out, const QString& name, quint16 type, quint16 cls, quint32 ttl,
                 const QByteArray& rdata) {
    writeName(out, name);
    writeU16(out, type);
    writeU16(out, cls);
    writeU32(out, ttl);
    writeU16(out, quint16(rdata.size()));
    out.append(rdata);
}

QByteArray buildSrvRdata(quint16 port, const QString& target) {
    QByteArray r;
    writeU16(r, 0);  // priority
    writeU16(r, 0);  // weight
    writeU16(r, port);
    writeName(r, target);
    return r;
}

QByteArray buildTxtRdata(const QVector<QByteArray>& entries) {
    QByteArray r;
    for (const QByteArray& e : entries) {
        if (e.size() > 255) continue;
        r.append(char(e.size()));
        r.append(e);
    }
    return r;
}

}  // namespace

DiscoveryResponder::DiscoveryResponder(QObject* parent) : QObject(parent) {}

DiscoveryResponder::~DiscoveryResponder() { stop(); }

QString DiscoveryResponder::instanceName() const {
    return QStringLiteral("LanScreen-%1._lanscreen._tcp.local")
        .arg(QString::fromLatin1(m_config.serverId.left(4).toHex()));
}

QString DiscoveryResponder::hostName() const {
    return QStringLiteral("lanscreen-%1.local")
        .arg(QString::fromLatin1(m_config.serverId.left(4).toHex()));
}

QString DiscoveryResponder::fingerprint() const {
    const QByteArray fp = crypto::sha256(m_config.identityPub);
    return QString::fromLatin1(fp.left(8).toHex());
}

QVector<QHostAddress> DiscoveryResponder::localAddresses() const {
    QVector<QHostAddress> result;
    for (const QNetworkInterface& iface : QNetworkInterface::allInterfaces()) {
        if (!(iface.flags() & QNetworkInterface::IsUp)) continue;
        if (iface.flags() & QNetworkInterface::IsLoopBack) continue;
        for (const QNetworkAddressEntry& entry : iface.addressEntries()) {
            const QHostAddress a = entry.ip();
            if (a.protocol() == QAbstractSocket::IPv4Protocol && !a.isLoopback()) {
                if (!result.contains(a)) result.append(a);
            }
        }
    }
    if (result.isEmpty()) result.append(QHostAddress(QHostAddress::LocalHost));
    return result;
}

QByteArray DiscoveryResponder::buildDiscoveryMessage(quint8 type, quint32 requestId) const {
    proto::DiscoveryMessage m;
    m.type = type;
    m.requestId = requestId;
    m.serverId = m_config.serverId;
    m.alias = m_config.alias;
    m.protoMin = 1;
    m.protoMax = 1;
    m.tcpPort = m_config.tcpPort;
    m.fingerprint = crypto::sha256(m_config.identityPub).left(32);
    m.consent = m_config.consent;
    return proto::encodeDiscovery(m);
}

bool DiscoveryResponder::start(const Config& config, QString* error) {
    stop();
    m_config = config;
    if (m_config.serverId.size() != 16) m_config.serverId = crypto::randomBytes(16);

    m_discoverySocket = new QUdpSocket(this);
    if (!m_discoverySocket->bind(QHostAddress::AnyIPv4, m_config.discoveryPort,
                                 QUdpSocket::DontShareAddress)) {
        if (error) {
            *error = QStringLiteral("UDP %1 被占用：%2")
                         .arg(m_config.discoveryPort)
                         .arg(m_discoverySocket->errorString());
        }
        m_discoverySocket->deleteLater();
        m_discoverySocket = nullptr;
        return false;
    }
    m_discoveryPort = m_config.discoveryPort;
    connect(m_discoverySocket, &QUdpSocket::readyRead, this,
            &DiscoveryResponder::onDiscoveryReadyRead);

    if (m_config.enableMdns) {
        QString mdnsError;
        if (!startMdns(&mdnsError)) {
            qCWarning(lcDiscovery) << "mDNS 启动失败（继续使用 UDP 广播）:" << mdnsError;
        }
    }

    m_announceCount = 0;
    m_announceTimer = new QTimer(this);
    m_announceTimer->setInterval(1000);
    connect(m_announceTimer, &QTimer::timeout, this, &DiscoveryResponder::announceTick);
    m_announceTimer->start();

    qCInfo(lcDiscovery) << "发现服务已启动 UDP" << m_discoveryPort
                        << "mDNS:" << (m_mdnsSocket != nullptr);
    return true;
}

void DiscoveryResponder::stop() {
    if (m_announceTimer) {
        m_announceTimer->stop();
        m_announceTimer->deleteLater();
        m_announceTimer = nullptr;
    }
    if (m_config.discoverable && m_mdnsSocket) sendBye();
    stopMdns();
    if (m_discoverySocket) {
        m_discoverySocket->close();
        m_discoverySocket->deleteLater();
        m_discoverySocket = nullptr;
    }
    m_discoveryPort = 0;
}

void DiscoveryResponder::setDiscoverable(bool on) {
    if (m_config.discoverable == on) return;
    m_config.discoverable = on;
    if (on) {
        if (m_config.enableMdns && !m_mdnsSocket) {
            QString err;
            startMdns(&err);
        }
        announceNow();
    } else {
        sendBye();
        stopMdns();
    }
    emit discoverabilityChanged(on);
}

void DiscoveryResponder::announceNow() {
    if (!m_config.discoverable || !m_discoverySocket) return;
    // 定向广播 + 全网广播
    sendAnnounce(QHostAddress(QHostAddress::Broadcast), 0);
    for (const QNetworkInterface& iface : QNetworkInterface::allInterfaces()) {
        if (!(iface.flags() & QNetworkInterface::IsUp)) continue;
        for (const QNetworkAddressEntry& entry : iface.addressEntries()) {
            if (entry.broadcast().isNull()) continue;
            if (entry.ip().protocol() != QAbstractSocket::IPv4Protocol) continue;
            sendAnnounce(entry.broadcast(), 0);
        }
    }
    if (m_mdnsSocket) {
        const QByteArray packet = buildMdnsResponse(QString(), 0, false, 0, false);
        sendMdnsPacket(packet, QHostAddress(QStringLiteral("224.0.0.251")), m_config.mdnsPort);
    }
}

void DiscoveryResponder::sendAnnounce(const QHostAddress& to, quint32 requestId, quint16 port) {
    if (!m_discoverySocket) return;
    const QByteArray packet = buildDiscoveryMessage(proto::DiscoveryMessage::Announce, requestId);
    const quint16 destPort = port == 0 ? m_config.discoveryPort : port;
    m_discoverySocket->writeDatagram(packet, to, destPort);
}

void DiscoveryResponder::sendBye() {
    if (!m_discoverySocket || !m_config.discoverable) return;
    const QByteArray packet = buildDiscoveryMessage(proto::DiscoveryMessage::Bye, 0);
    m_discoverySocket->writeDatagram(packet, QHostAddress(QHostAddress::Broadcast),
                                     m_config.discoveryPort);
    // mDNS goodbye：TTL = 0
    if (m_mdnsSocket) {
        QByteArray goodbye;
        const QByteArray rdata = [this]() {
            QByteArray r;
            writeName(r, instanceName());
            return r;
        }();
        writeRecord(goodbye, QStringLiteral("_lanscreen._tcp.local"), kDnsTypePTR, kDnsClassIN, 0,
                    rdata);
        QByteArray packet2;
        writeU16(packet2, 0);
        writeU16(packet2, 0x8400);
        writeU16(packet2, 0);
        writeU16(packet2, 1);
        writeU16(packet2, 0);
        writeU16(packet2, 0);
        packet2.append(goodbye);
        sendMdnsPacket(packet2, QHostAddress(QStringLiteral("224.0.0.251")), m_config.mdnsPort);
    }
}

void DiscoveryResponder::announceTick() {
    ++m_announceCount;
    if (m_announceCount > 3) {
        // 之后改为每 60s 一次（TTL 120s 的一半）
        if (m_announceTimer) m_announceTimer->setInterval(60000);
        if (m_config.discoverable) announceNow();
        return;
    }
    if (m_config.discoverable) announceNow();
}

void DiscoveryResponder::onDiscoveryReadyRead() {
    while (m_discoverySocket && m_discoverySocket->hasPendingDatagrams()) {
        QByteArray datagram;
        datagram.resize(int(m_discoverySocket->pendingDatagramSize()));
        QHostAddress from;
        quint16 fromPort = 0;
        m_discoverySocket->readDatagram(datagram.data(), datagram.size(), &from, &fromPort);
        qCDebug(lcDiscovery) << "UDP 发现报文" << datagram.size() << "字节 from" << from << fromPort;

        proto::DiscoveryMessage msg;
        if (!proto::decodeDiscovery(datagram, &msg)) continue;
        if (msg.type != proto::DiscoveryMessage::Probe) continue;
        emit probeReceived(from, msg.requestId);
        if (!m_config.discoverable) continue;
        // 单播回复 ANNOUNCE，端口必须是请求方源端口（协议 §8）
        sendAnnounce(from, msg.requestId, fromPort);
        qCDebug(lcDiscovery) << "回复 ANNOUNCE 到" << from << fromPort;
    }
}

// ---------------------------------------------------------------- mDNS
bool DiscoveryResponder::startMdns(QString* error) {
    if (m_mdnsSocket) return true;
    m_mdnsSocket = new QUdpSocket(this);
    if (!m_mdnsSocket->bind(QHostAddress::AnyIPv4, m_config.mdnsPort,
                            QUdpSocket::ShareAddress | QUdpSocket::ReuseAddressHint)) {
        if (error) *error = QStringLiteral("mDNS 绑定 5353 失败：%1").arg(m_mdnsSocket->errorString());
        m_mdnsSocket->deleteLater();
        m_mdnsSocket = nullptr;
        return false;
    }
    joinMulticast();
    connect(m_mdnsSocket, &QUdpSocket::readyRead, this, &DiscoveryResponder::onMdnsReadyRead);
    return true;
}

void DiscoveryResponder::stopMdns() {
    if (!m_mdnsSocket) return;
    m_mdnsSocket->close();
    m_mdnsSocket->deleteLater();
    m_mdnsSocket = nullptr;
}

void DiscoveryResponder::joinMulticast() {
    if (!m_mdnsSocket) return;
    const QHostAddress group(QStringLiteral("224.0.0.251"));
    bool joinedAny = false;
    for (const QNetworkInterface& iface : QNetworkInterface::allInterfaces()) {
        if (!(iface.flags() & QNetworkInterface::IsUp)) continue;
        if (!(iface.flags() & QNetworkInterface::CanMulticast)) continue;
        if (m_mdnsSocket->joinMulticastGroup(group, iface)) joinedAny = true;
    }
    if (!joinedAny) {
        // 至少尝试默认接口
        m_mdnsSocket->joinMulticastGroup(group);
    }
}

QByteArray DiscoveryResponder::buildMdnsResponse(const QString& questionName, quint16 questionType,
                                                 bool unicast, quint16 queryId,
                                                 bool includeQuestion) const {
    const QString instance = instanceName();
    const QString host = hostName();
    const QString service = QStringLiteral("_lanscreen._tcp.local");
    const quint32 ttl = kMdnsTtl;

    QByteArray answers;
    QByteArray additional;
    quint16 anCount = 0;
    quint16 arCount = 0;

    auto wants = [&](quint16 type, quint16 wanted) {
        return questionType == 0 || questionType == wanted || questionType == 255;
    };

    if (questionName.isEmpty() || questionName.compare(service, Qt::CaseInsensitive) == 0 ||
        questionName.compare(instance, Qt::CaseInsensitive) == 0) {
        if (wants(questionType, kDnsTypePTR)) {
            QByteArray rdata;
            writeName(rdata, instance);
            writeRecord(answers, service, kDnsTypePTR, kDnsClassIN, ttl, rdata);
            ++anCount;
        }
    }

    if (questionName.isEmpty() || questionName.compare(instance, Qt::CaseInsensitive) == 0) {
        if (wants(questionType, kDnsTypeSRV)) {
            writeRecord(answers, instance, kDnsTypeSRV, quint16(kDnsClassIN | (unicast ? 0 : 0x8000)),
                        ttl, buildSrvRdata(m_config.tcpPort, host));
            ++anCount;
        }
        if (wants(questionType, kDnsTypeTXT)) {
            QVector<QByteArray> entries;
            entries.append(QByteArrayLiteral("v=1"));
            entries.append(QByteArrayLiteral("id=") + m_config.serverId.toHex());
            entries.append(QByteArrayLiteral("alias=") + m_config.alias.toUtf8());
            entries.append(QByteArrayLiteral("fp=") + fingerprint().toLatin1());
            entries.append(QByteArrayLiteral("port=") + QByteArray::number(m_config.tcpPort));
            entries.append(QByteArrayLiteral("consent=") + QByteArray::number(int(m_config.consent)));
            writeRecord(answers, instance, kDnsTypeTXT,
                        quint16(kDnsClassIN | (unicast ? 0 : 0x8000)), ttl, buildTxtRdata(entries));
            ++anCount;
        }
    }

    if (questionName.isEmpty() || questionName.compare(host, Qt::CaseInsensitive) == 0 ||
        questionName.compare(instance, Qt::CaseInsensitive) == 0) {
        if (wants(questionType, kDnsTypeA) || questionType == 0) {
            for (const QHostAddress& a : localAddresses()) {
                if (a.protocol() != QAbstractSocket::IPv4Protocol) continue;
                const quint32 ip = a.toIPv4Address();
                QByteArray rdata;
                for (int i = 3; i >= 0; --i) rdata.append(char((ip >> (8 * i)) & 0xFF));
                writeRecord(additional, host, kDnsTypeA,
                            quint16(kDnsClassIN | (unicast ? 0 : 0x8000)), ttl, rdata);
                ++arCount;
            }
        }
    }

    QByteArray packet;
    writeU16(packet, queryId);
    writeU16(packet, 0x8400);  // QR=1, AA=1
    writeU16(packet, includeQuestion ? 1 : 0);
    writeU16(packet, anCount);
    writeU16(packet, 0);
    writeU16(packet, arCount);
    if (includeQuestion && !questionName.isEmpty()) {
        writeName(packet, questionName);
        writeU16(packet, questionType == 0 ? 255 : questionType);
        writeU16(packet, kDnsClassIN);
    }
    packet.append(answers);
    packet.append(additional);
    return packet;
}

void DiscoveryResponder::sendMdnsPacket(const QByteArray& packet, const QHostAddress& to,
                                        quint16 port) {
    if (!m_mdnsSocket) return;
    m_mdnsSocket->writeDatagram(packet, to, port);
}

void DiscoveryResponder::onMdnsReadyRead() {
    while (m_mdnsSocket && m_mdnsSocket->hasPendingDatagrams()) {
        QByteArray datagram;
        datagram.resize(int(m_mdnsSocket->pendingDatagramSize()));
        QHostAddress from;
        quint16 fromPort = 0;
        m_mdnsSocket->readDatagram(datagram.data(), datagram.size(), &from, &fromPort);
        if (datagram.size() < 12) continue;
        qCDebug(lcDiscovery) << "mDNS 收到" << datagram.size() << "字节 from" << from << fromPort;

        const quint16 id = quint16(quint8(datagram.at(0)) | (quint16(quint8(datagram.at(1))) << 8));
        const quint16 flags = quint16(quint8(datagram.at(2)) | (quint16(quint8(datagram.at(3))) << 8));
        if (flags & 0x8000) continue;  // 响应，忽略
        const quint16 qdCount = quint16(quint8(datagram.at(4)) | (quint16(quint8(datagram.at(5))) << 8));
        if (qdCount == 0) continue;

        int pos = 12;
        QString qname;
        if (!readName(datagram, pos, &qname)) {
            qCDebug(lcDiscovery) << "mDNS 名称解析失败";
            continue;
        }
        if (pos + 4 > datagram.size()) continue;
        const quint16 qtype = quint16(quint8(datagram.at(pos)) | (quint16(quint8(datagram.at(pos + 1))) << 8));
        const quint16 qclass = quint16(quint8(datagram.at(pos + 2)) | (quint16(quint8(datagram.at(pos + 3))) << 8));
        pos += 4;
        Q_UNUSED(qclass)

        if (!m_config.discoverable) continue;

        const QString service = QStringLiteral("_lanscreen._tcp.local");
        const QString instance = instanceName();
        const QString host = hostName();
        const bool matches = qname.compare(service, Qt::CaseInsensitive) == 0 ||
                             qname.compare(instance, Qt::CaseInsensitive) == 0 ||
                             qname.compare(host, Qt::CaseInsensitive) == 0;
        if (!matches) continue;

        const bool legacyUnicast = fromPort != m_config.mdnsPort;
        const QByteArray response = buildMdnsResponse(qname, qtype, legacyUnicast, id, true);
        if (legacyUnicast) {
            sendMdnsPacket(response, from, fromPort);
        } else {
            sendMdnsPacket(response, QHostAddress(QStringLiteral("224.0.0.251")),
                           m_config.mdnsPort);
        }
        qCDebug(lcDiscovery) << "mDNS 查询" << qname << qtype << "from" << from << fromPort
                             << "→ 响应" << response.size() << "字节";
    }
}

}  // namespace lsc
