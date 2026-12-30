// 协议 V2 向量一致性测试（对应 shared-protocol/vectors/v2/*.json）
package com.lanscreen.protocol

import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertFalse
import kotlin.test.assertNotNull
import kotlin.test.assertTrue

class V2VectorsTest {
    private fun intList(value: Any?): List<Int> = value.asList().map { it.asLong().toInt() }

    private fun hexList(value: Any?): List<ByteArray> = value.asList().map { it.hexBytes() }

    @Test
    fun handshakeV2Vector() {
        val doc = Vectors.load("v2/handshake_v2.json")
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
        assertEquals(2, inputs.proto)

        val serverPair = EcdhKeyPair.fromPrivate(
            inputsJson.hexField("server_eph_private"), inputs.serverEphPub,
        )
        val serverShared = serverPair.agree(inputs.deviceEphPub)
        assertBytesEquals(doc.hexField("shared_secret"), serverShared)

        val transcript = Handshake.buildTranscript(inputs)
        assertBytesEquals(expected.hexField("transcript"), transcript)
        assertEquals(expected.text("code"), Handshake.sixDigitCode(transcript))

        val secret = Handshake.pairingSecret(serverShared, transcript)
        assertBytesEquals(expected.hexField("pairing_secret"), secret)
        val combined = Handshake.combinePsk(doc.hexField("stored_psk"), secret, transcript)
        assertBytesEquals(expected.hexField("combined_psk"), combined)
        val pairKeys = Handshake.derivePairKeys(combined, transcript)
        assertBytesEquals(expected.hexField("pair_key_c2s"), pairKeys.keyC2S)
        assertBytesEquals(expected.hexField("pair_key_s2c"), pairKeys.keyS2C)
        assertBytesEquals(expected.hexField("pair_salt_c2s"), pairKeys.saltC2S)
        assertBytesEquals(expected.hexField("pair_salt_s2c"), pairKeys.saltS2C)

        val salt = concat(inputs.deviceNonce, inputs.serverNonce)
        val material = Crypto.hkdfSha256(
            combined, salt, "LanScreen-Session-v2".toByteArray(Charsets.US_ASCII), 208,
        )
        assertEquals(208, material.size)
        assertBytesEquals(expected.hexField("session_material_208_hex"), material)

        val session = Handshake.deriveSessionKeys(
            combined, inputs.deviceNonce, inputs.serverNonce, 2,
        )
        assertBytesEquals(expected.hexField("session_ctrl_key_c2s"), session.ctrlKeyC2S)
        assertBytesEquals(expected.hexField("session_ctrl_key_s2c"), session.ctrlKeyS2C)
        assertBytesEquals(expected.hexField("session_video_key"), session.videoKey)
        assertBytesEquals(expected.hexField("session_audio_key"), session.audioKey)
        assertBytesEquals(expected.hexField("session_ctrl_salt_c2s"), session.ctrlSaltC2S)
        assertBytesEquals(expected.hexField("session_ctrl_salt_s2c"), session.ctrlSaltS2C)
        assertBytesEquals(expected.hexField("session_video_salt"), session.videoSalt)
        assertBytesEquals(expected.hexField("session_audio_salt"), session.audioSalt)
        assertBytesEquals(expected.hexField("session_fec_key"), session.fecKey)
        assertBytesEquals(expected.hexField("session_fec_salt"), session.fecSalt)
        assertBytesEquals(material.copyOfRange(144, 176), session.fecKey)
        assertBytesEquals(material.copyOfRange(176, 180), session.fecSalt)

        val sessionV1 = Handshake.deriveSessionKeys(combined, inputs.deviceNonce, inputs.serverNonce)
        assertTrue(sessionV1.fecKey.isEmpty())
        assertTrue(sessionV1.fecSalt.isEmpty())
        assertBytesNotEquals(session.videoKey, sessionV1.videoKey)

        val proofC = Handshake.pairProof(
            combined, transcript, MessageType.PAIR_CONFIRM,
            expected.hexField("pair_confirm_body_no_proof"), true,
        )
        assertBytesEquals(expected.hexField("proof_c"), proofC)
        val proofS = Handshake.pairProof(
            combined, transcript, MessageType.PAIR_RESULT,
            expected.hexField("pair_result_body_no_proof"), false,
        )
        assertBytesEquals(expected.hexField("proof_s"), proofS)
        val proofAuth = Handshake.authProof(
            combined, inputs.deviceId, inputsJson.hexField("auth_nonce_c2"), inputs.serverNonce,
        )
        assertBytesEquals(expected.hexField("proof_auth"), proofAuth)
    }

