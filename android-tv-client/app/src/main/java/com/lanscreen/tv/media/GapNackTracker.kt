package com.lanscreen.tv.media

/**
 * 包级空洞检测（gap-based NACK，对齐 WebRTC / minirtc 的 NackRequester 思路）。
 *
 * 现有路径只在「帧超时」后（40–100ms）才按帧发 NACK，等重传回来时该帧早已过期——
 * 1080p30 帧间隔只有 33ms，丢一个分片就等于丢一帧。
 *
 * 这里改成收到包就检查序号空洞：发现缺包后先等 [firstDelayMs]（容忍乱序），
 * 仍未到就立即按 (frameId, fragIndex) 请求重传；之后按 15/30/60/100ms 退避，最多 [maxRetries] 次。
 * 过期 TTL 动态化（P0-3 重传死线对齐）：(rttMs*2 + frameIntervalMs*3) 夹在 [30,120]ms，
 * 不再为 300ms 前的死帧重传。一个 RTT（局域网 5–20ms）内就能补齐，帧还来得及在解码顺序里。
 *
 * 为什么能算出缺失包的 frameId/fragIndex：发送端按分片顺序单调分配 packetSeq，
 * 一帧的分片在序号上连续，因此用相邻两个已收包即可反推：
 *   base = seq - fragIndex  →  缺失序号 M 的 fragIndex = M - base
 *
 * 纯逻辑、无 Android 依赖，可直接单测。
 */
