#pragma once
// 在线更新：把安装包下载到临时目录，带进度与大小校验。
//
// 落盘位置：<Temp>/LanScreen-Setup-new.exe（固定名，避免与旧安装包混淆；
// 安装包内部版本信息由 NSIS 脚本决定，与文件名无关）。
// 校验：下载完成后文件字节数必须与 Release API 的 asset size（或 HTTP
// Content-Length）一致，否则删掉半成品并报失败。
//
// 国内网络回退：直连 GitHub 失败（网络错误 / HTTP 非 200 / 大小不符）时，
// 自动按 ghproxy 代理前缀重试（UpdateChecker::downloadUrlCandidates）。

#include <QFile>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QUrl>

class QNetworkAccessManager;
class QNetworkReply;

namespace lsc {

class UpdateDownloader : public QObject {
    Q_OBJECT
public:
    explicit UpdateDownloader(QObject* parent = nullptr);
    ~UpdateDownloader() override;

    static QString defaultTargetPath();

    QString targetPath() const { return m_targetPath; }
    bool isRunning() const { return m_reply != nullptr; }

    // expectedSize < 0 表示未知：此时以 HTTP Content-Length 为准；
    // 两者都拿不到则只要求下载到的字节数 > 0。
    void start(const QUrl& url, qint64 expectedSize = -1,
               const QString& targetPath = QString());
    void cancel();

signals:
    // 与 QNetworkReply::downloadProgress 同语义：total 未知时为 -1。
    void downloadProgress(qint64 received, qint64 total);
    void finished(const QString& path);
    void failed(const QString& reason);

private:
    void startNextAttempt();
    void cleanup();
    void abandonCurrentAttempt();

    QNetworkAccessManager* m_net = nullptr;
    QNetworkReply* m_reply = nullptr;
    QFile m_file;
    QString m_targetPath;
    QStringList m_candidates;
    int m_nextCandidate = 0;
    qint64 m_expectedSize = -1;
    qint64 m_written = 0;
    QString m_lastError;
};

}  // namespace lsc
