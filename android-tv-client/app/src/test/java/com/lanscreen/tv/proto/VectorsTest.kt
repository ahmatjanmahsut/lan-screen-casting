package com.lanscreen.tv.proto

import com.lanscreen.tv.control.ControlCrypto
import com.lanscreen.tv.proto.TestJson.arr
import com.lanscreen.tv.proto.TestJson.at
import com.lanscreen.tv.proto.TestJson.bool
import com.lanscreen.tv.proto.TestJson.hex
import com.lanscreen.tv.proto.TestJson.int
import com.lanscreen.tv.proto.TestJson.obj
import com.lanscreen.tv.proto.TestJson.str
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File

/**
 * 与 shared-protocol/vectors 的一致性门禁。
 * 这些用例是“非自证式”的：期望值来自规范向量，而不是本实现自己算出来的往返结果。
 * 覆盖 P0/P1 曾漂移的四类：控制帧 AAD、加密 seq、媒体 AAD、proof 的 u16 字节序。
 */
class VectorsTest {

    private fun vectorsDir(): File {
        System.getProperty("lsc.vectors.dir")?.let { return File(it) }
        // Gradle 测试工作目录默认为 app 模块目录
        return File("../../shared-protocol/vectors")
    }

    private fun load(name: String): TestJson.J {
        val f = File(vectorsDir(), name)
        assertTrue("向量文件不存在: ${f.absolutePath}", f.exists())
        return TestJson.parse(f.readText(Charsets.UTF_8))
    }

