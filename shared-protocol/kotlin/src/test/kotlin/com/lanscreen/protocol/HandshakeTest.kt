// 握手派生与控制面加密封装测试
package com.lanscreen.protocol

import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertFailsWith
import kotlin.test.assertFalse
import kotlin.test.assertTrue

class HandshakeTest {
    private fun fixed(count: Int, value: Int) = ByteArray(count) { value.toByte() }

    private fun pub(seed: Int): ByteArray {
        val key = ByteArray(65) { seed.toByte() }
        key[0] = 0x04
        return key
    }

    private fun sampleInputs() = HandshakeInputs(
        proto = 1,
        serverId = fixed(16, 0x10),
        deviceId = fixed(16, 0x20),
        serverIdentityPub = pub(0x30),
        deviceIdentityPub = pub(0x40),
        serverEphPub = pub(0x50),
        deviceEphPub = pub(0x60),
        serverNonce = fixed(16, 0x70),
        deviceNonce = fixed(16, 0x80),
        pairPolicy = PairingPolicy.SAS,
    )

    @Test
    fun transcriptDeterministicAndSensitive() {
        val inputs = sampleInputs()
        val first = Handshake.buildTranscript(inputs)
        assertEquals(32, first.size)
        assertBytesEquals(first, Handshake.buildTranscript(inputs))

        val changedPolicy = Handshake.buildTranscript(inputs.copy(pairPolicy = PairingPolicy.PIN))
        assertBytesNotEquals(first, changedPolicy)

        val changedNonce = Handshake.buildTranscript(
            inputs.copy(deviceNonce = fixed(16, 0x81)),
        )
        assertBytesNotEquals(first, changedNonce)

        val changedProto = Handshake.buildTranscript(inputs.copy(proto = 2))
        assertBytesNotEquals(first, changedProto)

        assertThrowsStatus(Status.OUT_OF_RANGE) {
            Handshake.buildTranscript(inputs.copy(deviceId = fixed(15, 0x20)))
        }
        assertThrowsStatus(Status.OUT_OF_RANGE) {
            Handshake.buildTranscript(inputs.copy(serverEphPub = fixed(64, 0x50)))
        }
    }

    @Test
    fun sixDigitCodeMatchesSpec() {
        val transcript = Crypto.sha256("lanscreen-code".toByteArray())
        val code = Handshake.sixDigitCode(transcript)
        assertEquals(6, code.length)

        val value = ((transcript[0].toLong() and 0xFF) shl 24) or
            ((transcript[1].toLong() and 0xFF) shl 16) or
            ((transcript[2].toLong() and 0xFF) shl 8) or
            (transcript[3].toLong() and 0xFF)
        assertEquals((value % 1_000_000).toString().padStart(6, '0'), code)

        assertThrowsStatus(Status.OUT_OF_RANGE) { Handshake.sixDigitCode(ByteArray(3)) }
    }

    @Test
    fun keyDerivation() {
        val inputs = sampleInputs()
        val transcript = Handshake.buildTranscript(inputs)
        val psk = fixed(32, 0x5A)

        val pairKeys = Handshake.derivePairKeys(psk, transcript)
        assertEquals(32, pairKeys.keyC2S.size)
        assertEquals(32, pairKeys.keyS2C.size)
        assertBytesNotEquals(pairKeys.keyC2S, pairKeys.keyS2C)
        assertBytesNotEquals(pairKeys.saltC2S, pairKeys.saltS2C)

        val session = Handshake.deriveSessionKeys(psk, inputs.deviceNonce, inputs.serverNonce)
        assertEquals(32, session.ctrlKeyC2S.size)
        assertEquals(32, session.videoKey.size)
        assertEquals(32, session.audioKey.size)
        assertBytesNotEquals(session.ctrlKeyC2S, session.ctrlKeyS2C)
        assertBytesNotEquals(session.videoKey, session.audioKey)
        assertBytesNotEquals(session.videoSalt, session.audioSalt)

        val other = Handshake.deriveSessionKeys(psk, inputs.deviceNonce,
            inputs.serverNonce.copyOf().also { it[0] = (it[0].toInt() xor 1).toByte() })
        assertBytesNotEquals(session.ctrlKeyC2S, other.ctrlKeyC2S)

        assertThrowsStatus(Status.OUT_OF_RANGE) {
            Handshake.derivePairKeys(fixed(31, 1), transcript)
        }
    }

