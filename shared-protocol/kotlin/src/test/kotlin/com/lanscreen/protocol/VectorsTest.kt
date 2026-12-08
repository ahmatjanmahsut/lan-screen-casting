// 双端 conformance：读取 vectors/*.json 并逐字节校验
package com.lanscreen.protocol

import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertFalse
import kotlin.test.assertNotNull
import kotlin.test.assertTrue

class VectorsTest {
    private fun reencode(type: MessageType, body: ByteArray): ByteArray = when (type) {
        MessageType.HELLO -> Codec.encodeHello(Codec.decodeHello(body))
        MessageType.HELLO_ACK -> Codec.encodeHelloAck(Codec.decodeHelloAck(body))
        MessageType.PAIR_CONFIRM -> Codec.encodePairConfirm(Codec.decodePairConfirm(body))
        MessageType.PAIR_RESULT -> Codec.encodePairResult(Codec.decodePairResult(body))
        MessageType.AUTH_REQ -> Codec.encodeAuthReq(Codec.decodeAuthReq(body))
        MessageType.AUTH_OK -> Codec.encodeAuthOk(Codec.decodeAuthOk(body))
        MessageType.AUTH_FAIL -> Codec.encodeAuthFail(Codec.decodeAuthFail(body))
        MessageType.STREAM_CONFIG -> Codec.encodeStreamConfig(Codec.decodeStreamConfig(body))
        MessageType.STREAM_CONFIG_ACK -> Codec.encodeStreamConfigAck(Codec.decodeStreamConfigAck(body))
        MessageType.STREAM_START -> Codec.encodeStreamStart(Codec.decodeStreamStart(body))
        MessageType.STREAM_STOP -> Codec.encodeStreamStop(Codec.decodeStreamStop(body))
        MessageType.KEYFRAME_REQ -> Codec.encodeKeyframeReq(Codec.decodeKeyframeReq(body))
        MessageType.NACK -> Codec.encodeNack(Codec.decodeNack(body))
        MessageType.STATS_REPORT -> Codec.encodeStatsReport(Codec.decodeStatsReport(body))
        MessageType.STATS_SNAPSHOT -> Codec.encodeStatsSnapshot(Codec.decodeStatsSnapshot(body))
        MessageType.INPUT_EVENT -> Codec.encodeInputEvent(Codec.decodeInputEvent(body))
        MessageType.INPUT_ACK -> Codec.encodeInputAck(Codec.decodeInputAck(body))
        MessageType.CLIPBOARD -> Codec.encodeClipboard(Codec.decodeClipboard(body))
        MessageType.LAYOUT_UPDATE -> Codec.encodeLayoutUpdate(Codec.decodeLayoutUpdate(body))
        MessageType.LAYOUT_ACK -> Codec.encodeLayoutAck(Codec.decodeLayoutAck(body))
        MessageType.PING -> Codec.encodePing(Codec.decodePing(body))
        MessageType.PONG -> Codec.encodePong(Codec.decodePong(body))
        MessageType.RESUME_REQ -> Codec.encodeResumeReq(Codec.decodeResumeReq(body))
        MessageType.RESUME_OK -> Codec.encodeResumeOk(Codec.decodeResumeOk(body))
        MessageType.DISCONNECT -> Codec.encodeDisconnect(Codec.decodeDisconnect(body))
        MessageType.ERROR -> Codec.encodeError(Codec.decodeError(body))
    }

    @Test
    fun hkdfVectors() {
        val doc = Vectors.load("crypto_hkdf.json")
        assertEquals(1L, doc.num("spec_version"))
        val cases = doc.arr("cases")
        assertTrue(cases.size >= 3)
        for (item in cases) {
            val case = item.asMap()
            val okm = Crypto.hkdfSha256(
                case.hexField("ikm"),
                case.hexField("salt"),
                case.hexField("info"),
                case.num("length").toInt(),
            )
            assertBytesEquals(case.hexField("okm"), okm, case.text("name"))
        }
    }

