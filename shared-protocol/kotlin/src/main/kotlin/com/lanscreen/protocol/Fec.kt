// LanScreen 协议库 — RS(255,k) FEC（GF(256)，Cauchy 矩阵，纯 Kotlin 实现）
// 算法与 C++ lsc::protocol (fec.h/fec.cpp) 完全一致，见 spec/protocol.md §5。
package com.lanscreen.protocol

/** GF(256) 基础运算：本原多项式 0x11D，生成元 2。 */
object Gf256 {
    private val exp = IntArray(512)
    private val log = IntArray(256)

    init {
        var x = 1
        for (i in 0 until 255) {
            exp[i] = x
            log[x] = i
            x = x shl 1
            if (x and 0x100 != 0) x = x xor 0x11D
        }
        for (i in 255 until 512) exp[i] = exp[i - 255]
    }

    fun mul(a: Int, b: Int): Int {
        val ua = a and 0xFF
        val ub = b and 0xFF
        if (ua == 0 || ub == 0) return 0
        return exp[log[ua] + log[ub]]
    }

    fun inv(a: Int): Int {
        val ua = a and 0xFF
        if (ua == 0) return 0
        return exp[255 - log[ua]]
    }

    fun pow(a: Int, e: Int): Int {
        val ua = a and 0xFF
        if (e <= 0) return 1
        if (ua == 0) return 0
        val exponent = e.toLong()
        return exp[((log[ua].toLong() * exponent) % 255L).toInt()]
    }
}

object Fec {
    const val PARITY_PREFIX_SIZE = 12
    const val FORMAT_VERSION = 1
    const val MAX_K = 127
    const val MAX_M = 100
    const val GROUP_MAX_DATA = 64

    data class GroupParams(
        val k: Int,
        val m: Int,
        val baseFrag: Int = 0,
        val totalFragCount: Int = 0,
        val shardLen: Int = 0,
        val lastShardLen: Int = 0,
    )

    /** Cauchy parity 行系数：c(p, j) = gfInv(p ^ (128 + j))。 */
    fun cauchyCoeff(p: Int, j: Int): Int {
        if (p !in 0 until MAX_M || j !in 0 until MAX_K) return 0
        return Gf256.inv(p xor (128 + j))
    }

    /** 编码：返回 m 个长度为 shardLen 的 parity 分片；短分片右补零。 */
    fun encode(dataShards: List<ByteArray>, shardLen: Int, m: Int): List<ByteArray> {
        val k = dataShards.size
        if (k !in 1..MAX_K) fail(Status.OUT_OF_RANGE)
        if (m !in 0..MAX_M) fail(Status.OUT_OF_RANGE)
        if (shardLen <= 0) fail(Status.OUT_OF_RANGE)

        val padded = List(k) { j ->
            val src = dataShards[j]
            ByteArray(shardLen).also { dst ->
                val copyLen = minOf(src.size, shardLen)
                System.arraycopy(src, 0, dst, 0, copyLen)
            }
        }

        val parity = ArrayList<ByteArray>(m)
        for (p in 0 until m) {
            val out = ByteArray(shardLen)
            for (j in 0 until k) {
                val coeff = cauchyCoeff(p, j)
                if (coeff == 0) continue
                val src = padded[j]
                for (t in 0 until shardLen) {
                    out[t] = (out[t].toInt() xor Gf256.mul(coeff, src[t].toInt() and 0xFF)).toByte()
                }
            }
            parity.add(out)
        }
        return parity
    }

    /** 构造 12B FEC 前缀；参数越界返回空数组。 */
    fun encodePrefix(params: GroupParams): ByteArray {
        if (params.k !in 1..MAX_K) return ByteArray(0)
        if (params.m !in 0..MAX_M) return ByteArray(0)
        if (params.shardLen <= 0) return ByteArray(0)
        if (params.lastShardLen !in 0..params.shardLen) return ByteArray(0)
        val w = ByteWriter()
        w.u8(FORMAT_VERSION)
        w.u8(params.k)
        w.u8(params.m)
        w.u8(0)
        w.u16(params.baseFrag)
        w.u16(params.totalFragCount)
        w.u16(params.shardLen)
        w.u16(params.lastShardLen)
        return w.toByteArray()
    }