    @Test
    fun controlFramesV2Vector() {
        val doc = Vectors.load("v2/control_frames_v2.json")
        val key = doc.hexField("key")
        val salt = doc.hexField("salt")
        val frames = doc.arr("frames")
        assertTrue(frames.size >= 6)

        for (item in frames) {
            val c = item.asMap()
            val name = c.text("name")
            val type = MessageType.fromCode(c.num("type").toInt())!!
            val encrypted = c.flag("encrypted")
            val seq = c.num("seq")
            val frame = c.hexField("hex")
            val plaintext = c.hexField("plaintext_hex")

            val header = ControlHeader.decode(frame)
            assertEquals(type, header.type, name)
            assertEquals(encrypted, header.encrypted, name)
            assertEquals(if (encrypted) 2 else 1, header.version, name)

            if (encrypted) {
                assertEquals(seq, header.seq, name)
                val opener = ControlOpener()
                opener.setEpoch(key, salt)
                val opened = opener.open(frame)
                assertBytesEquals(plaintext, opened.body, name)
                assertEquals(seq, opened.header.seq)
                assertEquals(2, opened.header.version)

                val sealer = ControlSealer(key, salt)
                sealer.setVersion(Protocol.PROTO_V2)
                val dummy = byteArrayOf(0x20, 0x00, 0x01, 0x00, 0x01)
                var s = 1L
                while (s < seq) {
                    sealer.seal(MessageType.STREAM_CONFIG, dummy)
                    s++
                }
                assertBytesEquals(frame, sealer.seal(type, plaintext), name)

                val tampered = frame.copyOf().also { it[it.size - 1] = (it[it.size - 1].toInt() xor 1).toByte() }
                val tamperOpener = ControlOpener()
                tamperOpener.setEpoch(key, salt)
                assertThrowsStatus(Status.AUTH_FAILED) { tamperOpener.open(tampered) }
            } else {
                assertEquals(1, header.version)
                assertEquals(0L, header.seq)
                assertBytesEquals(plaintext, frame.copyOfRange(Protocol.CONTROL_HEADER_SIZE, frame.size))
                val sealer = ControlSealer()
                assertBytesEquals(frame, sealer.sealPlaintext(type, plaintext), name)
                val r = TlvReader(plaintext)
                assertEquals(1, r.u16(Tag.PROTO_MIN))
                assertEquals(2, r.u16(Tag.PROTO_MAX))
            }

            when (name) {
                "stream_config_stats_interval_200" -> {
                    val config = Codec.decodeStreamConfig(plaintext)
                    assertEquals(VideoCodec.HEVC, config.codec)
                    assertEquals(1920, config.width)
                    assertEquals(1080, config.height)
                    assertEquals(60, config.fps)
                    assertEquals(16000L, config.bitrateKbps)
                    assertEquals(200, config.statsIntervalMs)
                    assertEquals(0, config.qosAction)
                }
                "stream_config_ack_qos_degrade_fps" -> {
                    val ack = Codec.decodeStreamConfigAck(plaintext)
                    assertEquals(200, ack.actual.statsIntervalMs)
                    assertEquals(2, ack.actual.qosAction)
                    assertEquals(30, ack.actual.fps)
                    assertEquals(4000L, ack.actual.bitrateKbps)
                }
                "stream_start_qos_degrade_resolution" -> {
                    val start = Codec.decodeStreamStart(plaintext)
                    assertEquals(99L, start.sessionTag)
                    assertEquals(200, start.config.statsIntervalMs)
                    assertEquals(3, start.config.qosAction)
                    assertEquals(VideoCodec.H264, start.config.codec)
                    assertEquals(1280, start.config.width)
                    assertEquals(720, start.config.height)
                    assertEquals(24, start.config.fps)
                    assertEquals(2000L, start.config.bitrateKbps)
                }
                "ping_encrypted_v2" -> {
                    assertEquals(1111L, Codec.decodePing(plaintext).t0Us)
                }
            }
        }
    }

