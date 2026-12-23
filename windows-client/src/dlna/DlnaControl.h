#pragma once
// DLNA/UPnP AVTransport SOAP 控制（SetAVTransportURI / Play / Stop）。
//
// 请求：POST controlUrl，Content-Type: text/xml; charset="utf-8"，
// SOAPACTION: "<serviceType>#<Action>"；解析 HTTP 200 与 UPnPError fault。
// 采用短超时（每请求 ≤1.5s，启动 SetURI+Play 总预算 ≤3s），失败信息可读。

#include <QByteArray>
#include <QObject>
#include <QString>

class QEventLoop;
class QNetworkAccessManager;
class QNetworkReply;

namespace lsc {

struct DlnaDeviceInfo {
    QString friendlyName;
    QString modelName;
    QString udn;
    QString controlUrl;
    QString serviceType;
};

class DlnaControl : public QObject {
    Q_OBJECT
public:
    static constexpr int kRequestTimeoutMs = 1500;  // 单请求超时（Set+Play ≤3s）

    explicit DlnaControl(QObject* parent = nullptr);
    ~DlnaControl() override;

    static QString defaultServiceType();
    /** 实时流 URI；token 非空时附 ?token=...（HttpLiveServer 按会话 token 鉴权） */
    static QString liveUri(const QString& host, quint16 port,
                           const QString& token = QString());

    // ---- 静态可测：DIDL / SOAP 构造 ----
    static QByteArray buildDidlMetadata(
        const QString& title,
        const QString& protocolInfo = QStringLiteral("http-get:*:video/mp2t:*"),
        const QString& resourceUrl = QString());
    static QByteArray buildSetAvTransportUriBody(const QString& currentUri,
                                                 const QString& metadata,
                                                 const QString& serviceType = QString(),
                                                 const QString& instanceId = QStringLiteral("0"));
    static QByteArray buildPlayBody(const QString& serviceType = QString(),
                                    const QString& speed = QStringLiteral("1"),
                                    const QString& instanceId = QStringLiteral("0"));
    static QByteArray buildStopBody(const QString& serviceType = QString(),
                                    const QString& instanceId = QStringLiteral("0"));
    /** SOAPACTION 头值（含引号）："<serviceType>#<Action>" */
    static QString soapActionHeader(const QString& serviceType, const QString& action);
    /** 解析 SOAP Fault / UPnPError；返回 true 表示响应是错误并填充 error */
    static bool parseUpnpFault(const QByteArray& body, QString* error);

    // ---- AVTransport 动作（同步短超时） ----
    bool setAvTransportUri(const QString& controlUrl, const QString& serviceType,
                           const QString& uri, const QString& metadata,
                           QString* error = nullptr);
    bool play(const QString& controlUrl, const QString& serviceType,
              const QString& speed = QStringLiteral("1"), QString* error = nullptr);
    bool stop(const QString& controlUrl, const QString& serviceType, QString* error = nullptr);
    /** 便捷组合：SetAVTransportURI(uri, DIDL) → Play(Speed=1) */
    bool startPlayback(const QString& controlUrl, const QString& serviceType, const QString& uri,
                       const QString& title, QString* error = nullptr);
    /** 取消在途 SOAP 请求（中止 reply 并退出嵌套事件循环）；无请求时安全 no-op */
    void cancelPending();

private:
    bool postSoap(const QString& controlUrl, const QString& serviceType, const QString& action,
                  const QByteArray& body, QString* error);
    QNetworkAccessManager* m_nam = nullptr;
    QNetworkReply* m_activeReply = nullptr;
    QEventLoop* m_activeLoop = nullptr;
};

}  // namespace lsc
