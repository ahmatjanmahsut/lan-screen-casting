#include "update/UpdateChecker.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QStringList>
#include <QUrl>

namespace lsc {
namespace {

// 取版本段的前导数字（"0-beta" -> 0），非数字视为 0。
qint64 segmentValue(const QString& segment) {
    qint64 value = 0;
    bool any = false;
    for (const QChar ch : segment) {
        if (!ch.isDigit()) break;
        value = value * 10 + (ch.unicode() - u'0');
        any = true;
    }
    return any ? value : 0;
}

QString stripVersionPrefix(const QString& text) {
    QString out = text.trimmed();
    while (!out.isEmpty() && (out.at(0) == QLatin1Char('v') || out.at(0) == QLatin1Char('V'))) {
        out.remove(0, 1);
    }
    return out;
}

}  // namespace

UpdateChecker::UpdateChecker(QObject* parent) : QObject(parent) {}

QString UpdateChecker::releaseApiUrl() {
    // 不能用 releases/latest：本仓库同时发布 android-v*（android-ci.yml），latest 是跨平台
    // 共享的，Android release 更新时 latest 的 tag_name 会是 android-vX.Y.Z，Windows 端
    // 解析版本号直接失败（真机复现："无法从 tag_name android-v1.1.1 解析版本号"）。
    // 拉 /releases 列表（每页 30 条，按发布时间倒序），取其中最新的 windows-v* release。
    return QStringLiteral(
        "https://api.github.com/repos/ahmatjanmahsut/lan-screen-casting/releases?per_page=30");
}

QString UpdateChecker::currentVersion() {
#ifdef LSC_APP_VERSION
    return QStringLiteral(LSC_APP_VERSION);
#else
    return QStringLiteral("1.2.0");
#endif
}

QString UpdateChecker::userAgent() {
    // GitHub API 要求带 User-Agent，否则直接 403。
    return QStringLiteral("LanScreen-WindowsClient/%1 (Windows)").arg(currentVersion());
}

int UpdateChecker::compareVersions(const QString& a, const QString& b) {
    const QStringList left = stripVersionPrefix(a).split(QLatin1Char('.'));
    const QStringList right = stripVersionPrefix(b).split(QLatin1Char('.'));
    const int segments = qMax(left.size(), right.size());
    for (int i = 0; i < segments; ++i) {
        const qint64 lv = i < left.size() ? segmentValue(left.at(i)) : 0;
        const qint64 rv = i < right.size() ? segmentValue(right.at(i)) : 0;
        if (lv != rv) return lv > rv ? 1 : -1;
    }
    return 0;
}

QString UpdateChecker::versionFromTag(const QString& tag) {
    QString text = tag.trimmed();
    // 约定 tag 为 "windows-vX.Y.Z"；也兼容裸 "vX.Y.Z" / "X.Y.Z"。
    if (text.startsWith(QStringLiteral("windows-"), Qt::CaseInsensitive)) text.remove(0, 8);
    text = stripVersionPrefix(text);
    static const QRegularExpression pattern(QStringLiteral("^\\d+(\\.\\d+)*$"));
    if (!pattern.match(text).hasMatch()) return QString();
    return text;
}

QString UpdateChecker::pickAssetUrl(const QJsonArray& assets, qint64* size,
                                    QString* assetName) {
    QString fallbackUrl;
    QString fallbackName;
    qint64 fallbackSize = -1;

    for (const QJsonValue& value : assets) {
        const QJsonObject asset = value.toObject();
        const QString name = asset.value(QStringLiteral("name")).toString();
        const QString url = asset.value(QStringLiteral("browser_download_url")).toString();
        if (name.isEmpty() || url.isEmpty()) continue;
        if (!name.endsWith(QStringLiteral(".exe"), Qt::CaseInsensitive)) continue;

        const qint64 bytes = static_cast<qint64>(
            asset.value(QStringLiteral("size")).toDouble(-1));
        // 主匹配：CI 产物名 LanScreen-Setup-<版本>.exe（见 installer/lanscreen.nsi OutFile）。
        if (name.startsWith(QStringLiteral("LanScreen-Setup-"), Qt::CaseInsensitive)) {
            if (size) *size = bytes;
            if (assetName) *assetName = name;
            return url;
        }
        // 退化匹配：任何带 setup 的 exe（例如改名后的安装包）。
        if (fallbackUrl.isEmpty() &&
            name.contains(QStringLiteral("setup"), Qt::CaseInsensitive)) {
            fallbackUrl = url;
            fallbackName = name;
            fallbackSize = bytes;
        }
    }

    if (!fallbackUrl.isEmpty()) {
        if (size) *size = fallbackSize;
        if (assetName) *assetName = fallbackName;
    }
    return fallbackUrl;
}

UpdateRelease UpdateChecker::parseReleaseJson(const QByteArray& json, QString* error) {
    UpdateRelease release;
    auto fail = [&release, error](const QString& message) {
        release.found = false;
        release.error = message;
        if (error) *error = message;
        return release;
    };

    QJsonParseError parseError{};
    const QJsonDocument doc = QJsonDocument::fromJson(json, &parseError);
    if (doc.isNull() || !doc.isObject()) {
        return fail(QStringLiteral("Release JSON 无法解析：%1").arg(parseError.errorString()));
    }

    const QJsonObject root = doc.object();
    // 404/限流时 GitHub 返回 {"message": "..."}，没有 tag_name。
    if (!root.contains(QStringLiteral("tag_name"))) {
        const QString message = root.value(QStringLiteral("message")).toString();
        return fail(message.isEmpty() ? QStringLiteral("响应缺少 tag_name")
                                     : QStringLiteral("GitHub 返回：%1").arg(message));
    }

    release.version = versionFromTag(root.value(QStringLiteral("tag_name")).toString());
    if (release.version.isEmpty()) {
        return fail(QStringLiteral("无法从 tag_name \"%1\" 解析版本号")
                        .arg(root.value(QStringLiteral("tag_name")).toString()));
    }

    release.downloadUrl = pickAssetUrl(root.value(QStringLiteral("assets")).toArray(),
                                       &release.assetSize, &release.assetName);
    if (release.downloadUrl.isEmpty()) {
        return fail(QStringLiteral("Release %1 中没有 LanScreen-Setup-*.exe 安装包")
                        .arg(release.version));
    }

    release.found = true;
    release.error.clear();
    if (error) error->clear();
    return release;
}

UpdateRelease UpdateChecker::pickWindowsRelease(const QByteArray& json, QString* error) {
    UpdateRelease none;
    QJsonParseError parseError{};
    const QJsonDocument doc = QJsonDocument::fromJson(json, &parseError);
    if (doc.isNull() || !doc.isArray()) {
        none.error = QStringLiteral("Release 列表无法解析：%1").arg(parseError.errorString());
        if (error) *error = none.error;
        return none;
    }

    // 按 GitHub 返回顺序（最新优先）找第一个 windows-v* release，跳过 android-v* 与
    // 其它平台/预览 tag（v0.9.5-preview 之类无 windows- 前缀但能解析出版本号的也不能要）。
    for (const QJsonValue& value : doc.array()) {
        const QJsonObject obj = value.toObject();
        const QString tag = obj.value(QStringLiteral("tag_name")).toString();
        if (!tag.startsWith(QStringLiteral("windows-"), Qt::CaseInsensitive)) continue;
        if (obj.value(QStringLiteral("draft")).toBool()) continue;

        // 复用单 release 解析：tag/asset 选择/版本号规则完全一致
        const QByteArray single = QJsonDocument(obj).toJson(QJsonDocument::Compact);
        UpdateRelease release = parseReleaseJson(single, error);
        if (release.found) return release;
        // 找到 windows-v* 但没有可用 exe：明确报错而不是继续翻更旧的（更旧的一定更旧）
        return release;
    }

    none.error = QStringLiteral("没有找到 windows-v* release");
    if (error) *error = none.error;
    return none;
}

void UpdateChecker::check() {
    if (m_inFlight) return;
    if (!m_net) m_net = new QNetworkAccessManager(this);

    QNetworkRequest request{QUrl(releaseApiUrl())};
    request.setHeader(QNetworkRequest::UserAgentHeader, userAgent());
    request.setRawHeader("Accept", "application/vnd.github+json");
    request.setTransferTimeout(10000);

    m_inFlight = true;
    QNetworkReply* reply = m_net->get(request);
    connect(reply, &QNetworkReply::finished, this, [this, reply]() {
        reply->deleteLater();
        m_inFlight = false;

        const int status =
            reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray body = reply->readAll();

        UpdateRelease release;
        // 仓库还没发过 Release：GitHub 返回 404，视为“无可用更新”，不是错误。
        if (status == 404) {
            emit finished(release);
            return;
        }
        if (reply->error() != QNetworkReply::NoError || status != 200) {
            release.error = QStringLiteral("网络请求失败（HTTP %1）：%2")
                                .arg(status)
                                .arg(reply->errorString());
            emit finished(release);
            return;
        }

        release = pickWindowsRelease(body);
        emit finished(release);
    });
}

}  // namespace lsc