    @Test
    fun handshakeVector() {
        val doc = Vectors.load("handshake.json")
        val inputsJson = doc.obj("inputs")
        val expected = doc.obj("expected")
        val inputs = HandshakeInputs(
            proto = inputsJson.num("proto").toInt(),
            serverId = inputsJson.hexField("server_id"),
            deviceId = inputsJson.hexField("device_id"),
            serverIdentityPub = inputsJson.hexField("server_identity_pub"),
            deviceIdentityPub = inputsJson.hexField("device_identity_pub"),
            serverEphPub = inputsJson.hexField("server_eph_pub"),
            deviceEphPub = inputsJson.hexField("device_eph_pub"),
            serverNonce = inputsJson.hexField("server_nonce"),
            deviceNonce = inputsJson.hexField("device_nonce"),
            pairPolicy = PairingPolicy.entries.first { it.code == inputsJson.num("pairing_policy").toInt() },
        )

        // ECDH：用向量里的私有标量恢复并派生，锁定大端约定
        val serverPair = EcdhKeyPair.fromPrivate(inputsJson.hexField("server_eph_private"), inputs.serverEphPub)
        val sharedServer = serverPair.agree(inputs.deviceEphPub)
        assertBytesEquals(doc.hexField("shared_secret"), sharedServer)
        val devicePair = EcdhKeyPair.fromPrivate(inputsJson.hexField("device_eph_private"), inputs.deviceEphPub)
        assertBytesEquals(doc.hexField("shared_secret"), devicePair.agree(inputs.serverEphPub))

        val transcript = Handshake.buildTranscript(inputs)
        assertBytesEquals(expected.hexField("transcript"), transcript)
        assertEquals(expected.text("code"), Handshake.sixDigitCode(transcript))

        val secret = Handshake.pairingSecret(sharedServer, transcript)
        assertBytesEquals(expected.hexField("pairing_secret"), secret)
        val combined = Handshake.combinePsk(doc.hexField("stored_psk"), secret, transcript)
        assertBytesEquals(expected.hexField("combined_psk"), combined)

        val pairKeys = Handshake.derivePairKeys(combined, transcript)
        assertBytesEquals(expected.hexField("pair_key_c2s"), pairKeys.keyC2S)
        assertBytesEquals(expected.hexField("pair_key_s2c"), pairKeys.keyS2C)
        assertBytesEquals(expected.hexField("pair_salt_c2s"), pairKeys.saltC2S)
        assertBytesEquals(expected.hexField("pair_salt_s2c"), pairKeys.saltS2C)

        val session = Handshake.deriveSessionKeys(combined, inputs.deviceNonce, inputs.serverNonce)
        assertBytesEquals(expected.hexField("session_ctrl_key_c2s"), session.ctrlKeyC2S)
        assertBytesEquals(expected.hexField("session_ctrl_key_s2c"), session.ctrlKeyS2C)
        assertBytesEquals(expected.hexField("session_video_key"), session.videoKey)
        assertBytesEquals(expected.hexField("session_audio_key"), session.audioKey)
        assertBytesEquals(expected.hexField("session_ctrl_salt_c2s"), session.ctrlSaltC2S)
        assertBytesEquals(expected.hexField("session_ctrl_salt_s2c"), session.ctrlSaltS2C)
        assertBytesEquals(expected.hexField("session_video_salt"), session.videoSalt)
        assertBytesEquals(expected.hexField("session_audio_salt"), session.audioSalt)

        val proofC = Handshake.pairProof(combined, transcript, MessageType.PAIR_CONFIRM,
            expected.hexField("pair_confirm_body_no_proof"), true)
        assertBytesEquals(expected.hexField("proof_c"), proofC)
        val proofS = Handshake.pairProof(combined, transcript, MessageType.PAIR_RESULT,
            expected.hexField("pair_result_body_no_proof"), false)
        assertBytesEquals(expected.hexField("proof_s"), proofS)

        val proofAuth = Handshake.authProof(combined, inputs.deviceId,
            inputsJson.hexField("auth_nonce_c2"), inputs.serverNonce)
        assertBytesEquals(expected.hexField("proof_auth"), proofAuth)
    }

    @Test
    fun ecdsaVector() {
        val doc = Vectors.load("ecdsa.json")
        val publicKey = doc.hexField("public_key")
        val message = doc.text("message_utf8").toByteArray(Charsets.UTF_8)
        val signature = doc.hexField("signature_r_s")
        assertTrue(EcdsaKeyPair.verify(publicKey, message, signature))
        assertFalse(
            EcdsaKeyPair.verify(publicKey, message,
                signature.copyOf().also { it[0] = (it[0].toInt() xor 1).toByte() }),
        )
        assertBytesEquals(doc.hexField("fingerprint"), fingerprintOf(publicKey))
    }

