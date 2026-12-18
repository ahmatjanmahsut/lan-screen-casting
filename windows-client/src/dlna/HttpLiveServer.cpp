#include "dlna/HttpLiveServer.h"

#include <QAbstractSocket>
#include <QLoggingCategory>
#include <QMetaObject>
#include <QMutexLocker>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>

#include <algorithm>

Q_LOGGING_CATEGORY(lcHttpLive, "lsc.dlna.http")

namespace lsc {
namespace {

constexpr int kMaxDiscardPerRead = 64 * 1024;

QByteArray liveResponseHeader() {
    return QByteArrayLiteral(
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: video/mp2t\r\n"
        "Cache-Control: no-cache\r\n"
        "Connection: close\r\n"
        "\r\n");
}

QByteArray notFoundResponse() {
    return QByteArrayLiteral(
        "HTTP/1.1 404 Not Found\r\n"
        "Content-Length: 0\r\n"
        "Connection: close\r\n"
        "\r\n");
}

QByteArray badRequestResponse() {
    return QByteArrayLiteral(
        "HTTP/1.1 400 Bad Request\r\n"
        "Content-Length: 0\r\n"
        "Connection: close\r\n"
        "\r\n");
}

QByteArray methodNotAllowedResponse() {
    return QByteArrayLiteral(
        "HTTP/1.1 405 Method Not Allowed\r\n"
        "Content-Length: 0\r\n"
        "Connection: close\r\n"
        "\r\n");
}

}  // namespace

HttpLiveServer::HttpLiveServer(QObject* parent) : QObject(parent) {}

HttpLiveServer::~HttpLiveServer() { stop(); }

bool HttpLiveServer::start(quint16 preferredPort, QString* error) {
    stop();
    m_server = new QTcpServer(this);
    connect(m_server, &QTcpServer::newConnection, this, &HttpLiveServer::onNewConnection);

    QVector<quint16> candidates;
    auto addCandidate = [&candidates](quint16 p) {
        if (p == 0) return;
        if (!candidates.contains(p)) candidates.append(p);
    };
    addCandidate(preferredPort);
    for (quint16 p = kFallbackFirst; p <= kFallbackLast; ++p) addCandidate(p);

    QString lastError;
    for (quint16 p : candidates) {
        if (m_server->listen(QHostAddress::AnyIPv4, p)) {
            m_port = m_server->serverPort();
            emit logMessage(QStringLiteral("DLNA 实时流 HTTP 服务已监听 0.0.0.0:%1").arg(m_port));
            return true;
        }
        lastError = m_server->errorString();
    }
    if (error) {
        *error = QStringLiteral("DLNA HTTP 端口 47828-47830 均不可用：%1").arg(lastError);
    }
    m_server->deleteLater();
    m_server = nullptr;
    m_port = 0;
    return false;
}

void HttpLiveServer::stop() {
    m_port = 0;
    if (m_server) {
        m_server->close();
        m_server->disconnect(this);
        m_server->deleteLater();
        m_server = nullptr;
    }
    QVector<Client*> clients;
    {
        QMutexLocker lock(&m_mutex);
        clients = m_clients;
        m_clients.clear();
    }
    m_bySocket.clear();
    for (Client* c : clients) {
        if (!c) continue;
        if (c->socket) {
            c->socket->disconnect(this);
            c->socket->abort();
            c->socket->deleteLater();
        }
        delete c;
    }
    m_flushScheduled.store(false);
}

bool HttpLiveServer::isListening() const { return m_server && m_server->isListening(); }

int HttpLiveServer::clientCount() const {
    QMutexLocker lock(&m_mutex);
    return m_clients.size();
}

void HttpLiveServer::onNewConnection() {
    if (!m_server) return;
    while (m_server->hasPendingConnections()) {
        QTcpSocket* socket = m_server->nextPendingConnection();
        if (!socket) continue;
        auto* client = new Client();
        client->socket = socket;
        {
            QMutexLocker lock(&m_mutex);
            m_clients.append(client);
        }
        m_bySocket.insert(socket, client);
        connect(socket, &QTcpSocket::readyRead, this, [this, client]() { onReadyRead(client); });
        connect(socket, &QTcpSocket::disconnected, this, [this, client]() { onDisconnected(client); });
        connect(socket, &QTcpSocket::bytesWritten, this, [this](qint64) { scheduleFlush(); });
        qCDebug(lcHttpLive) << "DLNA HTTP 客户端接入" << socket->peerAddress().toString();
    }
}

void HttpLiveServer::sendSimpleResponse(Client* client, const QByteArray& response) {
    if (!client || !client->socket) return;
    {
        QMutexLocker lock(&m_mutex);
        client->headerDone = true;
        client->streaming = false;
        client->queue.clear();
    }
    client->closeAfterWrite = true;
    client->socket->write(response);
    client->socket->disconnectFromHost();
}

void HttpLiveServer::onReadyRead(Client* client) {
    if (!client || !client->socket) return;
    QTcpSocket* socket = client->socket;
    if (client->headerDone) {
        // 已进入流模式/已拒绝：丢弃客户端多余输入，防止滥用内存
        while (socket->bytesAvailable() > 0) {
            const QByteArray junk = socket->read(kMaxDiscardPerRead);
            if (junk.isEmpty()) break;
        }
        return;
    }
    // 请求头读取上限 8 KiB（含 CRLFCRLF）：只读入上限内字节，尾部多余字节
    // 不进入请求缓冲（处理完头后由 headerDone 分支丢弃），避免绕过上限。
    const int maxBuffer = kMaxRequestHeaderBytes + 4;
    const qint64 room = qint64(maxBuffer) - client->request.size();
    if (room <= 0) {
        sendSimpleResponse(client, badRequestResponse());
        return;
    }
    const QByteArray incoming = socket->read(room);
    if (!incoming.isEmpty()) client->request.append(incoming);
    const int headerEnd = client->request.indexOf("\r\n\r\n");
    if (headerEnd < 0) {
        if (client->request.size() >= kMaxRequestHeaderBytes) {
            sendSimpleResponse(client, badRequestResponse());
        }
        return;
    }
    if (headerEnd + 4 > kMaxRequestHeaderBytes) {
        sendSimpleResponse(client, badRequestResponse());
        return;
    }
    const QByteArray headerBlock = client->request.left(headerEnd);
    client->request.clear();

    const QList<QByteArray> lines = headerBlock.split('\n');
    const QByteArray requestLine = lines.value(0).trimmed();
    const QList<QByteArray> parts = requestLine.split(' ');
    if (parts.size() < 2) {
        sendSimpleResponse(client, badRequestResponse());
        return;
    }
    const QByteArray method = parts.at(0).toUpper();
    QByteArray target = parts.at(1);
    const int queryPos = target.indexOf('?');
    if (queryPos >= 0) target = target.left(queryPos);

    if (method != "GET" && method != "HEAD") {
        sendSimpleResponse(client, methodNotAllowedResponse());
        return;
    }
    if (target != "/live.ts") {
        sendSimpleResponse(client, notFoundResponse());
        return;
    }

    const bool head = (method == "HEAD");
    client->headOnly = head;
    const QByteArray response = liveResponseHeader();
    const qint64 written = socket->write(response);
    if (written < 0) {
        removeClient(client);
        return;
    }
    if (head) {
        client->headerDone = true;
        client->closeAfterWrite = true;
        socket->disconnectFromHost();
        return;
    }
    {
        QMutexLocker lock(&m_mutex);
        client->headerDone = true;
        client->streaming = true;
        client->queue.clear();
    }
    emit logMessage(QStringLiteral("DLNA 客户端开始拉流：%1").arg(socket->peerAddress().toString()));
    scheduleFlush();
}

void HttpLiveServer::onDisconnected(Client* client) {
    if (!client) return;
    if (client->socket) {
        qCDebug(lcHttpLive) << "DLNA HTTP 客户端断开" << client->socket->peerAddress().toString();
    }
    removeClient(client);
}

void HttpLiveServer::removeClient(Client* client) {
    if (!client) return;
    QTcpSocket* socket = client->socket;
    {
        QMutexLocker lock(&m_mutex);
        m_clients.removeAll(client);
    }
    if (socket) {
        m_bySocket.remove(socket);
        socket->disconnect(this);
        socket->abort();
        socket->deleteLater();
    }
    delete client;
}

void HttpLiveServer::publish(const QByteArray& tsBytes) {
    if (tsBytes.isEmpty()) return;
    bool anyQueued = false;
    {
        QMutexLocker lock(&m_mutex);
        for (Client* c : m_clients) {
            if (!c || !c->streaming) continue;
            c->queue.append(tsBytes);
            if (c->queue.size() > kMaxQueueBytes) {
                // 慢客户端：按 188B TS 包对齐丢弃最旧数据，保持 0x47 同步对齐
                const int excess = int(c->queue.size()) - kMaxQueueBytes;
                int drop = ((excess + 187) / 188) * 188;
                if (drop > c->queue.size()) drop = int(c->queue.size());
                c->queue.remove(0, drop);
            }
            anyQueued = true;
        }
    }
    if (anyQueued) scheduleFlush();
}

void HttpLiveServer::scheduleFlush() {
    if (m_flushScheduled.exchange(true)) return;
    QMetaObject::invokeMethod(
        this,
        [this]() {
            m_flushScheduled.store(false);
            flushClients();
        },
        Qt::QueuedConnection);
}

void HttpLiveServer::flushClients() {
    QVector<Client*> toRemove;
    bool retry = false;
    {
        QMutexLocker lock(&m_mutex);
        for (Client* c : m_clients) {
            if (!c || !c->streaming || c->queue.isEmpty()) continue;
            QTcpSocket* socket = c->socket;
            if (!socket || socket->state() != QAbstractSocket::ConnectedState) {
                toRemove.append(c);
                continue;
            }
            const qint64 budget = qint64(kMaxSocketBufferBytes) - socket->bytesToWrite();
            if (budget <= 0) {
                retry = true;
                continue;
            }
            const int take = int(std::min<qint64>(budget, c->queue.size()));
            const qint64 written = socket->write(c->queue.constData(), take);
            if (written < 0) {
                toRemove.append(c);
                continue;
            }
            c->queue.remove(0, int(written));
            if (written < take || !c->queue.isEmpty()) retry = true;
        }
    }
    for (Client* c : toRemove) {
        if (m_bySocket.contains(c->socket)) removeClient(c);
    }
    if (retry) {
        QTimer::singleShot(10, this, [this]() { scheduleFlush(); });
    }
}

}  // namespace lsc
