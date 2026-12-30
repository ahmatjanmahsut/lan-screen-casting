package com.lanscreen.tv.proto

import com.lanscreen.tv.control.ControlCrypto
import com.lanscreen.tv.media.FastFeedbackCodec
import com.lanscreen.tv.media.FecDecoder
import com.lanscreen.tv.media.FecWire
import com.lanscreen.tv.media.Gf256
import com.lanscreen.tv.proto.TestJson.arr
import com.lanscreen.tv.proto.TestJson.at
import com.lanscreen.tv.proto.TestJson.bool
import com.lanscreen.tv.proto.TestJson.hex
import com.lanscreen.tv.proto.TestJson.int
import com.lanscreen.tv.proto.TestJson.str
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File

/**
 * 协议 V2 向量一致性门禁（只读 shared-protocol/vectors/v2/ 下 JSON，不改向量）。
 * V1 向量由既有 VectorsTest 覆盖；本文件覆盖 V2 握手/FEC/控制帧/媒体包/反馈包/时间戳回绕。
 */
class VectorsV2Test {

    private fun vectorsDir(): File {
        System.getProperty("lsc.vectors.dir")?.let { return File(it, "v2") }
        return File("../../shared-protocol/vectors/v2")
    }

    private fun load(name: String): TestJson.J {
        val f = File(vectorsDir(), name)
        assertTrue("V2 向量文件不存在: ${f.absolutePath}", f.exists())
        return TestJson.parse(f.readText(Charsets.UTF_8))
    }

