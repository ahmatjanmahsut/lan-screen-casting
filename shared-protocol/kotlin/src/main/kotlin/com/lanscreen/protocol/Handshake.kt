// LanScreen 协议库 — 配对/认证握手派生与控制面加密封装（spec/protocol.md §6、§3）
package com.lanscreen.protocol

data class HandshakeInputs(
    val proto: Int = Protocol.VERSION,
    val serverId: ByteArray,
    val deviceId: ByteArray,
    val serverIdentityPub: ByteArray,
    val deviceIdentityPub: ByteArray,
    val serverEphPub: ByteArray,
    val deviceEphPub: ByteArray,
    val serverNonce: ByteArray,
    val deviceNonce: ByteArray,
    val pairPolicy: PairingPolicy = PairingPolicy.SAS,
)

object Handshake {
    private const val LABEL = "LanScreen/1"

    private fun checkPub(value: ByteArray) {
        if (value.size != 65 || (value[0].toInt() and 0xFF) != 0x04) fail(Status.OUT_OF_RANGE)
    }

    /** transcript = SHA-256("LanScreen/1" || proto || ... || policy)，见规范 §6.2。 */
    fun buildTranscript(inputs: HandshakeInputs): ByteArray {
        if (inputs.serverId.size != 16 || inputs.deviceId.size != 16) fail(Status.OUT_OF_RANGE)
        checkPub(inputs.serverIdentityPub)
        checkPub(inputs.deviceIdentityPub)
        checkPub(inputs.serverEphPub)
        checkPub(inputs.deviceEphPub)
        if (inputs.serverNonce.size != 16 || inputs.deviceNonce.size != 16) fail(Status.OUT_OF_RANGE)

        val writer = ByteWriter()
        writer.str(LABEL)
        writer.u16(inputs.proto)
        writer.bytes(inputs.serverId)
        writer.bytes(inputs.deviceId)
        writer.bytes(inputs.serverIdentityPub)
        writer.bytes(inputs.deviceIdentityPub)
        writer.bytes(inputs.serverEphPub)
        writer.bytes(inputs.deviceEphPub)
        writer.bytes(inputs.serverNonce)
        writer.bytes(inputs.deviceNonce)
        writer.u8(inputs.pairPolicy.code)
        val preimage = writer.toByteArray()
        val transcript = Crypto.sha256(preimage)
        secureZero(preimage)
        return transcript
    }

    /** 6 位码（SAS 显示 / PIN 比对），永不上网。 */
    fun sixDigitCode(transcript: ByteArray): String {
        if (transcript.size < 4) fail(Status.OUT_OF_RANGE)
        val value = ((transcript[0].toLong() and 0xFF) shl 24) or
            ((transcript[1].toLong() and 0xFF) shl 16) or
            ((transcript[2].toLong() and 0xFF) shl 8) or
            (transcript[3].toLong() and 0xFF)
        return (value % 1_000_000).toString().padStart(6, '0')
    }

    private fun derive(ikm: ByteArray, salt: ByteArray, info: String, length: Int): ByteArray =
        Crypto.hkdfSha256(ikm, salt, info.toByteArray(Charsets.UTF_8), length)

    fun pairingSecret(shared: ByteArray, transcript: ByteArray): ByteArray {
        if (shared.size != 32 || transcript.size != 32) fail(Status.OUT_OF_RANGE)
        return derive(shared, transcript, "LanScreen-PSK-v1", 32)
    }

    fun combinePsk(storedPsk: ByteArray, pairingSecret: ByteArray, transcript: ByteArray): ByteArray {
        if (storedPsk.size != 32 || pairingSecret.size != 32 || transcript.size != 32) {
            fail(Status.OUT_OF_RANGE)
        }
        val ikm = concat(storedPsk, pairingSecret)
        val out = derive(ikm, transcript, "LanScreen-PSK-Combine-v1", 32)
        secureZero(ikm)
        return out
    }

    data class PairKeys(
        val keyC2S: ByteArray,
        val keyS2C: ByteArray,
        val saltC2S: ByteArray,
        val saltS2C: ByteArray,
    )

    fun derivePairKeys(psk: ByteArray, transcript: ByteArray): PairKeys {
        if (psk.size != 32 || transcript.size != 32) fail(Status.OUT_OF_RANGE)
        val material = derive(psk, transcript, "LanScreen-Pair-v1", 72)
        return PairKeys(
            keyC2S = material.copyOfRange(0, 32),
            keyS2C = material.copyOfRange(32, 64),
            saltC2S = material.copyOfRange(64, 68),
            saltS2C = material.copyOfRange(68, 72),
        )
    }

    data class SessionKeys(
        val ctrlKeyC2S: ByteArray,
        val ctrlKeyS2C: ByteArray,
        val videoKey: ByteArray,
        val audioKey: ByteArray,
        val ctrlSaltC2S: ByteArray,
        val ctrlSaltS2C: ByteArray,
        val videoSalt: ByteArray,
        val audioSalt: ByteArray,
        val fecKey: ByteArray = ByteArray(0),
        val fecSalt: ByteArray = ByteArray(0),
    )

