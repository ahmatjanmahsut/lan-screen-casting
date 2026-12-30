// RS(255,k) FEC / GF(256) 测试（V2 向量 + 随机丢片属性）
package com.lanscreen.protocol

import kotlin.random.Random
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertTrue

class FecTest {
    private fun intList(value: Any?): List<Int> = value.asList().map { it.asLong().toInt() }

    private fun hexList(value: Any?): List<ByteArray> = value.asList().map { it.hexBytes() }

    @Test
    fun gfVectorsAndFieldAxioms() {
        val doc = Vectors.load("v2/fec_cases.json")
        val cases = doc.arr("gf_cases")
        assertTrue(cases.size >= 8)
        for (item in cases) {
            val c = item.asMap()
            val a = c.num("a").toInt()
            val b = c.num("b").toInt()
            assertEquals(c.num("mul").toInt(), Gf256.mul(a, b), "mul($a,$b)")
            assertEquals(c.num("inv_a").toInt(), Gf256.inv(a), "inv($a)")
            assertEquals(c.num("pow_a_7").toInt(), Gf256.pow(a, 7), "pow($a,7)")
        }
        assertEquals(0, Gf256.inv(0))
        assertEquals(0, Gf256.mul(0, 123))
        assertEquals(1, Gf256.pow(0, 0))
        assertEquals(1, Gf256.pow(5, 0))
        for (a in 0 until 256) {
            assertEquals(a, Gf256.mul(a, 1))
            if (a != 0) {
                assertEquals(1, Gf256.mul(a, Gf256.inv(a)), "a=$a")
                assertEquals(a, Gf256.inv(Gf256.inv(a)), "a=$a")
            }
            for (b in 0 until 256) {
                assertEquals(Gf256.mul(a, b), Gf256.mul(b, a))
            }
        }
    }

    @Test
    fun cauchyCoeffsVector() {
        val doc = Vectors.load("v2/fec_cases.json")
        val coeffs = doc.obj("cauchy_coeffs")
        val k = coeffs.num("k").toInt()
        val rows = coeffs.arr("rows")
        assertEquals(2, rows.size)
        for (p in rows.indices) {
            val row = intList(rows[p])
            assertEquals(k, row.size)
            for (j in 0 until k) {
                assertEquals(row[j], Fec.cauchyCoeff(p, j))
            }
        }
        assertEquals(0, Fec.cauchyCoeff(-1, 0))
        assertEquals(0, Fec.cauchyCoeff(0, -1))
        assertEquals(0, Fec.cauchyCoeff(Fec.MAX_M, 0))
        assertEquals(0, Fec.cauchyCoeff(0, Fec.MAX_K))
    }

    @Test
    fun encodeVectorAndPrefix() {
        val doc = Vectors.load("v2/fec_cases.json")
        val cases = doc.arr("encode_cases")
        assertTrue(cases.isNotEmpty())
        for (item in cases) {
            val c = item.asMap()
            val name = c.text("name")
            val k = c.num("k").toInt()
            val m = c.num("m").toInt()
            val params = Fec.GroupParams(
                k = k,
                m = m,
                baseFrag = c.num("baseFrag").toInt(),
                totalFragCount = c.num("totalFragCount").toInt(),
                shardLen = c.num("shardLen").toInt(),
                lastShardLen = c.num("lastShardLen").toInt(),
            )
            val data = hexList(c["data_hex"])
            assertEquals(k, data.size)
            val parity = Fec.encode(data, params.shardLen, m)
            assertEquals(m, parity.size)
            val expectedParity = hexList(c["parity_hex"])
            for (p in 0 until m) {
                assertBytesEquals(expectedParity[p], parity[p], "$name parity $p")
            }
            val prefix = Fec.encodePrefix(params)
            assertEquals(Fec.PARITY_PREFIX_SIZE, prefix.size)
            val expectedPayloads = hexList(c["packet_payload_hex"])
            for (p in 0 until m) {
                val payload = concat(prefix, parity[p])
                assertBytesEquals(expectedPayloads[p], payload, "$name payload $p")
                val decoded = Fec.decodePrefix(payload)
                assertEquals(params, decoded)
            }
        }
    }

