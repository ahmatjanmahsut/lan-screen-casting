package com.lanscreen.tv.proto

import java.security.PrivateKey
import java.security.PublicKey
import javax.crypto.spec.SecretKeySpec
import javax.crypto.Cipher
import javax.crypto.spec.GCMParameterSpec

/**
 * 会话密钥集（V1：HKDF 输出 144B；V2：208B 追加 fecKey/fecSalt）：
 * [0..32) ctrlKeyC2S [32..64) ctrlKeyS2C [64..96) videoKey [96..128) audioKey
 * [128..132) ctrlSaltC2S [132..136) ctrlSaltS2C [136..140) videoSalt [140..144) audioSalt
 * V2: [144..176) fecKey [176..180) fecSalt
 */
data class SessionKeys(
    val ctrlKeyC2S: ByteArray, val ctrlKeyS2C: ByteArray,
    val videoKey: ByteArray, val audioKey: ByteArray,
    val ctrlSaltC2S: ByteArray, val ctrlSaltS2C: ByteArray,
    val videoSalt: ByteArray, val audioSalt: ByteArray,
    val fecKey: ByteArray = ByteArray(0),
    val fecSalt: ByteArray = ByteArray(0),
)

/**
 * 配对密钥集（pair HKDF 输出 72B）：
 * [0..32) pairKeyC2S [32..64) pairKeyS2C [64..68) pairSaltC2S [68..72) pairSaltS2C
 */
data class PairKeys(
    val pairKeyC2S: ByteArray, val pairKeyS2C: ByteArray,
    val pairSaltC2S: ByteArray, val pairSaltS2C: ByteArray,
)

/**
 * TV 端握手状态：HELLO→HELLO_ACK→(配对)→AUTH_REQ→AUTH_OK。
 * transcript 在 HELLO_ACK 验签后固化，之后所有派生共用。
 */
class HandshakeState {

    var deviceId: ByteArray = ByteArray(0); private set
    var serverId: ByteArray = ByteArray(0); private set
    var identityPriv: PrivateKey? = null; private set
    var serverIdentityPub: PublicKey? = null; private set
    var serverIdentityPub65: ByteArray = ByteArray(0); private set
    var ephPriv: PrivateKey? = null; private set
    var ephPub65: ByteArray = ByteArray(0); private set
    var nonceC: ByteArray = ByteArray(0); private set
    var nonceS: ByteArray = ByteArray(0); private set
    var serverPolicy: Int = Protocol.POLICY_SAS; private set
    var transcript: ByteArray = ByteArray(0); private set
    var psk: ByteArray = ByteArray(0); private set
    var pairKeys: PairKeys? = null; private set
    var sessionKeys: SessionKeys? = null; private set
    var sessionId: Int = 0; private set
    var sessionTag: Int = 0; private set
    var resumeToken: ByteArray = ByteArray(0); private set
    var feedbackPort: Int = Protocol.PORT_FEEDBACK; private set
    var heartbeatMs: Int = 2000; private set
    var capsGranted: Long = 0; private set
    var mediaPort: Int = Protocol.PORT_VIDEO; private set
    /** 协商后的会话协议版本（HELLO/HELLO_ACK 头仍为 1；RESUME 沿用保存值，默认 1） */
    var protoVersion: Int = Protocol.PROTO_V1; private set

    /** 阶段 1：准备 HELLO 的本地材料 */
    fun initHello(deviceId: ByteArray, identityPriv: PrivateKey, mediaPort: Int) {
        this.deviceId = deviceId
        this.identityPriv = identityPriv
        this.mediaPort = mediaPort
        val eph = Ecdh.generateEphemeral()
        this.ephPriv = eph.private
        this.ephPub65 = Crypto.encodePublicKey(eph.public)
        this.nonceC = Ecdh.randomNonce()
    }