    // ---------------- handshake ----------------
    @Test
    fun handshakeVectorMatches() {
        val root = load("handshake.json")
        val inp = root.at("inputs")
        val exp = root.at("expected")

        val proto = inp.at("proto").int()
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

        // ECDH（真实 P-256，锁定大端约定）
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

        // salt = nonceC || nonceS（规范 §6.5；deviceNonce||serverNonce）
        val ses = Crypto.hkdfSha256(combined, nonceC + nonceS, Protocol.INFO_SESSION.toByteArray(), 144)
        assertArrayEqualsHex(exp.at("session_ctrl_key_c2s").hex(), ses.copyOfRange(0, 32), "session_ctrl_key_c2s")
        assertArrayEqualsHex(exp.at("session_ctrl_key_s2c").hex(), ses.copyOfRange(32, 64), "session_ctrl_key_s2c")
        assertArrayEqualsHex(exp.at("session_video_key").hex(), ses.copyOfRange(64, 96), "session_video_key")
        assertArrayEqualsHex(exp.at("session_audio_key").hex(), ses.copyOfRange(96, 128), "session_audio_key")
        assertArrayEqualsHex(exp.at("session_ctrl_salt_c2s").hex(), ses.copyOfRange(128, 132), "session_ctrl_salt_c2s")
        assertArrayEqualsHex(exp.at("session_ctrl_salt_s2c").hex(), ses.copyOfRange(132, 136), "session_ctrl_salt_s2c")
        assertArrayEqualsHex(exp.at("session_video_salt").hex(), ses.copyOfRange(136, 140), "session_video_salt")
        assertArrayEqualsHex(exp.at("session_audio_salt").hex(), ses.copyOfRange(140, 144), "session_audio_salt")

        val hs = HandshakeState()
        hs.loadVectorState(
            deviceId = deviceId,
            transcript = transcript,
            psk = combined,
            nonceS = nonceS,
            pair = PairKeys(
                pairKeyC2S = pair.copyOfRange(0, 32), pairKeyS2C = pair.copyOfRange(32, 64),
                pairSaltC2S = pair.copyOfRange(64, 68), pairSaltS2C = pair.copyOfRange(68, 72),
            ),
            session = SessionKeys(
                ctrlKeyC2S = ses.copyOfRange(0, 32), ctrlKeyS2C = ses.copyOfRange(32, 64),
                videoKey = ses.copyOfRange(64, 96), audioKey = ses.copyOfRange(96, 128),
                ctrlSaltC2S = ses.copyOfRange(128, 132), ctrlSaltS2C = ses.copyOfRange(132, 136),
                videoSalt = ses.copyOfRange(136, 140), audioSalt = ses.copyOfRange(140, 144),
            ),
        )

        // proof 的 u16(len) 必须是小端（P1-8）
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

    // ---------------- control_frames ----------------
    @Test
    fun controlFrameAadAndSeqMatchVectors() {
        val root = load("control_frames.json")
        val key = root.at("key").hex()
        val salt = root.at("salt").hex()
        val frames = root.at("frames").arr().associateBy { it.at("name").str() }

        val pair = PairKeys(key, key, salt, salt)
        val session = SessionKeys(key, key, key, key, salt, salt, salt, salt)
        val state = HandshakeState()
        state.loadVectorState(ByteArray(16), ByteArray(32), ByteArray(32) { 1 }, ByteArray(16), pair, session)
        val crypto = ControlCrypto()
        crypto.hs = state

        // C2S 配对：PAIR_CONFIRM seq=1、AUTH_REQ seq=2
        crypto.beginPairEpoch()
        val pc = frames.getValue("pair_confirm")
        val sealedPc = crypto.encryptPair(Protocol.MSG_PAIR_CONFIRM, pc.at("plaintext_hex").hex())
        assertEquals(1, sealedPc.seq)
        assertArrayEqualsHex(pc.at("hex").hex(), encodeSealed(Protocol.MSG_PAIR_CONFIRM, sealedPc), "pair_confirm")

        val ar = frames.getValue("auth_req")
        val sealedAr = crypto.encryptPair(Protocol.MSG_AUTH_REQ, ar.at("plaintext_hex").hex())
        assertEquals(2, sealedAr.seq)
        assertArrayEqualsHex(ar.at("hex").hex(), encodeSealed(Protocol.MSG_AUTH_REQ, sealedAr), "auth_req")

        // C2S 会话：STREAM_CONFIG seq=1
        crypto.beginSessionEpoch()
        val sc = frames.getValue("stream_config")
        val sealedSc = crypto.encryptCtrl(Protocol.MSG_STREAM_CONFIG, sc.at("plaintext_hex").hex())
        assertEquals(1, sealedSc.seq)
        assertArrayEqualsHex(sc.at("hex").hex(), encodeSealed(Protocol.MSG_STREAM_CONFIG, sealedSc), "stream_config")

        // S2C 解密：PAIR_RESULT（配对密钥）、AUTH_OK/PONG/STREAM_START（会话密钥）
        crypto.beginPairEpoch()
        assertDecryptPair(crypto, frames.getValue("pair_result"))
        for (name in listOf("auth_ok", "stream_start", "pong", "layout_update", "stats_report", "error")) {
            crypto.beginSessionEpoch()
            assertDecryptCtrl(crypto, frames.getValue(name))
        }
    }

    private fun encodeSealed(type: Int, sealed: ControlCrypto.Sealed): ByteArray =
        ControlCodec.encode(ControlFrame(type, sealed.seq, sealed.flags, sealed.status, sealed.body))

    private fun assertDecryptPair(crypto: ControlCrypto, frame: TestJson.J) {
        val bytes = frame.at("hex").hex()
        val parsed = ControlCodec.parseFrame(bytes, bytes.size)
        val plain = crypto.decryptPair(parsed)
        assertArrayEqualsHex(frame.at("plaintext_hex").hex(), plain, frame.at("name").str())
    }

    private fun assertDecryptCtrl(crypto: ControlCrypto, frame: TestJson.J) {
        val bytes = frame.at("hex").hex()
        val parsed = ControlCodec.parseFrame(bytes, bytes.size)
        val plain = crypto.decryptCtrl(parsed)
        assertArrayEqualsHex(frame.at("plaintext_hex").hex(), plain, frame.at("name").str())
    }

    // ---------------- media_packets ----------------
    @Test
    fun mediaAadMatchesVectors() {
        val root = load("media_packets.json")
        for (case in root.at("sealed_cases").arr()) {
            val dg = case.at("datagram_hex").hex()
            val p = MediaCodec.parse(dg, dg.size)
            val plain = MediaCodec.decryptPayload(p, case.at("key").hex(), case.at("salt").hex())
            assertArrayEqualsHex(case.at("plaintext_hex").hex(), plain, case.at("name").str())
        }
    }

    // ---------------- feedback_packets ----------------
    @Test
    fun feedbackHmacMatchesVectors() {
        val root = load("feedback_packets.json")
        val key = root.at("key").hex()
        for (case in root.at("cases").arr()) {
            val fb = MediaCodec.Feedback(
                type = case.at("type").int(),
                sessionTag = case.at("session_tag").int(),
                feedbackSeq = case.at("feedback_seq").int(),
                frameId = case.at("frame_id").int(),
                reason = case.at("reason").int(),
                bitmap = case.at("bitmap_hex").hex(),
            )
            assertArrayEqualsHex(case.at("datagram_hex").hex(), MediaCodec.encodeFeedback(fb, key), case.at("name").str())
        }
    }

    private fun assertArrayEqualsHex(expected: ByteArray, actual: ByteArray, what: String) {
        assertEquals("$what 长度不一致", expected.size, actual.size)
        assertTrue("$what 字节不一致\n expected=${Crypto.toHex(expected)}\n actual  =${Crypto.toHex(actual)}",
            expected.contentEquals(actual))
    }
}