    @Test
    fun streamConfigOptionalTagsAndVersionAcceptance() {
        val base = StreamConfig(
            codec = VideoCodec.HEVC,
            width = 1920,
            height = 1080,
            fps = 60,
            bitrateKbps = 16000,
            gopMs = 2000,
            rc = RateControl.CBR,
            quality = 3,
            audio = false,
            scale = ScaleMode.FIT,
            rotation = 0,
        )
        val defaultBytes = Codec.encodeStreamConfig(base)
        val defaultReader = TlvReader(defaultBytes)
        assertFalse(defaultReader.has(Tag.STATS_INTERVAL_MS))
        assertFalse(defaultReader.has(Tag.QOS_ACTION))
        val decodedDefault = Codec.decodeStreamConfig(defaultBytes)
        assertEquals(500, decodedDefault.statsIntervalMs)
        assertEquals(0, decodedDefault.qosAction)

        val v2 = base.copy(statsIntervalMs = 200, qosAction = 3)
        val v2Bytes = Codec.encodeStreamConfig(v2)
        val v2Reader = TlvReader(v2Bytes)
        assertTrue(v2Reader.has(Tag.STATS_INTERVAL_MS))
        assertTrue(v2Reader.has(Tag.QOS_ACTION))
        val decodedV2 = Codec.decodeStreamConfig(v2Bytes)
        assertEquals(200, decodedV2.statsIntervalMs)
        assertEquals(3, decodedV2.qosAction)

        assertFalse(Codec.isValidStreamConfig(base.copy(statsIntervalMs = 49)))
        assertFalse(Codec.isValidStreamConfig(base.copy(statsIntervalMs = 2001)))
        assertFalse(Codec.isValidStreamConfig(base.copy(qosAction = 4)))
        assertTrue(Codec.isValidStreamConfig(base.copy(statsIntervalMs = 50, qosAction = 0)))
        assertTrue(Codec.isValidStreamConfig(base.copy(statsIntervalMs = 2000, qosAction = 3)))

        // 解码越界取默认
        val outOfRange = TlvWriter()
        outOfRange.putU8(Tag.CODEC, 1)
        outOfRange.putU16(Tag.WIDTH, 1280)
        outOfRange.putU16(Tag.HEIGHT, 720)
        outOfRange.putU8(Tag.FPS, 30)
        outOfRange.putU32(Tag.BITRATE_KBPS, 4000)
        outOfRange.putU16(Tag.STATS_INTERVAL_MS, 10)
        outOfRange.putU8(Tag.QOS_ACTION, 7)
        val decodedBad = Codec.decodeStreamConfig(outOfRange.toByteArray())
        assertEquals(500, decodedBad.statsIntervalMs)
        assertEquals(0, decodedBad.qosAction)

        // Version 接受 1/2，拒绝 0/3/9
        val header = ControlHeader(MessageType.PING, 0, 0, 0, 0, Protocol.PROTO_V2)
        val headerBytes = header.encode()
        assertEquals(2, ControlHeader.decode(headerBytes).version)
        for (bad in listOf(0, 3, 9)) {
            assertThrowsStatus(Status.BAD_VERSION) {
                ControlHeader.decode(headerBytes.copyOf().also { it[2] = bad.toByte() })
            }
        }
        val mh = MediaHeader(
            flags = Media.withPayloadType(MediaFlag.KEYFRAME, PayloadType.H264),
            sessionTag = 1, packetSeq = 2, frameId = 3, fragIndex = 0, fragCount = 1, sendTsUs = 4,
            version = Protocol.PROTO_V2,
        )
        val mhBytes = mh.encode()
        assertEquals(2, MediaHeader.decode(mhBytes).version)
        for (bad in listOf(0, 3, 9)) {
            assertThrowsStatus(Status.BAD_VERSION) {
                MediaHeader.decode(mhBytes.copyOf().also { it[2] = bad.toByte() })
            }
        }
    }

