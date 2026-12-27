// 控制消息编解码测试
package com.lanscreen.protocol

import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertFalse
import kotlin.test.assertNull
import kotlin.test.assertTrue

class CodecTest {
    private fun fixed(count: Int, value: Int) = ByteArray(count) { value.toByte() }

    private fun pub(seed: Int) = ByteArray(65) { seed.toByte() }.also { it[0] = 0x04 }

    private fun sampleConfig() = StreamConfig(
        codec = VideoCodec.HEVC,
        width = 1920,
        height = 1080,
        fps = 60,
        bitrateKbps = 16000,
        gopMs = 2000,
        rc = RateControl.VBR,
        quality = 4,
        audio = true,
        scale = ScaleMode.FILL,
        rotation = 90,
    )

    private fun assertConfig(expected: StreamConfig, actual: StreamConfig) {
        assertEquals(expected.codec, actual.codec)
        assertEquals(expected.width, actual.width)
        assertEquals(expected.height, actual.height)
        assertEquals(expected.fps, actual.fps)
        assertEquals(expected.bitrateKbps, actual.bitrateKbps)
        assertEquals(expected.gopMs, actual.gopMs)
        assertEquals(expected.rc, actual.rc)
        assertEquals(expected.quality, actual.quality)
        assertEquals(expected.audio, actual.audio)
        assertEquals(expected.scale, actual.scale)
        assertEquals(expected.rotation, actual.rotation)
    }

    @Test
    fun controlHeaderRoundtrip() {
        val header = ControlHeader(MessageType.STREAM_CONFIG, 123, 77,
            ControlFlag.ENCRYPTED or ControlFlag.ACK_REQ)
        val bytes = header.encode()
        assertEquals(16, bytes.size)
        val decoded = ControlHeader.decode(bytes)
        assertEquals(header, decoded)
        assertTrue(decoded.encrypted)

        assertThrowsStatus(Status.BAD_MAGIC) {
            ControlHeader.decode(bytes.copyOf().also { it[0] = 0 })
        }
        assertThrowsStatus(Status.BAD_VERSION) {
            ControlHeader.decode(bytes.copyOf().also { it[2] = 9 })
        }
        assertThrowsStatus(Status.BAD_TYPE) {
            ControlHeader.decode(bytes.copyOf().also { it[3] = 0x55 })
        }
        assertThrowsStatus(Status.BAD_LENGTH) {
            ControlHeader.decode(bytes.copyOf().also { it[12] = 0x80.toByte() })
        }
        assertThrowsStatus(Status.TRUNCATED) { ControlHeader.decode(bytes.copyOf(15)) }
    }

    @Test
    fun helloRoundtrip() {
        val hello = Hello(
            deviceId = fixed(16, 0x11),
            ephPub = pub(0x21),
            nonce = fixed(16, 0x31),
            mediaPort = 47822,
            identityPub = pub(0x41),
        )
        val body = Codec.encodeHello(hello)
        val decoded = Codec.decodeHello(body)
        assertBytesEquals(hello.deviceId, decoded.deviceId)
        assertBytesEquals(hello.ephPub, decoded.ephPub)
        assertBytesEquals(hello.identityPub, decoded.identityPub)
        assertEquals(47822, decoded.mediaPort)
        assertBytesEquals(body, Codec.encodeHello(decoded))
    }

    @Test
    fun helloAckRoundtrip() {
        val ack = HelloAck(
            serverId = fixed(16, 0x51),
            ephPub = pub(0x61),
            nonce = fixed(16, 0x71),
            identityPub = pub(0x81),
            identitySig = fixed(64, 0x91),
            fingerprint = fixed(32, 0xA1),
            pairingPolicy = PairingPolicy.PIN,
            feedbackPort = 47824,
        )
        val body = Codec.encodeHelloAck(ack)
        val decoded = Codec.decodeHelloAck(body)
        assertBytesEquals(ack.identitySig, decoded.identitySig)
        assertBytesEquals(ack.fingerprint, decoded.fingerprint)
        assertEquals(PairingPolicy.PIN, decoded.pairingPolicy)
        assertEquals(47824, decoded.feedbackPort)
        assertBytesEquals(body, Codec.encodeHelloAck(decoded))
    }

