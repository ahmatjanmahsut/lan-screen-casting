#pragma once
// 在线更新：从 GitHub Releases（/releases 列表）取最新 Windows 安装包信息。
//
// 设计：网络部分只有 UpdateChecker::check() 一小块，tag 解析 / asset 选择 /
// 版本比较全是纯函数，lsc_selftest 可以拿固定 JSON 离线自测，不依赖网络。
//
// 国内网络无法直连 GitHub 时：
//   - 检查更新按「直连 API → ghproxy 等代理前缀 + API → 直连 releases.atom →
//     代理前缀 + releases.atom」顺序回退（每项短超时，总预算 30s）；
//   - 下载安装包按「直连 → ghproxy 等代理前缀」顺序回退（见 UpdateDownloader）。
//   - 代理列表可用环境变量 LSC_GH_PROXY（逗号/分号分隔的前缀）覆盖/前置。
//
// 仓库：ahmatjanmahsut/lan-screen-casting
// tag 约定："windows-vX.Y.Z"；安装包 asset 约定："LanScreen-Setup-X.Y.Z.exe"。

#include <QByteArray>
#include <QMetaType>
#include <QObject>
#include <QString>
#include <QStringList>

class QJsonArray;
class QNetworkAccessManager;
class QNetworkReply;

namespace lsc {

struct UpdateRelease {
    bool found = false;         // 是否解析出可用的 .exe 安装包
    QString version;            // 三段版本号，如 "1.2.0"（来自 tag_name，不依赖文件名）
    QString downloadUrl;        // 安装包直链（GitHub 原始 URL；下载器自行决定是否走代理）
    QString assetName;          // asset 原始文件名（日志用）
    qint64 assetSize = -1;      // 字节数；API 未给出（atom 回退）时为 -1
    QString error;              // 失败原因（成功时为空）
};

class UpdateChecker : public QObject {
    Q_OBJECT
public:
    explicit UpdateChecker(QObject* parent = nullptr);

    static QString releaseApiUrl();
    static QString currentVersion();  // LSC_APP_VERSION（CMake 注入）
    static QString userAgent();

    // ---- GitHub 代理（ghproxy 风格前缀 + 原始 URL，如 https://gh-proxy.com/https://github.com/...）----
    /** 代理前缀列表：LSC_GH_PROXY 环境变量（逗号/分号分隔）在前，其后为内置常用镜像 */
    static QStringList proxyPrefixes();
    /** 检查更新候选：直连 API → 各代理+API */
    static QStringList apiUrlCandidates();
    /** releases.atom 候选：直连 → 各代理+atom（API 直连被墙时备用，只含 tag 与下载约定） */
    static QStringList atomUrlCandidates();
    /** 下载候选：直连 downloadUrl → 各代理+downloadUrl */
    static QStringList downloadUrlCandidates(const QString& directUrl);
    static QString releasesAtomUrl();
    /** GitHub Release 资源下载直链（tag + asset 文件名） */
    static QString releaseDownloadUrl(const QString& tag, const QString& assetName);

    // ---- 更新包完整性（SHA256SUMS.txt 与安装包同 release 同目录，CI 发布）----
    /** 由安装包直链推出同目录 SHA256SUMS.txt 直链（纯字符串规则）。 */
    static QString sha256SumsUrl(const QString& assetUrl);
    /** 从 SHA256SUMS 文本（"<64hex>  <文件名>" 每行一条）取 assetName 的期望哈希；
     *  找不到/格式非法返回空串。纯函数，selftest 离线覆盖。 */
    static QString parseSha256Sums(const QByteArray& sumsText, const QString& assetName);

    // 三段（或任意段）数字版本比较：a > b 返回 1，a < b 返回 -1，相等返回 0。
    // 缺段按 0 处理（"1.1" == "1.1.0"），段内非数字后缀忽略（"1.2.0-beta" == "1.2.0"）。
    static int compareVersions(const QString& a, const QString& b);
    // "windows-v1.2.0" / "v1.2.0" -> "1.2.0"；无法识别返回空串。
    static QString versionFromTag(const QString& tag);
    // 从 assets 里挑安装包：优先 "LanScreen-Setup-*.exe"，退化到名字含 setup 的 .exe。
    static QString pickAssetUrl(const QJsonArray& assets, qint64* size = nullptr,
                                QString* assetName = nullptr);
    // 解析单个 release 对象的 JSON（纯函数，不联网）。
    static UpdateRelease parseReleaseJson(const QByteArray& json, QString* error = nullptr);
    // 从 /releases 列表 JSON 里挑最新的 windows-v* release（纯函数，不联网）。
    // 跳过 android-v* / 预览 tag —— latest 是跨平台共享的，Android 发版后 Windows 端
    // 必须自己过滤，否则会拿 android tag 解析版本号而失败。
    static UpdateRelease pickWindowsRelease(const QByteArray& json, QString* error = nullptr);
    // 解析 GitHub releases.atom（纯函数，不联网）：取最新 windows-v* entry，按约定拼
    // 安装包直链（assetSize=-1）。feedValid 返回 XML/feed 是否有效（false 可换下一候选）。
    static UpdateRelease parseReleaseAtom(const QByteArray& xml, bool* feedValid = nullptr,
                                          QString* error = nullptr);

    // 异步检查；无论成功失败都会发一次 finished（失败时 release.error 非空）。
    void check();

signals:
    void finished(const lsc::UpdateRelease& release);

private:
    void requestNextCandidate();
    void onCheckReply(QNetworkReply* reply);
    void finishWithError(const QString& reason);

    QNetworkAccessManager* m_net = nullptr;
    bool m_inFlight = false;
    QStringList m_apiCandidates;
    QStringList m_atomCandidates;
    int m_stage = 0;       // 0 = API JSON，1 = releases.atom
    int m_nextIndex = 0;
    qint64 m_startedMs = 0;
    QString m_lastError;
};

}  // namespace lsc

// 信号参数需要跨线程/队列使用时能复制（MOC 友好）。
Q_DECLARE_METATYPE(lsc::UpdateRelease)
