package com.lanscreen.tv.control

import com.lanscreen.tv.proto.ControlFrame
import com.lanscreen.tv.proto.Crypto
import com.lanscreen.tv.proto.Gcm
import com.lanscreen.tv.proto.HandshakeState
import com.lanscreen.tv.proto.PairKeys
import com.lanscreen.tv.proto.Protocol
import com.lanscreen.tv.proto.ProtocolException
import com.lanscreen.tv.proto.ReplayWindow
import com.lanscreen.tv.proto.SessionKeys
import java.nio.ByteBuffer
import java.nio.ByteOrder

/**
 * 控制面加密上下文：
 * - 明文阶段：HELLO/HELLO_ACK
 * - 配对阶段：PAIR_CONFIRM/PAIR_RESULT/AUTH_REQ 用 pairKey（C2S seq: PAIR_CONFIRM=1、AUTH_REQ=2）
 * - 会话阶段：其余消息用 ctrlKey（C2S/S2C 各自 seq 从 1 起，AUTH_OK 开启新 epoch）
 *
 * 关键约束（规范 §3.1）：AAD 必须是**即将发送/刚接收的完整 16B 头**，其中 type/status/bodyLen/seq/flags
 * 都是真实值；因此本类不再使用占位头，而是在加密前用真实字段构造头，且由本类唯一分配加密帧的 seq。
 */
class ControlCrypto {

    var hs: HandshakeState? = null

    // 发送 seq（各密钥 epoch + 方向独立，从 1 递增）
    var pairSeqC2S: Int = 0; private set
    var ctrlSeqC2S: Int = 0; private set

    // 接收重放窗口（配对阶段 / 会话阶段）
    private val replayPair = ReplayWindow(Protocol.REPLAY_WINDOW)
    private val replayCtrl = ReplayWindow(Protocol.REPLAY_WINDOW)

    /** 一次加密后的帧要素：调用方必须用它构造线上头，保证 AAD 与线上头逐字节一致。 */
    data class Sealed(
        val seq: Int, val flags: Int, val status: Int, val body: ByteArray,
        val version: Int = Protocol.PROTO_V1,
    )

    /** 当前配对密钥集（PSK 派生后可用） */
    private fun pairKeys(): PairKeys = hs?.pairKeys ?: throw ProtocolException("pair keys 未就绪")
    private fun sessionKeys(): SessionKeys = hs?.sessionKeys ?: throw ProtocolException("session keys 未就绪")

    /** 会话协商版本（HELLO_ACK 后生效；默认 1） */
    private fun sessionVersion(): Int = hs?.protoVersion ?: Protocol.PROTO_V1

    // ---- epoch 管理 ----

    /** AUTH_OK / RESUME_OK 后开启新会话 epoch：seq 归 1，接收窗口清空 */
    fun beginSessionEpoch() {
        ctrlSeqC2S = 0
        resetReplay(replayCtrl)
    }

    /** 重新派生 PSK 后重置配对 epoch */
    fun beginPairEpoch() {
        pairSeqC2S = 0
        resetReplay(replayPair)
    }

    /** 已配对流程跳过 PAIR_CONFIRM：AUTH_REQ 仍按规范使用 seq=2。 */
    fun prepareAuthReqSeq() {
        pairSeqC2S = 1
    }

    private fun resetReplay(w: ReplayWindow) {
        // ReplayWindow 没有公开 reset：用同尺寸的新实例替换不可行（val），因此增加 reset()。
        w.reset()
    }

    // ---- 配对阶段 ----

    /** 加密配对阶段 C2S 消息（PAIR_CONFIRM/AUTH_REQ） */
    fun encryptPair(type: Int, tlvBody: ByteArray, status: Int = 0): Sealed {
        val pk = pairKeys()
        pairSeqC2S += 1
        val seq = pairSeqC2S
        val ver = sessionVersion()
        return Sealed(
            seq = seq,
            flags = Protocol.FLAG_ENCRYPTED,
            status = status,
            body = encryptWith(type, status, pk.pairKeyC2S, pk.pairSaltC2S, seq, tlvBody, ver),
            version = ver,
        )
    }