    @Test
    fun pairAndAuthRoundtrip() {
        val confirm = PairConfirm(
            deviceId = fixed(16, 1),
            deviceName = "客厅电视",
            model = "TV-9000",
            appVersion = "1.2.3",
            androidSdk = 28,
            caps = Capability.H264_DEC or Capability.H265_DEC,
            sasAck = true,
            proof = fixed(32, 0xAB),
        )
        val confirmBody = Codec.encodePairConfirm(confirm)
        val decodedConfirm = Codec.decodePairConfirm(confirmBody)
        assertEquals("客厅电视", decodedConfirm.deviceName)
        assertEquals(28, decodedConfirm.androidSdk)
        assertTrue(decodedConfirm.sasAck)
        assertBytesEquals(confirmBody, Codec.encodePairConfirm(decodedConfirm))

        val result = PairResult(
            serverId = fixed(16, 2),
            alias = "PC-ABC123",
            model = "Laptop",
            caps = Capability.H264_ENC,
            trusted = true,
            proof = fixed(32, 0xCD),
        )
        val resultBody = Codec.encodePairResult(result)
        val decodedResult = Codec.decodePairResult(resultBody)
        assertTrue(decodedResult.trusted)
        assertBytesEquals(resultBody, Codec.encodePairResult(decodedResult))

        val authReq = AuthReq(
            deviceId = fixed(16, 3),
            nonce = fixed(16, 4),
            caps = Capability.H264_DEC,
            mediaPort = 50000,
            proof = fixed(32, 5),
        )
        val authReqBody = Codec.encodeAuthReq(authReq)
        val decodedReq = Codec.decodeAuthReq(authReqBody)
        assertEquals(50000, decodedReq.mediaPort)
        assertBytesEquals(authReqBody, Codec.encodeAuthReq(decodedReq))

        val authOk = AuthOk(
            sessionId = 42,
            sessionTag = 7,
            capsGranted = Capability.H264_DEC,
            resumeToken = fixed(16, 6),
            serverTimeMs = 123456789,
            maxBitrateKbps = 50000,
            feedbackPort = 47824,
        )
        val authOkBody = Codec.encodeAuthOk(authOk)
        val decodedOk = Codec.decodeAuthOk(authOkBody)
        assertEquals(42L, decodedOk.sessionId)
        assertEquals(7L, decodedOk.sessionTag)
        assertBytesEquals(authOkBody, Codec.encodeAuthOk(decodedOk))

        val authFail = AuthFail(ErrorCode.CONSENT_DENIED.code, "用户拒绝", 5000)
        val failBody = Codec.encodeAuthFail(authFail)
        val decodedFail = Codec.decodeAuthFail(failBody)
        assertEquals(0x1003, decodedFail.errorCode)
        assertEquals(5000L, decodedFail.retryAfterMs)
        assertBytesEquals(failBody, Codec.encodeAuthFail(decodedFail))
    }

    @Test
    fun streamControlRoundtrip() {
        val config = sampleConfig()
        val configBody = Codec.encodeStreamConfig(config)
        assertConfig(config, Codec.decodeStreamConfig(configBody))
        assertBytesEquals(configBody, Codec.encodeStreamConfig(Codec.decodeStreamConfig(configBody)))

        val ack = StreamConfigAck(config, ErrorCode.UNSUPPORTED_CODEC.code, "HEVC 不可用")
        val ackBody = Codec.encodeStreamConfigAck(ack)
        val decodedAck = Codec.decodeStreamConfigAck(ackBody)
        assertConfig(config, decodedAck.actual)
        assertEquals(0x1008, decodedAck.errorCode)
        assertBytesEquals(ackBody, Codec.encodeStreamConfigAck(decodedAck))

        val start = StreamStart(99, config)
        val startBody = Codec.encodeStreamStart(start)
        assertEquals(99L, Codec.decodeStreamStart(startBody).sessionTag)
        assertBytesEquals(startBody, Codec.encodeStreamStart(Codec.decodeStreamStart(startBody)))

        assertEquals(4, Codec.decodeStreamStop(Codec.encodeStreamStop(StreamStop(4))).reason)
        assertEquals(2, Codec.decodeKeyframeReq(Codec.encodeKeyframeReq(KeyframeReq(2))).reason)

        val nack = NackMessage(1234, byteArrayOf(0x05, 0x80.toByte()), 2)
        val nackBody = Codec.encodeNack(nack)
        val decodedNack = Codec.decodeNack(nackBody)
        assertEquals(1234L, decodedNack.frameId)
        assertBytesEquals(nack.bitmap, decodedNack.bitmap)
        assertBytesEquals(nackBody, Codec.encodeNack(decodedNack))
    }

