#include "update/UpdateDownloader.h"

#include "update/UpdateChecker.h"

#include <QDir>
#include <QFileInfo>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QStandardPaths>
#include <QVariant>

namespace lsc {

UpdateDownloader::UpdateDownloader(QObject* parent) : QObject(parent) {}

UpdateDownloader::~UpdateDownloader() { cleanup(); }

QString UpdateDownloader::defaultTargetPath() {
    QString dir = QStandardPaths::writableLocation(QStandardPaths::TempLocation);
    if (dir.isEmpty()) dir = QDir::tempPath();
    return QDir(dir).filePath(QStringLiteral("LanScreen-Setup-new.exe"));
}

void UpdateDownloader::start(const QUrl& url, qint64 expectedSize,
                             const QString& targetPath) {
    if (m_reply) {
        emit failed(QStringLiteral("已有下载任务在进行"));
        return;
    }
    if (!url.isValid()) {
        emit failed(QStringLiteral("下载地址无效：%1").arg(url.toString()));
        return;
    }

    m_targetPath = targetPath.isEmpty() ? defaultTargetPath() : targetPath;
    m_expectedSize = expectedSize;
    m_candidates = UpdateChecker::downloadUrlCandidates(url.toString());
    m_nextCandidate = 0;
    m_lastError.clear();
    if (m_candidates.isEmpty()) {
        m_targetPath.clear();
        emit failed(QStringLiteral("下载地址无效：%1").arg(url.toString()));
        return;
    }
    if (!m_net) m_net = new QNetworkAccessManager(this);
    startNextAttempt();
}

void UpdateDownloader::startNextAttempt() {
    // 回收上一候选未完成的 reply（若有）
    if (m_reply) {
        QNetworkReply* reply = m_reply;
        m_reply = nullptr;
        reply->disconnect(this);
        reply->abort();
        reply->deleteLater();
    }
    if (m_file.isOpen()) m_file.close();

    if (m_nextCandidate >= m_candidates.size()) {
        const QString reason = m_lastError.isEmpty()
                                   ? QStringLiteral("下载失败（直连与代理均不可用）")
                                   : m_lastError;
        if (!m_targetPath.isEmpty()) QFile::remove(m_targetPath);
        m_targetPath.clear();
        emit failed(reason);
        return;
    }

    const QString url = m_candidates.at(m_nextCandidate++);
    m_written = 0;

    // 每次都从零写：旧文件可能是上次失败（或上一候选）留下的半成品。
    m_file.setFileName(m_targetPath);
    if (!m_file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        const QString reason = QStringLiteral("无法写入临时文件 %1：%2")
                                   .arg(m_targetPath, m_file.errorString());
        if (!m_targetPath.isEmpty()) QFile::remove(m_targetPath);
        m_targetPath.clear();
        emit failed(reason);
        return;
    }

    QNetworkRequest request{QUrl(url)};
    request.setHeader(QNetworkRequest::UserAgentHeader,
                      QStringLiteral("LanScreen-WindowsClient-Updater"));
    // 不压缩：这样 Content-Length 与实际字节数可比（大小校验依赖它）。
    request.setRawHeader("Accept-Encoding", "identity");
    request.setTransferTimeout(60000);  // 60s 无进展即放弃

    QNetworkReply* reply = m_net->get(request);
    m_reply = reply;

    connect(reply, &QNetworkReply::downloadProgress, this,
            [this, reply](qint64 received, qint64 total) {
                if (reply != m_reply) return;
                emit downloadProgress(received, total);
            });

    connect(reply, &QNetworkReply::readyRead, this, [this, reply]() {
        if (reply != m_reply) return;
        const QByteArray chunk = reply->readAll();
        if (chunk.isEmpty()) return;
        const qint64 written = m_file.write(chunk);
        if (written != chunk.size()) {
            // 本地磁盘写失败：重试其它候选没有意义
            const QString reason = QStringLiteral("写入临时文件失败：%1").arg(m_file.errorString());
            reply->disconnect(this);
            reply->abort();
            reply->deleteLater();
            m_reply = nullptr;
            if (m_file.isOpen()) m_file.close();
            if (!m_targetPath.isEmpty()) QFile::remove(m_targetPath);
            m_targetPath.clear();
            emit failed(reason);
            return;
        }
        m_written += written;
    });

    connect(reply, &QNetworkReply::finished, this, [this, reply]() {
        if (reply != m_reply) return;
        m_reply = nullptr;
        reply->deleteLater();

        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const auto retry = [this](const QString& reason) {
            m_lastError = reason;
            if (m_file.isOpen()) m_file.close();
            if (!m_targetPath.isEmpty()) QFile::remove(m_targetPath);
            emit downloadProgress(0, 0);  // 下一候选进度从头开始
            startNextAttempt();
        };

        if (reply->error() != QNetworkReply::NoError) {
            retry(QStringLiteral("下载失败：%1").arg(reply->errorString()));
            return;
        }
        if (status != 0 && status != 200) {
            retry(QStringLiteral("下载失败（HTTP %1）").arg(status));
            return;
        }

        // 兜底：把 finished 时仍未读走的尾部字节写盘。
        const QByteArray tail = reply->readAll();
        if (!tail.isEmpty()) {
            if (m_file.write(tail) != tail.size()) {
                retry(QStringLiteral("写入临时文件失败：%1").arg(m_file.errorString()));
                return;
            }
            m_written += tail.size();
        }
        m_file.flush();
        m_file.close();

        const qint64 actual = QFileInfo(m_targetPath).size();
        if (actual <= 0) {
            retry(QStringLiteral("下载到的安装包为空"));
            return;
        }

        // 大小校验：优先 HTTP Content-Length，其次 Release API 的 asset size；
        // 两者都有时必须都吻合，否则说明传输被截断或换成了别的文件。
        const QVariant announcedHeader =
            reply->header(QNetworkRequest::ContentLengthHeader);
        const qint64 announced = announcedHeader.isValid() ? announcedHeader.toLongLong() : -1;
        if (announced > 0 && actual != announced) {
            retry(QStringLiteral("安装包大小与 HTTP 头不一致（头 %1 字节，实际 %2 字节）")
                      .arg(announced)
                      .arg(actual));
            return;
        }
        if (m_expectedSize > 0 && actual != m_expectedSize) {
            retry(QStringLiteral("安装包大小与 Release 资产不一致（资产 %1 字节，实际 %2 字节）")
                      .arg(m_expectedSize)
                      .arg(actual));
            return;
        }

        emit finished(m_targetPath);
    });
}

void UpdateDownloader::cancel() {
    if (!m_reply) return;
    cleanup();
    m_targetPath.clear();
    m_lastError.clear();
    emit failed(QStringLiteral("下载已取消"));
}

void UpdateDownloader::cleanup() {
    if (m_reply) {
        QNetworkReply* reply = m_reply;
        m_reply = nullptr;  // 先清空：abort() 会同步发 finished，避免重入
        reply->disconnect(this);
        reply->abort();
        reply->deleteLater();
    }
    if (m_file.isOpen()) m_file.close();
    if (!m_targetPath.isEmpty()) QFile::remove(m_targetPath);
    m_candidates.clear();
    m_nextCandidate = 0;
}

}  // namespace lsc
