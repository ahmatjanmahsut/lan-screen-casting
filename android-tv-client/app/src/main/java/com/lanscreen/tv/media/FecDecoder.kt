package com.lanscreen.tv.media

/**
 * 接收端 RS(255,k) FEC 恢复器（协议 V2 §5）：
 * - 数据分片（正常解密路径）通过 [offerData] 缓存；parity 包（flags bit7）通过 [offerParity] 注入；
 * - 组由 parity 包的 12B 前缀确定（k/m/baseFrag/totalFragCount/shardLen/lastShardLen）；
 * - 当组内已收不同行分片数 >= k 且仍有缺失数据分片时，用 Cauchy 矩阵求逆恢复全部 k 个数据分片，
 *   仅对原本缺失的分片回调 [Listener.onRecoveredFragment]（截断到真实长度），并标记已交付；
 * - 组过期：frameId < highestFrameId - 64 或创建超过 500ms；组表上限 64（淘汰最老）。
 *
 * 线程安全：内部 lock 保护全部状态；listener 回调在释放锁之后执行（避免嵌套持锁回调）。
 * 纯 Kotlin、无 Android 依赖，可直接 JVM 单测。
 */
class FecDecoder(private val listener: Listener? = null) {

    interface Listener {
        /**
         * 恢复出一个原本缺失的数据分片。
         * @param data 截断到真实长度的分片字节（组内最后一行截到 lastShardLen，其余 shardLen）
         * @param marker 该分片是否为整帧最后一个分片（fragIndex == totalFragCount - 1）
         * @param baseSeq 该帧首分片 packetSeq（= packetSeq - fragIndex），用于反推 seq 消洞
         */
        fun onRecoveredFragment(
            frameId: Int, fragIndex: Int, fragCount: Int, data: ByteArray,
            keyframe: Boolean, marker: Boolean, sendTsUs: Long, baseSeq: Int,
        )
    }

    companion object {
        const val MAX_GROUPS = 64
        const val GROUP_MAX_AGE_MS = 500L
        const val FRAME_WINDOW = 64
        private const val MAX_PENDING_FRAMES = 8
        private const val MAX_PENDING_FRAGS_PER_FRAME = 4096
        private const val PENDING_MAX_AGE_MS = 500L
    }

    private class PendingFrag(
        val payload: ByteArray, val keyframe: Boolean, val sendTsUs: Long,
        val baseSeq: Int, val fragCount: Int, val createdMs: Long,
    )

    private class Group(
        val frameId: Int, val baseFrag: Int,
        val k: Int, val m: Int, val totalFragCount: Int,
        val shardLen: Int, val lastShardLen: Int,
        val createdMs: Long,
    ) {
        // row -> padded shard（数据行 0..k-1；parity 行 k+p）
        val shards = HashMap<Int, ByteArray>()
        // 已交付（收到或已恢复）的数据行
        val dataRowsPresent = HashSet<Int>()
        var complete = false
        var hasMeta = false
        var keyframe = false
        var sendTsUs = 0L
        var baseSeq = 0
    }

    private class Recovered(
        val frameId: Int, val fragIndex: Int, val fragCount: Int, val data: ByteArray,
        val keyframe: Boolean, val marker: Boolean, val sendTsUs: Long, val baseSeq: Int,
    )

    private val lock = Any()
    // (frameId << 16) | baseFrag -> Group
    private val groups = LinkedHashMap<Long, Group>()
    // frameId -> fragIndex -> 尚未归属任何组的原始数据分片
    private val pending = LinkedHashMap<Int, LinkedHashMap<Int, PendingFrag>>()
    private var highestFrameId = -1

    /** 接收一个已解密的视频数据分片（非 FEC 包）。baseSeq = packetSeq - fragIndex（该帧首包 seq）。 */
    fun offerData(
        frameId: Int, fragIndex: Int, fragCount: Int, payload: ByteArray,
        keyframe: Boolean, sendTsUs: Long, baseSeq: Int = 0,
        nowMs: Long = System.currentTimeMillis(),
    ) {
        val events = synchronized(lock) {
            val out = ArrayList<Recovered>(4)
            offerDataLocked(frameId, fragIndex, fragCount, payload, keyframe, sendTsUs, baseSeq, nowMs, out)
            out
        }
        dispatch(events)
    }

    /** 接收一个 FEC parity 包（明文 payload = 12B 前缀 + shardLen 字节 parity）。 */
    fun offerParity(
        frameId: Int, parityIndex: Int, payload: ByteArray,
        packetSeq: Int = 0, nowMs: Long = System.currentTimeMillis(),
        keyframe: Boolean = false, sendTsUs: Long = 0L,
    ) {
        val parsed = FecWire.decodeParityPayload(payload) ?: return
        val (prefix, parity) = parsed
        if (parityIndex < 0 || parityIndex >= prefix.m) return
        val events = synchronized(lock) {
            val out = ArrayList<Recovered>(4)
            offerParityLocked(
                frameId, parityIndex, prefix, parity, packetSeq, nowMs, keyframe, sendTsUs, out,
            )
            out
        }
        dispatch(events)
    }