    @Test
    fun mediaPacketsV2Vector() {
        val doc = Vectors.load("v2/media_packets_v2.json")
        for (item in doc.arr("fragment_cases")) {
            val c = item.asMap()
            val version = c.num("version").toInt()
            val frame = c.hexField("frame_hex")
            val fragments = fragmentFrame(
                sessionTag = c.num("session_tag"),
                firstPacketSeq = c.num("first_seq"),
                frameId = c.num("frame_id"),
                type = PayloadType.fromCode(c.num("payload_type").toInt())!!,
                extraFlags = c.num("extra_flags").toInt(),
                frame = frame,
                sendTsUs = c.num("send_ts_us"),
                version = version,
            )
            val expected = c.arr("fragments").map { it.asMap() }
            assertEquals(expected.size, fragments.size)
            val rebuilt = ByteArray(frame.size)
            var offset = 0
            for (i in expected.indices) {
                val e = expected[i]
                val fragment = fragments[i]
                assertEquals(2, fragment.header.version)
                assertEquals(2, fragment.header.encode()[2].toInt())
                assertEquals(e.num("packet_seq"), fragment.header.packetSeq)
                assertEquals(e.num("frag_index").toInt(), fragment.header.fragIndex)
                assertEquals(e.num("frag_count").toInt(), fragment.header.fragCount)
                assertEquals(e.flag("marker"), fragment.header.marker)
                assertBytesEquals(e.hexField("payload_hex"), fragment.payload)
                System.arraycopy(fragment.payload, 0, rebuilt, offset, fragment.payload.size)
                offset += fragment.payload.size
            }
            assertBytesEquals(frame, rebuilt)
        }

        for (item in doc.arr("sealed_cases")) {
            val c = item.asMap()
            val key = c.hexField("key")
            val salt = c.hexField("salt")
            val plaintext = c.hexField("plaintext_hex")
            val datagram = c.hexField("datagram_hex")
            val retransmitDatagram = c.hexField("retransmit_datagram_hex")
            val retransmitAad = c.hexField("retransmit_aad_hex")
            val version = c.num("version").toInt()
            assertEquals(2, version)
            val header = MediaHeader(
                flags = c.num("flags").toInt(),
                sessionTag = c.num("session_tag"),
                packetSeq = c.num("packet_seq"),
                frameId = c.num("frame_id"),
                fragIndex = c.num("frag_index").toInt(),
                fragCount = c.num("frag_count").toInt(),
                sendTsUs = c.num("send_ts_us"),
                version = version,
            )
            assertBytesEquals(datagram, sealMediaPacket(header, plaintext, key, salt))

            val (openedHeader, opened) = openMediaPacket(datagram, key, salt)
            assertBytesEquals(plaintext, opened)
            assertEquals(2, openedHeader.version)
            assertTrue(openedHeader.encrypted)
            assertFalse(openedHeader.retransmit)

            assertEquals(
                (datagram[3].toInt() or MediaFlag.RETRANSMIT).toByte(),
                retransmitDatagram[3],
            )
            assertBytesEquals(
                datagram.copyOfRange(Media.HEADER_SIZE, datagram.size),
                retransmitDatagram.copyOfRange(Media.HEADER_SIZE, retransmitDatagram.size),
            )
            assertBytesEquals(datagram.copyOfRange(0, Media.HEADER_SIZE), retransmitAad)

            val rtxHeader = header.copy(flags = header.flags or MediaFlag.RETRANSMIT)
            assertBytesEquals(retransmitDatagram, sealMediaPacket(rtxHeader, plaintext, key, salt))

            val (rtxOpenedHeader, rtxOpened) = openMediaPacket(retransmitDatagram, key, salt)
            assertBytesEquals(plaintext, rtxOpened)
            assertTrue(rtxOpenedHeader.retransmit)
            assertEquals(2, rtxOpenedHeader.version)

            // 仅把原线包 flags 置 bit3（不重封）也能打开（AAD 掩码）
            val wireRtx = datagram.copyOf().also { it[3] = (it[3].toInt() or MediaFlag.RETRANSMIT).toByte() }
            val (_, wireOpened) = openMediaPacket(wireRtx, key, salt)
            assertBytesEquals(plaintext, wireOpened)

            val tampered = retransmitDatagram.copyOf().also {
                it[Media.HEADER_SIZE + 1] = (it[Media.HEADER_SIZE + 1].toInt() xor 1).toByte()
            }
            assertThrowsStatus(Status.AUTH_FAILED) { openMediaPacket(tampered, key, salt) }
        }

        val fecCase = doc.obj("fec_packet_case")
        val datagram = fecCase.hexField("datagram_hex")
        val flagsByte = fecCase.num("header_flags_byte").toInt()
        assertEquals(0xA0, flagsByte)
        val header = MediaHeader.decode(datagram)
        assertEquals(2, header.version)
        assertEquals(flagsByte, header.flags)
        assertTrue(header.fec)
        assertFalse(header.encrypted)
        assertEquals(PayloadType.H264, header.payloadType)
        assertEquals(77L, header.sessionTag)
        assertEquals(500L, header.packetSeq)
        assertEquals(10L, header.frameId)
        assertEquals(0, header.fragIndex)
        assertEquals(3, header.fragCount)
        assertEquals(2000L, header.sendTsUs)
        val payload = datagram.copyOfRange(Media.HEADER_SIZE, datagram.size)
        val params = Fec.decodePrefix(payload)
        assertEquals(Fec.GroupParams(4, 1, 0, 3, 16, 16), params)
        assertEquals(Fec.PARITY_PREFIX_SIZE + params.shardLen, payload.size)
    }