    // ---------------- handshake_v2 ----------------
    @Test
    fun handshakeV2VectorMatches() {
        val root = load("handshake_v2.json")
        val inp = root.at("inputs")
        val exp = root.at("expected")

        val proto = inp.at("proto").int()
        assertEquals(2, proto)
        val serverId = inp.at("server_id").hex()
        val deviceId = inp.at("device_id").hex()
        val idS = inp.at("server_identity_pub").hex()
        val idC = inp.at("device_identity_pub").hex()
        val ephS = inp.at("server_eph_pub").hex()
        val ephC = inp.at("device_eph_pub").hex()
        val nonceS = inp.at("server_nonce").hex()
        val nonceC = inp.at("device_nonce").hex()
        val policy = inp.at("pairing_policy").int()
        val nonceC2 = inp.at("auth_nonce_c2").hex()

        val transcript = Crypto.transcript(proto, serverId, deviceId, idS, idC, ephS, ephC, nonceS, nonceC, policy)
        assertArrayEqualsHex(exp.at("transcript").hex(), transcript, "transcript")
        assertEquals(exp.at("code").str(), Crypto.pairingCode(transcript))

        val devicePriv = Crypto.decodePrivateKeyScalar(inp.at("device_eph_private").hex())
        val serverPub = Crypto.decodePublicKey(ephS)
        val shared = Ecdh.sharedSecret(devicePriv, serverPub)
        assertArrayEqualsHex(root.at("shared_secret").hex(), shared, "shared_secret")

        val pairingSecret = Crypto.hkdfSha256(shared, transcript, Protocol.INFO_PSK.toByteArray(), 32)
        assertArrayEqualsHex(exp.at("pairing_secret").hex(), pairingSecret, "pairing_secret")

        val combined = Crypto.hkdfSha256(
            root.at("stored_psk").hex() + pairingSecret,
            transcript, Protocol.INFO_PSK_COMBINE.toByteArray(), 32,
        )
        assertArrayEqualsHex(exp.at("combined_psk").hex(), combined, "combined_psk")

        val pair = Crypto.hkdfSha256(combined, transcript, Protocol.INFO_PAIR.toByteArray(), 72)
        assertArrayEqualsHex(exp.at("pair_key_c2s").hex(), pair.copyOfRange(0, 32), "pair_key_c2s")
        assertArrayEqualsHex(exp.at("pair_key_s2c").hex(), pair.copyOfRange(32, 64), "pair_key_s2c")
        assertArrayEqualsHex(exp.at("pair_salt_c2s").hex(), pair.copyOfRange(64, 68), "pair_salt_c2s")
        assertArrayEqualsHex(exp.at("pair_salt_s2c").hex(), pair.copyOfRange(68, 72), "pair_salt_s2c")

        // Session-v2：208B，前 144B 布局不变 + fecKey [144,176) + fecSalt [176,180)
        val ses = Crypto.hkdfSha256(combined, nonceC + nonceS, Protocol.INFO_SESSION_V2.toByteArray(), 208)
        assertArrayEqualsHex(exp.at("session_material_208_hex").hex(), ses, "session_material_208")
        assertArrayEqualsHex(exp.at("session_ctrl_key_c2s").hex(), ses.copyOfRange(0, 32), "session_ctrl_key_c2s")
        assertArrayEqualsHex(exp.at("session_ctrl_key_s2c").hex(), ses.copyOfRange(32, 64), "session_ctrl_key_s2c")
        assertArrayEqualsHex(exp.at("session_video_key").hex(), ses.copyOfRange(64, 96), "session_video_key")
        assertArrayEqualsHex(exp.at("session_audio_key").hex(), ses.copyOfRange(96, 128), "session_audio_key")
        assertArrayEqualsHex(exp.at("session_ctrl_salt_c2s").hex(), ses.copyOfRange(128, 132), "session_ctrl_salt_c2s")
        assertArrayEqualsHex(exp.at("session_ctrl_salt_s2c").hex(), ses.copyOfRange(132, 136), "session_ctrl_salt_s2c")
        assertArrayEqualsHex(exp.at("session_video_salt").hex(), ses.copyOfRange(136, 140), "session_video_salt")
        assertArrayEqualsHex(exp.at("session_audio_salt").hex(), ses.copyOfRange(140, 144), "session_audio_salt")
        assertArrayEqualsHex(exp.at("session_fec_key").hex(), ses.copyOfRange(144, 176), "session_fec_key")
        assertArrayEqualsHex(exp.at("session_fec_salt").hex(), ses.copyOfRange(176, 180), "session_fec_salt")

        // HandshakeState deriveSessionKeys 在 protoVersion=2 时产出同样 208B 切片
        val pairKeys = PairKeys(
            pairKeyC2S = pair.copyOfRange(0, 32), pairKeyS2C = pair.copyOfRange(32, 64),
            pairSaltC2S = pair.copyOfRange(64, 68), pairSaltS2C = pair.copyOfRange(68, 72),
        )
        val sessionKeys = SessionKeys(
            ctrlKeyC2S = ses.copyOfRange(0, 32), ctrlKeyS2C = ses.copyOfRange(32, 64),
            videoKey = ses.copyOfRange(64, 96), audioKey = ses.copyOfRange(96, 128),
            ctrlSaltC2S = ses.copyOfRange(128, 132), ctrlSaltS2C = ses.copyOfRange(132, 136),
            videoSalt = ses.copyOfRange(136, 140), audioSalt = ses.copyOfRange(140, 144),
            fecKey = ses.copyOfRange(144, 176), fecSalt = ses.copyOfRange(176, 180),
        )
        val hs = HandshakeState()
        hs.loadVectorState(
            deviceId = deviceId, transcript = transcript, psk = combined,
            nonceS = nonceS, pair = pairKeys, session = sessionKeys, protoVersion = 2,
        )
        assertEquals(2, hs.protoVersion)
        hs.deriveSessionKeys(nonceC)
        val derived = hs.sessionKeys!!
        assertArrayEqualsHex(exp.at("session_ctrl_key_c2s").hex(), derived.ctrlKeyC2S, "derived ctrlKeyC2S")
        assertArrayEqualsHex(exp.at("session_video_key").hex(), derived.videoKey, "derived videoKey")
        assertArrayEqualsHex(exp.at("session_fec_key").hex(), derived.fecKey, "derived fecKey")
        assertArrayEqualsHex(exp.at("session_fec_salt").hex(), derived.fecSalt, "derived fecSalt")

        // 配对密钥与 proof 完全不变（与 V1 同一 HKDF/HMAC 规则）
        assertArrayEqualsHex(
            exp.at("proof_c").hex(),
            hs.pairProofC(exp.at("pair_confirm_body_no_proof").hex()),
            "proof_c",
        )
        assertTrue(
            "proof_s 校验失败",
            hs.verifyPairProofS(exp.at("pair_result_body_no_proof").hex(), exp.at("proof_s").hex()),
        )
        assertArrayEqualsHex(exp.at("proof_auth").hex(), hs.authProof(nonceC2), "proof_auth")
    }