    /**
     * salt = nonceC || nonceS（AUTH: nonceC2||nonceS；RESUME: nonceC3||nonceS2）。
     * protoVersion >= 2 时用 "LanScreen-Session-v2" 派生 208B（前 144B 布局同 V1）。
     */
    fun deriveSessionKeys(
        psk: ByteArray,
        nonceC: ByteArray,
        nonceS: ByteArray,
        protoVersion: Int = Protocol.VERSION,
    ): SessionKeys {
        if (psk.size != 32 || nonceC.size != 16 || nonceS.size != 16) fail(Status.OUT_OF_RANGE)
        if (protoVersion == 0) fail(Status.OUT_OF_RANGE)
        val v2 = protoVersion >= 2
        val material = if (v2) {
            derive(psk, concat(nonceC, nonceS), "LanScreen-Session-v2", 208)
        } else {
            derive(psk, concat(nonceC, nonceS), "LanScreen-Session-v1", 144)
        }
        return SessionKeys(
            ctrlKeyC2S = material.copyOfRange(0, 32),
            ctrlKeyS2C = material.copyOfRange(32, 64),
            videoKey = material.copyOfRange(64, 96),
            audioKey = material.copyOfRange(96, 128),
            ctrlSaltC2S = material.copyOfRange(128, 132),
            ctrlSaltS2C = material.copyOfRange(132, 136),
            videoSalt = material.copyOfRange(136, 140),
            audioSalt = material.copyOfRange(140, 144),
            fecKey = if (v2) material.copyOfRange(144, 176) else ByteArray(0),
            fecSalt = if (v2) material.copyOfRange(176, 180) else ByteArray(0),
        )
    }

    fun pairProof(
        psk: ByteArray,
        transcript: ByteArray,
        type: MessageType,
        bodyNoProof: ByteArray,
        client: Boolean,
    ): ByteArray {
        if (psk.size != 32 || transcript.size != 32) fail(Status.OUT_OF_RANGE)
        if (type != MessageType.PAIR_CONFIRM && type != MessageType.PAIR_RESULT) {
            fail(Status.OUT_OF_RANGE)
        }
        if (bodyNoProof.size > 0xFFFF) fail(Status.OUT_OF_RANGE)
        val writer = ByteWriter()
        writer.str(if (client) "LSPAIR1/client" else "LSPAIR1/server")
        writer.bytes(transcript)
        writer.u8(type.code)
        writer.u16(bodyNoProof.size)
        writer.bytes(bodyNoProof)
        val input = writer.toByteArray()
        val proof = Crypto.hmacSha256(psk, input)
        secureZero(input)
        return proof
    }

    fun pairProofFromBody(
        psk: ByteArray,
        transcript: ByteArray,
        type: MessageType,
        bodyWithProof: ByteArray,
        client: Boolean,
    ): ByteArray {
        val stripped = stripTlv(bodyWithProof, Tag.PROOF) ?: fail(Status.MISSING_FIELD)
        return pairProof(psk, transcript, type, stripped, client)
    }

    fun authProof(psk: ByteArray, deviceId: ByteArray, nonceC2: ByteArray, nonceS: ByteArray): ByteArray {
        if (psk.size != 32 || deviceId.size != 16 || nonceC2.size != 16 || nonceS.size != 16) {
            fail(Status.OUT_OF_RANGE)
        }
        val writer = ByteWriter()
        writer.str("LSAUTH1")
        writer.bytes(deviceId)
        writer.bytes(nonceC2)
        writer.bytes(nonceS)
        val input = writer.toByteArray()
        val proof = Crypto.hmacSha256(psk, input)
        secureZero(input)
        return proof
    }
}

/** 控制面发送封装：维护 seq（每个密钥 epoch 从 1 开始）。 */
class ControlSealer(private var key: ByteArray = ByteArray(0), private var salt: ByteArray = ByteArray(0)) {
    private var seq: Long = 1
    var version: Int = Protocol.VERSION
        private set

    init {
        if (key.isNotEmpty()) {
            if (key.size != Crypto.AES256_KEY_SIZE || salt.size != 4) fail(Status.OUT_OF_RANGE)
            key = key.copyOf()
            salt = salt.copyOf()
        }
    }

    /** 控制帧头 version（默认 1；V2 会话设为 2）。HELLO/HELLO_ACK 明文帧恒为 1。 */
    fun setVersion(value: Int) {
        if (value == Protocol.PROTO_V1 || value == Protocol.PROTO_V2) version = value
    }

    fun resetEpoch(key: ByteArray, salt: ByteArray) {
        if (key.size != Crypto.AES256_KEY_SIZE || salt.size != 4) fail(Status.OUT_OF_RANGE)
        this.key = key.copyOf()
        this.salt = salt.copyOf()
        seq = 1
    }

    fun nextSeq(): Long = seq

    fun hasKey(): Boolean = key.isNotEmpty()

