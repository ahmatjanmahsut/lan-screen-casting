#include "Types.h"

namespace lsc {

QString toString(Codec c) {
    switch (c) {
        case Codec::H264: return QStringLiteral("H.264");
        case Codec::H265: return QStringLiteral("H.265");
        case Codec::Auto:
        default: return QStringLiteral("自动");
    }
}

QString toString(SourceState s) {
    switch (s) {
        case SourceState::Starting: return QStringLiteral("启动中");
        case SourceState::Active: return QStringLiteral("活动");
        case SourceState::Suspended: return QStringLiteral("已暂停");
        case SourceState::Fallback: return QStringLiteral("已回退主屏");
        case SourceState::Lost: return QStringLiteral("已失效");
    }
    return QStringLiteral("未知");
}

QString toString(SessionState s) {
    switch (s) {
        case SessionState::Idle: return QStringLiteral("空闲");
        case SessionState::Handshaking: return QStringLiteral("握手中");
        case SessionState::ConsentPending: return QStringLiteral("等待确认");
        case SessionState::Pairing: return QStringLiteral("配对中");
        case SessionState::AuthPending: return QStringLiteral("认证中");
        case SessionState::Authenticated: return QStringLiteral("已认证");
        case SessionState::Streaming: return QStringLiteral("串流中");
        case SessionState::Reconfiguring: return QStringLiteral("重配中");
        case SessionState::Degraded: return QStringLiteral("降级");
        case SessionState::SourceDegraded: return QStringLiteral("源降级");
        case SessionState::Suspended: return QStringLiteral("挂起");
        case SessionState::Closing: return QStringLiteral("关闭中");
        case SessionState::Closed: return QStringLiteral("已关闭");
    }
    return QStringLiteral("未知");
}

QString toHex(const QByteArray& data) {
    return QString::fromLatin1(data.toHex());
}

QByteArray fromHex(const QString& hex, bool* ok) {
    QByteArray cleaned = hex.toLatin1();
    cleaned.replace(":", "");
    cleaned.replace("-", "");
    cleaned.replace(" ", "");
    bool good = false;
    for (const QChar ch : cleaned) {
        if (!((ch >= QLatin1Char('0') && ch <= QLatin1Char('9')) ||
              (ch >= QLatin1Char('a') && ch <= QLatin1Char('f')) ||
              (ch >= QLatin1Char('A') && ch <= QLatin1Char('F')))) {
            good = false;
            if (ok) *ok = false;
            return {};
        }
        good = true;
    }
    QByteArray out = QByteArray::fromHex(cleaned);
    if (ok) *ok = good || cleaned.isEmpty();
    return out;
}

}  // namespace lsc
