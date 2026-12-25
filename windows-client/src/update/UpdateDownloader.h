#pragma once
// 在线更新：把安装包下载到临时目录，带进度与完整性校验。
//
// 落盘位置：<Temp>/LanScreen-Setup-new.exe（固定名，避免与旧安装包混淆；
// 安装包内部版本信息由 NSIS 脚本决定，与文件名无关）。
// 校验链（信任闭环，见 docs/code-signing.md）：
//   1. 大小：文件字节数必须与 Release API 的 asset size / HTTP Content-Length 一致；
//   2. SHA-256：先取同 release 的 SHA256SUMS.txt（CI 发布），下载完成后逐字节哈希比对；
//      sums 文件 404（旧 release 未发布）时退回仅大小校验并告警；
//   3. Authenticode：有签名必须有效（WinVerifyTrust），无效即拒；未签名暂放行并告警
//      （正式签名证书接入后收紧为强制）。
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
    bool isRunning() const { return m_reply != nullptr || m_sumsReply != nullptr; }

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
    // SHA256SUMS 先行获取（异步，直连/代理候选），成功后才下载安装包。
    void startSumsFetch();
    void onSumsFinished(QNetworkReply* reply);
    // 安装包落盘后：SHA-256 比对 + Authenticode 验签，通过发 finished，否则 failed。
    void verifyDownloaded();

    QNetworkAccessManager* m_net = nullptr;
    QNetworkReply* m_reply = nullptr;
    QFile m_file;
    QString m_targetPath;
    QStringList m_candidates;
    int m_nextCandidate = 0;
    qint64 m_expectedSize = -1;
    qint64 m_written = 0;
    QString m_lastError;

    // SHA256SUMS 获取状态
    QNetworkReply* m_sumsReply = nullptr;
    QStringList m_sumsCandidates;
    int m_sumsNext = 0;
    bool m_sumsSaw404 = false;      // 任一候选 404 → 旧 release 无 sums，退回大小校验
    QString m_assetFileName;        // sums 行匹配用（安装包 asset 原始文件名）
    QString m_expectedSha256;       // 空 = 未要求哈希校验（legacy）
};

}  // namespace lsc