    @Test
    fun mediaAadMaskV1Unchanged() {
        val key = ByteArray(32) { 0x51 }
        val salt = byteArrayOf(0x61, 0x62, 0x63, 0x64)
        val plain = ByteArray(100) { 0xA0.toByte() }
        val base = MediaHeader(
            flags = Media.withPayloadType(MediaFlag.KEYFRAME, PayloadType.H264),
            sessionTag = 77, packetSeq = 4242, frameId = 10, fragIndex = 0, fragCount = 1,
            sendTsUs = 1000,
        )

        // V1：AAD 含 RETRANSMIT 位
        val v1 = base.copy(version = Protocol.PROTO_V1)
        val v1Rtx = v1.copy(flags = v1.flags or MediaFlag.RETRANSMIT)
        val sealedV1 = sealMediaPacket(v1, plain, key, salt)
        val sealedV1Rtx = sealMediaPacket(v1Rtx, plain, key, salt)
        assertFalse(sealedV1.contentEquals(sealedV1Rtx))
        assertBytesEquals(
            sealedV1.copyOfRange(24, sealedV1.size - 16),
            sealedV1Rtx.copyOfRange(24, sealedV1Rtx.size - 16),
        )
        assertBytesNotEquals(
            sealedV1.copyOfRange(sealedV1.size - 16, sealedV1.size),
            sealedV1Rtx.copyOfRange(sealedV1Rtx.size - 16, sealedV1Rtx.size),
        )
        val v1WireRtx = sealedV1.copyOf().also { it[3] = (it[3].toInt() or MediaFlag.RETRANSMIT).toByte() }
        assertThrowsStatus(Status.AUTH_FAILED) { openMediaPacket(v1WireRtx, key, salt) }
        val (v1OpenedHeader, _) = openMediaPacket(sealedV1Rtx, key, salt)
        assertTrue(v1OpenedHeader.retransmit)

        // V2：AAD 掩掉 bit3，原包与重传包密文+tag 完全一致
        val v2 = base.copy(version = Protocol.PROTO_V2)
        val v2Rtx = v2.copy(flags = v2.flags or MediaFlag.RETRANSMIT)
        val sealedV2 = sealMediaPacket(v2, plain, key, salt)
        val sealedV2Rtx = sealMediaPacket(v2Rtx, plain, key, salt)
        assertBytesEquals(
            sealedV2.copyOfRange(24, sealedV2.size),
            sealedV2Rtx.copyOfRange(24, sealedV2Rtx.size),
        )
        assertEquals(
            (sealedV2[3].toInt() or MediaFlag.RETRANSMIT).toByte(),
            sealedV2Rtx[3],
        )
        val v2WireRtx = sealedV2.copyOf().also { it[3] = (it[3].toInt() or MediaFlag.RETRANSMIT).toByte() }
        val (v2OpenedHeader, v2Opened) = openMediaPacket(v2WireRtx, key, salt)
        assertBytesEquals(plain, v2Opened)
        assertTrue(v2OpenedHeader.retransmit)

        // V2 改其它 flag 位仍 AuthFailed
        val v2Tampered = sealedV2.copyOf().also {
            it[3] = (it[3].toInt() xor MediaFlag.KEYFRAME).toByte()
        }
        assertThrowsStatus(Status.AUTH_FAILED) { openMediaPacket(v2Tampered, key, salt) }
    }

