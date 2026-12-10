#pragma once
// 在线更新：从 GitHub Releases（releases/latest）取最新 Windows 安装包信息。
//
// 设计：网络部分只有 UpdateChecker::check() 一小块，tag 解析 / asset 选择 /
// 版本比较全是纯函数，lsc_selftest 可以拿固定 JSON 离线自测，不依赖网络。
//
// 仓库：ahmatjanmahsut/lan-screen-casting
// tag 约定："windows-vX.Y.Z"；安装包 asset 约定："LanScreen-Setup-X.Y.Z.exe"。

#include <QByteArray>
#include <QMetaType>
#include <QObject>
#include <QString>

class QJsonArray;
class QNetworkAccessManager;

namespace lsc {

struct UpdateRelease {
    bool found = false;         // 是否解析出可用的 .exe 安装包
    QString version;            // 三段版本号，如 "1.2.0"（来自 tag_name，不依赖文件名）
    QString downloadUrl;        // 安装包 browser_download_url
    QString assetName;          // asset 原始文件名（日志用）
    qint64 assetSize = -1;      // 字节数；API 未给出时为 -1
    QString error;              // 失败原因（成功时为空）
};

class UpdateChecker : public QObject {
    Q_OBJECT
public:
    explicit UpdateChecker(QObject* parent = nullptr);

    static QString releaseApiUrl();
    static QString currentVersion();  // LSC_APP_VERSION（CMake 注入）
    static QString userAgent();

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

    // 异步检查；无论成功失败都会发一次 finished（失败时 release.error 非空）。
    void check();

signals:
    void finished(const lsc::UpdateRelease& release);

private:
    QNetworkAccessManager* m_net = nullptr;
    bool m_inFlight = false;
};

}  // namespace lsc

// 信号参数需要跨线程/队列使用时能复制（MOC 友好）。
Q_DECLARE_METATYPE(lsc::UpdateRelease)