    @Test
    fun recoverVectors() {
        val doc = Vectors.load("v2/fec_cases.json")
        val encodeCase = doc.arr("encode_cases").first().asMap()
        val k = encodeCase.num("k").toInt()
        val shardLen = encodeCase.num("shardLen").toInt()
        val lastShardLen = encodeCase.num("lastShardLen").toInt()
        val cases = doc.arr("recover_cases")
        assertTrue(cases.size >= 5)
        for (item in cases) {
            val c = item.asMap()
            val name = c.text("name")
            val rows = intList(c["row_indices"])
            val shards = hexList(c["shard_hex_list"])
            val expected = hexList(c["expected_data_hex"])
            val recovered = Fec.recover(rows, shards, k, shardLen)
            assertEquals(k, recovered.size)
            for (j in 0 until k) {
                val len = if (j == k - 1) lastShardLen else shardLen
                assertBytesEquals(
                    expected[j],
                    recovered[j].copyOfRange(0, len),
                    "$name shard $j",
                )
            }
        }
    }

    @Test
    fun prefixAndEncodeValidation() {
        val good = Fec.GroupParams(k = 4, m = 2, baseFrag = 1, totalFragCount = 5, shardLen = 16, lastShardLen = 8)
        val prefix = Fec.encodePrefix(good)
        assertEquals(Fec.PARITY_PREFIX_SIZE, prefix.size)

        val badVersion = prefix.copyOf().also { it[0] = 2 }
        assertThrowsStatus(Status.BAD_VERSION) { Fec.decodePrefix(badVersion) }
        assertThrowsStatus(Status.TRUNCATED) { Fec.decodePrefix(prefix.copyOf(11)) }
        assertThrowsStatus(Status.OUT_OF_RANGE) { Fec.decodePrefix(prefix.copyOf().also { it[1] = 0 }) }
        assertThrowsStatus(Status.OUT_OF_RANGE) { Fec.decodePrefix(prefix.copyOf().also { it[2] = 101 }) }

        assertTrue(Fec.encodePrefix(good.copy(k = 0)).isEmpty())
        assertTrue(Fec.encodePrefix(good.copy(k = 128)).isEmpty())
        assertTrue(Fec.encodePrefix(good.copy(m = 101)).isEmpty())
        assertTrue(Fec.encodePrefix(good.copy(shardLen = 0)).isEmpty())
        assertTrue(Fec.encodePrefix(good.copy(lastShardLen = 17)).isEmpty())

        val one = byteArrayOf(1, 2, 3, 4)
        assertThrowsStatus(Status.OUT_OF_RANGE) { Fec.encode(listOf(one), 0, 1) }
        assertThrowsStatus(Status.OUT_OF_RANGE) { Fec.encode(listOf(one), 4, -1) }
        assertThrowsStatus(Status.OUT_OF_RANGE) { Fec.encode(listOf(one), 4, 101) }
        assertThrowsStatus(Status.OUT_OF_RANGE) { Fec.encode(emptyList(), 4, 1) }
        assertTrue(Fec.encode(listOf(one), 4, 0).isEmpty())
        val short = Fec.encode(listOf(byteArrayOf(1, 2)), 4, 1)
        val c0 = Fec.cauchyCoeff(0, 0)
        assertBytesEquals(byteArrayOf(Gf256.mul(c0, 1).toByte(), Gf256.mul(c0, 2).toByte(), 0, 0), short[0])
    }

