// LanScreen 协议库 — 控制消息编解码（spec/protocol.md §5）
//
// 编码按 tag 升序写出，与 C++ `lsc::protocol` 逐字节一致。
package com.lanscreen.protocol

object Codec {
    const val MAX_INPUT_TEXT = 256
    const val MAX_ERROR_TEXT = 512
    const val MAX_TARGET_ID = 64
    const val MAX_CLIPBOARD = 256 * 1024
    const val MAX_NACK_BITMAP = 1024

    fun isValidRotation(rotation: Int): Boolean =
        rotation == 0 || rotation == 90 || rotation == 180 || rotation == 270

    fun isValidPairingPolicy(code: Int): Boolean =
        PairingPolicy.entries.any { it.code == code }

    fun isValidRect(rect: LayoutRect): Boolean =
        rect.w in 1..7680 && rect.h in 1..4320

    fun isValidStreamConfig(config: StreamConfig): Boolean =
        config.codec.code in 0..2 &&
            config.width in 640..3840 &&
            config.height in 360..2160 &&
            config.fps in 24..60 &&
            config.bitrateKbps in 1000..50000 &&
            config.gopMs in 0..10000 &&
            config.rc.code in 0..1 &&
            config.quality in 1..5 &&
            config.scale.code in 0..2 &&
            isValidRotation(config.rotation) &&
            config.statsIntervalMs in 50..2000 &&
            config.qosAction in 0..3

    // ---------- 流配置 ----------

    fun writeStreamConfig(writer: TlvWriter, config: StreamConfig) {
        writer.putU8(Tag.CODEC, config.codec.code)
        writer.putU16(Tag.WIDTH, config.width)
        writer.putU16(Tag.HEIGHT, config.height)
        writer.putU8(Tag.FPS, config.fps)
        writer.putU32(Tag.BITRATE_KBPS, config.bitrateKbps)
        writer.putU16(Tag.GOP_MS, config.gopMs)
        writer.putU8(Tag.RC_MODE, config.rc.code)
        writer.putU8(Tag.QUALITY, config.quality)
        writer.putBool(Tag.AUDIO, config.audio)
        writer.putU8(Tag.SCALE_MODE, config.scale.code)
        writer.putU16(Tag.ROTATION, config.rotation)
        // V2 可选字段：仅非默认值才写，保证 V1 向量重编码逐字节一致。
        if (config.statsIntervalMs != 500) writer.putU16(Tag.STATS_INTERVAL_MS, config.statsIntervalMs)
        if (config.qosAction != 0) writer.putU8(Tag.QOS_ACTION, config.qosAction)
    }

    fun readStreamConfig(reader: TlvReader): StreamConfig {
        reader.require(Tag.CODEC)
        reader.require(Tag.WIDTH)
        reader.require(Tag.HEIGHT)
        reader.require(Tag.FPS)
        reader.require(Tag.BITRATE_KBPS)

        val rawStats = reader.u16(Tag.STATS_INTERVAL_MS)
        val statsIntervalMs = if (rawStats != null && rawStats in 50..2000) rawStats else 500
        val rawQos = reader.u8(Tag.QOS_ACTION)
        val qosAction = if (rawQos != null && rawQos in 0..3) rawQos else 0

        val config = StreamConfig(
            codec = VideoCodec.entries.firstOrNull { it.code == (reader.u8(Tag.CODEC) ?: 0) }
                ?: fail(Status.OUT_OF_RANGE, "codec"),
            width = reader.u16(Tag.WIDTH)!!,
            height = reader.u16(Tag.HEIGHT)!!,
            fps = reader.u8(Tag.FPS)!!,
            bitrateKbps = reader.u32(Tag.BITRATE_KBPS)!!,
            gopMs = reader.u16(Tag.GOP_MS) ?: 2000,
            rc = RateControl.entries.firstOrNull { it.code == (reader.u8(Tag.RC_MODE) ?: 0) }
                ?: fail(Status.OUT_OF_RANGE, "rc_mode"),
            quality = reader.u8(Tag.QUALITY) ?: 3,
            audio = reader.bool(Tag.AUDIO) ?: false,
            scale = ScaleMode.entries.firstOrNull { it.code == (reader.u8(Tag.SCALE_MODE) ?: 0) }
                ?: fail(Status.OUT_OF_RANGE, "scale_mode"),
            rotation = reader.u16(Tag.ROTATION) ?: 0,
            statsIntervalMs = statsIntervalMs,
            qosAction = qosAction,
        )
        if (!isValidStreamConfig(config)) fail(Status.OUT_OF_RANGE)
        return config
    }