    @Test
    fun controlFrameVectors() {
        val doc = Vectors.load("control_frames.json")
        val key = doc.hexField("key")
        val salt = doc.hexField("salt")
        val frames = doc.arr("frames")
        assertTrue(frames.size >= 10)

        for (item in frames) {
            val case = item.asMap()
            val name = case.text("name")
            val type = MessageType.fromCode(case.num("type").toInt())!!
            val encrypted = case.flag("encrypted")
            val seq = case.num("seq")
            val frame = case.hexField("hex")
            val plaintext = case.hexField("plaintext_hex")

            val header = ControlHeader.decode(frame)
            assertEquals(type, header.type, name)
            assertEquals(encrypted, header.encrypted, name)

            if (encrypted) {
                val opener = ControlOpener()
                opener.setEpoch(key, salt)
                val opened = opener.open(frame)
                assertBytesEquals(plaintext, opened.body, name)
                assertEquals(seq, opened.header.seq)

                val sealer = ControlSealer(key, salt)
                val dummy = byteArrayOf(0x20, 0x00, 0x01, 0x00, 0x02)
                var index = 1L
                while (index < seq) {
                    sealer.seal(MessageType.STREAM_CONFIG, dummy)
                    index++
                }
                assertBytesEquals(frame, sealer.seal(type, plaintext), name)

                assertThrowsStatus(Status.AUTH_FAILED) {
                    val tampered = frame.copyOf().also { it[it.size - 1] = (it[it.size - 1].toInt() xor 1).toByte() }
                    ControlOpener().also { it.setEpoch(key, salt) }.open(tampered)
                }
            } else {
                assertBytesEquals(plaintext, frame.copyOfRange(Protocol.CONTROL_HEADER_SIZE, frame.size), name)
            }

            // 消息层规范化：解码后重新编码必须与 plaintext 完全一致
            assertBytesEquals(plaintext, reencode(type, plaintext), name)
        }
    }

    @Test
    fun mediaFragmentVectors() {
        val doc = Vectors.load("media_packets.json")
        for (item in doc.arr("fragment_cases")) {
            val case = item.asMap()
            val frame = case.hexField("frame_hex")
            val fragments = fragmentFrame(
                case.num("session_tag"),
                case.num("first_seq"),
                case.num("frame_id"),
                PayloadType.fromCode(case.num("payload_type").toInt())!!,
                case.num("extra_flags").toInt(),
                frame,
                case.num("send_ts_us"),
            )
            val expected = case.arr("fragments")
            assertEquals(expected.size, fragments.size)
            val rebuilt = ArrayList<Byte>()
            for (i in expected.indices) {
                val e = expected[i].asMap()
                assertEquals(e.num("packet_seq"), fragments[i].header.packetSeq)
                assertEquals(e.num("frag_index").toInt(), fragments[i].header.fragIndex)
                assertEquals(e.num("frag_count").toInt(), fragments[i].header.fragCount)
                assertEquals(e.flag("marker"), fragments[i].header.marker)
                assertBytesEquals(e.hexField("payload_hex"), fragments[i].payload)
                fragments[i].payload.forEach { rebuilt.add(it) }
            }
            assertBytesEquals(frame, rebuilt.toByteArray())
        }
    }

    @Test
    fun mediaSealedVectors() {
        val doc = Vectors.load("media_packets.json")
        for (item in doc.arr("sealed_cases")) {
            val case = item.asMap()
            val key = case.hexField("key")
            val salt = case.hexField("salt")
            val plaintext = case.hexField("plaintext_hex")
            val datagram = case.hexField("datagram_hex")

            val header = MediaHeader(
                flags = case.num("flags").toInt(),
                sessionTag = case.num("session_tag"),
                packetSeq = case.num("packet_seq"),
                frameId = case.num("frame_id"),
                fragIndex = case.num("frag_index").toInt(),
                fragCount = case.num("frag_count").toInt(),
                sendTsUs = case.num("send_ts_us"),
            )
            assertBytesEquals(datagram, sealMediaPacket(header, plaintext, key, salt))

            val (openedHeader, opened) = openMediaPacket(datagram, key, salt)
            assertBytesEquals(plaintext, opened)
            assertEquals(header.sessionTag, openedHeader.sessionTag)
            assertEquals(header.frameId, openedHeader.frameId)

            assertThrowsStatus(Status.AUTH_FAILED) {
                val tampered = datagram.copyOf().also {
                    it[Media.HEADER_SIZE + 2] = (it[Media.HEADER_SIZE + 2].toInt() xor 1).toByte()
                }
                openMediaPacket(tampered, key, salt)
            }
        }
    }