    /**
     * 阶段 2：处理 HELLO_ACK 并验签。
     * transcript = SHA256(prefix || proto || server_id || device_id || idPubS || idPubC || ephS || ephC || nonceS || nonceC || policy)
     * 这里 proto 取 HELLO_ACK 通告的共同版本。
     */
    fun onHelloAck(
        serverId: ByteArray,
        serverIdentityPub: PublicKey,
        serverIdentityPub65: ByteArray,
        ephPubS65: ByteArray,
        nonceS: ByteArray,
        policy: Int,
        protoVersion: Int,
    ) {
        this.serverId = serverId
        this.serverIdentityPub = serverIdentityPub
        this.serverIdentityPub65 = serverIdentityPub65
        this.nonceS = nonceS
        this.serverPolicy = policy
        this.protoVersion = protoVersion
        val idPubC65 = Crypto.encodePublicKey(identityKeyPub())
        this.transcript = Crypto.transcript(
            protoVersion, serverId, deviceId,
            serverIdentityPub65, idPubC65,
            ephPubS65, ephPub65, nonceS, nonceC, policy,
        )
        // 验证服务器签名（对 transcript）
        // signature 由调用方先行校验；这里保存 transcript 供后续
    }

    /** identityPubC 65B（HELLO 携带） */
    fun identityKeyPub(): PublicKey {
        val priv = identityPriv ?: throw ProtocolException("握手未初始化")
        return EcKeys.publicFromPrivate(priv)
    }

    /** 阶段 3：验签通过后派生 PSK（首次配对 psk = pairing_secret；已配对则 combine） */
    fun derivePsk(previousPsk: ByteArray?) {
        val ephPubS65 = serverEphPub ?: throw ProtocolException("缺少服务器临时公钥")
        val peerPub = Crypto.decodePublicKey(ephPubS65)
        val shared = Ecdh.sharedSecret(ephPriv!!, peerPub)
        val pairingSecret = Crypto.hkdfSha256(shared, transcript, Protocol.INFO_PSK.toByteArray(), 32)
        this.psk = if (previousPsk != null && previousPsk.isNotEmpty()) {
            Crypto.hkdfSha256(previousPsk + pairingSecret, transcript, Protocol.INFO_PSK_COMBINE.toByteArray(), 32)
        } else {
            pairingSecret
        }
        // pair keys
        val pair = Crypto.hkdfSha256(psk, transcript, Protocol.INFO_PAIR.toByteArray(), 72)
        this.pairKeys = PairKeys(
            pairKeyC2S = pair.copyOfRange(0, 32),
            pairKeyS2C = pair.copyOfRange(32, 64),
            pairSaltC2S = pair.copyOfRange(64, 68),
            pairSaltS2C = pair.copyOfRange(68, 72),
        )
    }

    var serverEphPub: ByteArray? = null; private set

    fun setServerEphemeral(ephPubS65: ByteArray) { this.serverEphPub = ephPubS65 }

    /**
     * 阶段 4：AUTH_OK 后派生会话密钥。
     * protoVersion == 1：info=Session-v1，144B（与 V1 逐字节一致）。
     * protoVersion >= 2：info=Session-v2，208B，追加 fecKey=[144,176)、fecSalt=[176,180)。
     */
    fun deriveSessionKeys(nonceC2: ByteArray) {
        val salt = nonceC2 + nonceS
        val v2 = protoVersion >= Protocol.PROTO_V2
        val info = if (v2) Protocol.INFO_SESSION_V2 else Protocol.INFO_SESSION
        val len = if (v2) Protocol.SESSION_KEY_LEN_V2 else Protocol.SESSION_KEY_LEN
        val s = Crypto.hkdfSha256(psk, salt, info.toByteArray(), len)
        this.sessionKeys = SessionKeys(
            ctrlKeyC2S = s.copyOfRange(0, 32),
            ctrlKeyS2C = s.copyOfRange(32, 64),
            videoKey = s.copyOfRange(64, 96),
            audioKey = s.copyOfRange(96, 128),
            ctrlSaltC2S = s.copyOfRange(128, 132),
            ctrlSaltS2C = s.copyOfRange(132, 136),
            videoSalt = s.copyOfRange(136, 140),
            audioSalt = s.copyOfRange(140, 144),
            fecKey = if (v2) s.copyOfRange(Protocol.FEC_KEY_OFF, Protocol.FEC_KEY_OFF + Protocol.FEC_KEY_LEN) else ByteArray(0),
            fecSalt = if (v2) s.copyOfRange(Protocol.FEC_SALT_OFF, Protocol.FEC_SALT_OFF + Protocol.FEC_SALT_LEN) else ByteArray(0),
        )
    }