    fun encodeStreamConfig(config: StreamConfig): ByteArray {
        val writer = TlvWriter()
        writeStreamConfig(writer, config)
        return writer.toByteArray()
    }

    fun decodeStreamConfig(body: ByteArray): StreamConfig = readStreamConfig(TlvReader(body))

    // ---------- HELLO / HELLO_ACK ----------

    fun encodeHello(msg: Hello): ByteArray {
        val writer = TlvWriter()
        writer.putU16(Tag.PROTO_MIN, msg.protoMin)
        writer.putU16(Tag.PROTO_MAX, msg.protoMax)
        writer.putBytes(Tag.DEVICE_ID, msg.deviceId)
        writer.putBytes(Tag.EPH_PUB, msg.ephPub)
        writer.putBytes(Tag.NONCE, msg.nonce)
        writer.putU16(Tag.MEDIA_PORT, msg.mediaPort)
        writer.putBytes(Tag.IDENTITY_PUB, msg.identityPub)
        return writer.toByteArray()
    }

    fun decodeHello(body: ByteArray): Hello {
        val reader = TlvReader(body)
        val protoMin = reader.u16(Tag.PROTO_MIN) ?: fail(Status.MISSING_FIELD)
        val protoMax = reader.u16(Tag.PROTO_MAX) ?: fail(Status.MISSING_FIELD)
        if (protoMin > protoMax) fail(Status.OUT_OF_RANGE)
        val deviceId = reader.requireSize(Tag.DEVICE_ID, 16)
        val ephPub = reader.requireSize(Tag.EPH_PUB, 65)
        val nonce = reader.requireSize(Tag.NONCE, 16)
        val identityPub = reader.requireSize(Tag.IDENTITY_PUB, 65)
        if ((ephPub[0].toInt() and 0xFF) != 0x04 || (identityPub[0].toInt() and 0xFF) != 0x04) {
            fail(Status.INVALID_ENCODING)
        }
        val mediaPort = reader.u16(Tag.MEDIA_PORT) ?: fail(Status.MISSING_FIELD)
        return Hello(protoMin, protoMax, deviceId, ephPub, nonce, mediaPort, identityPub)
    }

    fun encodeHelloAck(msg: HelloAck): ByteArray {
        val writer = TlvWriter()
        writer.putU16(Tag.PROTO_MIN, msg.protoMin)
        writer.putU16(Tag.PROTO_MAX, msg.protoMax)
        writer.putBytes(Tag.DEVICE_ID, msg.serverId)
        writer.putBytes(Tag.EPH_PUB, msg.ephPub)
        writer.putBytes(Tag.NONCE, msg.nonce)
        writer.putU8(Tag.PAIRING_POLICY, msg.pairingPolicy.code)
        writer.putBytes(Tag.IDENTITY_PUB, msg.identityPub)
        writer.putBytes(Tag.IDENTITY_SIG, msg.identitySig)
        writer.putBytes(Tag.FINGERPRINT, msg.fingerprint)
        msg.feedbackPort?.let { writer.putU16(Tag.FEEDBACK_PORT, it) }
        return writer.toByteArray()
    }

    fun decodeHelloAck(body: ByteArray): HelloAck {
        val reader = TlvReader(body)
        val protoMin = reader.u16(Tag.PROTO_MIN) ?: fail(Status.MISSING_FIELD)
        val protoMax = reader.u16(Tag.PROTO_MAX) ?: fail(Status.MISSING_FIELD)
        val serverId = reader.requireSize(Tag.DEVICE_ID, 16)
        val ephPub = reader.requireSize(Tag.EPH_PUB, 65)
        val nonce = reader.requireSize(Tag.NONCE, 16)
        val identityPub = reader.requireSize(Tag.IDENTITY_PUB, 65)
        val identitySig = reader.requireSize(Tag.IDENTITY_SIG, 64)
        val fingerprint = reader.requireSize(Tag.FINGERPRINT, 32)
        val policyCode = reader.u8(Tag.PAIRING_POLICY) ?: fail(Status.MISSING_FIELD)
        if (!isValidPairingPolicy(policyCode)) fail(Status.OUT_OF_RANGE)
        if ((ephPub[0].toInt() and 0xFF) != 0x04 || (identityPub[0].toInt() and 0xFF) != 0x04) {
            fail(Status.INVALID_ENCODING)
        }
        return HelloAck(
            protoMin = protoMin,
            protoMax = protoMax,
            serverId = serverId,
            ephPub = ephPub,
            nonce = nonce,
            identityPub = identityPub,
            identitySig = identitySig,
            fingerprint = fingerprint,
            pairingPolicy = PairingPolicy.entries.first { it.code == policyCode },
            feedbackPort = reader.u16(Tag.FEEDBACK_PORT),
        )
    }