    @Test
    fun feedbackVectors() {
        val doc = Vectors.load("feedback_packets.json")
        val key = doc.hexField("key")
        for (item in doc.arr("cases")) {
            val case = item.asMap()
            val packet = FeedbackPacket(
                type = FeedbackType.fromCode(case.num("type").toInt())!!,
                sessionTag = case.num("session_tag"),
                feedbackSeq = case.num("feedback_seq"),
                frameId = case.num("frame_id"),
                reason = case.num("reason").toInt(),
                bitmap = case.hexField("bitmap_hex"),
            )
            val expected = case.hexField("datagram_hex")
            assertBytesEquals(expected, encodeFeedbackPacket(packet, key), case.text("name"))

            val decoded = decodeFeedbackPacket(expected, key)
            assertEquals(packet.sessionTag, decoded.sessionTag)
            assertEquals(packet.feedbackSeq, decoded.feedbackSeq)
            assertBytesEquals(packet.bitmap, decoded.bitmap)

            assertThrowsStatus(Status.AUTH_FAILED) {
                decodeFeedbackPacket(
                    expected.copyOf().also { it[it.size - 1] = (it[it.size - 1].toInt() xor 1).toByte() },
                    key,
                )
            }
        }
    }

    @Test
    fun discoveryVectors() {
        val doc = Vectors.load("discovery.json")
        for (item in doc.arr("udp_cases")) {
            val case = item.asMap()
            val datagram = case.hexField("datagram_hex")
            val decoded = decodeDiscovery(datagram)
            assertEquals(DiscoveryType.fromCode(case.num("type").toInt()), decoded.type)
            assertEquals(case.num("request_id"), decoded.requestId)
            assertBytesEquals(case.hexField("server_id_hex"), decoded.serverId)
            assertEquals(case.text("alias"), decoded.alias)
            assertEquals(case.num("tcp_port").toInt(), decoded.tcpPort)
            assertBytesEquals(case.hexField("fingerprint_hex"), decoded.fingerprint)
            assertEquals(case.flag("consent"), decoded.consentRequired)
            assertBytesEquals(datagram, encodeDiscovery(decoded))
        }

        for (item in doc.arr("txt_cases")) {
            val case = item.asMap()
            val infoJson = case.obj("service_info")
            val info = Mdns.ServiceInfo(
                serverId = infoJson.hexField("server_id"),
                alias = infoJson.text("alias"),
                fingerprint = infoJson.hexField("fingerprint"),
                port = infoJson.num("port").toInt(),
                consentRequired = infoJson.flag("consent"),
                version = infoJson.num("version").toInt(),
            )
            val txt = Mdns.encodeTxtRdata(Mdns.toTxtRecords(info))
            assertBytesEquals(case.hexField("txt_hex"), txt)
            assertEquals(case.text("instance_label"), Mdns.instanceLabel(info))

            val parsed = assertNotNull(Mdns.fromTxtRecords(Mdns.decodeTxtRdata(txt)))
            assertBytesEquals(info.serverId, parsed.serverId)
            assertBytesEquals(info.fingerprint, parsed.fingerprint)
            assertEquals(info.port, parsed.port)
            assertEquals(info.alias, parsed.alias)
            assertEquals(info.consentRequired, parsed.consentRequired)
        }

        for (item in doc.arr("dns_name_cases")) {
            val case = item.asMap()
            val text = case.text("text")
            val encoded = Mdns.encodeDnsName(text)
            assertBytesEquals(case.hexField("hex"), encoded)
            val decoded = assertNotNull(Mdns.decodeDnsName(encoded, 0))
            assertEquals(text.removeSuffix("."), decoded.first)
        }
    }
}