    @Test
    fun pairingSecretAndCombine() {
        val shared = fixed(32, 0x11)
        val transcript = fixed(32, 0x22)
        val secret = Handshake.pairingSecret(shared, transcript)
        assertEquals(32, secret.size)

        val combined = Handshake.combinePsk(fixed(32, 0x33), secret, transcript)
        assertEquals(32, combined.size)
        assertBytesNotEquals(secret, combined)
        assertBytesEquals(combined, Handshake.combinePsk(fixed(32, 0x33), secret, transcript))
    }

    @Test
    fun proofs() {
        val psk = fixed(32, 0x5A)
        val transcript = Handshake.buildTranscript(sampleInputs())

        val bodyWriter = TlvWriter()
        bodyWriter.putBytes(Tag.DEVICE_ID, fixed(16, 0x01))
        bodyWriter.putU64(Tag.CAPS, Capability.H264_DEC)
        val bodyNoProof = bodyWriter.toByteArray()

        val clientProof = Handshake.pairProof(psk, transcript, MessageType.PAIR_CONFIRM, bodyNoProof, true)
        val serverProof = Handshake.pairProof(psk, transcript, MessageType.PAIR_CONFIRM, bodyNoProof, false)
        assertEquals(32, clientProof.size)
        assertBytesNotEquals(clientProof, serverProof)
        assertBytesNotEquals(
            clientProof,
            Handshake.pairProof(psk, transcript, MessageType.PAIR_RESULT, bodyNoProof, true),
        )

        val proofWriter = TlvWriter()
        proofWriter.putBytes(Tag.PROOF, clientProof)
        val bodyWithProof = concat(bodyNoProof, proofWriter.toByteArray())
        assertBytesEquals(
            clientProof,
            Handshake.pairProofFromBody(psk, transcript, MessageType.PAIR_CONFIRM, bodyWithProof, true),
        )

        val auth = Handshake.authProof(psk, fixed(16, 0x20), fixed(16, 0x04), fixed(16, 0x70))
        assertEquals(32, auth.size)
        assertBytesNotEquals(auth, Handshake.authProof(psk, fixed(16, 0x20), fixed(16, 0x04), fixed(16, 0x71)))
    }

    @Test
    fun sealerOpenerRoundtrip() {
        val key = fixed(32, 0x0F)
        val salt = byteArrayOf(1, 2, 3, 4)
        val sealer = ControlSealer(key, salt)
        val opener = ControlOpener()
        opener.setEpoch(key, salt)

        val writer = TlvWriter()
        writer.putU16(Tag.SESSION_ID, 7)
        val body = writer.toByteArray()

        val frame = sealer.seal(MessageType.AUTH_OK, body)
        assertEquals(2L, sealer.nextSeq())
        val opened = opener.open(frame)
        assertEquals(MessageType.AUTH_OK, opened.header.type)
        assertEquals(1L, opened.header.seq)
        assertTrue(opened.header.encrypted)
        assertBytesEquals(body, opened.body)

        val second = opener.open(sealer.seal(MessageType.PING, body))
        assertEquals(2L, second.header.seq)

        assertThrowsStatus(Status.UNSUPPORTED) { sealer.seal(MessageType.HELLO, body) }
    }

