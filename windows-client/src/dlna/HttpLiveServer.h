#pragma once
// DLNA 实时流 HTTP 服务：GET/HEAD /live.ts → 持续写出 MPEG-TS（video/mp2t）。
//
// - 绑定 AnyIPv4，优先 TCP 47828，占用依次回退 47829/47830（防火墙规则范围内）；
// - publish() 线程安全（编码/音频线程直接调用），QTcpSocket 操作全部回到对象线程；
// - 请求头读取上限 8 KiB；每客户端发送队列上限 3 MiB，慢客户端按 188B TS 包对齐
//   丢弃最旧数据（保持同步字节 0x47 对齐）；写失败/断开立即清理客户端。

#include <QByteArray>
#include <QHash>
#include <QMutex>
#include <QObject>
#include <QString>
#include <QVector>

#include <atomic>

class QTcpServer;
class QTcpSocket;

namespace lsc {

class HttpLiveServer : public QObject {
    Q_OBJECT
public:
    static constexpr quint16 kDefaultPort = 47828;
    static constexpr quint16 kFallbackFirst = 47828;
    static constexpr quint16 kFallbackLast = 47830;
    static constexpr int kMaxQueueBytes = 3 * 1024 * 1024;     // 每客户端发送队列上限 3 MiB
    static constexpr int kMaxRequestHeaderBytes = 8 * 1024;    // 请求头读取上限
    static constexpr int kMaxSocketBufferBytes = 1024 * 1024;  // Qt 写缓冲阈值

    explicit HttpLiveServer(QObject* parent = nullptr);
    ~HttpLiveServer() override;

    /** 启动监听：优先 preferredPort，再依次尝试 47828–47830 */
    bool start(quint16 preferredPort = kDefaultPort, QString* error = nullptr);
    void stop();
    bool isListening() const;
    quint16 port() const { return m_port; }
    /** 线程安全：把 TS 字节追加到所有正在推送的客户端队列 */
    void publish(const QByteArray& tsBytes);
    int clientCount() const;

    static QByteArray livePath() { return QByteArrayLiteral("/live.ts"); }

signals:
    void logMessage(const QString& text);

private:
    struct Client {
        QTcpSocket* socket = nullptr;
        QByteArray request;
        QByteArray queue;       // 受 m_mutex 保护
        bool headerDone = false;
        bool streaming = false; // 受 m_mutex 保护
        bool headOnly = false;
        bool closeAfterWrite = false;
    };

    void onNewConnection();
    void onReadyRead(Client* client);
    void onDisconnected(Client* client);
    void removeClient(Client* client);
    void sendSimpleResponse(Client* client, const QByteArray& response);
    void flushClients();
    void scheduleFlush();

    QTcpServer* m_server = nullptr;
    mutable QMutex m_mutex;
    QVector<Client*> m_clients;            // 受 m_mutex 保护
    QHash<QTcpSocket*, Client*> m_bySocket;  // 仅对象线程访问
    quint16 m_port = 0;
    std::atomic<bool> m_flushScheduled{false};
};

}  // namespace lsc