    // ---------------- control_frames_v2 ----------------
    @Test
    fun controlFramesV2Match() {
        val root = load("control_frames_v2.json")
        val key = root.at("key").hex()
        val salt = root.at("salt").hex()
        val frames = root.at("frames").arr()

        // 明文 HELLO / HELLO_ACK 头 version=1，可解析且 body 与 plaintext 一致
        var sawHello = false
        var sawHelloAck = false
        for (f in frames) {
            if (!f.at("encrypted").bool()) {
                val bytes = f.at("hex").hex()
                val parsed = ControlCodec.parseFrame(bytes, bytes.size)
                assertEquals("明文握手帧头 version 固定 1", 1, parsed.version)
                assertArrayEqualsHex(f.at("plaintext_hex").hex(), parsed.body, f.at("name").str())
                val name = f.at("name").str()
                if (name.startsWith("hello_v2")) sawHello = true
                if (name.startsWith("hello_ack_v2")) sawHelloAck = true
                // HELLO body 的 proto_min=1 / proto_max=2
                val m = Tlv.toMap(Tlv.parse(parsed.body))
                assertEquals(1, m[Protocol.TAG_PROTO_MIN]!!.asInt())
                assertEquals(2, m[Protocol.TAG_PROTO_MAX]!!.asInt())
            }
        }
        assertTrue("缺少 V2 HELLO 明文向量", sawHello)
        assertTrue("缺少 V2 HELLO_ACK 明文向量", sawHelloAck)

        // 构造 V2 会话加密上下文（protoVersion=2）
        fun makeCrypto(): ControlCrypto {
            val pair = PairKeys(key, key, salt, salt)
            val session = SessionKeys(key, key, key, key, salt, salt, salt, salt)
            val state = HandshakeState()
            state.loadVectorState(
                ByteArray(16), ByteArray(32), ByteArray(32) { 1 }, ByteArray(16),
                pair, session, protoVersion = 2,
            )
            return ControlCrypto().also { it.hs = state }
        }

        // 解密：version=2 加密帧，AAD=收到的 16B 头（version=2）
        val dec = makeCrypto()
        dec.beginSessionEpoch()
        var encryptedCount = 0
        for (f in frames) {
            if (!f.at("encrypted").bool()) continue
            val bytes = f.at("hex").hex()
            val parsed = ControlCodec.parseFrame(bytes, bytes.size)
            assertEquals("加密控制帧 version=2", 2, parsed.version)
            val plain = dec.decryptCtrl(parsed)
            assertArrayEqualsHex(f.at("plaintext_hex").hex(), plain, f.at("name").str())
            encryptedCount++
        }
        assertEquals(4, encryptedCount)

        // 加密：同序重放（seq 1..4）应逐字节复现向量 hex
        val enc = makeCrypto()
        enc.beginSessionEpoch()
        for (f in frames) {
            if (!f.at("encrypted").bool()) continue
            val sealed = enc.encryptCtrl(f.at("type").int(), f.at("plaintext_hex").hex())
            assertEquals(f.at("seq").int(), sealed.seq)
            assertEquals(2, sealed.version)
            val encoded = ControlCodec.encode(
                ControlFrame(f.at("type").int(), sealed.seq, sealed.flags, sealed.status, sealed.body, sealed.version)
            )
            assertArrayEqualsHex(f.at("hex").hex(), encoded, f.at("name").str())
        }

        // TLV 0x0076 / 0x0079 值校验
        val byName = frames.associateBy { it.at("name").str() }
        val cfg = Tlv.toMap(Tlv.parse(byName.getValue("stream_config_stats_interval_200").at("plaintext_hex").hex()))
        assertEquals(200, cfg[Protocol.TAG_STATS_INTERVAL_MS]!!.asInt())
        val ack = Tlv.toMap(Tlv.parse(byName.getValue("stream_config_ack_qos_degrade_fps").at("plaintext_hex").hex()))
        assertEquals(200, ack[Protocol.TAG_STATS_INTERVAL_MS]!!.asInt())
        assertEquals(2, ack[Protocol.TAG_QOS_ACTION]!!.asInt())
        val start = Tlv.toMap(Tlv.parse(byName.getValue("stream_start_qos_degrade_resolution").at("plaintext_hex").hex()))
        assertEquals(200, start[Protocol.TAG_STATS_INTERVAL_MS]!!.asInt())
        assertEquals(3, start[Protocol.TAG_QOS_ACTION]!!.asInt())
    }