    @Test
    fun statsAndInputRoundtrip() {
        val report = StatsReport(
            recvPackets = 10000, lostPackets = 42, recoveredPackets = 30,
            decodeMsAvg = 7, decodeMsMax = 21, renderFps = 60, jitterMs = 12,
            rttMs = 3, bufferMs = 33, sendKbps = 16000, encoderMs = 6, queueMs = 1,
        )
        val reportBody = Codec.encodeStatsReport(report)
        val decodedReport = Codec.decodeStatsReport(reportBody)
        assertEquals(10000L, decodedReport.recvPackets)
        assertEquals(42L, decodedReport.lostPackets)
        assertBytesEquals(reportBody, Codec.encodeStatsReport(decodedReport))

        val event = InputEvent(
            kind = InputKind.MOUSE, action = InputAction.MOVE,
            xNorm = 65535, yNorm = 32768, buttons = 0b101, wheel = -120,
            modifiers = 3, clientTsUs = 123456, inputSeq = 9001,
        )
        val eventBody = Codec.encodeInputEvent(event)
        val decodedEvent = Codec.decodeInputEvent(eventBody)
        assertEquals(InputKind.MOUSE, decodedEvent.kind)
        assertEquals(-120, decodedEvent.wheel)
        assertBytesEquals(eventBody, Codec.encodeInputEvent(decodedEvent))

        val text = InputEvent(InputKind.TEXT, InputAction.RELEASE, text = "你好 LanScreen", inputSeq = 9002)
        assertEquals("你好 LanScreen", Codec.decodeInputEvent(Codec.encodeInputEvent(text)).text)

        val inputAck = InputAck(9001, 3)
        val inputAckBody = Codec.encodeInputAck(inputAck)
        assertEquals(3L, Codec.decodeInputAck(inputAckBody).dropped)
    }

    @Test
    fun clipboardAndLayoutRoundtrip() {
        val clipboard = ClipboardMessage("text/plain", byteArrayOf('h'.code.toByte(), 'i'.code.toByte()),
            ClipboardMode.PC_TO_TV)
        val clipboardBody = Codec.encodeClipboard(clipboard)
        val decodedClipboard = Codec.decodeClipboard(clipboardBody)
        assertEquals("text/plain", decodedClipboard.mime)
        assertEquals(ClipboardMode.PC_TO_TV, decodedClipboard.mode)
        assertBytesEquals(clipboardBody, Codec.encodeClipboard(decodedClipboard))

        val update = LayoutUpdate(
            targetId = "tv-1",
            rect = LayoutRect(-100, 32, 1920, 1080),
            sourceKind = SourceKind.REGION,
            sourceId = 3,
            sourceRect = intArrayOf(10, 20, 800, 600),
            sourceState = SourceState.FALLBACK,
            sourceReason = SourceReason.MINIMIZED,
        )
        val updateBody = Codec.encodeLayoutUpdate(update)
        val decodedUpdate = Codec.decodeLayoutUpdate(updateBody)
        assertEquals(-100, decodedUpdate.rect.x)
        assertEquals(SourceKind.REGION, decodedUpdate.sourceKind)
        assertEquals(800, decodedUpdate.sourceRect[2])
        assertEquals(SourceState.FALLBACK, decodedUpdate.sourceState)
        assertBytesEquals(updateBody, Codec.encodeLayoutUpdate(decodedUpdate))

        val ack = LayoutAck("tv-1", update.rect)
        val ackBody = Codec.encodeLayoutAck(ack)
        assertEquals(32, Codec.decodeLayoutAck(ackBody).rect.y)
    }