    /** 清空所有组与暂存（会话切换/重置）。 */
    fun reset() {
        synchronized(lock) {
            groups.clear()
            pending.clear()
            highestFrameId = -1
        }
    }

    /** 当前组数量（诊断/测试）。 */
    fun groupCount(): Int = synchronized(lock) { groups.size }

    fun pendingFragCount(): Int = synchronized(lock) { pending.values.sumOf { it.size } }

    // ---- 内部实现（均在 lock 内调用） ----

    private fun dispatch(events: List<Recovered>) {
        val l = listener ?: return
        for (e in events) {
            l.onRecoveredFragment(
                e.frameId, e.fragIndex, e.fragCount, e.data, e.keyframe, e.marker, e.sendTsUs, e.baseSeq,
            )
        }
    }

    private fun offerDataLocked(
        frameId: Int, fragIndex: Int, fragCount: Int, payload: ByteArray,
        keyframe: Boolean, sendTsUs: Long, baseSeq: Int, nowMs: Long,
        out: MutableList<Recovered>,
    ) {
        // 注：真实包已由 MediaCodec.parse 校验 fragIndex < fragCount；此处不重复该约束，
        // 以兼容 V2 向量 fec_cases 的合成参数（baseFrag > totalFragCount）。
        if (fragCount < 1 || fragIndex < 0) return
        if (highestFrameId >= 0 && frameId < highestFrameId - FRAME_WINDOW) {
            // 新 epoch（编码器/进程重建后 frameId 从头开始）：关键帧触发整体重置
            if (keyframe) {
                groups.clear()
                pending.clear()
                highestFrameId = frameId
            } else {
                return
            }
        }
        if (frameId > highestFrameId) highestFrameId = frameId
        cleanup(nowMs)

        // 1) 已存在匹配的组（parity 先到）：直接入组
        val g = findGroupFor(frameId, fragIndex)
        if (g != null) {
            addDataToGroup(g, fragIndex, payload, keyframe, sendTsUs, baseSeq)
            tryRecover(g, out)
            return
        }
        // 2) parity 后到（正常顺序）：暂存等待 parity 建立组
        var frameMap = pending[frameId]
        if (frameMap == null) {
            if (pending.size >= MAX_PENDING_FRAMES) {
                val oldest = pending.keys.firstOrNull() ?: -1
                pending.remove(oldest)
            }
            frameMap = LinkedHashMap()
            pending[frameId] = frameMap
        }
        if (frameMap.size < MAX_PENDING_FRAGS_PER_FRAME) {
            frameMap[fragIndex] = PendingFrag(payload, keyframe, sendTsUs, baseSeq, fragCount, nowMs)
        }
    }

    private fun offerParityLocked(
        frameId: Int, parityIndex: Int, prefix: FecWire.Prefix, parity: ByteArray,
        packetSeq: Int, nowMs: Long, keyframe: Boolean, sendTsUs: Long,
        out: MutableList<Recovered>,
    ) {
        if (prefix.totalFragCount < 1) return
        if (highestFrameId >= 0 && frameId < highestFrameId - FRAME_WINDOW) {
            // 新 epoch parity 先到：与 offerData 一致清理旧 epoch 状态
            groups.clear()
            pending.clear()
            highestFrameId = frameId
        }
        if (frameId > highestFrameId) highestFrameId = frameId
        cleanup(nowMs)

        val key = groupKey(frameId, prefix.baseFrag)
        var g = groups[key]
        if (g == null) {
            if (groups.size >= MAX_GROUPS) {
                val oldestKey = groups.keys.firstOrNull() ?: 0L
                groups.remove(oldestKey)
            }
            g = Group(
                frameId = frameId, baseFrag = prefix.baseFrag,
                k = prefix.k, m = prefix.m,
                totalFragCount = prefix.totalFragCount,
                shardLen = prefix.shardLen, lastShardLen = prefix.lastShardLen,
                createdMs = nowMs,
            )
            g.baseSeq = packetSeq - prefix.baseFrag
            g.hasMeta = false
            g.keyframe = keyframe
            g.sendTsUs = sendTsUs
            groups[key] = g
            // 吸收此前到达、属于本组范围的数据分片
            val frameMap = pending[frameId]
            if (frameMap != null) {
                val consumed = ArrayList<Int>()
                for ((fragIdx, pf) in frameMap) {
                    if (fragIdx in prefix.baseFrag until (prefix.baseFrag + prefix.k)) {
                        addDataToGroup(g, fragIdx, pf.payload, pf.keyframe, pf.sendTsUs, pf.baseSeq)
                        consumed.add(fragIdx)
                    }
                }
                for (i in consumed) frameMap.remove(i)
                if (frameMap.isEmpty()) pending.remove(frameId)
            }
        } else {
            // 同组重复 parity 包：前缀参数不一致则忽略
            if (g.k != prefix.k || g.m != prefix.m || g.shardLen != prefix.shardLen ||
                g.totalFragCount != prefix.totalFragCount || g.lastShardLen != prefix.lastShardLen) {
                return
            }
        }
        val row = g.k + parityIndex
        if (g.shards.containsKey(row)) return
        g.shards[row] = parity.copyOf(g.shardLen)
        tryRecover(g, out)
    }