    // ---------- 配对 / 认证 ----------

    fun encodePairConfirm(msg: PairConfirm): ByteArray {
        val writer = TlvWriter()
        writer.putBytes(Tag.DEVICE_ID, msg.deviceId)
        writer.putString(Tag.DEVICE_NAME, msg.deviceName)
        writer.putString(Tag.MODEL, msg.model)
        writer.putString(Tag.APP_VERSION, msg.appVersion)
        writer.putU16(Tag.ANDROID_SDK, msg.androidSdk)
        writer.putU64(Tag.CAPS, msg.caps)
        writer.putBool(Tag.SAS_ACK, msg.sasAck)
        writer.putBytes(Tag.PROOF, msg.proof)
        return writer.toByteArray()
    }

    fun decodePairConfirm(body: ByteArray): PairConfirm {
        val reader = TlvReader(body)
        val deviceId = reader.requireSize(Tag.DEVICE_ID, 16)
        val proof = reader.requireSize(Tag.PROOF, 32)
        return PairConfirm(
            deviceId = deviceId,
            deviceName = reader.string(Tag.DEVICE_NAME, 64) ?: "",
            model = reader.string(Tag.MODEL, 64) ?: "",
            appVersion = reader.string(Tag.APP_VERSION, 32) ?: "",
            androidSdk = reader.u16(Tag.ANDROID_SDK) ?: 0,
            caps = reader.u64(Tag.CAPS) ?: 0,
            sasAck = reader.bool(Tag.SAS_ACK) ?: false,
            proof = proof,
        )
    }

    fun encodePairResult(msg: PairResult): ByteArray {
        val writer = TlvWriter()
        writer.putBytes(Tag.DEVICE_ID, msg.serverId)
        writer.putString(Tag.DEVICE_NAME, msg.alias)
        writer.putString(Tag.MODEL, msg.model)
        writer.putU64(Tag.CAPS, msg.caps)
        writer.putBool(Tag.TRUSTED, msg.trusted)
        writer.putBytes(Tag.PROOF, msg.proof)
        return writer.toByteArray()
    }

    fun decodePairResult(body: ByteArray): PairResult {
        val reader = TlvReader(body)
        return PairResult(
            serverId = reader.requireSize(Tag.DEVICE_ID, 16),
            alias = reader.string(Tag.DEVICE_NAME, 64) ?: "",
            model = reader.string(Tag.MODEL, 64) ?: "",
            caps = reader.u64(Tag.CAPS) ?: 0,
            trusted = reader.bool(Tag.TRUSTED) ?: false,
            proof = reader.requireSize(Tag.PROOF, 32),
        )
    }

    fun encodeAuthReq(msg: AuthReq): ByteArray {
        val writer = TlvWriter()
        writer.putBytes(Tag.DEVICE_ID, msg.deviceId)
        writer.putBytes(Tag.NONCE, msg.nonce)
        writer.putU64(Tag.CAPS, msg.caps)
        writer.putU16(Tag.MEDIA_PORT, msg.mediaPort)
        writer.putBytes(Tag.PROOF, msg.proof)
        return writer.toByteArray()
    }

    fun decodeAuthReq(body: ByteArray): AuthReq {
        val reader = TlvReader(body)
        return AuthReq(
            deviceId = reader.requireSize(Tag.DEVICE_ID, 16),
            nonce = reader.requireSize(Tag.NONCE, 16),
            caps = reader.u64(Tag.CAPS) ?: 0,
            mediaPort = reader.u16(Tag.MEDIA_PORT) ?: Protocol.DEFAULT_MEDIA_PORT,
            proof = reader.requireSize(Tag.PROOF, 32),
        )
    }

    fun encodeAuthOk(msg: AuthOk): ByteArray {
        val writer = TlvWriter()
        writer.putU32(Tag.SESSION_ID, msg.sessionId)
        writer.putU32(Tag.SESSION_TAG, msg.sessionTag)
        writer.putBytes(Tag.RESUME_TOKEN, msg.resumeToken)
        writer.putU16(Tag.HEARTBEAT_MS, msg.heartbeatMs)
        writer.putU64(Tag.SERVER_TIME_MS, msg.serverTimeMs)
        writer.putU32(Tag.MAX_BITRATE_KBPS, msg.maxBitrateKbps)
        writer.putU64(Tag.CAPS_GRANTED, msg.capsGranted)
        writer.putU16(Tag.FEEDBACK_PORT, msg.feedbackPort)
        return writer.toByteArray()
    }

