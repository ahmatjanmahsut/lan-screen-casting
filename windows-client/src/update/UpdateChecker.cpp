#include "update/UpdateChecker.h"

#include <QDateTime>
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
#include <QXmlStreamReader>

namespace lsc {
namespace {

constexpr qint64 kAttemptTimeoutMs = 6000;    // 单个候选（直连/镜像）超时
constexpr qint64 kOverallBudgetMs = 30000;    // 一轮检查总预算（多候选回退）

const QString kRepoBase = QStringLiteral(
    "https://github.com/ahmatjanmahsut/lan-screen-casting");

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

QStringList UpdateChecker::proxyPrefixes() {
    // ghproxy 风格前缀：把原始 GitHub URL 整段接在前缀后（例如
    // https://gh-proxy.com/https://github.com/.../releases/download/...）。
    // 可用环境变量 LSC_GH_PROXY（逗号/分号分隔）前置自定义/自建镜像。
    QStringList out;
    const QString env = qEnvironmentVariable("LSC_GH_PROXY").trimmed();
    if (!env.isEmpty()) {
        const QStringList parts = env.split(QRegularExpression(QStringLiteral("[,;\\s]+")),
                                            Qt::SkipEmptyParts);
        for (QString p : parts) {
            p = p.trimmed();
            if (p.isEmpty()) continue;
            if (!p.endsWith(QLatin1Char('/'))) p += QLatin1Char('/');
            if (!out.contains(p)) out.append(p);
        }
    }
    static const char* const kDefaults[] = {
        "https://gh-proxy.com/",
        "https://ghproxy.net/",
        "https://ghfast.top/",
        "https://github.moeyy.xyz/",
        "https://gh.llkk.cc/",
    };
    for (const char* p : kDefaults) {
        const QString prefix = QString::fromLatin1(p);
        if (!out.contains(prefix)) out.append(prefix);
    }
    return out;
}

QStringList UpdateChecker::apiUrlCandidates() {
    const QString api = releaseApiUrl();
    QStringList out{api};
    for (const QString& prefix : proxyPrefixes()) {
        const QString u = prefix + api;
        if (!out.contains(u)) out.append(u);
    }
    return out;
}

QString UpdateChecker::releasesAtomUrl() {
    return kRepoBase + QStringLiteral("/releases.atom");
}

QStringList UpdateChecker::atomUrlCandidates() {
    const QString atom = releasesAtomUrl();
    QStringList out{atom};
    for (const QString& prefix : proxyPrefixes()) {
        const QString u = prefix + atom;
        if (!out.contains(u)) out.append(u);
    }
    return out;
}

QString UpdateChecker::releaseDownloadUrl(const QString& tag, const QString& assetName) {
    return kRepoBase + QStringLiteral("/releases/download/") + tag + QLatin1Char('/') + assetName;
}

QStringList UpdateChecker::downloadUrlCandidates(const QString& directUrl) {
    const QUrl url(directUrl);
    if (directUrl.isEmpty() || !url.isValid()) return {};
    QStringList out{directUrl};
    for (const QString& prefix : proxyPrefixes()) {
        const QString u = prefix + directUrl;
        if (!out.contains(u)) out.append(u);
    }
    return out;
}

QString UpdateChecker::currentVersion() {
#ifdef LSC_APP_VERSION
    return QStringLiteral(LSC_APP_VERSION);
#else
    return QStringLiteral("1.5.5");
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

UpdateRelease UpdateChecker::parseReleaseAtom(const QByteArray& xml, bool* feedValid,
                                              QString* error) {
    if (feedValid) *feedValid = false;
    UpdateRelease none;
    auto fail = [&none, error](const QString& message) {
        none.found = false;
        none.error = message;
        if (error) *error = message;
        return none;
    };
    if (xml.isEmpty()) return fail(QStringLiteral("releases.atom 响应为空"));

    QXmlStreamReader reader(xml);
    bool sawFeed = false;
    bool inEntry = false;
    QString entryTag;
    while (!reader.atEnd()) {
        reader.readNext();
        if (reader.isStartElement()) {
            const QString name = reader.name().toString();
            if (name == QLatin1String("feed")) {
                sawFeed = true;
            } else if (name == QLatin1String("entry")) {
                inEntry = true;
                entryTag.clear();
            } else if (inEntry && entryTag.isEmpty() && name == QLatin1String("id")) {
                // GitHub releases.atom entry id: tag:github.com,2008:Repository/<id>/<tag>
                const QString id = reader.readElementText().trimmed();
                const int slash = id.lastIndexOf(QLatin1Char('/'));
                if (slash >= 0) entryTag = id.mid(slash + 1);
            }
        } else if (reader.isEndElement()) {
            const QString name = reader.name().toString();
            if (name == QLatin1String("entry") && inEntry) {
                inEntry = false;
                if (!entryTag.startsWith(QStringLiteral("windows-v"), Qt::CaseInsensitive)) {
                    continue;
                }
                const QString version = versionFromTag(entryTag);
                if (version.isEmpty()) continue;
                UpdateRelease rel;
                rel.found = true;
                rel.version = version;
                rel.assetName = QStringLiteral("LanScreen-Setup-%1.exe").arg(version);
                rel.downloadUrl = releaseDownloadUrl(entryTag, rel.assetName);
                rel.assetSize = -1;
                rel.error.clear();
                if (feedValid) *feedValid = true;
                if (error) error->clear();
                return rel;
            }
        }
    }
    if (reader.hasError() || !sawFeed) {
        return fail(QStringLiteral("releases.atom 解析失败：%1").arg(reader.errorString()));
    }
    if (feedValid) *feedValid = true;
    // feed 有效但没有 windows-v* entry：视为暂无可用更新（不是网络错误）
    none.found = false;
    none.error.clear();
    if (error) error->clear();
    return none;
}

void UpdateChecker::finishWithError(const QString& reason) {
    m_inFlight = false;
    UpdateRelease release;
    release.error = reason;
    emit finished(release);
}

void UpdateChecker::check() {
    if (m_inFlight) return;
    if (!m_net) m_net = new QNetworkAccessManager(this);
    m_apiCandidates = apiUrlCandidates();
    m_atomCandidates = atomUrlCandidates();
    m_stage = 0;
    m_nextIndex = 0;
    m_lastError.clear();
    m_startedMs = QDateTime::currentMSecsSinceEpoch();
    m_inFlight = true;
    requestNextCandidate();
}

void UpdateChecker::requestNextCandidate() {
    if (!m_inFlight) return;
    if (QDateTime::currentMSecsSinceEpoch() - m_startedMs > kOverallBudgetMs) {
        finishWithError(QStringLiteral("检查更新超时（直连与镜像均失败）%1")
                            .arg(m_lastError.isEmpty()
                                     ? QString()
                                     : QStringLiteral("；最近错误：") + m_lastError));
        return;
    }
    const QStringList& candidates = (m_stage == 0) ? m_apiCandidates : m_atomCandidates;
    if (m_nextIndex >= candidates.size()) {
        if (m_stage == 0) {
            m_stage = 1;
            m_nextIndex = 0;
            requestNextCandidate();
            return;
        }
        finishWithError(QStringLiteral("无法连接 GitHub 或镜像（已尝试直连与 %1 个代理）%2")
                            .arg(QString::number(proxyPrefixes().size()),
                                 m_lastError.isEmpty()
                                     ? QString()
                                     : QStringLiteral("；最近错误：") + m_lastError));
        return;
    }
    const QString url = candidates.at(m_nextIndex++);
    QNetworkRequest request{QUrl(url)};
    request.setHeader(QNetworkRequest::UserAgentHeader, userAgent());
    request.setRawHeader("Accept", m_stage == 0 ? "application/vnd.github+json"
                                                : "application/atom+xml");
    request.setTransferTimeout(kAttemptTimeoutMs);
    QNetworkReply* reply = m_net->get(request);
    connect(reply, &QNetworkReply::finished, this, [this, reply]() { onCheckReply(reply); });
}

void UpdateChecker::onCheckReply(QNetworkReply* reply) {
    reply->deleteLater();
    if (!m_inFlight) return;
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QByteArray body = reply->readAll();

    if (m_stage == 0) {
        // 仓库还没发过 Release：GitHub 返回 404，视为“无可用更新”，不是错误。
        if (status == 404) {
            m_inFlight = false;
            emit finished(UpdateRelease{});
            return;
        }
        if (reply->error() != QNetworkReply::NoError || status != 200) {
            m_lastError = QStringLiteral("HTTP %1 %2").arg(status).arg(reply->errorString());
            requestNextCandidate();
            return;
        }
        QJsonParseError parseError{};
        const QJsonDocument doc = QJsonDocument::fromJson(body, &parseError);
        if (doc.isNull() || !doc.isArray()) {
            // 代理返回了 HTML/错误页/非列表 JSON：换下一候选
            m_lastError = QStringLiteral("响应不是 Releases JSON（%1）")
                              .arg(parseError.errorString());
            requestNextCandidate();
            return;
        }
        const UpdateRelease release = pickWindowsRelease(body);
        m_inFlight = false;
        emit finished(release);
        return;
    }

    // releases.atom 回退
    if (reply->error() != QNetworkReply::NoError || status != 200) {
        m_lastError = QStringLiteral("atom HTTP %1 %2").arg(status).arg(reply->errorString());
        requestNextCandidate();
        return;
    }
    bool feedValid = false;
    const UpdateRelease release = parseReleaseAtom(body, &feedValid);
    if (!feedValid) {
        m_lastError = release.error;
        requestNextCandidate();
        return;
    }
    m_inFlight = false;
    emit finished(release);
}

// ---------------------------------------------------------------- SHA256SUMS

QString UpdateChecker::sha256SumsUrl(const QString& assetUrl) {
    const int slash = assetUrl.lastIndexOf(QLatin1Char('/'));
    if (slash < 0) return QString();
    return assetUrl.left(slash + 1) + QStringLiteral("SHA256SUMS.txt");
}

QString UpdateChecker::parseSha256Sums(const QByteArray& sumsText, const QString& assetName) {
    if (assetName.isEmpty()) return QString();
    const QStringList lines = QString::fromUtf8(sumsText).split(QLatin1Char('\n'));
    for (const QString& raw : lines) {
        const QString line = raw.trimmed();
        if (line.isEmpty()) continue;
        // sha256sum 约定 "<64hex>  <文件名>"（两空格）；容忍单空格/Tab。
        int sp = line.indexOf(QLatin1Char(' '));
        if (sp < 0) sp = line.indexOf(QLatin1Char('\t'));
        if (sp <= 0) continue;
        const QString hex = line.left(sp).toLower();
        const QString name = line.mid(sp).trimmed();
        if (hex.size() != 64 || name != assetName) continue;
        bool ok = true;
        for (const QChar& c : hex) {
            if (!((c >= QLatin1Char('0') && c <= QLatin1Char('9')) ||
                  (c >= QLatin1Char('a') && c <= QLatin1Char('f')))) {
                ok = false;
                break;
            }
        }
        if (ok) return hex;
    }
    return QString();
}

}  // namespace lsc