    @Test
    fun heartbeatAndResumeRoundtrip() {
        val pingBody = Codec.encodePing(Ping(1111))
        assertEquals(1111L, Codec.decodePing(pingBody).t0Us)

        val pongBody = Codec.encodePong(Pong(1111, 2222, 3333))
        assertEquals(3333L, Codec.decodePong(pongBody).t2Us)

        val resumeReq = ResumeReq(fixed(16, 0x77), fixed(16, 0x88))
        val resumeReqBody = Codec.encodeResumeReq(resumeReq)
        val decodedReq = Codec.decodeResumeReq(resumeReqBody)
        assertBytesEquals(resumeReq.resumeToken, decodedReq.resumeToken)
        assertBytesEquals(resumeReqBody, Codec.encodeResumeReq(decodedReq))

        val resumeOk = ResumeOk(5, 6, fixed(16, 0x99), sampleConfig(), true, 47824)
        val resumeOkBody = Codec.encodeResumeOk(resumeOk)
        val decodedOk = Codec.decodeResumeOk(resumeOkBody)
        assertEquals(6L, decodedOk.sessionTag)
        assertTrue(decodedOk.idrPending)
        assertConfig(sampleConfig(), decodedOk.config)
        assertBytesEquals(resumeOkBody, Codec.encodeResumeOk(decodedOk))
    }

    @Test
    fun disconnectAndErrorRoundtrip() {
        val disconnect = DisconnectMessage(3, ErrorCode.IDENTITY_MISMATCH.code, "PC 指纹不匹配")
        val body = Codec.encodeDisconnect(disconnect)
        val decoded = Codec.decodeDisconnect(body)
        assertEquals(3, decoded.reason)
        assertEquals(0x100D, decoded.errorCode)

        val error = ErrorMessage(ErrorCode.MALFORMED_MESSAGE.code, "TLV 长度非法")
        val errorBody = Codec.encodeError(error)
        assertEquals(0x1002, Codec.decodeError(errorBody).errorCode)
        assertBytesEquals(errorBody, Codec.encodeError(Codec.decodeError(errorBody)))
    }

    @Test
    fun missingRequiredFields() {
        assertThrowsStatus(Status.MISSING_FIELD) { Codec.decodeHello(ByteArray(0)) }
        assertThrowsStatus(Status.MISSING_FIELD) { Codec.decodePing(ByteArray(0)) }

        val partial = TlvWriter()
        partial.putU16(Tag.PROTO_MIN, 1)
        partial.putU16(Tag.PROTO_MAX, 1)
        partial.putBytes(Tag.DEVICE_ID, fixed(16, 1))
        partial.putBytes(Tag.EPH_PUB, pub(1))
        partial.putBytes(Tag.NONCE, fixed(16, 1))
        partial.putU16(Tag.MEDIA_PORT, 47822)
        assertThrowsStatus(Status.MISSING_FIELD) { Codec.decodeHello(partial.toByteArray()) }

        val auth = TlvWriter()
        auth.putBytes(Tag.DEVICE_ID, fixed(16, 1))
        auth.putBytes(Tag.NONCE, fixed(16, 2))
        assertThrowsStatus(Status.MISSING_FIELD) { Codec.decodeAuthReq(auth.toByteArray()) }
    }

