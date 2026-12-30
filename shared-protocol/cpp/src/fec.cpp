// LanScreen 协议库 — RS(255,k) FEC 实现（GF(256)，Cauchy 编码与 Gauss-Jordan 恢复）
#include "lsc/protocol/fec.h"

#include <algorithm>
#include <array>
#include <utility>

namespace lsc::protocol {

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
        for (int i = 255; i < 512; ++i) exp[static_cast<std::size_t>(i)] = exp[static_cast<std::size_t>(i - 255)];
    }
};

const GfTables &gfTables() {
    static const GfTables tables;
    return tables;
}

inline std::uint8_t gfMulFast(std::uint8_t a, std::uint8_t b) {
    if (a == 0 || b == 0) return 0;
    const GfTables &t = gfTables();
    return t.exp[static_cast<std::size_t>(t.log[a]) + static_cast<std::size_t>(t.log[b])];
}

}  // namespace

std::uint8_t gfMul(std::uint8_t a, std::uint8_t b) { return gfMulFast(a, b); }

std::uint8_t gfInv(std::uint8_t a) {
    if (a == 0) return 0;
    const GfTables &t = gfTables();
    return t.exp[255 - static_cast<std::size_t>(t.log[a])];
}

std::uint8_t gfPow(std::uint8_t a, unsigned e) {
    if (e == 0) return 1;
    if (a == 0) return 0;
    const GfTables &t = gfTables();
    const unsigned logA = t.log[a];
    return t.exp[static_cast<std::size_t>((static_cast<unsigned long long>(logA) * e) % 255ULL)];
}

std::uint8_t fecCauchyCoeff(int p, int j) {
    if (p < 0 || p >= kFecMaxM || j < 0 || j >= kFecMaxK) return 0;
    return gfInv(static_cast<std::uint8_t>(p ^ (128 + j)));
}

Result<std::vector<Bytes>> fecEncode(const std::vector<ByteView> &dataShards,
                                     std::uint16_t shardLen, int m) {
    const int k = static_cast<int>(dataShards.size());
    if (k < 1 || k > kFecMaxK) return Status::OutOfRange;
    if (m < 0 || m > kFecMaxM) return Status::OutOfRange;
    if (shardLen == 0) return Status::OutOfRange;

    std::vector<Bytes> padded(static_cast<std::size_t>(k), Bytes(shardLen, 0));
    for (int j = 0; j < k; ++j) {
        const ByteView src = dataShards[static_cast<std::size_t>(j)];
        const std::size_t copyLen = std::min<std::size_t>(src.size(), shardLen);
        std::copy(src.begin(), src.begin() + static_cast<std::ptrdiff_t>(copyLen),
                  padded[static_cast<std::size_t>(j)].begin());
    }

    std::vector<Bytes> parity;
    parity.reserve(static_cast<std::size_t>(m));
    for (int p = 0; p < m; ++p) {
        Bytes out(shardLen, 0);
        for (int j = 0; j < k; ++j) {
            const std::uint8_t coeff = fecCauchyCoeff(p, j);
            if (coeff == 0) continue;
            const Bytes &src = padded[static_cast<std::size_t>(j)];
            for (std::size_t t = 0; t < shardLen; ++t) {
                out[t] = static_cast<std::uint8_t>(out[t] ^ gfMulFast(coeff, src[t]));
            }
        }
        parity.push_back(std::move(out));
    }
    return parity;
}

Bytes encodeFecPrefix(const FecGroupParams &params) {
    if (params.k < 1 || params.k > kFecMaxK) return {};
    if (params.m > kFecMaxM) return {};
    if (params.shardLen == 0) return {};
    if (params.lastShardLen > params.shardLen) return {};
    Bytes out;
    out.reserve(kFecParityPrefixSize);
    writeU8(out, kFecFormatVersion);
    writeU8(out, params.k);
    writeU8(out, params.m);
    writeU8(out, 0);
    writeU16(out, params.baseFrag);
    writeU16(out, params.totalFragCount);
    writeU16(out, params.shardLen);
    writeU16(out, params.lastShardLen);
    return out;
}

Result<FecGroupParams> decodeFecPrefix(ByteView data) {
    if (data.size() < kFecParityPrefixSize) return Status::Truncated;
    ByteReader reader(data);
    std::uint8_t version = 0;
    std::uint8_t reserved = 0;
    FecGroupParams params;
    if (!reader.readU8(version)) return Status::Truncated;
    if (version != kFecFormatVersion) return Status::BadVersion;
    if (!reader.readU8(params.k)) return Status::Truncated;
    if (!reader.readU8(params.m)) return Status::Truncated;
    if (!reader.readU8(reserved)) return Status::Truncated;
    if (!reader.readU16(params.baseFrag) || !reader.readU16(params.totalFragCount) ||
        !reader.readU16(params.shardLen) || !reader.readU16(params.lastShardLen))
        return Status::Truncated;
    if (params.k < 1 || params.k > kFecMaxK) return Status::OutOfRange;
    if (params.m > kFecMaxM) return Status::OutOfRange;
    if (params.shardLen == 0) return Status::OutOfRange;
    if (params.lastShardLen > params.shardLen) return Status::OutOfRange;
    return params;
}