    fun decodeAuthOk(body: ByteArray): AuthOk {
        val reader = TlvReader(body)
        return AuthOk(
            sessionId = reader.u32(Tag.SESSION_ID) ?: fail(Status.MISSING_FIELD),
            sessionTag = reader.u32(Tag.SESSION_TAG) ?: fail(Status.MISSING_FIELD),
            capsGranted = reader.u64(Tag.CAPS_GRANTED) ?: 0,
            resumeToken = reader.requireSize(Tag.RESUME_TOKEN, 16),
            heartbeatMs = reader.u16(Tag.HEARTBEAT_MS) ?: 2000,
            serverTimeMs = reader.u64(Tag.SERVER_TIME_MS) ?: 0,
            maxBitrateKbps = reader.u32(Tag.MAX_BITRATE_KBPS) ?: 0,
            feedbackPort = reader.u16(Tag.FEEDBACK_PORT) ?: Protocol.DEFAULT_FEEDBACK_PORT,
        )
    }

    fun encodeAuthFail(msg: AuthFail): ByteArray {
        val writer = TlvWriter()
        writer.putU16(Tag.ERROR_CODE, msg.errorCode)
        writer.putString(Tag.ERROR_TEXT, msg.errorText)
        msg.retryAfterMs?.let { writer.putU32(Tag.RETRY_AFTER_MS, it) }
        return writer.toByteArray()
    }

    fun decodeAuthFail(body: ByteArray): AuthFail {
        val reader = TlvReader(body)
        return AuthFail(
            errorCode = reader.u16(Tag.ERROR_CODE) ?: fail(Status.MISSING_FIELD),
            errorText = reader.string(Tag.ERROR_TEXT, MAX_ERROR_TEXT) ?: "",
            retryAfterMs = reader.u32(Tag.RETRY_AFTER_MS),
        )
    }

    // ---------- 流控 ----------

    fun encodeStreamConfigAck(msg: StreamConfigAck): ByteArray {
        val writer = TlvWriter()
        msg.errorCode?.let { writer.putU16(Tag.ERROR_CODE, it) }
        if (msg.errorText.isNotEmpty()) writer.putString(Tag.ERROR_TEXT, msg.errorText)
        writeStreamConfig(writer, msg.actual)
        return writer.toByteArray()
    }

    fun decodeStreamConfigAck(body: ByteArray): StreamConfigAck {
        val reader = TlvReader(body)
        return StreamConfigAck(
            actual = readStreamConfig(reader),
            errorCode = reader.u16(Tag.ERROR_CODE),
            errorText = reader.string(Tag.ERROR_TEXT, MAX_ERROR_TEXT) ?: "",
        )
    }

    fun encodeStreamStart(msg: StreamStart): ByteArray {
        val writer = TlvWriter()
        writer.putU32(Tag.SESSION_TAG, msg.sessionTag)
        writeStreamConfig(writer, msg.config)
        return writer.toByteArray()
    }

    fun decodeStreamStart(body: ByteArray): StreamStart {
        val reader = TlvReader(body)
        val sessionTag = reader.u32(Tag.SESSION_TAG) ?: fail(Status.MISSING_FIELD)
        return StreamStart(sessionTag, readStreamConfig(reader))
    }

    fun encodeStreamStop(msg: StreamStop): ByteArray {
        val writer = TlvWriter()
        writer.putU8(Tag.REASON, msg.reason)
        return writer.toByteArray()
    }

    fun decodeStreamStop(body: ByteArray): StreamStop =
        StreamStop(TlvReader(body).u8(Tag.REASON) ?: 0)

    fun encodeKeyframeReq(msg: KeyframeReq): ByteArray {
        val writer = TlvWriter()
        writer.putU8(Tag.REASON, msg.reason)
        return writer.toByteArray()
    }

    fun decodeKeyframeReq(body: ByteArray): KeyframeReq =
        KeyframeReq(TlvReader(body).u8(Tag.REASON) ?: fail(Status.MISSING_FIELD))

    fun encodeNack(msg: NackMessage): ByteArray {
        val writer = TlvWriter()
        writer.putU32(Tag.FRAME_ID, msg.frameId)
        writer.putBytes(Tag.FRAG_BITMAP, msg.bitmap)
        writer.putU8(Tag.REASON, msg.reason)
        return writer.toByteArray()
    }