    // ---------------- media_packets_v2 ----------------
    @Test
    fun mediaPacketsV2Match() {
        val root = load("media_packets_v2.json")

        for (case in root.at("sealed_cases").arr()) {
            val key = case.at("key").hex()
            val salt = case.at("salt").hex()
            val plainExpected = case.at("plaintext_hex").hex()

            // 原包：version=2，AAD 掩 RETRANSMIT 位后 GCM 解密
            val dg = case.at("datagram_hex").hex()
            val pkt = MediaCodec.parse(dg, dg.size)
            assertEquals(2, pkt.version)
            assertFalse(pkt.fec)
            assertEquals(Protocol.PAYLOAD_H264, pkt.payloadType)
            assertFalse(pkt.retransmit)
            val plain = MediaCodec.decryptPayload(pkt, key, salt)
            assertArrayEqualsHex(plainExpected, plain, case.at("name").str() + " original")

            // 重传包：线头 flags 带 RETRANSMIT bit3，但 AAD 掩掉 bit3 → 同一密文可解出相同明文
            val retxHex = case.at("retransmit_datagram_hex").hex()
            val retxPkt = MediaCodec.parse(retxHex, retxHex.size)
            assertEquals(2, retxPkt.version)
            assertTrue(retxPkt.retransmit)
            val retxPlain = MediaCodec.decryptPayload(retxPkt, key, salt)
            assertArrayEqualsHex(plainExpected, retxPlain, case.at("name").str() + " retransmit")

            // 线头保留 RETRANSMIT bit3；AAD 副本 flags bit3 清零后等于向量 retransmit_aad_hex
            val hdr = MediaCodec.encodeHeader(retxPkt)
            assertTrue("线头应保留 RETRANSMIT bit3", (hdr[3].toInt() and 0x08) != 0)
            hdr[3] = (hdr[3].toInt() and 0xF7).toByte()
            assertArrayEqualsHex(case.at("retransmit_aad_hex").hex(), hdr, "masked aad")
            // 原包与重传包密文+tag 完全一致（只有头 byte3 bit3 不同）
            assertTrue(dg.copyOfRange(24, dg.size).contentEquals(retxHex.copyOfRange(24, retxHex.size)))
        }

        // FEC parity 包：version=2、fec=true、payloadType 仍正确（bit7 不污染 payloadType 位域）
        val fecCase = root.at("fec_packet_case")
        val fecBytes = fecCase.at("datagram_hex").hex()
        val fecPkt = MediaCodec.parse(fecBytes, fecBytes.size)
        assertEquals(2, fecPkt.version)
        assertTrue(fecPkt.fec)
        assertFalse(fecPkt.encrypted)
        assertEquals(Protocol.PAYLOAD_H264, fecPkt.payloadType)
        assertEquals(fecCase.at("header_flags_byte").int(), fecPkt.flags)
        val parsedPrefix = FecWire.decodeParityPayload(fecPkt.payload)
        assertNotNull(parsedPrefix)
        assertEquals(4, parsedPrefix!!.first.k)
        assertEquals(1, parsedPrefix.first.m)
        assertEquals(16, parsedPrefix.first.shardLen)
    }

