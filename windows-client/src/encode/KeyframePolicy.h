#pragma once
// 关键帧调度策略：时间驱动 IDR + 首帧冗余（连续 IDR 突发）
//
// 黑屏根因（现场证据 lsc.tx: frames=47 keyframe=1，帧缺片超时 frameId=0）：
// GOP 按帧数配置（gopFrames() = fps * gopMs / 1000），桌面静止时 fps 降到 2，
// 60 帧 GOP 就是 30 秒；首包到达时 frag=47/198，说明首个 IDR 在接收端就绪前
// 已经发完并丢失，之后只能等下一个 GOP —— 黑屏半分钟。
//
// 本策略只看墙钟，与 fps 解耦：
//   - 时间驱动：距上次 IDR ≥ intervalMs（默认 1000ms）就强制 IDR；
//   - 首帧冗余：会话开始后连续 burstCount（默认 3）个 IDR，相邻间隔 ≥ burstSpacingMs（100ms），
//     前 1-2 个在接收端就绪前丢失时，第 3 个仍能解码。
//
// 纯值类型、无 Qt 对象、无线程：由 EncoderWorker 在持锁状态下调用，
// 自测可直接覆盖（见 tests/selftest_main.cpp testKeyframePolicy）。

#include <QtGlobal>

#include <algorithm>

namespace lsc {

class KeyframePolicy {
public:
    explicit KeyframePolicy(quint16 intervalMs = 1000, int burstCount = 3,
                            int burstSpacingMs = 100)
        : m_intervalMs(std::max<quint16>(1, intervalMs)),
          m_burstCount(std::max(0, burstCount)),
          m_burstSpacingMs(std::max(0, burstSpacingMs)) {}

    quint16 intervalMs() const { return m_intervalMs; }
    void setIntervalMs(quint16 ms) { m_intervalMs = std::max<quint16>(1, ms); }

    int burstRemaining() const { return m_burstRemaining; }
    bool burstPending() const { return m_burstRemaining > 0; }

    // 请求一次突发：count<0 时用构造时的默认帧数；nowMs 为当前墙钟。
    void requestBurst(qint64 nowMs, int count = -1) {
        m_burstRemaining = std::max(0, count < 0 ? m_burstCount : count);
        m_burstNextMs = nowMs;
    }

    // 首帧冗余：这一帧是否应当强制 IDR（突发未用完且已过间隔）
    bool burstDue(qint64 nowMs) const {
        return m_burstRemaining > 0 && nowMs >= m_burstNextMs;
    }

    // 时间驱动：距上次 IDR 已到间隔，且中间至少编码了 minFramesBetweenIdr 帧。
    // 后者用于打断"低帧率 → 每秒 IDR → 几乎每帧都是 IDR → 更低帧率"的恶性循环
    // （真机实测 keyframe 占 46%，编码耗时翻倍）。
    bool timeDue(qint64 nowMs) const {
        if (m_framesSinceIdr < minFramesBetweenIdr) return false;
        return m_lastIdrMs < 0 || (nowMs - m_lastIdrMs) >= qint64(m_intervalMs);
    }

    /// 每提交一个非 IDR 帧调用一次（与 onIdr 互斥）
    void onFrame() { ++m_framesSinceIdr; }

    /// 请求驱动的 IDR 是否允许：与上一个 IDR 至少隔 minFramesForcedIdr 帧。
    /// 防止连续 KEYFRAME_REQ 把码率全花在 IDR 上（真机实测 IDR 占 46%）。
    bool canForceIdr() const { return m_framesSinceIdr >= minFramesForcedIdr; }
    static constexpr int minFramesForcedIdr = 5;

    // 距上次 IDR 的毫秒数；尚未出过 IDR 返回 -1
    qint64 msSinceLastIdr(qint64 nowMs) const {
        return m_lastIdrMs < 0 ? -1 : nowMs - m_lastIdrMs;
    }

    // 记录一个真正发出的 IDR（调用方已提交 forceKeyframe=true）
    void onIdr(qint64 nowMs) {
        m_lastIdrMs = nowMs;
        m_framesSinceIdr = 0;
        if (m_burstRemaining > 0) {
            --m_burstRemaining;
            m_burstNextMs = nowMs + m_burstSpacingMs;
        }
        ++m_idrCount;
    }

    /// 两次 IDR 之间的最少帧数（默认 15）：低于该值时时间驱动不插入 IDR
    static constexpr int minFramesBetweenIdr = 15;

    quint64 idrCount() const { return m_idrCount; }

private:
    quint16 m_intervalMs;
    int m_burstCount;
    int m_burstSpacingMs;
    int m_burstRemaining = 0;
    qint64 m_burstNextMs = 0;
    qint64 m_lastIdrMs = -1;
    quint64 m_idrCount = 0;
    int m_framesSinceIdr = 0;
};

}  // namespace lsc
