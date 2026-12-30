package com.lanscreen.tv.proto

import java.io.ByteArrayOutputStream
import java.nio.ByteBuffer
import java.nio.ByteOrder

/**
 * 控制帧：16B 定长头 + body（TLV 或 密文+16B tag）。
 * | magic u16 | version u8 | type u8 | bodyLen u32 | seq u32 | flags u8 | reserved u8 | status u16 |
 * 全小端。加密时 AAD = 16B 头。
 */
data class ControlFrame(
    val type: Int,
    val seq: Int,
    val flags: Int,
    val status: Int,
    val body: ByteArray,
    /** 帧头 version 字节（V1=1 / V2=2；默认 1 保持 V1 向量逐字节一致） */
    val version: Int = Protocol.PROTO_V1,
) {
    fun isEncrypted(): Boolean = flags and Protocol.FLAG_ENCRYPTED != 0
}

object ControlCodec {

    /** 编码帧（body 为明文 TLV 或已加密的 密文||tag） */
    fun encode(frame: ControlFrame): ByteArray {
        val out = ByteArray(Protocol.CTRL_HEADER_LEN + frame.body.size)
        val b = ByteBuffer.wrap(out).order(ByteOrder.LITTLE_ENDIAN)
        b.putShort(Protocol.CTRL_MAGIC.toShort())
        b.put(frame.version.toByte())               // version
        b.put(frame.type.toByte())
        b.putInt(frame.body.size)
        b.putInt(frame.seq)
        b.put(frame.flags.toByte())
        b.put(0.toByte())                            // reserved
        b.putShort(frame.status.toShort())
        System.arraycopy(frame.body, 0, out, Protocol.CTRL_HEADER_LEN, frame.body.size)
        return out
    }

    /** 头解析（从流缓冲前 16B） */
    fun parseHeader(head16: ByteArray): Triple<Int, Int, Int> {
        // 返回 (type, flags, bodyLen)
        val b = ByteBuffer.wrap(head16).order(ByteOrder.LITTLE_ENDIAN)
        val magic = b.short.toInt() and 0xFFFF
        if (magic != Protocol.CTRL_MAGIC) throw ProtocolException("控制帧 magic 非法: $magic")
        val version = b.get().toInt() and 0xFF
        if (version !in Protocol.PROTO_MIN..Protocol.PROTO_MAX) throw ProtocolException("控制协议版本不支持: $version")
        val type = b.get().toInt() and 0xFF
        val bodyLen = b.int
        if (bodyLen < 0 || bodyLen > Protocol.MAX_CTRL_BODY) throw ProtocolException("body 长度非法: $bodyLen")
        return Triple(type, 0, bodyLen)   // flags/status 由 parseFrame 完整解析
    }

    /** 完整帧解析（头 + body 齐备后调用） */
    fun parseFrame(data: ByteArray, len: Int): ControlFrame {
        if (len < Protocol.CTRL_HEADER_LEN) throw ProtocolException("帧长度不足")
        val b = ByteBuffer.wrap(data, 0, len).order(ByteOrder.LITTLE_ENDIAN)
        val magic = b.short.toInt() and 0xFFFF
        if (magic != Protocol.CTRL_MAGIC) throw ProtocolException("控制帧 magic 非法")
        val version = b.get().toInt() and 0xFF
        if (version !in Protocol.PROTO_MIN..Protocol.PROTO_MAX) throw ProtocolException("控制协议版本不支持: $version")
        val type = b.get().toInt() and 0xFF
        val bodyLen = b.int
        if (bodyLen < 0 || len - Protocol.CTRL_HEADER_LEN < bodyLen) throw ProtocolException("body 长度非法")
        val seq = b.int
        val flags = b.get().toInt() and 0xFF
        b.get()  // reserved
        val status = b.short.toInt() and 0xFFFF
        val body = ByteArray(bodyLen)
        System.arraycopy(data, Protocol.CTRL_HEADER_LEN, body, 0, bodyLen)
        return ControlFrame(type, seq, flags, status, body, version)
    }

    // ---- 消息构造辅助：TLV body 组装 ----
    fun buildTlv(build: (ByteArrayOutputStream) -> Unit): ByteArray {
        val out = ByteArrayOutputStream()
        build(out)
        return out.toByteArray()
    }

    /** 加密一个控制 body（TLV 明文 → 密文||tag） */
    fun encryptBody(key: ByteArray, salt4: ByteArray, seq: Int, header16: ByteArray, plaintext: ByteArray): ByteArray {
        val nonce = Crypto.gcmNonce(salt4, seq.toLong())
        return Gcm.encrypt(key, nonce, header16, plaintext)
    }

    /** 解密一个控制 body */
    fun decryptBody(key: ByteArray, salt4: ByteArray, seq: Int, header16: ByteArray, body: ByteArray): ByteArray {
        val nonce = Crypto.gcmNonce(salt4, seq.toLong())
        return Gcm.decrypt(key, nonce, header16, body)
    }
}