    /** 解密 S2C 配对阶段消息（PAIR_RESULT / 加密的 AUTH_FAIL） */
    fun decryptPair(frame: ControlFrame): ByteArray {
        val pk = pairKeys()
        val (key, salt) = if (frame.type == Protocol.MSG_PAIR_RESULT || frame.type == Protocol.MSG_AUTH_FAIL) {
            pk.pairKeyS2C to pk.pairSaltS2C
        } else {
            pk.pairKeyC2S to pk.pairSaltC2S
        }
        if (!replayPair.accept(frame.seq.toLong())) throw ProtocolException("配对消息 seq 重放: ${frame.seq}")
        return decryptWith(key, salt, frame)
    }

    // ---- 会话阶段 ----

    /** 加密会话阶段消息（S2C 不经过这里；本端作为 TV 只发 C2S） */
    fun encryptCtrl(type: Int, tlvBody: ByteArray, status: Int = 0): Sealed {
        val sk = sessionKeys()
        ctrlSeqC2S += 1
        val seq = ctrlSeqC2S
        val ver = sessionVersion()
        return Sealed(
            seq = seq,
            flags = Protocol.FLAG_ENCRYPTED,
            status = status,
            body = encryptWith(type, status, sk.ctrlKeyC2S, sk.ctrlSaltC2S, seq, tlvBody, ver),
            version = ver,
        )
    }

    /** 解密会话阶段 S→C 消息（AUTH_OK/RESUME_OK 及之后所有消息） */
    fun decryptCtrl(frame: ControlFrame): ByteArray {
        val sk = sessionKeys()
        if (!replayCtrl.accept(frame.seq.toLong())) throw ProtocolException("控制消息 seq 重放: ${frame.seq}")
        return decryptWith(sk.ctrlKeyS2C, sk.ctrlSaltS2C, frame)
    }

    // ---- 底层 ----

    private fun encryptWith(type: Int, status: Int, key: ByteArray, salt: ByteArray, seq: Int,
                            plaintext: ByteArray, version: Int): ByteArray {
        val cipherLen = plaintext.size + 16
        // AAD = 与线上完全一致的 16B 头（含真实 type/status/seq/bodyLen/flags/version）
        val head = buildHeader(type, status, cipherLen, seq, Protocol.FLAG_ENCRYPTED, version)
        val nonce = Crypto.gcmNonce(salt, seq.toLong())
        return Gcm.encrypt(key, nonce, head, plaintext)
    }

    private fun decryptWith(key: ByteArray, salt: ByteArray, frame: ControlFrame): ByteArray {
        // AAD = 收到的 16B 头逐字节重建（含收到的 version 字节；reserved 规范恒为 0）
        val head = buildHeader(frame.type, frame.status, frame.body.size, frame.seq, frame.flags, frame.version)
        val nonce = Crypto.gcmNonce(salt, frame.seq.toLong())
        return Gcm.decrypt(key, nonce, head, frame.body)
    }

    /** 构造真实 16B 控制帧头（LE）。version 默认 1（HELLO/HELLO_ACK 固定 1）。 */
    fun buildHeader(type: Int, status: Int, bodyLen: Int, seq: Int, flags: Int,
                    version: Int = Protocol.PROTO_V1): ByteArray {
        val out = ByteArray(Protocol.CTRL_HEADER_LEN)
        val b = ByteBuffer.wrap(out).order(ByteOrder.LITTLE_ENDIAN)
        b.putShort(Protocol.CTRL_MAGIC.toShort())
        b.put(version.toByte())   // version（HANDSHAKE 后 = 会话协商版本）
        b.put(type.toByte())
        b.putInt(bodyLen)
        b.putInt(seq)
        b.put(flags.toByte())
        b.put(0)                             // reserved 必须为 0（参与 AAD）
        b.putShort(status.toShort())
        return out
    }
}
