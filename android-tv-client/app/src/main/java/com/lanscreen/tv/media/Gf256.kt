package com.lanscreen.tv.media

/**
 * GF(256) 运算与 RS(255, k) Cauchy 矩阵恢复/编码（协议 V2 §5）。
 * 本原多项式 0x11D，生成元 α=2；系统码前 k 行为单位阵，parity p 行系数
 * c(p, j) = gfInv(p xor (128 + j))。k ∈ [1,127]，m ∈ [0,100]。
 * 纯 Kotlin、无 Android 依赖，可 JVM 单测。
 */
object Gf256 {
    private const val PRIMITIVE_POLY = 0x11D
    private val EXP = IntArray(512)
    private val LOG = IntArray(256)

    init {
        var x = 1
        for (i in 0 until 255) {
            EXP[i] = x
            LOG[x] = i
            x = x shl 1
            if (x and 0x100 != 0) x = x xor PRIMITIVE_POLY
        }
        for (i in 255 until 512) EXP[i] = EXP[i - 255]
    }

    fun gfMul(a: Int, b: Int): Int {
        val aa = a and 0xFF
        val bb = b and 0xFF
        if (aa == 0 || bb == 0) return 0
        return EXP[LOG[aa] + LOG[bb]]
    }

    /** 乘法逆元；a == 0 时返回 0（与 shared-protocol 契约一致）。 */
    fun gfInv(a: Int): Int {
        val aa = a and 0xFF
        if (aa == 0) return 0
        return EXP[255 - LOG[aa]]
    }

    fun gfPow(a: Int, e: Int): Int {
        val aa = a and 0xFF
        if (aa == 0) return if (e == 0) 1 else 0
        var ee = e % 255
        if (ee < 0) ee += 255
        return EXP[(LOG[aa] * ee) % 255]
    }

    /** Cauchy parity 系数：c(p, j) = 1 / (p xor (128 + j))，p ∈ [0,m)，j ∈ [0,k)。 */
    fun cauchyCoeff(p: Int, j: Int): Int = gfInv((p and 0xFF) xor ((128 + j) and 0xFF))

    /** V2 FEC 前缀中 k 的上限（128+j 需落在 [128,254]，与 p ∈ [0,100] 不重叠）。 */
    const val MAX_K = 127
    const val MAX_M = 100
    const val PREFIX_SIZE = 12

    /**
     * 编码：dataShards 恰好 k 个，每个右侧补零到 shardLen；返回 m 个长度 shardLen 的 parity。
     * 参数非法返回 null。
     */
    fun fecEncode(dataShards: List<ByteArray>, shardLen: Int, m: Int): List<ByteArray>? {
        val k = dataShards.size
        if (k !in 1..MAX_K || m !in 0..MAX_M || shardLen !in 1..1160) return null
        val padded = Array(k) { idx ->
            val src = dataShards[idx]
            val out = ByteArray(shardLen)
            System.arraycopy(src, 0, out, 0, minOf(src.size, shardLen))
            out
        }
        val out = ArrayList<ByteArray>(m)
        for (p in 0 until m) {
            val parity = ByteArray(shardLen)
            for (j in 0 until k) {
                val c = cauchyCoeff(p, j)
                if (c == 0) continue
                val d = padded[j]
                for (t in 0 until shardLen) {
                    parity[t] = (parity[t].toInt() xor gfMul(c, d[t].toInt() and 0xFF)).toByte()
                }
            }
            out.add(parity)
        }
        return out
    }

    /**
     * 恢复：rowIndices[r] 为第 r 个已收分片的行号（数据片 0..k-1；parity 片 k+p，p∈[0,m)），
     * shards[r] 必须长 shardLen。至少需要 k 个互不相同的合法行号（取前 k 个），否则返回 null。
     * 返回恰好 k 个长度 shardLen 的数据分片（未截断）。
     */
    fun fecRecover(rowIndices: IntArray, shards: List<ByteArray>, k: Int, shardLen: Int): List<ByteArray>? {
        if (k !in 1..MAX_K || shardLen < 1) return null
        if (rowIndices.size != shards.size || shards.size < k) return null
        // 选前 k 个互不相同的合法行号
        val rows = ArrayList<Int>(k)
        val rowShards = ArrayList<ByteArray>(k)
        val seen = HashSet<Int>()
        for (i in rowIndices.indices) {
            val r = rowIndices[i]
            val valid = (r in 0 until k) || (r >= k && r < k + MAX_M)
            if (!valid || !seen.add(r)) continue
            if (shards[i].size != shardLen) return null
            rows.add(r)
            rowShards.add(shards[i])
            if (rows.size == k) break
        }
        if (rows.size < k) return null

        // M[r][c] = G 的第 rows[r] 行、第 c 列
        val aug = Array(k) { r ->
            IntArray(2 * k) { c ->
                when {
                    c >= k -> if (c - k == r) 1 else 0
                    else -> {
                        val row = rows[r]
                        if (row < k) {
                            if (c == row) 1 else 0
                        } else {
                            cauchyCoeff(row - k, c)
                        }
                    }
                }
            }
        }
        // Gauss-Jordan 求逆（右半部分为 M^{-1}）
        for (col in 0 until k) {
            var pivot = -1
            for (r in col until k) {
                if (aug[r][col] != 0) { pivot = r; break }
            }
            if (pivot < 0) return null
            if (pivot != col) {
                val tmp = aug[pivot]; aug[pivot] = aug[col]; aug[col] = tmp
            }
            val invP = gfInv(aug[col][col])
            if (invP == 0) return null
            for (c in 0 until 2 * k) aug[col][c] = gfMul(aug[col][c], invP)
            for (r in 0 until k) {
                if (r == col) continue
                val factor = aug[r][col]
                if (factor == 0) continue
                for (c in 0 until 2 * k) {
                    aug[r][c] = aug[r][c] xor gfMul(factor, aug[col][c])
                }
            }
        }
        // D_j = XOR_r Minv[j][r] * R_r
        val out = ArrayList<ByteArray>(k)
        for (j in 0 until k) {
            val data = ByteArray(shardLen)
            for (r in 0 until k) {
                val coeff = aug[j][k + r]
                if (coeff == 0) continue
                val src = rowShards[r]
                for (t in 0 until shardLen) {
                    data[t] = (data[t].toInt() xor gfMul(coeff, src[t].toInt() and 0xFF)).toByte()
                }
            }
            out.add(data)
        }
        return out
    }
}
