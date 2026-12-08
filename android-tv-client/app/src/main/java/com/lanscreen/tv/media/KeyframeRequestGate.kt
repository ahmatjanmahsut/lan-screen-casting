package com.lanscreen.tv.media

/**
 * 关键帧缺片请求节流（黑屏根治）：
 * 同一 frameId 最多 maxAttempts 次请求，两次间隔 ≥ retryIntervalMs，避免缺片风暴刷爆反馈通道；
 * 记录超过 ttlMs 未再触碰即可被 sweepExpired 清理（组帧窗口只有 64 帧 ≈ 1s，超时帧早已不在窗口内）。
 *
 * 纯 JVM 状态机（无 android 依赖），由 StreamReceiver 持有：关键帧缺片超时 → acquire 放行 →
 * 调用方立即发请求并在 retryIntervalMs 后用 acquire 做第二次（受同一配额约束）。
 */
class KeyframeRequestGate(
    private val maxAttempts: Int,
    private val retryIntervalMs: Long,
    private val ttlMs: Long,
) {
    private class Entry(var attempts: Int, var lastMs: Long)

    private val entries = HashMap<Int, Entry>()

    /**
     * 尝试为 frameId 获取一次关键帧请求配额。
     * @return 请求序号（1..maxAttempts）；0 = 配额已用尽或距上次请求间隔不足，调用方不得发请求
     */
    @Synchronized
    fun acquire(frameId: Int, nowMs: Long): Int {
        val e = entries[frameId]
        if (e == null) {
            entries[frameId] = Entry(1, nowMs)
            return 1
        }
        if (nowMs - e.lastMs > ttlMs) {
            // 距上次请求已超过 TTL（该帧早已离开组帧窗口）：视为新事件重新计数
            e.attempts = 1
            e.lastMs = nowMs
            return 1
        }
        if (e.attempts >= maxAttempts) return 0
        if (nowMs - e.lastMs < retryIntervalMs) return 0
        e.attempts++
        e.lastMs = nowMs
        return e.attempts
    }

    /** 清理超过 TTL 的记录（由周期统计线程调用即可，避免长会话无限增长） */
    @Synchronized
    fun sweepExpired(nowMs: Long) {
        entries.values.removeAll { nowMs - it.lastMs > ttlMs }
    }

    /** 新会话 epoch（applySession/clearSession/stop）：清空所有记录 */
    @Synchronized
    fun reset() {
        entries.clear()
    }
}