    // ---------------- feedback_packets_v2 ----------------
    @Test
    fun feedbackPacketsV2Match() {
        val root = load("feedback_packets_v2.json")
        val key = root.at("key").hex()
        for (case in root.at("cases").arr()) {
            val datagram = case.at("datagram_hex").hex()
            // 尾部 8B = HMAC(ctrlKeyC2S, header||bitmap)[:8]
            val mac = Crypto.hmacSha256(key, datagram.copyOfRange(0, datagram.size - 8))
            assertTrue(
                case.at("name").str() + " HMAC 不匹配",
                datagram.copyOfRange(datagram.size - 8, datagram.size)
                    .contentEquals(mac.copyOfRange(0, 8)),
            )
            val fb = MediaCodec.Feedback(
                type = case.at("type").int(),
                sessionTag = case.at("session_tag").int(),
                feedbackSeq = case.at("feedback_seq").int(),
                frameId = case.at("frame_id").int(),
                reason = case.at("reason").int(),
                bitmap = case.at("bitmap_hex").hex(),
                version = case.at("version").int(),
            )
            assertArrayEqualsHex(datagram, MediaCodec.encodeFeedback(fb, key), case.at("name").str())
        }

        val cases = root.at("cases").arr().associateBy { it.at("name").str() }
        val sf = cases.getValue("stats_fast_v2")
        val fields = sf.at("payload_fields")
        val encoded = FastFeedbackCodec.encode(
            lossPermille = fields.at("loss_permille").int(),
            intervalLost = fields.at("interval_lost").int(),
            intervalRecv = fields.at("interval_recv").int(),
            jitterScaled = fields.at("jitter_scaled").int(),
            trendDelayMs = fields.at("trend_delay_ms").int(),
            decodeMsAvg = fields.at("decode_ms_avg").int(),
            bufferFrames = fields.at("buffer_frames").int(),
        )
        assertEquals(18, encoded.size)
        assertArrayEqualsHex(sf.at("bitmap_hex").hex(), encoded, "stats_fast_v2 payload")
        val decoded = FastFeedbackCodec.decode(encoded)
        assertNotNull(decoded)
        assertEquals(-7, decoded!!.trendDelayMs)

        // stats_fast_v2_overuse 18B 布局（正 trend）
        val sf2 = cases.getValue("stats_fast_v2_overuse")
        val e2 = FastFeedbackCodec.encode(120, 6, 44, 50, 55, 18, 3)
        assertArrayEqualsHex(sf2.at("bitmap_hex").hex(), e2, "stats_fast_v2_overuse payload")

        // V1 stats_fast_empty 编码保持 version=1 0B payload
        val v1 = cases.getValue("stats_fast_v1_empty")
        val fb1 = MediaCodec.Feedback(
            type = Protocol.FEEDBACK_TYPE_STATS, sessionTag = 77, feedbackSeq = 102,
            frameId = 0, reason = 0, bitmap = ByteArray(0), version = Protocol.PROTO_V1,
        )
        assertArrayEqualsHex(v1.at("datagram_hex").hex(), MediaCodec.encodeFeedback(fb1, key), "stats_fast_v1_empty")
    }