    fun decodeNack(body: ByteArray): NackMessage {
        val reader = TlvReader(body)
        return NackMessage(
            frameId = reader.u32(Tag.FRAME_ID) ?: fail(Status.MISSING_FIELD),
            bitmap = reader.bytes(Tag.FRAG_BITMAP, MAX_NACK_BITMAP) ?: fail(Status.MISSING_FIELD),
            reason = reader.u8(Tag.REASON) ?: 0,
        )
    }

    // ---------- 统计 ----------

    fun encodeStatsReport(msg: StatsReport): ByteArray {
        val writer = TlvWriter()
        writer.putU16(Tag.INTERVAL_MS, msg.intervalMs)
        writer.putU32(Tag.RECV_PACKETS, msg.recvPackets)
        writer.putU32(Tag.LOST_PACKETS, msg.lostPackets)
        writer.putU32(Tag.RECOVERED_PACKETS, msg.recoveredPackets)
        writer.putU16(Tag.DECODE_MS_AVG, msg.decodeMsAvg)
        writer.putU16(Tag.DECODE_MS_MAX, msg.decodeMsMax)
        writer.putU16(Tag.RENDER_FPS, msg.renderFps)
        writer.putU16(Tag.JITTER_MS, msg.jitterMs)
        writer.putU16(Tag.RTT_MS, msg.rttMs)
        writer.putU16(Tag.BUFFER_MS, msg.bufferMs)
        writer.putU32(Tag.SEND_KBPS, msg.sendKbps)
        writer.putU16(Tag.ENCODER_MS, msg.encoderMs)
        writer.putU16(Tag.QUEUE_MS, msg.queueMs)
        return writer.toByteArray()
    }

    fun decodeStatsReport(body: ByteArray): StatsReport {
        val reader = TlvReader(body)
        return StatsReport(
            intervalMs = reader.u16(Tag.INTERVAL_MS) ?: 500,
            recvPackets = reader.u32(Tag.RECV_PACKETS) ?: 0,
            lostPackets = reader.u32(Tag.LOST_PACKETS) ?: 0,
            recoveredPackets = reader.u32(Tag.RECOVERED_PACKETS) ?: 0,
            decodeMsAvg = reader.u16(Tag.DECODE_MS_AVG) ?: 0,
            decodeMsMax = reader.u16(Tag.DECODE_MS_MAX) ?: 0,
            renderFps = reader.u16(Tag.RENDER_FPS) ?: 0,
            jitterMs = reader.u16(Tag.JITTER_MS) ?: 0,
            rttMs = reader.u16(Tag.RTT_MS) ?: 0,
            bufferMs = reader.u16(Tag.BUFFER_MS) ?: 0,
            sendKbps = reader.u32(Tag.SEND_KBPS) ?: 0,
            encoderMs = reader.u16(Tag.ENCODER_MS) ?: 0,
            queueMs = reader.u16(Tag.QUEUE_MS) ?: 0,
        )
    }

    fun encodeStatsSnapshot(msg: StatsSnapshot): ByteArray {
        val writer = TlvWriter()
        writer.putU16(Tag.INTERVAL_MS, msg.intervalMs)
        writer.putU32(Tag.LOST_PACKETS, msg.lostPackets)
        writer.putU16(Tag.RENDER_FPS, msg.renderFps)
        writer.putU16(Tag.RTT_MS, msg.rttMs)
        writer.putU32(Tag.SEND_KBPS, msg.sendKbps)
        writer.putU16(Tag.ENCODER_MS, msg.encoderMs)
        writer.putU16(Tag.QUEUE_MS, msg.queueMs)
        if (msg.encoderOutKbps != 0L) writer.putU32(Tag.ENCODER_OUT_KBPS, msg.encoderOutKbps)
        return writer.toByteArray()
    }

    fun decodeStatsSnapshot(body: ByteArray): StatsSnapshot {
        val reader = TlvReader(body)
        return StatsSnapshot(
            intervalMs = reader.u16(Tag.INTERVAL_MS) ?: 500,
            renderFps = reader.u16(Tag.RENDER_FPS) ?: 0,
            sendKbps = reader.u32(Tag.SEND_KBPS) ?: 0,
            encoderMs = reader.u16(Tag.ENCODER_MS) ?: 0,
            queueMs = reader.u16(Tag.QUEUE_MS) ?: 0,
            rttMs = reader.u16(Tag.RTT_MS) ?: 0,
            lostPackets = reader.u32(Tag.LOST_PACKETS) ?: 0,
            encoderOutKbps = reader.u32(Tag.ENCODER_OUT_KBPS) ?: 0,
        )
    }

