#include "Fingerprint.h"

#include "protocol/Protocol.h"

namespace lsc {
namespace Fingerprint {

QString full(const QByteArray& identityPub) { return proto::fingerprintHex(identityPub); }

QString compact(const QByteArray& identityPub) {
    return proto::compactFingerprint(identityPub);
}

QString twoLines(const QString& fullFingerprint) {
    QStringList groups = fullFingerprint.split(QLatin1Char('-'), Qt::SkipEmptyParts);
    if (groups.size() <= 4) return fullFingerprint;
    const QString first = groups.mid(0, 4).join(QLatin1Char('-'));
    const QString second = groups.mid(4).join(QLatin1Char('-'));
    return first + QLatin1Char('\n') + second;
}

QString raw(const QString& formatted) {
    QString copy = formatted;
    copy.remove(QLatin1Char('-'));
    copy.remove(QLatin1Char('\n'));
    copy.remove(QLatin1Char(' '));
    return copy;
}

}  // namespace Fingerprint
}  // namespace lsc