    fun seal(
        type: MessageType,
        plaintextBody: ByteArray,
        status: Int = 0,
        extraFlags: Int = 0,
    ): ByteArray {
        if (key.isEmpty()) fail(Status.INTERNAL)
        if (type == MessageType.HELLO || type == MessageType.HELLO_ACK) fail(Status.UNSUPPORTED)
        if (plaintextBody.size + Protocol.GCM_TAG_SIZE > Protocol.MAX_CONTROL_BODY) {
            fail(Status.BAD_LENGTH)
        }
        if (seq >= 0xFFFFFFFFL) fail(Status.OUT_OF_RANGE)

        val header = ControlHeader(
            type = type,
            bodyLen = plaintextBody.size + Protocol.GCM_TAG_SIZE,
            seq = seq,
            flags = ControlFlag.ENCRYPTED or (extraFlags and ControlFlag.ENCRYPTED.inv()),
            status = status,
            version = version,
        )
        val headerBytes = header.encode()
        val nonce = concat(salt, u64(seq))
        val aead = Crypto.aesGcmEncrypt(key, nonce, headerBytes, plaintextBody)
        seq++
        return concat(headerBytes, aead.ciphertext, aead.tag)
    }

    fun sealPlaintext(
        type: MessageType,
        body: ByteArray,
        status: Int = 0,
        flags: Int = 0,
    ): ByteArray {
        // HELLO/HELLO_ACK 帧头版本必须恒为 1，旧端才能解析（版本通过 TLV 协商）。
        val headerVersion = if (type == MessageType.HELLO || type == MessageType.HELLO_ACK) {
            Protocol.PROTO_V1
        } else {
            version
        }
        val header = ControlHeader(
            type = type,
            bodyLen = body.size,
            seq = 0,
            flags = flags and ControlFlag.ENCRYPTED.inv(),
            status = status,
            version = headerVersion,
        )
        return concat(header.encode(), body)
    }

    private fun u64(value: Long): ByteArray {
        val writer = ByteWriter()
        writer.u64(value)
        return writer.toByteArray()
    }
}

data class OpenedControl(val header: ControlHeader, val body: ByteArray)

/** 控制面接收封装：校验头、重放窗口 64、GCM 解密。 */
class ControlOpener {
    private var key: ByteArray = ByteArray(0)
    private var salt: ByteArray = ByteArray(0)
    private var highest: Long = 0
    private var bits: Long = 0
    private var any: Boolean = false

    fun setEpoch(key: ByteArray, salt: ByteArray) {
        if (key.size != Crypto.AES256_KEY_SIZE || salt.size != 4) fail(Status.OUT_OF_RANGE)
        this.key = key.copyOf()
        this.salt = salt.copyOf()
        highest = 0
        bits = 0
        any = false
    }

    fun hasKey(): Boolean = key.isNotEmpty()

    fun open(frame: ByteArray): OpenedControl {
        if (frame.size < Protocol.CONTROL_HEADER_SIZE) fail(Status.TRUNCATED)
        val header = ControlHeader.decode(frame)
        if (header.bodyLen > Protocol.MAX_CONTROL_BODY) fail(Status.BAD_LENGTH)
        if (frame.size != Protocol.CONTROL_HEADER_SIZE + header.bodyLen) fail(Status.BAD_LENGTH)

        val body = frame.copyOfRange(Protocol.CONTROL_HEADER_SIZE, frame.size)
        if (!header.encrypted) {
            if (!header.type.plaintext) fail(Status.UNSUPPORTED)
            return OpenedControl(header, body)
        }

        if (key.isEmpty()) fail(Status.AUTH_FAILED)
        if (header.bodyLen < Protocol.GCM_TAG_SIZE) fail(Status.BAD_LENGTH)
        if (!checkReplay(header.seq)) fail(Status.REPLAY)

        val ciphertext = body.copyOfRange(0, body.size - Protocol.GCM_TAG_SIZE)
        val tag = body.copyOfRange(body.size - Protocol.GCM_TAG_SIZE, body.size)
        val nonce = concat(salt, u64(header.seq))
        val aad = frame.copyOfRange(0, Protocol.CONTROL_HEADER_SIZE)
        val plaintext = Crypto.aesGcmDecrypt(key, nonce, aad, ciphertext, tag)

        // 解密成功后校验 TLV 结构，避免把畸形消息交给上层。
        TlvReader(plaintext)
        commitReplay(header.seq)
        return OpenedControl(header, plaintext)
    }

    private fun checkReplay(seq: Long): Boolean {
        if (!any) return true
        if (seq > highest) return true
        val distance = highest - seq
        if (distance >= Protocol.CONTROL_REPLAY_WINDOW) return false
        return (bits shr distance.toInt()) and 1L == 0L
    }

    private fun commitReplay(seq: Long) {
        if (!any) {
            any = true
            highest = seq
            bits = 1
            return
        }
        if (seq > highest) {
            val distance = seq - highest
            bits = if (distance >= 64) 1 else (bits shl distance.toInt()) or 1
            highest = seq
            return
        }
        bits = bits or (1L shl (highest - seq).toInt())
    }

    private fun u64(value: Long): ByteArray {
        val writer = ByteWriter()
        writer.u64(value)
        return writer.toByteArray()
    }
}
