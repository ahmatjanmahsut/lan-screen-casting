// LanScreen 协议库 — RS(255,k) FEC（GF(256)，Cauchy 矩阵，纯软件实现）
// 规范见 spec/protocol.md §5 / 契约附录 B。
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "lsc/protocol/bytes.h"

namespace lsc::protocol {

inline constexpr std::size_t kFecParityPrefixSize = 12;
inline constexpr std::uint8_t kFecFormatVersion = 1;
inline constexpr int kFecMaxK = 127;
inline constexpr int kFecMaxM = 100;
inline constexpr int kFecGroupMaxData = 64;

// GF(256) 基础运算（本原多项式 0x11D，生成元 2）。
std::uint8_t gfMul(std::uint8_t a, std::uint8_t b);
std::uint8_t gfInv(std::uint8_t a);  // a==0 时返回 0
std::uint8_t gfPow(std::uint8_t a, unsigned e);
// Cauchy parity 行系数：c(p, j) = gfInv(p ^ (128 + j))。
std::uint8_t fecCauchyCoeff(int p, int j);

struct FecGroupParams {
    std::uint8_t k = 0;
    std::uint8_t m = 0;
    std::uint16_t baseFrag = 0;
    std::uint16_t totalFragCount = 0;
    std::uint16_t shardLen = 0;
    std::uint16_t lastShardLen = 0;
};

// 编码：返回 m 个长度为 shardLen 的 parity 分片；参数非法返回 Status::OutOfRange。
// 输入分片长度 ≤ shardLen（更短时右侧补零；更长时截断到 shardLen）。
Result<std::vector<Bytes>> fecEncode(const std::vector<ByteView> &dataShards,
                                     std::uint16_t shardLen, int m);

// 构造 12B FEC 前缀；k/m/shardLen 越界返回空 Bytes。
Bytes encodeFecPrefix(const FecGroupParams &params);

// 解析 12B FEC 前缀（至少 12B）；校验 fecVersion==1、1<=k<=127、0<=m<=100、shardLen>0。
Result<FecGroupParams> decodeFecPrefix(ByteView data);

// 恢复：rowIndices[r] 为第 r 个已收分片的行号（数据片 0..k-1；parity 片 k+p，p∈[0,m)）。
// 至少需要 k 个互不相同的合法行号，否则返回 Status::OutOfRange。
// 返回恰好 k 个 Bytes，每个长度 shardLen（未截断；调用方按 lastShardLen 截断组尾分片）。
Result<std::vector<Bytes>> fecRecover(const std::vector<int> &rowIndices,
                                      const std::vector<ByteView> &shards,
                                      int k, std::uint16_t shardLen);

// 自适应 parity 比例（按丢失千分比 + 是否关键帧），返回 5..30。
int fecParityPercentForLoss(std::uint32_t lossPermille, bool isKeyframe);

}  // namespace lsc::protocol
