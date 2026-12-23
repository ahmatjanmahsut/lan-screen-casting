#include "dlna/DlnaControl.h"

#include <QEventLoop>
#include <QLoggingCategory>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimer>
#include <QUrl>
#include <QXmlStreamReader>

Q_LOGGING_CATEGORY(lcDlnaControl, "lsc.dlna.control")

namespace lsc {
namespace {

QString escapeXml(const QString& s) {
    QString out;
    out.reserve(s.size() + 16);
    for (const QChar c : s) {
        const ushort u = c.unicode();
        // XML 1.0 不允许的控制字符无法通过实体转义表达，直接丢弃避免产出非法 XML
        if (u < 0x20 && u != 0x09 && u != 0x0A && u != 0x0D) continue;
        switch (u) {
            case '&': out += QStringLiteral("&amp;"); break;
            case '<': out += QStringLiteral("&lt;"); break;
            case '>': out += QStringLiteral("&gt;"); break;
            case '"': out += QStringLiteral("&quot;"); break;
            case '\'': out += QStringLiteral("&apos;"); break;
            default: out += c; break;
        }
    }
    return out;
}

/** HTTP 头值不允许 CR/LF（防头注入） */
QString sanitizeHeaderValue(const QString& s) {
    QString out;
    out.reserve(s.size());
    for (const QChar c : s) {
        if (c == QLatin1Char('\r') || c == QLatin1Char('\n')) continue;
        out += c;
    }
    return out;
}

QString localNameOf(const QXmlStreamReader& xml) {
    QString n = xml.name().toString();
    const int colon = n.indexOf(QLatin1Char(':'));
    if (colon >= 0) n = n.mid(colon + 1);
    return n;
}

QByteArray soapEnvelope(const QString& serviceType, const QString& action,
                        const QByteArray& innerArgs) {
    const QString st = serviceType.isEmpty() ? QStringLiteral("urn:schemas-upnp-org:service:AVTransport:1")
                                             : serviceType;
    QByteArray body;
    body += "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n";
    body += "<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
            "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\">";
    body += "<s:Body>";
    body += "<u:" + action.toUtf8() + " xmlns:u=\"" + escapeXml(st).toUtf8() + "\">";
    body += innerArgs;
    body += "</u:" + action.toUtf8() + "></s:Body></s:Envelope>";
    return body;
}

}  // namespace

QString DlnaControl::defaultServiceType() {
    return QStringLiteral("urn:schemas-upnp-org:service:AVTransport:1");
}

QString DlnaControl::liveUri(const QString& host, quint16 port, const QString& token) {
    const QString base = QStringLiteral("http://%1:%2/live.ts").arg(host).arg(port);
    if (token.isEmpty()) return base;
    return base + QStringLiteral("?token=") +
           QString::fromLatin1(QUrl::toPercentEncoding(token));
}

QByteArray DlnaControl::buildDidlMetadata(const QString& title, const QString& protocolInfo,
                                          const QString& resourceUrl) {
    const QString t = title.trimmed().isEmpty() ? QStringLiteral("LanScreen") : title;
    const QString proto =
        protocolInfo.isEmpty() ? QStringLiteral("http-get:*:video/mp2t:*") : protocolInfo;
    QByteArray out;
    out += "<?xml version=\"1.0\" encoding=\"utf-8\"?>";
    out += "<DIDL-Lite xmlns=\"urn:schemas-upnp-org:metadata-1-0/DIDL-Lite/\" "
           "xmlns:dc=\"http://purl.org/dc/elements/1.1/\" "
           "xmlns:upnp=\"urn:schemas-upnp-org:metadata-1-0/upnp/\">";
    out += "<item id=\"0\" parentID=\"-1\" restricted=\"1\">";
    out += "<dc:title>" + escapeXml(t).toUtf8() + "</dc:title>";
    out += "<upnp:class>object.item.videoItem</upnp:class>";
    out += "<res protocolInfo=\"" + escapeXml(proto).toUtf8() + "\">" +
           escapeXml(resourceUrl).toUtf8() + "</res>";
    out += "</item></DIDL-Lite>";
    return out;
}

QByteArray DlnaControl::buildSetAvTransportUriBody(const QString& currentUri,
                                                   const QString& metadata,
                                                   const QString& serviceType,
                                                   const QString& instanceId) {
    QByteArray args;
    args += "<InstanceID>" + escapeXml(instanceId).toUtf8() + "</InstanceID>";
    args += "<CurrentURI>" + escapeXml(currentUri).toUtf8() + "</CurrentURI>";
    args += "<CurrentURIMetaData>" + escapeXml(metadata).toUtf8() + "</CurrentURIMetaData>";
    return soapEnvelope(serviceType, QStringLiteral("SetAVTransportURI"), args);
}

QByteArray DlnaControl::buildPlayBody(const QString& serviceType, const QString& speed,
                                      const QString& instanceId) {
    QByteArray args;
    args += "<InstanceID>" + escapeXml(instanceId).toUtf8() + "</InstanceID>";
    args += "<Speed>" + escapeXml(speed).toUtf8() + "</Speed>";
    return soapEnvelope(serviceType, QStringLiteral("Play"), args);
}

QByteArray DlnaControl::buildStopBody(const QString& serviceType, const QString& instanceId) {
    QByteArray args;
    args += "<InstanceID>" + escapeXml(instanceId).toUtf8() + "</InstanceID>";
    return soapEnvelope(serviceType, QStringLiteral("Stop"), args);
}

QString DlnaControl::soapActionHeader(const QString& serviceType, const QString& action) {
    const QString st = serviceType.isEmpty() ? defaultServiceType() : serviceType;
    return QStringLiteral("\"%1#%2\"").arg(sanitizeHeaderValue(st), sanitizeHeaderValue(action));
}

bool DlnaControl::parseUpnpFault(const QByteArray& body, QString* error) {
    if (body.isEmpty() || body.size() > 64 * 1024) return false;
    QXmlStreamReader xml(body);
    QString errorCode;
    QString errorText;
    QString faultString;
    bool hasFault = false;
    bool inFault = false;
    while (!xml.atEnd()) {
        xml.readNext();
        if (xml.isStartElement()) {
            const QString name = localNameOf(xml);
            if (name == QLatin1String("Fault")) {
                hasFault = true;
                inFault = true;
            } else if (inFault && name == QLatin1String("errorCode")) {
                errorCode = xml.readElementText().trimmed();
            } else if (inFault && name == QLatin1String("errorText")) {
                errorText = xml.readElementText().trimmed();
            } else if (inFault && name == QLatin1String("faultstring")) {
                faultString = xml.readElementText().trimmed();
            }
        } else if (xml.isEndElement()) {
            if (localNameOf(xml) == QLatin1String("Fault")) inFault = false;
        }
    }
    if (xml.hasError()) {
        if (!hasFault && !body.contains("<Fault") && !body.contains(":Fault")) return false;
        if (error) *error = QStringLiteral("SOAP Fault（响应 XML 解析失败）");
        return true;
    }
    if (hasFault) {
        if (!errorCode.isEmpty() || !errorText.isEmpty()) {
            if (error) {
                *error = QStringLiteral("UPnPError %1%2%3")
                             .arg(errorCode.isEmpty() ? QStringLiteral("?") : errorCode,
                                  errorText.isEmpty() ? QString() : QStringLiteral(": "),
                                  errorText);
            }
        } else if (error) {
            *error = faultString.isEmpty() ? QStringLiteral("SOAP Fault")
                                           : QStringLiteral("SOAP Fault: %1").arg(faultString);
        }
        return true;
    }
    return false;
}

DlnaControl::DlnaControl(QObject* parent) : QObject(parent) {}

DlnaControl::~DlnaControl() { cancelPending(); }

void DlnaControl::cancelPending() {
    if (m_activeReply) m_activeReply->abort();
    if (m_activeLoop) m_activeLoop->quit();
}

bool DlnaControl::postSoap(const QString& controlUrl, const QString& serviceType,
                           const QString& action, const QByteArray& body, QString* error) {
    auto fail = [error](const QString& text) {
        if (error) *error = text;
        return false;
    };
    const QUrl url(controlUrl);
    if (controlUrl.isEmpty() || !url.isValid() ||
        (url.scheme() != QLatin1String("http") && url.scheme() != QLatin1String("https"))) {
        return fail(QStringLiteral("DLNA 控制地址无效：%1").arg(controlUrl));
    }
    const QString service = serviceType.isEmpty() ? defaultServiceType() : serviceType;
    if (!m_nam) m_nam = new QNetworkAccessManager(this);

    QNetworkRequest req(url);
    req.setHeader(QNetworkRequest::ContentTypeHeader,
                  QStringLiteral("text/xml; charset=\"utf-8\""));
    req.setRawHeader("SOAPACTION", soapActionHeader(service, action).toUtf8());
    req.setTransferTimeout(kRequestTimeoutMs);

    QNetworkReply* reply = m_nam->post(req, body);
    QEventLoop loop;
    QTimer timer;
    timer.setSingleShot(true);
    bool timedOut = false;
    bool oversize = false;
    constexpr qint64 kMaxSoapResponseBytes = 64 * 1024;
    m_activeReply = reply;
    m_activeLoop = &loop;
    connect(&timer, &QTimer::timeout, &loop, [&]() {
        timedOut = true;
        if (m_activeReply == reply) reply->abort();
        loop.quit();
    });
    connect(reply, &QNetworkReply::readyRead, &loop, [&]() {
        if (reply->bytesAvailable() > kMaxSoapResponseBytes) {
            oversize = true;
            reply->abort();
            loop.quit();
        }
    });
    connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    timer.start(kRequestTimeoutMs);
    if (!reply->isFinished()) loop.exec();
    timer.stop();
    disconnect(reply, nullptr, &loop, nullptr);
    disconnect(&timer, nullptr, &loop, nullptr);
    if (m_activeReply == reply) m_activeReply = nullptr;
    if (m_activeLoop == &loop) m_activeLoop = nullptr;

    const QNetworkReply::NetworkError netErr = reply->error();
    const QString errStr = reply->errorString();
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QByteArray respBody = oversize ? QByteArray() : reply->readAll();
    reply->deleteLater();

    if (oversize) {
        return fail(QStringLiteral("DLNA 响应过大（>%1 字节）：%2#%3")
                        .arg(kMaxSoapResponseBytes)
                        .arg(service, action));
    }
    if (timedOut || netErr == QNetworkReply::OperationCanceledError) {
        return fail(QStringLiteral("DLNA 请求超时或已取消（%1ms）：%2#%3")
                        .arg(kRequestTimeoutMs)
                        .arg(service, action));
    }
    if (status == 0) {
        return fail(QStringLiteral("DLNA 请求失败（%1#%2）：%3").arg(service, action, errStr));
    }
    if (status != 200) {
        QString fault;
        if (parseUpnpFault(respBody, &fault)) {
            return fail(QStringLiteral("HTTP %1：%2").arg(status).arg(fault));
        }
        return fail(QStringLiteral("HTTP %1：%2").arg(status).arg(errStr));
    }
    QString fault;
    if (parseUpnpFault(respBody, &fault)) return fail(fault);
    if (error) error->clear();
    return true;
}

bool DlnaControl::setAvTransportUri(const QString& controlUrl, const QString& serviceType,
                                    const QString& uri, const QString& metadata,
                                    QString* error) {
    const QByteArray body = buildSetAvTransportUriBody(uri, metadata, serviceType);
    return postSoap(controlUrl, serviceType, QStringLiteral("SetAVTransportURI"), body, error);
}

bool DlnaControl::play(const QString& controlUrl, const QString& serviceType, const QString& speed,
                       QString* error) {
    const QByteArray body = buildPlayBody(serviceType, speed);
    return postSoap(controlUrl, serviceType, QStringLiteral("Play"), body, error);
}

bool DlnaControl::stop(const QString& controlUrl, const QString& serviceType, QString* error) {
    const QByteArray body = buildStopBody(serviceType);
    return postSoap(controlUrl, serviceType, QStringLiteral("Stop"), body, error);
}

bool DlnaControl::startPlayback(const QString& controlUrl, const QString& serviceType,
                                const QString& uri, const QString& title, QString* error) {
    const QByteArray didl = buildDidlMetadata(title, QStringLiteral("http-get:*:video/mp2t:*"), uri);
    if (!setAvTransportUri(controlUrl, serviceType, uri, QString::fromUtf8(didl), error)) {
        return false;
    }
    return play(controlUrl, serviceType, QStringLiteral("1"), error);
}

}  // namespace lsc
