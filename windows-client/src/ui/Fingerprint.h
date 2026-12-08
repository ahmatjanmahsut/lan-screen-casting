#pragma once
// 指纹显示格式（§6.13）：
//   FP-FULL    = 64 位小写 hex，8 组 × 8，'-' 连接（71 字符）
//   FP-COMPACT = 前 16 位 hex，4 组 × 4，'-' 连接（19 字符）
// 复制时使用无分隔符的原始 64 位字符串。

#include <QByteArray>
#include <QString>

namespace lsc {
namespace Fingerprint {

QString full(const QByteArray& identityPub);
QString compact(const QByteArray& identityPub);
QString twoLines(const QString& fullFingerprint);
QString raw(const QString& formatted);

}  // namespace Fingerprint
}  // namespace lsc