    // ---------- 输入 ----------

    fun encodeInputEvent(msg: InputEvent): ByteArray {
        val writer = TlvWriter()
        writer.putU8(Tag.INPUT_KIND, msg.kind.code)
        writer.putU8(Tag.INPUT_ACTION, msg.action.code)
        writer.putU16(Tag.KEY_CODE, msg.keyCode)
        writer.putU16(Tag.SCAN_CODE, msg.scanCode)
        writer.putU16(Tag.X_NORM, msg.xNorm)
        writer.putU16(Tag.Y_NORM, msg.yNorm)
        writer.putU8(Tag.BUTTONS, msg.buttons)
        writer.putI16(Tag.WHEEL, msg.wheel)
        writer.putU8(Tag.MODIFIERS, msg.modifiers)
        if (msg.text.isNotEmpty()) writer.putString(Tag.TEXT, msg.text)
        writer.putU32(Tag.CLIENT_TS_US, msg.clientTsUs)
        writer.putU32(Tag.INPUT_SEQ, msg.inputSeq)
        return writer.toByteArray()
    }

    fun decodeInputEvent(body: ByteArray): InputEvent {
        val reader = TlvReader(body)
        val kindCode = reader.u8(Tag.INPUT_KIND) ?: fail(Status.MISSING_FIELD)
        val kind = InputKind.entries.firstOrNull { it.code == kindCode } ?: fail(Status.OUT_OF_RANGE)
        val actionCode = reader.u8(Tag.INPUT_ACTION) ?: fail(Status.MISSING_FIELD)
        val action = InputAction.entries.firstOrNull { it.code == actionCode }
            ?: fail(Status.OUT_OF_RANGE)
        return InputEvent(
            kind = kind,
            action = action,
            keyCode = reader.u16(Tag.KEY_CODE) ?: 0,
            scanCode = reader.u16(Tag.SCAN_CODE) ?: 0,
            xNorm = reader.u16(Tag.X_NORM) ?: 0,
            yNorm = reader.u16(Tag.Y_NORM) ?: 0,
            buttons = reader.u8(Tag.BUTTONS) ?: 0,
            wheel = reader.i16(Tag.WHEEL) ?: 0,
            modifiers = reader.u8(Tag.MODIFIERS) ?: 0,
            text = reader.string(Tag.TEXT, MAX_INPUT_TEXT) ?: "",
            clientTsUs = reader.u32(Tag.CLIENT_TS_US) ?: 0,
            inputSeq = reader.u32(Tag.INPUT_SEQ) ?: fail(Status.MISSING_FIELD),
        )
    }

    fun encodeInputAck(msg: InputAck): ByteArray {
        val writer = TlvWriter()
        writer.putU32(Tag.INPUT_SEQ, msg.inputSeq)
        writer.putU32(Tag.LOST_PACKETS, msg.dropped)
        return writer.toByteArray()
    }

    fun decodeInputAck(body: ByteArray): InputAck {
        val reader = TlvReader(body)
        return InputAck(
            inputSeq = reader.u32(Tag.INPUT_SEQ) ?: fail(Status.MISSING_FIELD),
            dropped = reader.u32(Tag.LOST_PACKETS) ?: 0,
        )
    }

    // ---------- 剪贴板 ----------

    fun encodeClipboard(msg: ClipboardMessage): ByteArray {
        val writer = TlvWriter()
        writer.putString(Tag.MIME, msg.mime)
        writer.putBytes(Tag.DATA, msg.data)
        writer.putU8(Tag.CLIPBOARD_MODE, msg.mode.code)
        return writer.toByteArray()
    }

    fun decodeClipboard(body: ByteArray): ClipboardMessage {
        val reader = TlvReader(body)
        val mime = reader.string(Tag.MIME, 64) ?: fail(Status.MISSING_FIELD)
        if (mime !in listOf("text/plain", "text/html", "image/png")) fail(Status.OUT_OF_RANGE)
        val data = reader.bytes(Tag.DATA, MAX_CLIPBOARD) ?: fail(Status.MISSING_FIELD)
        val modeCode = reader.u8(Tag.CLIPBOARD_MODE) ?: 0
        val mode = ClipboardMode.entries.firstOrNull { it.code == modeCode }
            ?: fail(Status.OUT_OF_RANGE)
        return ClipboardMessage(mime, data, mode)
    }

    // ---------- 布局 ----------

