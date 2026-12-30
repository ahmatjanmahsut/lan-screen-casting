#pragma once
// ABR 计数换算与协议 V2 QoS 纯函数（便于单测覆盖）。
//
// 真机回归背景（1.3.7/1.3.8）：TV 的 lostPackets = expected - recv，UDP 乱序到达时
// recv 会 +1 而 expected 不变 → 累计 lost 偶尔**回退**。旧实现把"新值 < 旧值"当成
// 计数器重置，直接用整个累计 lost 做本窗口丢包（几千 / 几百 → 991‰），ABR 4 秒内把
// 16000kbps 砍到 2000 地板，画面 fps 出现 0↔37 的锯齿。这里把语义固定下来并有测试。
//
// V2 新增（docs/protocol-v2-contract.md §6.1 / §5.2）：
//   - qosLocalDropPermille / qosIsDelayOveruse / fecPercentForLoss（冻结分档）
//   - GF(256)（本原多项式 0x11D）+ Cauchy 编码 + Gauss-Jordan 恢复（RS-FEC parity 计算，
//     与 shared-protocol/cpp/src/fec.cpp 同一套算法，测试用 fec_cases.json 裁决）

#include <QtGlobal>

#include <algorithm>
#include <array>
#include <cstdint>
#include <vector>

namespace lsc {

/** 累计收包 → 本区间增量；回退视为会话重置（使用新值）。 */
inline quint64 qosRecvDelta(quint64 prevRecv, quint64 recv) {
    return recv >= prevRecv ? recv - prevRecv : recv;
}

/**
 * 累计丢包 → 本区间增量。
 *
 * 关键：lost 不是严格单调的（乱序到达会让它回退 1..N）。回退只能按 **0** 处理，
 * 绝不能把整个累计值当成一个窗口的丢包。
 */
inline quint64 qosLostDelta(quint64 prevLost, quint64 lost) {
    return lost >= prevLost ? lost - prevLost : 0;
}

/** 丢包率（‰，0–1000）；total==0 返回 0。 */
inline quint32 qosLossPermille(quint64 recv, quint64 lost) {
    const quint64 total = recv + lost;
    if (total == 0) return 0;
    return quint32(std::min<quint64>(1000, lost * 1000 / total));
}

/**
 * 本地发送队列丢弃率（‰，0–1000）：dropped*1000/(sent+dropped)。
 * 分母（含分子）为 0 返回 0。契约 §6.1：发送端主动丢弃的分片分配了 packetSeq 却从未发出，
 * TV 按 seq 跨度会记成网络丢包；ABR 参与阈值判断时用 max(网络丢包率, 本地丢弃率)。
 */
inline quint32 qosLocalDropPermille(quint64 droppedPackets, quint64 sentPackets) {
    const quint64 total = sentPackets + droppedPackets;
    if (total == 0) return 0;
    return quint32(std::min<quint64>(1000, droppedPackets * 1000 / total));
}

/** 到达延迟趋势拥塞判定：trendDelayMs ≥ thresholdMs（默认 25ms，契约 §6.1）。 */
inline bool qosIsDelayOveruse(qint32 trendDelayMs, qint32 thresholdMs = 25) {
    return trendDelayMs >= thresholdMs;
}

/**
 * FEC parity 比例分档（契约 §6.1 冻结）：按丢包率 ‰ 选择 parity 百分比。
 *   loss <= 10 → 5；<= 30 → 10；<= 80 → 15；<= 150 → 20；> 150 → 25。
 * 关键帧（IDR）时至少 15（IDR 丢不起，宁多花 1.5% 带宽），整体上限 30。
 */
inline int fecPercentForLoss(quint32 lossPermille, bool isKeyframe) {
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

// ---------------------------------------------------------------- GF(256) / Cauchy FEC
// 与 shared-protocol/cpp/src/fec.cpp 逐算法一致（本原多项式 0x11D，生成元 α=2）；
// fec_cases.json 的 gf_cases / cauchy_coeffs / encode_cases / recover_cases 是裁决基准。
namespace fec {

inline constexpr int kMaxK = 127;   // Cauchy 定义域：数据列 128+j ∈ [128,254] 与 p∈[0,m) 不重叠
inline constexpr int kMaxM = 100;
inline constexpr int kGroupMaxData = 64;  // 每组最多 64 个数据分片（契约 §5.2）
inline constexpr std::size_t kParityPrefixSize = 12;
inline constexpr std::uint8_t kFormatVersion = 1;

// GF(2^8) 乘法 / 逆元（查表实现；a==0 时 gfInv 返回 0，与 shared-protocol 一致）。
std::uint8_t gfMul(std::uint8_t a, std::uint8_t b);
std::uint8_t gfInv(std::uint8_t a);

// Cauchy 系数：c(p, j) = gfInv(p ^ (128 + j))（p∈[0,m)，j∈[0,k)，两者 XOR 恒非零）。
inline std::uint8_t cauchyCoeff(int p, int j) {
    if (p < 0 || p >= kMaxM || j < 0 || j >= kMaxK) return 0;
    return gfInv(static_cast<std::uint8_t>(p ^ (128 + j)));
}

/**
 * RS 编码：m 个 parity 分片，每个 shardLen 字节。
 * 输入不足 shardLen 右侧补零；k ∈ [1,127]，m ∈ [0,100]，shardLen > 0，非法返回空。
 */
std::vector<std::vector<std::uint8_t>> encodeParity(const std::vector<std::vector<std::uint8_t>>& dataShards,
                                                    std::uint16_t shardLen, int m);

/**
 * 恢复：rowIndices[r] 为第 r 个已收分片的行号（数据片 0..k-1；parity 片 k+p，p∈[0,m)）。
 * 至少 k 个互不相同的合法行号，否则返回空。返回恰好 k 个 shardLen 字节分片
 * （调用方按组尾 lastShardLen 截断）。
 */
std::vector<std::vector<std::uint8_t>> recover(const std::vector<int>& rowIndices,
                                               const std::vector<std::vector<std::uint8_t>>& shards,
                                               int k, std::uint16_t shardLen);

}  // namespace fec

}  // namespace lsc