    @Test
    fun replayAndTamperDetection() {
        val key = fixed(32, 0x1F)
        val salt = byteArrayOf(9, 8, 7, 6)
        val sealer = ControlSealer(key, salt)
        val opener = ControlOpener()
        opener.setEpoch(key, salt)

        val writer = TlvWriter()
        writer.putU8(Tag.QUALITY, 3)
        val body = writer.toByteArray()

        val first = sealer.seal(MessageType.STREAM_CONFIG, body)
        val second = sealer.seal(MessageType.STREAM_CONFIG, body)
        val third = sealer.seal(MessageType.STREAM_CONFIG, body)

        opener.open(first)
        assertThrowsStatus(Status.REPLAY) { opener.open(first) }

        opener.open(third)
        opener.open(second)
        assertThrowsStatus(Status.REPLAY) { opener.open(second) }

        val tampered = sealer.seal(MessageType.STREAM_CONFIG, body)
        tampered[20] = (tampered[20].toInt() xor 1).toByte()
        assertThrowsStatus(Status.AUTH_FAILED) { opener.open(tampered) }

        val wrong = ControlOpener()
        wrong.setEpoch(fixed(32, 0x2F), salt)
        assertThrowsStatus(Status.AUTH_FAILED) {
            wrong.open(sealer.seal(MessageType.STREAM_CONFIG, body))
        }

        val truncated = sealer.seal(MessageType.STREAM_CONFIG, body).copyOf()
            .let { it.copyOf(it.size - 1) }
        assertThrowsStatus(Status.BAD_LENGTH) { opener.open(truncated) }
    }

    @Test
    fun plaintextFrames() {
        val helloBody = byteArrayOf(0x01, 0x00, 0x02, 0x00, 0x01, 0x00)
        val sealer = ControlSealer()
        val frame = sealer.sealPlaintext(MessageType.HELLO, helloBody)

        val opener = ControlOpener()
        val opened = opener.open(frame)
        assertEquals(MessageType.HELLO, opened.header.type)
        assertFalse(opened.header.encrypted)
        assertBytesEquals(helloBody, opened.body)

        val unsupported = sealer.sealPlaintext(MessageType.AUTH_REQ, helloBody)
        assertThrowsStatus(Status.UNSUPPORTED) { opener.open(unsupported) }
    }

    @Test
    fun epochReset() {
        val keyA = fixed(32, 0x31)
        val keyB = fixed(32, 0x32)
        val salt = byteArrayOf(5, 5, 5, 5)
        val sealer = ControlSealer(keyA, salt)
        val opener = ControlOpener()
        opener.setEpoch(keyA, salt)

        val body = byteArrayOf(0x20, 0x00, 0x01, 0x00, 0x02)
        opener.open(sealer.seal(MessageType.STREAM_CONFIG, body))

        sealer.resetEpoch(keyB, salt)
        opener.setEpoch(keyB, salt)
        assertEquals(1L, sealer.nextSeq())
        opener.open(sealer.seal(MessageType.STREAM_CONFIG, body))

        // 旧密钥：现有 opener 的窗口已记录 seq=1 → REPLAY；全新 opener → AUTH_FAILED
        val oldFrame = ControlSealer(keyA, salt).seal(MessageType.STREAM_CONFIG, body)
        assertThrowsStatus(Status.REPLAY) { opener.open(oldFrame) }
        val fresh = ControlOpener()
        fresh.setEpoch(keyB, salt)
        assertThrowsStatus(Status.AUTH_FAILED) { fresh.open(oldFrame) }
    }

    @Test
    fun invalidHeaderRejected() {
        val key = fixed(32, 0x41)
        val salt = byteArrayOf(1, 1, 1, 1)
        val sealer = ControlSealer(key, salt)
        val frame = sealer.seal(MessageType.PING, TlvWriter().apply { putU64(Tag.T0_US, 1) }.toByteArray())

        val badMagic = frame.copyOf().also { it[0] = 0 }
        assertThrowsStatus(Status.BAD_MAGIC) { ControlOpener().let { op -> op.setEpoch(key, salt); op.open(badMagic) } }

        val badVersion = frame.copyOf().also { it[2] = 9 }
        assertThrowsStatus(Status.BAD_VERSION) {
            ControlOpener().let { op -> op.setEpoch(key, salt); op.open(badVersion) }
        }
    }
}