    @Test
    fun feedbackPacketsV2Vector() {
        val doc = Vectors.load("v2/feedback_packets_v2.json")
        val key = doc.hexField("key")
        val cases = doc.arr("cases")
        assertTrue(cases.size >= 5)
        for (item in cases) {
            val c = item.asMap()
            val name = c.text("name")
            val packet = FeedbackPacket(
                type = FeedbackType.fromCode(c.num("type").toInt())!!,
                sessionTag = c.num("session_tag"),
                feedbackSeq = c.num("feedback_seq"),
                frameId = c.num("frame_id"),
                reason = c.num("reason").toInt(),
                bitmap = c.hexField("bitmap_hex"),
                version = c.num("version").toInt(),
            )
            val expected = c.hexField("datagram_hex")
            val encoded = encodeFeedbackPacket(packet, key)
            assertBytesEquals(expected, encoded, name)
            assertEquals(packet.version, encoded[2].toInt() and 0xFF)

            val decoded = decodeFeedbackPacket(expected, key)
            assertEquals(packet.type, decoded.type, name)
            assertEquals(packet.version, decoded.version, name)
            assertEquals(packet.sessionTag, decoded.sessionTag, name)
            assertEquals(packet.feedbackSeq, decoded.feedbackSeq, name)
            assertEquals(packet.frameId, decoded.frameId, name)
            assertEquals(packet.reason, decoded.reason, name)
            assertBytesEquals(packet.bitmap, decoded.bitmap, name)
            assertBytesEquals(expected, encodeFeedbackPacket(decoded, key), name)

            val tampered = expected.copyOf().also {
                it[it.size - 1] = (it[it.size - 1].toInt() xor 1).toByte()
            }
            assertThrowsStatus(Status.AUTH_FAILED) { decodeFeedbackPacket(tampered, key) }

            if (name == "stats_fast_v2") {
                assertEquals(18, decoded.bitmap.size)
                val r = ByteReader(decoded.bitmap)
                val fields = c.obj("payload_fields")
                assertEquals(fields.num("loss_permille").toInt(), r.u16())
                assertEquals(fields.num("interval_lost"), r.u32())
                assertEquals(fields.num("interval_recv"), r.u32())
                assertEquals(fields.num("jitter_scaled").toInt(), r.u16())
                assertEquals(fields.num("trend_delay_ms").toInt(), r.i16())
                assertEquals(fields.num("decode_ms_avg").toInt(), r.u16())
                assertEquals(fields.num("buffer_frames").toInt(), r.u16())
                assertTrue(r.atEnd())
                assertEquals(-7, fields.num("trend_delay_ms").toInt())
            } else if (name == "stats_fast_v1_empty") {
                assertEquals(1, decoded.version)
                assertTrue(decoded.bitmap.isEmpty())
            }
        }
    }

