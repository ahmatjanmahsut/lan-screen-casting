// LanScreen 协议库 — Qt 互操作辅助（可选，仅当包含路径中有 Qt 时生效）
//
// Windows 客户端使用 QByteArray 传递二进制；协议库核心不依赖 Qt，
// 这里提供零拷贝视图与转换，避免每处写 reinterpret_cast。
#pragma once

#include "lsc/protocol/bytes.h"

#if defined(__has_include)
#if __has_include(<QByteArray>)
#define LSC_PROTOCOL_HAS_QT 1
#include <QByteArray>
#endif
#endif

#ifdef LSC_PROTOCOL_HAS_QT
namespace lsc::protocol::qt {

// QByteArray → ByteView（不复制，调用方保证生命周期）。
inline ByteView view(const QByteArray &data) {
    return ByteView(reinterpret_cast<const std::uint8_t *>(data.constData()),
                    static_cast<std::size_t>(data.size()));
}

// Bytes / ByteView → QByteArray（复制）。
inline QByteArray toByteArray(ByteView data) {
    return QByteArray(reinterpret_cast<const char *>(data.data()), static_cast<int>(data.size()));
}
inline QByteArray toByteArray(const Bytes &data) {
    return QByteArray(reinterpret_cast<const char *>(data.data()), static_cast<int>(data.size()));
}

}  // namespace lsc::protocol::qt
#endif  // LSC_PROTOCOL_HAS_QT