    fun encodeLayoutUpdate(msg: LayoutUpdate): ByteArray {
        val writer = TlvWriter()
        writer.putString(Tag.TARGET_ID, msg.targetId)
        writer.putI32(Tag.RECT_X, msg.rect.x)
        writer.putI32(Tag.RECT_Y, msg.rect.y)
        writer.putU32(Tag.RECT_W, msg.rect.w)
        writer.putU32(Tag.RECT_H, msg.rect.h)
        msg.sourceKind?.let { writer.putU8(Tag.SOURCE_KIND, it.code) }
        writer.putU32(Tag.SOURCE_ID, msg.sourceId)
        val rect = ByteWriter()
        rect.i32(msg.sourceRect[0])
        rect.i32(msg.sourceRect[1])
        rect.i32(msg.sourceRect[2])
        rect.i32(msg.sourceRect[3])
        writer.putBytes(Tag.SOURCE_RECT, rect.toByteArray())
        writer.putU8(Tag.SOURCE_STATE, msg.sourceState.code)
        writer.putU8(Tag.SOURCE_REASON, msg.sourceReason.code)
        return writer.toByteArray()
    }

    fun decodeLayoutUpdate(body: ByteArray): LayoutUpdate {
        val reader = TlvReader(body)
        val targetId = reader.string(Tag.TARGET_ID, MAX_TARGET_ID) ?: fail(Status.MISSING_FIELD)
        val rect = LayoutRect(
            x = reader.i32(Tag.RECT_X) ?: fail(Status.MISSING_FIELD),
            y = reader.i32(Tag.RECT_Y) ?: fail(Status.MISSING_FIELD),
            w = reader.u32(Tag.RECT_W) ?: fail(Status.MISSING_FIELD),
            h = reader.u32(Tag.RECT_H) ?: fail(Status.MISSING_FIELD),
        )
        if (!isValidRect(rect)) fail(Status.OUT_OF_RANGE)
        val stateCode = reader.u8(Tag.SOURCE_STATE) ?: fail(Status.MISSING_FIELD)
        val state = SourceState.entries.firstOrNull { it.code == stateCode }
            ?: fail(Status.OUT_OF_RANGE)

        var sourceRect = intArrayOf(0, 0, 0, 0)
        reader.find(Tag.SOURCE_RECT)?.let { value ->
            if (value.size != 16) fail(Status.BAD_LENGTH)
            val r = ByteReader(value)
            for (i in 0 until 4) sourceRect[i] = r.i32()
        }

        val kindCode = reader.u8(Tag.SOURCE_KIND)
        val kind = kindCode?.let {
            SourceKind.entries.firstOrNull { k -> k.code == it } ?: fail(Status.OUT_OF_RANGE)
        }
        val reasonCode = reader.u8(Tag.SOURCE_REASON) ?: 0
        val reason = SourceReason.entries.firstOrNull { it.code == reasonCode }
            ?: fail(Status.OUT_OF_RANGE)

        return LayoutUpdate(
            targetId = targetId,
            rect = rect,
            sourceKind = kind,
            sourceId = reader.u32(Tag.SOURCE_ID) ?: 0,
            sourceRect = sourceRect,
            sourceState = state,
            sourceReason = reason,
        )
    }

    fun encodeLayoutAck(msg: LayoutAck): ByteArray {
        val writer = TlvWriter()
        writer.putString(Tag.TARGET_ID, msg.targetId)
        writer.putI32(Tag.RECT_X, msg.rect.x)
        writer.putI32(Tag.RECT_Y, msg.rect.y)
        writer.putU32(Tag.RECT_W, msg.rect.w)
        writer.putU32(Tag.RECT_H, msg.rect.h)
        return writer.toByteArray()
    }

    fun decodeLayoutAck(body: ByteArray): LayoutAck {
        val reader = TlvReader(body)
        return LayoutAck(
            targetId = reader.string(Tag.TARGET_ID, MAX_TARGET_ID) ?: fail(Status.MISSING_FIELD),
            rect = LayoutRect(
                x = reader.i32(Tag.RECT_X) ?: fail(Status.MISSING_FIELD),
                y = reader.i32(Tag.RECT_Y) ?: fail(Status.MISSING_FIELD),
                w = reader.u32(Tag.RECT_W) ?: fail(Status.MISSING_FIELD),
                h = reader.u32(Tag.RECT_H) ?: fail(Status.MISSING_FIELD),
            ),
        )
    }

    // ---------- 心跳 ----------

    fun encodePing(msg: Ping): ByteArray {
        val writer = TlvWriter()
        writer.putU64(Tag.T0_US, msg.t0Us)
        return writer.toByteArray()
    }