    @Test
    fun feedbackValidationRules() {
        val key = ByteArray(32) { 0x3C }
        assertThrowsStatus(Status.BAD_VERSION) {
            encodeFeedbackPacket(
                FeedbackPacket(FeedbackType.KEYFRAME_REQUEST, 1, 1, 1, 2, ByteArray(0), 3),
                key,
            )
        }
        assertThrowsStatus(Status.BAD_VERSION) {
            encodeFeedbackPacket(
                FeedbackPacket(FeedbackType.KEYFRAME_REQUEST, 1, 1, 1, 2, ByteArray(0), 0),
                key,
            )
        }
        // StatsFast 空或 18B
        assertTrue(
            encodeFeedbackPacket(
                FeedbackPacket(FeedbackType.STATS_FAST, 1, 1, 1, 0, ByteArray(0), 2), key,
            ).isNotEmpty(),
        )
        assertTrue(
            encodeFeedbackPacket(
                FeedbackPacket(FeedbackType.STATS_FAST, 1, 1, 1, 0, ByteArray(18) { 1 }, 2), key,
            ).isNotEmpty(),
        )
        for (len in listOf(5, 17, 19)) {
            assertThrowsStatus(Status.BAD_LENGTH) {
                encodeFeedbackPacket(
                    FeedbackPacket(FeedbackType.STATS_FAST, 1, 1, 1, 0, ByteArray(len) { 1 }, 2), key,
                )
            }
        }
        assertThrowsStatus(Status.OUT_OF_RANGE) {
            encodeFeedbackPacket(
                FeedbackPacket(FeedbackType.KEYFRAME_REQUEST, 1, 1, 1, 1, byteArrayOf(1), 2), key,
            )
        }
        assertThrowsStatus(Status.OUT_OF_RANGE) {
            encodeFeedbackPacket(FeedbackPacket(FeedbackType.NACK, 1, 1, 1, 0, ByteArray(0), 2), key)
        }

        fun forge(version: Int, type: Int, reason: Int, bitmap: ByteArray): ByteArray {
            val w = ByteWriter()
            w.u16(Protocol.FEEDBACK_MAGIC)
            w.u8(version)
            w.u8(type)
            w.u32(7L)
            w.u32(1L)
            w.u32(1L)
            w.u16(bitmap.size)
            w.u16(reason)
            w.bytes(bitmap)
            val body = w.toByteArray()
            val mac = Crypto.hmacSha256(key, body)
            return concat(body, mac.copyOfRange(0, Feedback.HMAC_SIZE))
        }

        assertThrowsStatus(Status.BAD_VERSION) { decodeFeedbackPacket(forge(0, 3, 0, ByteArray(0)), key) }
        assertThrowsStatus(Status.BAD_VERSION) { decodeFeedbackPacket(forge(3, 3, 0, ByteArray(0)), key) }
        assertThrowsStatus(Status.BAD_LENGTH) { decodeFeedbackPacket(forge(2, 3, 0, ByteArray(5)), key) }
        assertThrowsStatus(Status.BAD_LENGTH) { decodeFeedbackPacket(forge(2, 3, 0, ByteArray(19)), key) }
        decodeFeedbackPacket(forge(2, 3, 0, ByteArray(0)), key)
        decodeFeedbackPacket(forge(2, 3, 0, ByteArray(18)), key)
        assertThrowsStatus(Status.BAD_LENGTH) { decodeFeedbackPacket(forge(2, 2, 2, ByteArray(2)), key) }
        assertThrowsStatus(Status.BAD_LENGTH) { decodeFeedbackPacket(forge(2, 1, 0, ByteArray(0)), key) }
    }

    @Test
    fun statsSnapshotAndTimestampWrap() {
        val snap = StatsSnapshot(
            intervalMs = 500, lostPackets = 3, renderFps = 60, rttMs = 5,
            sendKbps = 12000, encoderMs = 2, queueMs = 1,
        )
        val v1Bytes = Codec.encodeStatsSnapshot(snap)
        assertFalse(TlvReader(v1Bytes).has(Tag.ENCODER_OUT_KBPS))
        assertEquals(0L, Codec.decodeStatsSnapshot(v1Bytes).encoderOutKbps)
        assertBytesEquals(v1Bytes, Codec.encodeStatsSnapshot(Codec.decodeStatsSnapshot(v1Bytes)))

        val v2 = snap.copy(encoderOutKbps = 14500)
        val v2Bytes = Codec.encodeStatsSnapshot(v2)
        assertTrue(TlvReader(v2Bytes).has(Tag.ENCODER_OUT_KBPS))
        assertEquals(14500L, Codec.decodeStatsSnapshot(v2Bytes).encoderOutKbps)
        assertBytesEquals(v2Bytes, Codec.encodeStatsSnapshot(Codec.decodeStatsSnapshot(v2Bytes)))

        val doc = Vectors.load("v2/timestamp_wrap.json")
        val seq = doc.arr("seq_u32").map { it.asLong() and 0xFFFFFFFFL }
        val expected = doc.arr("expected_u64").map { it.asLong() }
        assertEquals(seq.size, expected.size)
        var epochHigh = 0L
        var prev = 0L
        for (i in seq.indices) {
            val cur = seq[i]
            if (i > 0 && cur < prev && prev - cur > 0x80000000L) epochHigh += 0x100000000L
            assertEquals(expected[i], epochHigh + cur, "index $i")
            prev = cur
        }
    }
}