    fun onAuthOk(sessionId: Int, sessionTag: Int, resumeToken: ByteArray, feedbackPort: Int, heartbeatMs: Int, caps: Long) {
        this.sessionId = sessionId
        this.sessionTag = sessionTag
        this.resumeToken = resumeToken
        this.feedbackPort = feedbackPort
        this.heartbeatMs = heartbeatMs
        this.capsGranted = caps
    }

    /** 6 位配对码（transcript 派生，不上网） */
    fun pairingCode(): String = Crypto.pairingCode(transcript)

    /**
     * RESUME 阶段：新连接没有 transcript，只需 psk 与本次 nonceC3。
     * 规范 §10 的恢复密钥为 HKDF(psk, salt=nonceC3||nonceS2, info=Session-v1)。
     */
    fun initResume(deviceId: ByteArray, psk: ByteArray, nonceC3: ByteArray, mediaPort: Int,
                   protoVersion: Int = Protocol.PROTO_V1) {
        this.deviceId = deviceId
        this.psk = psk.copyOf()
        this.nonceC = nonceC3.copyOf()
        this.mediaPort = mediaPort
        this.protoVersion = protoVersion
    }

    /** RESUME_OK 后按 nonceC3||nonceS2 重派生会话密钥（新 epoch） */
    fun deriveResumeSessionKeys(nonceS2: ByteArray) {
        require(psk.size == 32) { "psk 未就绪" }
        require(nonceC.size == 16 && nonceS2.size == 16) { "resume nonce 长度非法" }
        this.nonceS = nonceS2.copyOf()
        deriveSessionKeys(nonceC)
    }

    // ---- PAIR_CONFIRM proof：HMAC(psk, ctx || transcript || type || u16(len) || bodyWithoutProof) ----
    // 规范 §6.6：u16 为小端（与全部定长整数一致）。
    fun pairProofC(bodyWithoutProof: ByteArray): ByteArray {
        val lenBytes = byteArrayOf(
            (bodyWithoutProof.size and 0xFF).toByte(), ((bodyWithoutProof.size shr 8) and 0xFF).toByte()
        )
        return Crypto.hmacSha256(
            psk,
            Protocol.HMAC_PAIR_CONTEXT_CLIENT.toByteArray(),
            transcript,
            byteArrayOf(Protocol.MSG_PAIR_CONFIRM.toByte()),
            lenBytes,
            bodyWithoutProof,
        )
    }

    fun verifyPairProofS(bodyWithoutProof: ByteArray, proof: ByteArray): Boolean {
        val lenBytes = byteArrayOf(
            (bodyWithoutProof.size and 0xFF).toByte(), ((bodyWithoutProof.size shr 8) and 0xFF).toByte()
        )
        val expect = Crypto.hmacSha256(
            psk,
            Protocol.HMAC_PAIR_CONTEXT_SERVER.toByteArray(),
            transcript,
            byteArrayOf(Protocol.MSG_PAIR_RESULT.toByte()),
            lenBytes,
            bodyWithoutProof,
        )
        return Crypto.constTimeEquals(expect, proof)
    }

    /** AUTH_REQ proof：HMAC(psk, LSAUTH1 || device_id || nonceC2 || nonceS) */
    fun authProof(nonceC2: ByteArray): ByteArray =
        Crypto.hmacSha256(psk, Protocol.HMAC_AUTH_CONTEXT.toByteArray(), deviceId, nonceC2, nonceS)

    /**
     * 仅供一致性测试注入向量状态（不参与生产流程）。
     * 用于以 vectors/handshake.json 校验 proof 字节序、密钥布局与 transcript 绑定。
     */
    internal fun loadVectorState(
        deviceId: ByteArray,
        transcript: ByteArray,
        psk: ByteArray,
        nonceS: ByteArray,
        pair: PairKeys,
        session: SessionKeys,
        protoVersion: Int = Protocol.PROTO_V1,
    ) {
        this.deviceId = deviceId.copyOf()
        this.transcript = transcript.copyOf()
        this.psk = psk.copyOf()
        this.nonceS = nonceS.copyOf()
        this.pairKeys = pair
        this.sessionKeys = session
        this.protoVersion = protoVersion
    }
}
