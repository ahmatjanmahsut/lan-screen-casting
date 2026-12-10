#pragma once
// ABR 计数换算（纯函数，便于单测覆盖）。
//
// 真机回归背景（1.3.7/1.3.8）：TV 的 lostPackets = expected - recv，UDP 乱序到达时
// recv 会 +1 而 expected 不变 → 累计 lost 偶尔**回退**。旧实现把"新值 < 旧值"当成
// 计数器重置，直接用整个累计 lost 做本窗口丢包（几千 / 几百 → 991‰），ABR 4 秒内把
// 16000kbps 砍到 2000 地板，画面 fps 出现 0↔37 的锯齿。这里把语义固定下来并有测试。

#include <QtGlobal>

#include <algorithm>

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

}  // namespace lsc