    /** 解析 12B FEC 前缀；失败抛 ProtocolException。 */
    fun decodePrefix(data: ByteArray): GroupParams {
        if (data.size < PARITY_PREFIX_SIZE) fail(Status.TRUNCATED)
        val r = ByteReader(data)
        val version = r.u8()
        if (version != FORMAT_VERSION) fail(Status.BAD_VERSION)
        val k = r.u8()
        val m = r.u8()
        r.u8() // reserved
        val baseFrag = r.u16()
        val totalFragCount = r.u16()
        val shardLen = r.u16()
        val lastShardLen = r.u16()
        if (k !in 1..MAX_K) fail(Status.OUT_OF_RANGE)
        if (m !in 0..MAX_M) fail(Status.OUT_OF_RANGE)
        if (shardLen <= 0) fail(Status.OUT_OF_RANGE)
        if (lastShardLen > shardLen) fail(Status.OUT_OF_RANGE)
        return GroupParams(k, m, baseFrag, totalFragCount, shardLen, lastShardLen)
    }

    /**
     * 恢复：rowIndices[r] 为第 r 个已收分片的行号（数据片 0..k-1；parity 片 k+p）。
     * 至少需要 k 个互不相同的合法行号，否则抛 OUT_OF_RANGE。
     * 返回恰好 k 个长度为 shardLen 的字节数组（未截断）。
     */
    fun recover(rowIndices: List<Int>, shards: List<ByteArray>, k: Int, shardLen: Int): List<ByteArray> {
        if (k !in 1..MAX_K) fail(Status.OUT_OF_RANGE)
        if (shardLen <= 0) fail(Status.OUT_OF_RANGE)
        if (rowIndices.size != shards.size) fail(Status.OUT_OF_RANGE)
        if (shards.size < k) fail(Status.OUT_OF_RANGE)

        val rows = ArrayList<Int>(k)
        val sources = ArrayList<Int>(k)
        for (i in rowIndices.indices) {
            if (rows.size >= k) break
            val row = rowIndices[i]
            if (row < 0 || row >= k + MAX_M) fail(Status.OUT_OF_RANGE)
            if (rows.contains(row)) continue
            rows.add(row)
            sources.add(i)
        }
        if (rows.size < k) fail(Status.OUT_OF_RANGE)

        val w = 2 * k
        val aug = Array(k) { IntArray(w) }
        for (r in 0 until k) {
            val row = rows[r]
            if (row < k) {
                aug[r][row] = 1
            } else {
                val p = row - k
                for (j in 0 until k) aug[r][j] = cauchyCoeff(p, j)
            }
            aug[r][k + r] = 1
        }

        // Gauss-Jordan 求逆
        for (col in 0 until k) {
            var pivot = -1
            for (r in col until k) {
                if (aug[r][col] != 0) {
                    pivot = r
                    break
                }
            }
            if (pivot < 0) fail(Status.OUT_OF_RANGE)
            if (pivot != col) {
                val tmp = aug[pivot]
                aug[pivot] = aug[col]
                aug[col] = tmp
            }
            val invPivot = Gf256.inv(aug[col][col])
            if (invPivot == 0) fail(Status.OUT_OF_RANGE)
            for (c in 0 until w) aug[col][c] = Gf256.mul(aug[col][c], invPivot)
            for (r in 0 until k) {
                if (r == col) continue
                val factor = aug[r][col]
                if (factor == 0) continue
                for (c in 0 until w) {
                    aug[r][c] = aug[r][c] xor Gf256.mul(factor, aug[col][c])
                }
            }
        }

        val received = List(k) { r ->
            val src = shards[sources[r]]
            ByteArray(shardLen).also { dst ->
                val copyLen = minOf(src.size, shardLen)
                System.arraycopy(src, 0, dst, 0, copyLen)
            }
        }

        val data = ArrayList<ByteArray>(k)
        for (j in 0 until k) {
            val out = ByteArray(shardLen)
            for (r in 0 until k) {
                val coeff = aug[j][k + r]
                if (coeff == 0) continue
                val src = received[r]
                for (t in 0 until shardLen) {
                    out[t] = (out[t].toInt() xor Gf256.mul(coeff, src[t].toInt() and 0xFF)).toByte()
                }
            }
            data.add(out)
        }
        return data
    }

    fun parityPercentForLoss(lossPermille: Long, isKeyframe: Boolean): Int {
        var percent = when {
            lossPermille <= 10 -> 5
            lossPermille <= 30 -> 10
            lossPermille <= 80 -> 15
            lossPermille <= 150 -> 20
            else -> 25
        }
        if (isKeyframe) percent = maxOf(percent, 15)
        return minOf(percent, 30)
    }
}
