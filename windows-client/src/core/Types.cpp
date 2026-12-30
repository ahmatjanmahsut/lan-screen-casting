#include "Types.h"
#include "QosMath.h"  // fec::kMaxK/kMaxM/cauchyCoeff/gfMul/gfInv 声明（实现在本文件）

#include <algorithm>
#include <array>
#include <cstdint>
#include <utility>
#include <vector>

namespace lsc {

// RS-FEC GF(256) 与 Cauchy 编码/恢复（契约 §5.2；QosMath.h 只放声明，
// 实现放这里是因为 QosMath.h 是无对应 .cpp 的纯头文件，没有非 inline 存储位置）。
namespace fec {

namespace {

struct GfTables {
    std::array<std::uint8_t, 512> exp{};
    std::array<std::uint8_t, 256> log{};

    GfTables() {
        std::uint16_t x = 1;
        for (int i = 0; i < 255; ++i) {
            exp[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(x);
            log[x] = static_cast<std::uint8_t>(i);
            x <<= 1;
            if (x & 0x100) x ^= 0x11D;
        }
        for (int i = 255; i < 512; ++i) {
            exp[static_cast<std::size_t>(i)] = exp[static_cast<std::size_t>(i - 255)];
        }
    }
};

const GfTables& tables() {
    static const GfTables t;
    return t;
}

inline std::uint8_t mulFast(std::uint8_t a, std::uint8_t b) {
    if (a == 0 || b == 0) return 0;
    const GfTables& t = tables();
    return t.exp[static_cast<std::size_t>(t.log[a]) + static_cast<std::size_t>(t.log[b])];
}

}  // namespace

std::uint8_t gfMul(std::uint8_t a, std::uint8_t b) { return mulFast(a, b); }

std::uint8_t gfInv(std::uint8_t a) {
    if (a == 0) return 0;
    const GfTables& t = tables();
    return t.exp[255 - static_cast<std::size_t>(t.log[a])];
}

std::vector<std::vector<std::uint8_t>> encodeParity(
    const std::vector<std::vector<std::uint8_t>>& dataShards, std::uint16_t shardLen, int m) {
    const int k = static_cast<int>(dataShards.size());
    if (k < 1 || k > kMaxK) return {};
    if (m < 0 || m > kMaxM) return {};
    if (shardLen == 0) return {};
    // 右侧补零到 shardLen
    std::vector<std::vector<std::uint8_t>> padded(static_cast<std::size_t>(k),
                                                  std::vector<std::uint8_t>(shardLen, 0));
    for (int j = 0; j < k; ++j) {
        const std::size_t copyLen =
            std::min<std::size_t>(dataShards[static_cast<std::size_t>(j)].size(), shardLen);
        std::copy(dataShards[static_cast<std::size_t>(j)].begin(),
                  dataShards[static_cast<std::size_t>(j)].begin() +
                      static_cast<std::ptrdiff_t>(copyLen),
                  padded[static_cast<std::size_t>(j)].begin());
    }
    // parity_p[t] = XOR_j c(p,j) * D_j[t]
    std::vector<std::vector<std::uint8_t>> parity;
    parity.reserve(static_cast<std::size_t>(m));
    for (int p = 0; p < m; ++p) {
        std::vector<std::uint8_t> out(shardLen, 0);
        for (int j = 0; j < k; ++j) {
            const std::uint8_t coeff = cauchyCoeff(p, j);
            if (coeff == 0) continue;
            const std::vector<std::uint8_t>& src = padded[static_cast<std::size_t>(j)];
            for (std::uint16_t t = 0; t < shardLen; ++t) {
                out[t] = static_cast<std::uint8_t>(out[t] ^ mulFast(coeff, src[t]));
            }
        }
        parity.push_back(std::move(out));
    }
    return parity;
}

std::vector<std::vector<std::uint8_t>> recover(const std::vector<int>& rowIndices,
                                               const std::vector<std::vector<std::uint8_t>>& shards,
                                               int k, std::uint16_t shardLen) {
    if (k < 1 || k > kMaxK) return {};
    if (shardLen == 0) return {};
    if (rowIndices.size() != shards.size()) return {};
    if (static_cast<int>(shards.size()) < k) return {};

    // 前 k 个互不相同的合法行号
    std::vector<int> rows;
    std::vector<int> sources;
    rows.reserve(static_cast<std::size_t>(k));
    sources.reserve(static_cast<std::size_t>(k));
    for (std::size_t i = 0; i < rowIndices.size() && static_cast<int>(rows.size()) < k; ++i) {
        const int row = rowIndices[i];
        if (row < 0 || row >= k + kMaxM) return {};
        if (std::find(rows.begin(), rows.end(), row) != rows.end()) continue;
        rows.push_back(row);
        sources.push_back(static_cast<int>(i));
    }
    if (static_cast<int>(rows.size()) < k) return {};

    // k×k 生成矩阵子块 M
    std::vector<std::uint8_t> mat(static_cast<std::size_t>(k) * static_cast<std::size_t>(k), 0);
    for (int r = 0; r < k; ++r) {
        const int row = rows[static_cast<std::size_t>(r)];
        if (row < k) {
            mat[static_cast<std::size_t>(r) * static_cast<std::size_t>(k) +
                static_cast<std::size_t>(row)] = 1;
        } else {
            const int p = row - k;
            for (int j = 0; j < k; ++j) {
                mat[static_cast<std::size_t>(r) * static_cast<std::size_t>(k) +
                    static_cast<std::size_t>(j)] = cauchyCoeff(p, j);
            }
        }
    }

    // Gauss-Jordan 求逆（增广 [M | I]）
    const std::size_t w = static_cast<std::size_t>(2 * k);
    std::vector<std::uint8_t> aug(static_cast<std::size_t>(k) * w, 0);
    for (int r = 0; r < k; ++r) {
        for (int c = 0; c < k; ++c) {
            aug[static_cast<std::size_t>(r) * w + static_cast<std::size_t>(c)] =
                mat[static_cast<std::size_t>(r) * static_cast<std::size_t>(k) +
                    static_cast<std::size_t>(c)];
        }
        aug[static_cast<std::size_t>(r) * w + static_cast<std::size_t>(k) +
            static_cast<std::size_t>(r)] = 1;
    }
    for (int col = 0; col < k; ++col) {
        int pivot = -1;
        for (int r = col; r < k; ++r) {
            if (aug[static_cast<std::size_t>(r) * w + static_cast<std::size_t>(col)] != 0) {
                pivot = r;
                break;
            }
        }
        if (pivot < 0) return {};
        if (pivot != col) {
            for (std::size_t c = 0; c < w; ++c) {
                std::swap(aug[static_cast<std::size_t>(pivot) * w + c],
                          aug[static_cast<std::size_t>(col) * w + c]);
            }
        }
        const std::uint8_t invPivot =
            gfInv(aug[static_cast<std::size_t>(col) * w + static_cast<std::size_t>(col)]);
        if (invPivot == 0) return {};
        for (std::size_t c = 0; c < w; ++c) {
            aug[static_cast<std::size_t>(col) * w + c] =
                mulFast(aug[static_cast<std::size_t>(col) * w + c], invPivot);
        }
        for (int r = 0; r < k; ++r) {
            if (r == col) continue;
            const std::uint8_t factor =
                aug[static_cast<std::size_t>(r) * w + static_cast<std::size_t>(col)];
            if (factor == 0) continue;
            for (std::size_t c = 0; c < w; ++c) {
                aug[static_cast<std::size_t>(r) * w + c] = static_cast<std::uint8_t>(
                    aug[static_cast<std::size_t>(r) * w + c] ^
                    mulFast(factor, aug[static_cast<std::size_t>(col) * w + c]));
            }
        }
    }

    // 收到的分片补零/截断到 shardLen
    std::vector<std::vector<std::uint8_t>> received(static_cast<std::size_t>(k),
                                                    std::vector<std::uint8_t>(shardLen, 0));
    for (int r = 0; r < k; ++r) {
        const std::vector<std::uint8_t>& src =
            shards[static_cast<std::size_t>(sources[static_cast<std::size_t>(r)])];
        const std::size_t copyLen = std::min<std::size_t>(src.size(), shardLen);
        std::copy(src.begin(), src.begin() + static_cast<std::ptrdiff_t>(copyLen),
                  received[static_cast<std::size_t>(r)].begin());
    }

    // D_j = XOR_r Minv[j][r] * R_r
    std::vector<std::vector<std::uint8_t>> data(static_cast<std::size_t>(k),
                                                std::vector<std::uint8_t>(shardLen, 0));
    for (int j = 0; j < k; ++j) {
        std::vector<std::uint8_t>& out = data[static_cast<std::size_t>(j)];
        for (int r = 0; r < k; ++r) {
            const std::uint8_t coeff =
                aug[static_cast<std::size_t>(j) * w + static_cast<std::size_t>(k) +
                    static_cast<std::size_t>(r)];
            if (coeff == 0) continue;
            const std::vector<std::uint8_t>& src = received[static_cast<std::size_t>(r)];
            for (std::uint16_t t = 0; t < shardLen; ++t) {
                out[t] = static_cast<std::uint8_t>(out[t] ^ mulFast(coeff, src[t]));
            }
        }
    }
    return data;
}

}  // namespace fec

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