    @Test
    fun invalidValues() {
        fun configBody(width: Int, height: Int, fps: Int, bitrate: Long, rotation: Int): ByteArray {
            val w = TlvWriter()
            w.putU8(Tag.CODEC, 1)
            w.putU16(Tag.WIDTH, width)
            w.putU16(Tag.HEIGHT, height)
            w.putU8(Tag.FPS, fps)
            w.putU32(Tag.BITRATE_KBPS, bitrate)
            w.putU16(Tag.ROTATION, rotation)
            return w.toByteArray()
        }
        assertThrowsStatus(Status.OUT_OF_RANGE) { Codec.decodeStreamConfig(configBody(100, 1080, 60, 16000, 0)) }
        // 4K 起 height 上限 2160：3840x2160 合法，4320/7680 越界
        Codec.decodeStreamConfig(configBody(3840, 2160, 60, 50000, 0))
        assertThrowsStatus(Status.OUT_OF_RANGE) { Codec.decodeStreamConfig(configBody(1920, 4320, 60, 16000, 0)) }
        assertThrowsStatus(Status.OUT_OF_RANGE) { Codec.decodeStreamConfig(configBody(7680, 2160, 60, 16000, 0)) }
        assertThrowsStatus(Status.OUT_OF_RANGE) { Codec.decodeStreamConfig(configBody(1920, 1080, 120, 16000, 0)) }
        assertThrowsStatus(Status.OUT_OF_RANGE) { Codec.decodeStreamConfig(configBody(1920, 1080, 60, 100, 0)) }
        assertThrowsStatus(Status.OUT_OF_RANGE) { Codec.decodeStreamConfig(configBody(1920, 1080, 60, 16000, 45)) }
        Codec.decodeStreamConfig(configBody(1920, 1080, 60, 16000, 270))

        val input = TlvWriter()
        input.putU8(Tag.INPUT_KIND, 9)
        input.putU8(Tag.INPUT_ACTION, 0)
        input.putU32(Tag.INPUT_SEQ, 1)
        assertThrowsStatus(Status.OUT_OF_RANGE) { Codec.decodeInputEvent(input.toByteArray()) }

        val clipboard = TlvWriter()
        clipboard.putString(Tag.MIME, "application/zip")
        clipboard.putBytes(Tag.DATA, byteArrayOf(1))
        clipboard.putU8(Tag.CLIPBOARD_MODE, 1)
        assertThrowsStatus(Status.OUT_OF_RANGE) { Codec.decodeClipboard(clipboard.toByteArray()) }

        val layout = TlvWriter()
        layout.putString(Tag.TARGET_ID, "tv")
        layout.putI32(Tag.RECT_X, 0)
        layout.putI32(Tag.RECT_Y, 0)
        layout.putU32(Tag.RECT_W, 0)
        layout.putU32(Tag.RECT_H, 1080)
        layout.putU8(Tag.SOURCE_STATE, 1)
        assertThrowsStatus(Status.OUT_OF_RANGE) { Codec.decodeLayoutUpdate(layout.toByteArray()) }

        val error = TlvWriter()
        error.putU16(Tag.ERROR_CODE, 0x1002)
        error.putString(Tag.ERROR_TEXT, "x".repeat(600))
        assertThrowsStatus(Status.BAD_LENGTH) { Codec.decodeError(error.toByteArray()) }
    }

    @Test
    fun unknownTagsTolerated() {
        val hello = Hello(
            deviceId = fixed(16, 0x11),
            ephPub = pub(0x21),
            nonce = fixed(16, 0x31),
            identityPub = pub(0x41),
        )
        val body = Codec.encodeHello(hello)
        val extra = ByteWriter()
        extra.u16(0x00F0)
        extra.u16(3)
        extra.bytes(byteArrayOf(9, 9, 9))
        val decoded = Codec.decodeHello(concat(body, extra.toByteArray()))
        assertBytesEquals(hello.deviceId, decoded.deviceId)
        assertEquals(hello.mediaPort, Codec.decodeHello(body).mediaPort)
    }

    @Test
    fun errorCodeMapping() {
        assertEquals(ErrorCode.AUTH_FAILED, errorCodeFor(Status.AUTH_FAILED))
        assertEquals(ErrorCode.RESUME_EXPIRED, errorCodeFor(Status.REPLAY))
        assertEquals(ErrorCode.MALFORMED_MESSAGE, errorCodeFor(Status.TRUNCATED))
        assertTrue(MessageType.HELLO.plaintext)
        assertFalse(MessageType.AUTH_REQ.plaintext)
        assertEquals(MessageType.ERROR, MessageType.fromCode(0x7F))
        assertNull(MessageType.fromCode(0x00))
    }
}