    @Test
    fun recoverRejectionsAndPolicy() {
        val shard = ByteArray(8) { 0x11 }
        val shards = List(4) { shard }
        assertThrowsStatus(Status.OUT_OF_RANGE) { Fec.recover(listOf(0, 1, 2, 3), List(3) { shard }, 4, 8) }
        assertThrowsStatus(Status.OUT_OF_RANGE) { Fec.recover(listOf(0, 1, 2), shards, 4, 8) }
        assertThrowsStatus(Status.OUT_OF_RANGE) { Fec.recover(listOf(0, 0, 1, 1), shards, 4, 8) }
        assertThrowsStatus(Status.OUT_OF_RANGE) { Fec.recover(listOf(-1, 1, 2, 3), shards, 4, 8) }
        assertThrowsStatus(Status.OUT_OF_RANGE) {
            Fec.recover(listOf(0, 1, 2, 4 + Fec.MAX_M), shards, 4, 8)
        }
        assertThrowsStatus(Status.OUT_OF_RANGE) { Fec.recover(listOf(0, 1, 2, 3), shards, 0, 8) }
        assertThrowsStatus(Status.OUT_OF_RANGE) { Fec.recover(listOf(0, 1, 2, 3), shards, 4, 0) }

        assertEquals(5, Fec.parityPercentForLoss(0, false))
        assertEquals(5, Fec.parityPercentForLoss(10, false))
        assertEquals(10, Fec.parityPercentForLoss(11, false))
        assertEquals(10, Fec.parityPercentForLoss(30, false))
        assertEquals(15, Fec.parityPercentForLoss(31, false))
        assertEquals(15, Fec.parityPercentForLoss(80, false))
        assertEquals(20, Fec.parityPercentForLoss(81, false))
        assertEquals(20, Fec.parityPercentForLoss(150, false))
        assertEquals(25, Fec.parityPercentForLoss(151, false))
        assertEquals(15, Fec.parityPercentForLoss(0, true))
        assertEquals(25, Fec.parityPercentForLoss(1000, true))
    }

    @Test
    fun randomErasureProperty() {
        val rng = Random(0xC0FFEE)
        for (k in 1..20) {
            for (m in 1..8) {
                repeat(4) { trial ->
                    val shardLen = 1 + rng.nextInt(64)
                    val lastLen = 1 + rng.nextInt(shardLen)
                    val data = List(k) { j ->
                        val len = if (j == k - 1) lastLen else shardLen
                        ByteArray(len) { rng.nextInt(256).toByte() }
                    }
                    val parity = Fec.encode(data, shardLen, m)
                    val all = ArrayList<ByteArray>(k + m)
                    for (j in 0 until k) {
                        val padded = ByteArray(shardLen)
                        System.arraycopy(data[j], 0, padded, 0, data[j].size)
                        all.add(padded)
                    }
                    all.addAll(parity)

                    val pool = (0 until k + m).shuffled(rng).take(k)
                    val picked = pool.map { all[it] }
                    val recovered = Fec.recover(pool, picked, k, shardLen)
                    for (j in 0 until k) {
                        val len = if (j == k - 1) lastLen else shardLen
                        assertBytesEquals(
                            data[j],
                            recovered[j].copyOfRange(0, len),
                            "k=$k m=$m trial=$trial shard=$j",
                        )
                    }

                    // 多余重复行应被跳过
                    val dupRows = listOf(pool.first()) + pool
                    val dupShards = listOf(picked.first()) + picked
                    val recoveredDup = Fec.recover(dupRows, dupShards, k, shardLen)
                    for (j in 0 until k) {
                        val len = if (j == k - 1) lastLen else shardLen
                        assertBytesEquals(data[j], recoveredDup[j].copyOfRange(0, len))
                    }

                    // m >= k 时纯 parity 行也能恢复
                    if (m >= k) {
                        val parityRows = (0 until k).map { k + it }
                        val parityShards = (0 until k).map { parity[it] }
                        val fromParity = Fec.recover(parityRows, parityShards, k, shardLen)
                        for (j in 0 until k) {
                            val len = if (j == k - 1) lastLen else shardLen
                            assertBytesEquals(data[j], fromParity[j].copyOfRange(0, len))
                        }
                    }
                }
            }
        }
    }

    @Test
    fun smallGroupExhaustiveRows() {
        val shardLen = 12
        val data = List(3) { j ->
            ByteArray(shardLen) { t -> ((j + 1) * 37 + t * 11).toByte() }
        }
        val parity = Fec.encode(data, shardLen, 3)
        val all = data + parity
        for (a in 0 until 6) {
            for (b in a + 1 until 6) {
                for (c in b + 1 until 6) {
                    val rows = listOf(a, b, c)
                    val shards = rows.map { all[it] }
                    val recovered = Fec.recover(rows, shards, 3, shardLen)
                    for (j in 0 until 3) assertBytesEquals(data[j], recovered[j])
                }
            }
        }
    }
}