    // ---------------- fec_cases ----------------
    @Test
    fun fecCasesMatch() {
        val root = load("fec_cases.json")

        // GF 运算
        for (c in root.at("gf_cases").arr()) {
            val a = c.at("a").int()
            val b = c.at("b").int()
            assertEquals("gfMul($a,$b)", c.at("mul").int(), Gf256.gfMul(a, b))
            assertEquals("gfInv($a)", c.at("inv_a").int(), Gf256.gfInv(a))
            assertEquals("gfPow($a,7)", c.at("pow_a_7").int(), Gf256.gfPow(a, 7))
        }

        // Cauchy 系数矩阵
        val cauchy = root.at("cauchy_coeffs")
        val ck = cauchy.at("k").int()
        val cm = cauchy.at("m").int()
        val rows = cauchy.at("rows").arr()
        for (p in 0 until cm) {
            val row = rows[p].arr()
            for (j in 0 until ck) {
                assertEquals("cauchy($p,$j)", row[j].int(), Gf256.cauchyCoeff(p, j))
            }
        }

        // encode_cases：12B 前缀 + parity 字节逐字节一致
        for (c in root.at("encode_cases").arr()) {
            val k = c.at("k").int()
            val m = c.at("m").int()
            val baseFrag = c.at("baseFrag").int()
            val totalFragCount = c.at("totalFragCount").int()
            val shardLen = c.at("shardLen").int()
            val lastShardLen = c.at("lastShardLen").int()
            val data = c.at("data_hex").arr().map { it.hex() }
            val parityExpected = c.at("parity_hex").arr().map { it.hex() }
            val packetExpected = c.at("packet_payload_hex").arr().map { it.hex() }

            val parity = Gf256.fecEncode(data, shardLen, m) ?: error("fecEncode 返回 null")
            assertEquals(m, parity.size)
            for (p in 0 until m) {
                assertArrayEqualsHex(parityExpected[p], parity[p], "parity[$p]")
            }
            val prefix = FecWire.encodePrefix(
                FecWire.Prefix(k, m, baseFrag, totalFragCount, shardLen, lastShardLen)
            )
            assertEquals(12, prefix.size)
            for (p in 0 until m) {
                val payload = prefix + parity[p]
                assertArrayEqualsHex(packetExpected[p], payload, "packet_payload[$p]")
                val decoded = FecWire.decodeParityPayload(payload)
                assertNotNull(decoded)
                assertEquals(k, decoded!!.first.k)
                assertEquals(m, decoded.first.m)
                assertEquals(baseFrag, decoded.first.baseFrag)
                assertEquals(totalFragCount, decoded.first.totalFragCount)
                assertEquals(shardLen, decoded.first.shardLen)
                assertEquals(lastShardLen, decoded.first.lastShardLen)
            }
        }

        // recover_cases：FecDecoder 沿真实接包路径（数据分片 offerData + parity offerParity）恢复
        val encCase = root.at("encode_cases").arr()[0]
        val k = encCase.at("k").int()
        val m = encCase.at("m").int()
        val baseFrag = encCase.at("baseFrag").int()
        val totalFragCount = encCase.at("totalFragCount").int()
        val shardLen = encCase.at("shardLen").int()
        val lastShardLen = encCase.at("lastShardLen").int()
        val prefix = FecWire.encodePrefix(FecWire.Prefix(k, m, baseFrag, totalFragCount, shardLen, lastShardLen))
        val frameId = 10
        val baseSeq = 500

        for (rc in root.at("recover_cases").arr()) {
            val name = rc.at("name").str()
            val rowIndices = rc.at("row_indices").arr().map { it.int() }
            val shardHex = rc.at("shard_hex_list").arr().map { it.hex() }
            val expectedData = rc.at("expected_data_hex").arr().map { it.hex() }

            val recovered = LinkedHashMap<Int, ByteArray>()
            val dec = FecDecoder(object : FecDecoder.Listener {
                override fun onRecoveredFragment(
                    frameId: Int, fragIndex: Int, fragCount: Int, data: ByteArray,
                    keyframe: Boolean, marker: Boolean, sendTsUs: Long, baseSeq: Int,
                ) {
                    recovered[fragIndex] = data
                }
            })
            // 先喂数据行，再喂 parity（p = row - k），直到达到可恢复条件
            val dataRows = rowIndices.indices.filter { rowIndices[it] < k }
            val parityRows = rowIndices.indices.filter { rowIndices[it] >= k }
            for (i in dataRows) {
                val row = rowIndices[i]
                dec.offerData(
                    frameId = frameId, fragIndex = baseFrag + row, fragCount = totalFragCount,
                    payload = shardHex[i], keyframe = true, sendTsUs = 1000L,
                    baseSeq = baseSeq, nowMs = 1000L,
                )
            }
            for (i in parityRows) {
                val row = rowIndices[i]
                val p = row - k
                dec.offerParity(
                    frameId = frameId, parityIndex = p,
                    payload = prefix + shardHex[i], packetSeq = baseSeq + baseFrag,
                    nowMs = 1000L, keyframe = true, sendTsUs = 1000L,
                )
            }
            // 原本缺失的数据行应全部被恢复，且字节与 expected_data_hex 逐字节一致
            for (row in 0 until k) {
                if (dataRows.any { rowIndices[it] == row }) continue
                val fragIndex = baseFrag + row
                val got = recovered[fragIndex]
                assertNotNull("$name 未恢复 row=$row", got)
                assertArrayEqualsHex(expectedData[row], got!!, "$name recovered row=$row")
            }
        }
    }

    private fun assertArrayEqualsHex(expected: ByteArray, actual: ByteArray, what: String) {
        assertEquals("$what 长度不一致", expected.size, actual.size)
        assertTrue(
            "$what 字节不一致\n expected=${Crypto.toHex(expected)}\n actual  =${Crypto.toHex(actual)}",
            expected.contentEquals(actual),
        )
    }
}
