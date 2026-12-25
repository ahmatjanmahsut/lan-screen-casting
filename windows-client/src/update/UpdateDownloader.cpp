#include "update/UpdateDownloader.h"

#include "update/UpdateChecker.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QStandardPaths>
#include <QVariant>

#include <windows.h>
#include <wintrust.h>
#include <softpub.h>

namespace lsc {
namespace {

// Authenticode 验签三态：未签名（当前发布现状，暂放行）/ 有效 / 无效（拒装）。
enum class SignatureState { Unsigned, Valid, Invalid };

SignatureState verifyAuthenticode(const QString& path) {
    WINTRUST_FILE_INFO fileInfo{};
    fileInfo.cbStruct = sizeof(fileInfo);
    fileInfo.pcwszFilePath = reinterpret_cast<LPCWSTR>(path.utf16());

    WINTRUST_DATA data{};
    data.cbStruct = sizeof(data);
    data.dwUIChoice = WTD_UI_NONE;             // 静默，不弹系统对话框
    data.fdwRevocationChecks = WTD_REVOKE_NONE; // 离线：不做吊销链网络检查
    data.dwUnionChoice = WTD_CHOICE_FILE;
    data.pFile = &fileInfo;
    data.dwStateAction = WTD_STATEACTION_VERIFY;
    data.dwProvFlags = WTD_CACHE_ONLY_URL_RETRIEVAL;

    GUID action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    const LONG status = WinVerifyTrust(nullptr, &action, &data);
    data.dwStateAction = WTD_STATEACTION_CLOSE;
    WinVerifyTrust(nullptr, &action, &data);

    if (status == ERROR_SUCCESS) return SignatureState::Valid;
    if (status == TRUST_E_NOSIGNATURE || status == TRUST_E_SUBJECT_FORM_UNKNOWN ||
        status == TRUST_E_PROVIDER_UNKNOWN) {
        return SignatureState::Unsigned;
    }
    return SignatureState::Invalid;
}

}  // namespace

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
    // SHA256SUMS 先行：与安装包同 release 同目录（CI 发布）；旧 release 404 时退回大小校验。
    m_assetFileName = url.fileName();
    m_expectedSha256.clear();
    m_sumsSaw404 = false;
    m_sumsNext = 0;
    m_sumsCandidates =
        UpdateChecker::downloadUrlCandidates(UpdateChecker::sha256SumsUrl(url.toString()));
    if (m_candidates.isEmpty()) {
        m_targetPath.clear();
        emit failed(QStringLiteral("下载地址无效：%1").arg(url.toString()));
        return;
    }
    if (!m_net) m_net = new QNetworkAccessManager(this);
    if (!m_sumsCandidates.isEmpty()) {
        startSumsFetch();
    } else {
        startNextAttempt();
    }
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

        verifyDownloaded();
    });
}

// ---------------------------------------------------------------- SHA256SUMS 获取

void UpdateDownloader::startSumsFetch() {
    if (m_sumsReply) {
        QNetworkReply* reply = m_sumsReply;
        m_sumsReply = nullptr;
        reply->disconnect(this);
        reply->abort();
        reply->deleteLater();
    }
    if (m_sumsNext >= m_sumsCandidates.size()) {
        if (m_sumsSaw404) {
            // 旧 release 没发布 sums：退回仅大小校验（信任锚降级，日志留痕）。
            qWarning("lsc.update: SHA256SUMS.txt 不存在（旧 release），退回仅大小校验");
            startNextAttempt();
        } else {
            if (!m_targetPath.isEmpty()) QFile::remove(m_targetPath);
            m_targetPath.clear();
            emit failed(QStringLiteral("无法获取 SHA256SUMS 校验文件（直连与代理均失败）"));
        }
        return;
    }

    const QString url = m_sumsCandidates.at(m_sumsNext++);
    QNetworkRequest request{QUrl(url)};
    request.setHeader(QNetworkRequest::UserAgentHeader,
                      QStringLiteral("LanScreen-WindowsClient-Updater"));
    request.setRawHeader("Accept-Encoding", "identity");
    request.setTransferTimeout(15000);  // sums 只有几十字节，短超时快换候选
    QNetworkReply* reply = m_net->get(request);
    m_sumsReply = reply;
    connect(reply, &QNetworkReply::finished, this, [this, reply]() { onSumsFinished(reply); });
}

void UpdateDownloader::onSumsFinished(QNetworkReply* reply) {
    if (reply != m_sumsReply) {
        reply->deleteLater();
        return;
    }
    m_sumsReply = nullptr;
    reply->deleteLater();
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (reply->error() == QNetworkReply::NoError && status == 200) {
        const QString expected =
            UpdateChecker::parseSha256Sums(reply->readAll(), m_assetFileName);
        if (expected.isEmpty()) {
            // sums 存在却没有本安装包条目：release 产物不完整/被替换，拒装。
            if (!m_targetPath.isEmpty()) QFile::remove(m_targetPath);
            m_targetPath.clear();
            emit failed(QStringLiteral("SHA256SUMS.txt 中没有 %1 的哈希条目").arg(m_assetFileName));
            return;
        }
        m_expectedSha256 = expected;
        startNextAttempt();
        return;
    }
    if (status == 404) m_sumsSaw404 = true;
    startSumsFetch();  // 下一候选
}

// ---------------------------------------------------------------- 落盘后校验

void UpdateDownloader::verifyDownloaded() {
    const auto reject = [this](const QString& reason) {
        if (!m_targetPath.isEmpty()) QFile::remove(m_targetPath);
        m_targetPath.clear();
        emit failed(reason);
    };

    if (!m_expectedSha256.isEmpty()) {
        QFile f(m_targetPath);
        if (!f.open(QIODevice::ReadOnly)) {
            reject(QStringLiteral("无法读取下载的安装包做哈希校验"));
            return;
        }
        QCryptographicHash hash(QCryptographicHash::Sha256);
        while (!f.atEnd()) hash.addData(f.read(1024 * 1024));
        f.close();
        const QString actual = QString::fromLatin1(hash.result().toHex());
        if (actual != m_expectedSha256) {
            reject(QStringLiteral("安装包 SHA-256 校验失败（期望 %1…，实际 %2…），已删除")
                       .arg(m_expectedSha256.left(12), actual.left(12)));
            return;
        }
    }

    switch (verifyAuthenticode(m_targetPath)) {
    case SignatureState::Invalid:
        reject(QStringLiteral("安装包数字签名无效（Authenticode），已拒绝"));
        return;
    case SignatureState::Unsigned:
        qWarning("lsc.update: 安装包未签名（Authenticode）：暂按 SHA-256/大小校验放行");
        break;
    case SignatureState::Valid:
        qInfo("lsc.update: 安装包 Authenticode 签名有效");
        break;
    }

    emit finished(m_targetPath);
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
    if (m_sumsReply) {
        QNetworkReply* reply = m_sumsReply;
        m_sumsReply = nullptr;
        reply->disconnect(this);
        reply->abort();
        reply->deleteLater();
    }
    if (m_file.isOpen()) m_file.close();
    if (!m_targetPath.isEmpty()) QFile::remove(m_targetPath);
    m_candidates.clear();
    m_nextCandidate = 0;
    m_sumsCandidates.clear();
    m_sumsNext = 0;
    m_sumsSaw404 = false;
    m_expectedSha256.clear();
}

}  // namespace lsc