Result<std::vector<Bytes>> fecRecover(const std::vector<int> &rowIndices,
                                      const std::vector<ByteView> &shards,
                                      int k, std::uint16_t shardLen) {
    if (k < 1 || k > kFecMaxK) return Status::OutOfRange;
    if (shardLen == 0) return Status::OutOfRange;
    if (rowIndices.size() != shards.size()) return Status::OutOfRange;
    if (static_cast<int>(shards.size()) < k) return Status::OutOfRange;

    // 筛选前 k 个互不相同的合法行号；非法行号直接拒绝。
    std::vector<int> rows;
    std::vector<int> sources;
    rows.reserve(static_cast<std::size_t>(k));
    sources.reserve(static_cast<std::size_t>(k));
    for (std::size_t i = 0; i < rowIndices.size() && static_cast<int>(rows.size()) < k; ++i) {
        const int row = rowIndices[i];
        if (row < 0 || row >= k + kFecMaxM) return Status::OutOfRange;
        if (std::find(rows.begin(), rows.end(), row) != rows.end()) continue;
        rows.push_back(row);
        sources.push_back(static_cast<int>(i));
    }
    if (static_cast<int>(rows.size()) < k) return Status::OutOfRange;

    // 构造 k×k 生成矩阵子块 M。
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
                    static_cast<std::size_t>(j)] = fecCauchyCoeff(p, j);
            }
        }
    }

    // Gauss-Jordan 求逆（增广 [M | I]）。
    const std::size_t w = static_cast<std::size_t>(2 * k);
    std::vector<std::uint8_t> aug(static_cast<std::size_t>(k) * w, 0);
    for (int r = 0; r < k; ++r) {
        for (int c = 0; c < k; ++c) {
            aug[static_cast<std::size_t>(r) * w + static_cast<std::size_t>(c)] =
                mat[static_cast<std::size_t>(r) * static_cast<std::size_t>(k) +
                    static_cast<std::size_t>(c)];
        }
        aug[static_cast<std::size_t>(r) * w + static_cast<std::size_t>(k + r)] = 1;
    }

    for (int col = 0; col < k; ++col) {
        int pivot = -1;
        for (int r = col; r < k; ++r) {
            if (aug[static_cast<std::size_t>(r) * w + static_cast<std::size_t>(col)] != 0) {
                pivot = r;
                break;
            }
        }
        if (pivot < 0) return Status::OutOfRange;
        if (pivot != col) {
            for (std::size_t c = 0; c < w; ++c) {
                std::swap(aug[static_cast<std::size_t>(pivot) * w + c],
                          aug[static_cast<std::size_t>(col) * w + c]);
            }
        }
        const std::uint8_t invPivot =
            gfInv(aug[static_cast<std::size_t>(col) * w + static_cast<std::size_t>(col)]);
        if (invPivot == 0) return Status::OutOfRange;
        for (std::size_t c = 0; c < w; ++c) {
            aug[static_cast<std::size_t>(col) * w + c] =
                gfMulFast(aug[static_cast<std::size_t>(col) * w + c], invPivot);
        }
        for (int r = 0; r < k; ++r) {
            if (r == col) continue;
            const std::uint8_t factor =
                aug[static_cast<std::size_t>(r) * w + static_cast<std::size_t>(col)];
            if (factor == 0) continue;
            for (std::size_t c = 0; c < w; ++c) {
                aug[static_cast<std::size_t>(r) * w + c] = static_cast<std::uint8_t>(
                    aug[static_cast<std::size_t>(r) * w + c] ^
                    gfMulFast(factor, aug[static_cast<std::size_t>(col) * w + c]));
            }
        }
    }

    // 提取收到的分片（不足 shardLen 右侧补零，超出截断）。
    std::vector<Bytes> received(static_cast<std::size_t>(k), Bytes(shardLen, 0));
    for (int r = 0; r < k; ++r) {
        const ByteView src = shards[static_cast<std::size_t>(sources[static_cast<std::size_t>(r)])];
        const std::size_t copyLen = std::min<std::size_t>(src.size(), shardLen);
        std::copy(src.begin(), src.begin() + static_cast<std::ptrdiff_t>(copyLen),
                  received[static_cast<std::size_t>(r)].begin());
    }

    // D_j = XOR_r Minv[j][r] * R_r。
    std::vector<Bytes> data(static_cast<std::size_t>(k), Bytes(shardLen, 0));
    for (int j = 0; j < k; ++j) {
        Bytes out(shardLen, 0);
        for (int r = 0; r < k; ++r) {
            const std::uint8_t coeff =
                aug[static_cast<std::size_t>(j) * w + static_cast<std::size_t>(k + r)];
            if (coeff == 0) continue;
            const Bytes &src = received[static_cast<std::size_t>(r)];
            for (std::size_t t = 0; t < shardLen; ++t) {
                out[t] = static_cast<std::uint8_t>(out[t] ^ gfMulFast(coeff, src[t]));
            }
        }
        data[static_cast<std::size_t>(j)] = std::move(out);
    }
    return data;
}

int fecParityPercentForLoss(std::uint32_t lossPermille, bool isKeyframe) {
    int percent;
    if (lossPermille <= 10) {
        percent = 5;
    } else if (lossPermille <= 30) {
        percent = 10;
    } else if (lossPermille <= 80) {
        percent = 15;
    } else if (lossPermille <= 150) {
        percent = 20;
    } else {
        percent = 25;
    }
    if (isKeyframe) percent = std::max(percent, 15);
    return std::min(percent, 30);
}

}  // namespace lsc::protocol
