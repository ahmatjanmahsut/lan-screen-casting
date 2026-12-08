package com.lanscreen.tv.proto

import java.io.ByteArrayOutputStream
import java.nio.ByteBuffer
import java.nio.ByteOrder

/**
 * 发现包（UDP 47820）：12B 头 | magic u32(LSD1) | version u8 | type u8 | bodyLen u16 | requestId u32 |
 * body 为 TLV：0003 server_id、0004 alias、0001/0002 proto、0015 tcp_port、001E fingerprint、000C consent。
 */
data class DiscoveryPacket(
    val type: Int,
    val requestId: Int,
    val body: ByteArray,
) {
    // 惰性解析一次：避免 5 个属性各自整包 Tlv.parse（/24 扫描时是 N 倍冗余分配）
    private val fields: Map<Int, Tlv.Entry> by lazy(LazyThreadSafetyMode.SYNCHRONIZED) {
        Tlv.toMap(Tlv.parse(body))
    }
    val serverId: ByteArray? get() = fields[Protocol.TAG_DEVICE_ID]?.value
    val alias: String? get() = fields[Protocol.TAG_DEVICE_NAME]?.asString()
    val controlPort: Int get() = fields[Protocol.TAG_MEDIA_PORT]?.asInt() ?: Protocol.PORT_CONTROL
    val fingerprint: ByteArray? get() = fields[Protocol.TAG_FINGERPRINT]?.value
    val needConsent: Boolean get() = fields[Protocol.TAG_CONSENT]?.asBool() ?: true
}

object DiscoveryCodec {

    fun encodeProbe(requestId: Int): ByteArray = encode(Protocol.DISC_TYPE_PROBE, requestId, ByteArray(0))

    fun encodeAnnounce(requestId: Int, serverId: ByteArray, alias: String, protoMin: Int, protoMax: Int,
                       tcpPort: Int, fingerprint: ByteArray, consent: Boolean): ByteArray {
        val body = Tlv.buildTlv {
            Tlv.write(it, Protocol.TAG_DEVICE_ID, serverId)
            Tlv.str(it, Protocol.TAG_DEVICE_NAME, alias)
            Tlv.u16(it, Protocol.TAG_PROTO_MIN, protoMin)
            Tlv.u16(it, Protocol.TAG_PROTO_MAX, protoMax)
            Tlv.u16(it, Protocol.TAG_MEDIA_PORT, tcpPort)
            Tlv.write(it, Protocol.TAG_FINGERPRINT, fingerprint)
            Tlv.u8(it, Protocol.TAG_CONSENT, if (consent) 1 else 0)
        }
        return encode(Protocol.DISC_TYPE_ANNOUNCE, requestId, body)
    }

    private fun encode(type: Int, requestId: Int, body: ByteArray): ByteArray {
        val out = ByteArray(Protocol.DISC_HEADER_LEN + body.size)
        val b = ByteBuffer.wrap(out).order(ByteOrder.LITTLE_ENDIAN)
        b.putInt(Protocol.DISC_MAGIC.toInt())
        b.put(1.toByte())                      // version
        b.put(type.toByte())
        b.putShort(body.size.toShort())
        b.putInt(requestId)
        System.arraycopy(body, 0, out, Protocol.DISC_HEADER_LEN, body.size)
        return out
    }

    /** 解析（PC→TV 的 ANNOUNCE 或校验 PROBE） */
    fun parse(data: ByteArray, len: Int): DiscoveryPacket {
        if (len < Protocol.DISC_HEADER_LEN) throw ProtocolException("发现包长度不足")
        val b = ByteBuffer.wrap(data, 0, Protocol.DISC_HEADER_LEN).order(ByteOrder.LITTLE_ENDIAN)
        val magic = b.int.toLong() and 0xFFFFFFFFL
        if (magic != Protocol.DISC_MAGIC) throw ProtocolException("发现包 magic 非法")
        val version = b.get().toInt() and 0xFF
        if (version != 1) throw ProtocolException("发现协议版本不支持: $version")
        val type = b.get().toInt() and 0xFF
        val bodyLen = b.short.toInt() and 0xFFFF
        val requestId = b.int
        if (len - Protocol.DISC_HEADER_LEN < bodyLen) throw ProtocolException("发现包 body 长度非法")
        val body = ByteArray(bodyLen)
        System.arraycopy(data, Protocol.DISC_HEADER_LEN, body, 0, bodyLen)
        return DiscoveryPacket(type, requestId, body)
    }
}