    private fun groupKey(frameId: Int, baseFrag: Int): Long =
        (frameId.toLong() shl 16) or (baseFrag.toLong() and 0xFFFFL)

    private fun findGroupFor(frameId: Int, fragIndex: Int): Group? {
        for (g in groups.values) {
            if (g.frameId == frameId && fragIndex >= g.baseFrag && fragIndex < g.baseFrag + g.k) return g
        }
        return null
    }

    private fun addDataToGroup(
        g: Group, fragIndex: Int, payload: ByteArray,
        keyframe: Boolean, sendTsUs: Long, baseSeq: Int,
    ) {
        val row = fragIndex - g.baseFrag
        if (row < 0 || row >= g.k) return
        if (g.dataRowsPresent.contains(row)) return
        val padded = ByteArray(g.shardLen)
        System.arraycopy(payload, 0, padded, 0, minOf(payload.size, g.shardLen))
        g.shards[row] = padded
        g.dataRowsPresent.add(row)
        if (!g.hasMeta) {
            g.hasMeta = true
            g.keyframe = keyframe
            g.sendTsUs = sendTsUs
        }
        if (baseSeq != 0 && g.baseSeq == 0) g.baseSeq = baseSeq
    }

    private fun tryRecover(g: Group, out: MutableList<Recovered>) {
        if (g.complete) return
        val missingData = ArrayList<Int>()
        for (row in 0 until g.k) if (!g.dataRowsPresent.contains(row)) missingData.add(row)
        if (missingData.isEmpty()) {
            g.complete = true
            return
        }
        if (g.shards.size < g.k) return
        val rows = g.shards.keys.toIntArray()
        val shards = rows.map { g.shards.getValue(it) }
        val recovered = Gf256.fecRecover(rows, shards, g.k, g.shardLen) ?: return

        for (row in missingData) {
            val realLen = fecShardRealLen(row, g.k, g.shardLen, g.lastShardLen)
            val data = recovered[row].copyOfRange(0, realLen.coerceIn(0, g.shardLen))
            // 标记已交付并回填 padded，避免重复恢复/重复回调
            g.shards[row] = recovered[row].copyOf(g.shardLen)
            g.dataRowsPresent.add(row)
            val fragIndex = g.baseFrag + row
            out.add(
                Recovered(
                    frameId = g.frameId,
                    fragIndex = fragIndex,
                    fragCount = g.totalFragCount,
                    data = data,
                    keyframe = g.keyframe,
                    marker = fragIndex == g.totalFragCount - 1,
                    sendTsUs = g.sendTsUs,
                    baseSeq = g.baseSeq,
                )
            )
        }
        if (g.dataRowsPresent.size == g.k) g.complete = true
    }

    private fun cleanup(nowMs: Long) {
        // 组过期：frameId 落后超过 64 帧或创建超过 500ms
        val it = groups.entries.iterator()
        while (it.hasNext()) {
            val g = it.next().value
            val staleFrame = highestFrameId >= 0 && g.frameId < highestFrameId - FRAME_WINDOW
            val staleAge = nowMs - g.createdMs > GROUP_MAX_AGE_MS
            if (staleFrame || staleAge) it.remove()
        }
        while (groups.size > MAX_GROUPS) {
            val oldestKey = groups.keys.firstOrNull() ?: break
            groups.remove(oldestKey)
        }
        // 暂存过期
        val pit = pending.entries.iterator()
        while (pit.hasNext()) {
            val (frameId, map) = pit.next()
            val staleFrame = highestFrameId >= 0 && frameId < highestFrameId - FRAME_WINDOW
            val oldest = map.values.minOfOrNull { it.createdMs } ?: nowMs
            if (staleFrame || nowMs - oldest > PENDING_MAX_AGE_MS) pit.remove()
        }
        while (pending.size > MAX_PENDING_FRAMES) {
            val oldest = pending.keys.firstOrNull() ?: break
            pending.remove(oldest)
        }
    }
}