    fun decodePing(body: ByteArray): Ping =
        Ping(TlvReader(body).u64(Tag.T0_US) ?: fail(Status.MISSING_FIELD))

    fun encodePong(msg: Pong): ByteArray {
        val writer = TlvWriter()
        writer.putU64(Tag.T0_US, msg.t0Us)
        writer.putU64(Tag.T1_US, msg.t1Us)
        writer.putU64(Tag.T2_US, msg.t2Us)
        return writer.toByteArray()
    }

    fun decodePong(body: ByteArray): Pong {
        val reader = TlvReader(body)
        return Pong(
            t0Us = reader.u64(Tag.T0_US) ?: fail(Status.MISSING_FIELD),
            t1Us = reader.u64(Tag.T1_US) ?: fail(Status.MISSING_FIELD),
            t2Us = reader.u64(Tag.T2_US) ?: fail(Status.MISSING_FIELD),
        )
    }

    // ---------- 恢复 ----------

    fun encodeResumeReq(msg: ResumeReq): ByteArray {
        val writer = TlvWriter()
        writer.putBytes(Tag.NONCE, msg.nonce)
        writer.putBytes(Tag.RESUME_TOKEN, msg.resumeToken)
        return writer.toByteArray()
    }

    fun decodeResumeReq(body: ByteArray): ResumeReq {
        val reader = TlvReader(body)
        return ResumeReq(
            resumeToken = reader.requireSize(Tag.RESUME_TOKEN, 16),
            nonce = reader.requireSize(Tag.NONCE, 16),
        )
    }

    fun encodeResumeOk(msg: ResumeOk): ByteArray {
        val writer = TlvWriter()
        writer.putBytes(Tag.NONCE, msg.nonce)
        writer.putU32(Tag.SESSION_ID, msg.sessionId)
        writer.putU32(Tag.SESSION_TAG, msg.sessionTag)
        writer.putBool(Tag.IDR_PENDING, msg.idrPending)
        writer.putU16(Tag.FEEDBACK_PORT, msg.feedbackPort)
        writeStreamConfig(writer, msg.config)
        return writer.toByteArray()
    }

    fun decodeResumeOk(body: ByteArray): ResumeOk {
        val reader = TlvReader(body)
        val nonce = reader.requireSize(Tag.NONCE, 16)
        val sessionId = reader.u32(Tag.SESSION_ID) ?: fail(Status.MISSING_FIELD)
        val sessionTag = reader.u32(Tag.SESSION_TAG) ?: fail(Status.MISSING_FIELD)
        val idrPending = reader.bool(Tag.IDR_PENDING) ?: false
        return ResumeOk(
            sessionId = sessionId,
            sessionTag = sessionTag,
            nonce = nonce,
            config = readStreamConfig(reader),
            idrPending = idrPending,
            feedbackPort = reader.u16(Tag.FEEDBACK_PORT) ?: Protocol.DEFAULT_FEEDBACK_PORT,
        )
    }

    // ---------- 断开 / 错误 ----------

    fun encodeDisconnect(msg: DisconnectMessage): ByteArray {
        val writer = TlvWriter()
        msg.errorCode?.let { writer.putU16(Tag.ERROR_CODE, it) }
        if (msg.errorText.isNotEmpty()) writer.putString(Tag.ERROR_TEXT, msg.errorText)
        msg.reason?.let { writer.putU8(Tag.REASON, it) }
        return writer.toByteArray()
    }

    fun decodeDisconnect(body: ByteArray): DisconnectMessage {
        val reader = TlvReader(body)
        return DisconnectMessage(
            reason = reader.u8(Tag.REASON),
            errorCode = reader.u16(Tag.ERROR_CODE),
            errorText = reader.string(Tag.ERROR_TEXT, MAX_ERROR_TEXT) ?: "",
        )
    }

    fun encodeError(msg: ErrorMessage): ByteArray {
        val writer = TlvWriter()
        writer.putU16(Tag.ERROR_CODE, msg.errorCode)
        writer.putString(Tag.ERROR_TEXT, msg.errorText)
        return writer.toByteArray()
    }

    fun decodeError(body: ByteArray): ErrorMessage {
        val reader = TlvReader(body)
        return ErrorMessage(
            errorCode = reader.u16(Tag.ERROR_CODE) ?: fail(Status.MISSING_FIELD),
            errorText = reader.string(Tag.ERROR_TEXT, MAX_ERROR_TEXT) ?: "",
        )
    }
}