class GapNackTracker(
    private val maxWindow: Int = 512,
    private val firstDelayMs: Long = 5,
    private val maxRetries: Int = 4,
    rttMs: Long = 15,
    frameIntervalMs: Long = 17,
) {
    companion object {
        /** 退避间隔（第 n 次重发前的等待，P0-3） */
        private val BACKOFF_MS = longArrayOf(15, 30, 60, 100)
        const val TTL_MIN_MS = 30L
        const val TTL_MAX_MS = 120L
    }

    @Volatile private var rttMs: Long = rttMs.coerceAtLeast(0)
    @Volatile private var frameIntervalMs: Long = frameIntervalMs.coerceAtLeast(0)

    /** 动态过期 TTL：覆盖 2*RTT + 3 帧间隔，夹在 [30,120]ms */
    fun effectiveTtlMs(): Long =
        (rttMs * 2 + frameIntervalMs * 3).coerceIn(TTL_MIN_MS, TTL_MAX_MS)

    /** 更新链路时序参数（RTT 与帧间隔，单位 ms） */
    fun updateTiming(rttMs: Long, frameIntervalMs: Long) {
        this.rttMs = rttMs.coerceAtLeast(0)
        this.frameIntervalMs = frameIntervalMs.coerceAtLeast(0)
    }

    /** 别名：对齐协议 V2 契约 §7.2 的命名 */
    fun updateNetworkTiming(rttMs: Long, frameIntervalMs: Long) = updateTiming(rttMs, frameIntervalMs)

    /** 一次 NACK 请求（同一帧的缺失分片合并成一张位图） */
    data class NackRequest(val frameId: Int, val fragCount: Int, val missingFrags: IntArray) {
        override fun equals(other: Any?): Boolean =
            other is NackRequest && frameId == other.frameId &&
                fragCount == other.fragCount && missingFrags.contentEquals(other.missingFrags)
        override fun hashCode(): Int =
            (frameId * 31 + fragCount) * 31 + missingFrags.contentHashCode()
    }

    private class Hole(
        val seq: Int, val frameId: Int, val fragIndex: Int, val fragCount: Int,
        var attempts: Int = 0, var nextDueMs: Long = 0, var expireMs: Long = 0,
    )

    private val holes = LinkedHashMap<Int, Hole>()   // seq → hole
    private var lastSeq = -1
    private var lastFrameId = -1
    private var lastFragIndex = 0
    private var lastFragCount = 0

    /** 序号跳变超过窗口（切会话/长时间断流）：调用方据此决定是否请求关键帧 */
    @Volatile var lastResync = false
        private set

    @Synchronized
    fun reset() {
        holes.clear()
        lastSeq = -1
        lastFrameId = -1
        lastFragIndex = 0
        lastFragCount = 0
        lastResync = false
    }

    /**
     * 收到一个已解密视频包。返回**立即可发**的 NACK（首轮前已等待 firstDelayMs 的除外，见 [poll]）。
     * 调用方应对每个成功解析的视频包调用（包括 RETRANSMIT 包——它们正好用来消除空洞）。
     */
    @Synchronized
    fun onPacket(seq: Int, frameId: Int, fragIndex: Int, fragCount: Int, nowMs: Long): List<NackRequest> {
        lastResync = false
        // 重传/重复包：直接消除对应空洞，不参与空洞推断
        holes.remove(seq)
        if (lastSeq < 0) {
            updateLast(seq, frameId, fragIndex, fragCount)
            return emptyList()
        }
        if (seq <= lastSeq) return emptyList()          // 旧包/乱序包，序号游标不回退

        val gap = seq - lastSeq - 1
        if (gap > 0 && gap <= maxWindow) {
            scheduleHoles(lastSeq + 1, seq, frameId, fragIndex, fragCount, nowMs)
        } else if (gap > maxWindow) {
            // 断流/切会话：清空洞，标记 resync（避免按错误的帧结构乱 NACK）
            holes.clear()
            lastResync = true
        }
        updateLast(seq, frameId, fragIndex, fragCount)
        return poll(nowMs)
    }

    /** 取出所有到期需要（重）发的 NACK */
    @Synchronized
    fun poll(nowMs: Long): List<NackRequest> {
        if (holes.isEmpty()) return emptyList()
        val due = ArrayList<Hole>()
        val it = holes.values.iterator()
        while (it.hasNext()) {
            val h = it.next()
            if (nowMs >= h.expireMs) {
                it.remove()
                continue
            }
            if (nowMs >= h.nextDueMs) due.add(h)
        }
        if (due.isEmpty()) return emptyList()

        // 同帧合并成位图
        val grouped = LinkedHashMap<Long, MutableList<Int>>()   // key = frameId<<16 | fragCount
        val counts = HashMap<Long, Int>()
        for (h in due) {
            val key = (h.frameId.toLong() shl 16) or (h.fragCount.toLong() and 0xFFFF)
            grouped.getOrPut(key) { ArrayList() }.add(h.fragIndex)
            counts[key] = h.fragCount
            h.attempts++
            if (h.attempts >= maxRetries) {
                holes.remove(h.seq)
            } else {
                val wait = BACKOFF_MS[(h.attempts - 1).coerceIn(0, BACKOFF_MS.size - 1)]
                h.nextDueMs = nowMs + wait
            }
        }
        return grouped.map { (key, frags) ->
            val frameId = (key ushr 16).toInt()
            NackRequest(frameId, counts[key] ?: 0, frags.sorted().toIntArray())
        }
    }

    /** FEC 恢复/外部补齐某 seq：直接消除对应空洞（不存在则无操作） */
    @Synchronized
    fun cancelHole(seq: Int) {
        holes.remove(seq)
    }

    /** 未消除的空洞数（诊断） */
    @Synchronized
    fun pendingHoles(): Int = holes.size

    private fun updateLast(seq: Int, frameId: Int, fragIndex: Int, fragCount: Int) {
        lastSeq = seq
        lastFrameId = frameId
        lastFragIndex = fragIndex
        lastFragCount = fragCount
    }

    private fun scheduleHoles(
        fromSeq: Int, curSeq: Int, curFrameId: Int, curFragIndex: Int, curFragCount: Int, nowMs: Long,
    ) {
        val toSeq = curSeq - 1
        val expireAt = nowMs + effectiveTtlMs()
        // 前驱帧信息：baseLast = 上一包所在帧的第 0 片序号
        val baseLast = lastSeq - lastFragIndex
        // 当前帧信息：baseCur = 当前包所在帧的第 0 片序号
        val baseCur = curSeq - curFragIndex
        for (m in fromSeq..toSeq) {
            if (holes.containsKey(m)) continue
            // 先按“前驱帧”解释（序号落在上一帧的范围内），再按“当前帧”解释；
            // 必须用 fragCount 卡住范围，否则跨帧空洞会被错误地算到上一帧的越界分片上。
            val fragLast = m - baseLast
            val fragCur = m - baseCur
            val hole = when {
                fragLast in 0 until lastFragCount ->
                    Hole(m, lastFrameId, fragLast, lastFragCount, expireMs = expireAt)
                fragCur in 0 until curFragCount ->
                    Hole(m, curFrameId, fragCur, curFragCount, expireMs = expireAt)
                else -> null
            } ?: continue
            hole.nextDueMs = nowMs + firstDelayMs
            holes[hole.seq] = hole
        }
        // 空洞表上限：超了丢最老的（极端丢包下防膨胀）
        while (holes.size > maxWindow) {
            val oldest = holes.keys.firstOrNull() ?: break
            holes.remove(oldest)
        }
    }
}
