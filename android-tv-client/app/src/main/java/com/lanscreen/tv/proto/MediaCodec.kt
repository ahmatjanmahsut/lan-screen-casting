package com.lanscreen.tv.proto

import java.nio.ByteBuffer
import java.nio.ByteOrder

/**
 * 媒体包：24B 头 + 分片载荷（GCM 时为 密文||16B tag）。
 * | magic u16 | version u8 | flags u8 | sessionTag u32 | packetSeq u32 | frameId u32 | fragIndex u16 | fragCount u16 | sendTsUs u32 |
 * flags: bit0 KEYFRAME bit1 CONFIG bit2 MARKER bit3 RETRANSMIT bit4 ENCRYPTED bits5-7 payloadType
 * 加密：视频 videoKey/videoSalt、音频 audioKey/audioSalt，nonce = 4B salt || u64(packetSeq)，AAD = 24B 头。
 */
data class MediaPacket(
    val flags: Int,
    val sessionTag: Int,
    val packetSeq: Int,
    val frameId: Int,
    val fragIndex: Int,
    val fragCount: Int,
    val sendTsUs: Int,
    val payload: ByteArray,
) {
    val keyframe: Boolean get() = flags and Protocol.MFLAG_KEYFRAME != 0
    val config: Boolean get() = flags and Protocol.MFLAG_CONFIG != 0
    val marker: Boolean get() = flags and Protocol.MFLAG_MARKER != 0
    val retransmit: Boolean get() = flags and Protocol.MFLAG_RETRANSMIT != 0
    val encrypted: Boolean get() = flags and Protocol.MFLAG_ENCRYPTED != 0
    val payloadType: Int get() = (flags shr Protocol.MFLAG_PAYLOAD_SHIFT) and 0x07
}

object MediaCodec {

    /** 解析 24B 头 + 载荷（不做解密；调用方用 packetSeq/salt 解密） */
    fun parse(data: ByteArray, len: Int): MediaPacket {
        if (len < Protocol.MEDIA_HEADER_LEN) throw ProtocolException("媒体包长度不足: $len")
        // 规范 §7：UDP 载荷 ≤ 1440B（24 头 + 1400 明文 + 16 tag），不触发 IP 分片
        if (len > Protocol.MEDIA_MAX_PAYLOAD) throw ProtocolException("媒体包超长: $len")
        val b = ByteBuffer.wrap(data, 0, Protocol.MEDIA_HEADER_LEN).order(ByteOrder.LITTLE_ENDIAN)
        val magic = b.short.toInt() and 0xFFFF
        if (magic != Protocol.MEDIA_MAGIC) throw ProtocolException("媒体包 magic 非法")
        val version = b.get().toInt() and 0xFF
        if (version != 1) throw ProtocolException("媒体协议版本不支持: $version")
        val flags = b.get().toInt() and 0xFF
        val sessionTag = b.int
        val packetSeq = b.int
        val frameId = b.int
        val fragIndex = b.short.toInt() and 0xFFFF
        val fragCount = b.short.toInt() and 0xFFFF
        val sendTsUs = b.int
        if (fragCount < 1 || fragCount > Protocol.MAX_FRAG_COUNT) throw ProtocolException("fragCount 非法: $fragCount")
        if (fragIndex >= fragCount) throw ProtocolException("fragIndex 越界: $fragIndex/$fragCount")
        val payloadType = (flags shr Protocol.MFLAG_PAYLOAD_SHIFT) and 0x07
        if (payloadType != Protocol.PAYLOAD_H264 && payloadType != Protocol.PAYLOAD_H265 &&
            payloadType != Protocol.PAYLOAD_OPUS) {
            throw ProtocolException("payloadType 非法: $payloadType")
        }
        val payload = ByteArray(len - Protocol.MEDIA_HEADER_LEN)
        System.arraycopy(data, Protocol.MEDIA_HEADER_LEN, payload, 0, payload.size)
        return MediaPacket(flags, sessionTag, packetSeq, frameId, fragIndex, fragCount, sendTsUs, payload)
    }

    /** 重建 24B 媒体头（用于 GCM AAD；发送端 AAD 就是收到的这段头）。 */
    fun encodeHeader(p: MediaPacket): ByteArray {
        val head = ByteArray(Protocol.MEDIA_HEADER_LEN)
        val b = ByteBuffer.wrap(head).order(ByteOrder.LITTLE_ENDIAN)
        b.putShort(Protocol.MEDIA_MAGIC.toShort())
        b.put(1)                                  // version
        b.put(p.flags.toByte())
        b.putInt(p.sessionTag)
        b.putInt(p.packetSeq)
        b.putInt(p.frameId)
        b.putShort(p.fragIndex.toShort())
        b.putShort(p.fragCount.toShort())
        b.putInt(p.sendTsUs)
        return head
    }

    /** 用视频/音频密钥解密载荷；规范 §7：AAD = 完整 24B 头。 */
    fun decryptPayload(p: MediaPacket, key: ByteArray, salt4: ByteArray): ByteArray {
        val nonce = Crypto.gcmNonce(salt4, p.packetSeq.toLong() and 0xFFFFFFFFL)
        return Gcm.decrypt(key, nonce, encodeHeader(p), p.payload)
    }

    // ---- 反馈包（TV→PC UDP 47824）----
    // 20B 头 | magic u16 | version u8 | type u8 | sessionTag u32 | feedbackSeq u32 | frameId u32 | bitmapLen u16 | reason u16 |
    // 尾部 8B HMAC = HMAC-SHA256(ctrlKeyC2S, header||bitmap) 前 8B
    data class Feedback(
        val type: Int,
        val sessionTag: Int,
        val feedbackSeq: Int,
        val frameId: Int,
        val reason: Int,
        val bitmap: ByteArray,
    )

    /** 编码反馈包（含尾部 8B HMAC） */
    fun encodeFeedback(fb: Feedback, ctrlKeyC2S: ByteArray): ByteArray {
        val head = ByteArray(Protocol.FEEDBACK_HEADER_LEN)
        val b = ByteBuffer.wrap(head).order(ByteOrder.LITTLE_ENDIAN)
        b.putShort(Protocol.FEEDBACK_MAGIC.toShort())
        b.put(1.toByte())                              // version
        b.put(fb.type.toByte())
        b.putInt(fb.sessionTag)
        b.putInt(fb.feedbackSeq)
        b.putInt(fb.frameId)
        b.putShort(fb.bitmap.size.toShort())
        b.putShort(fb.reason.toShort())
        val out = ByteArray(head.size + fb.bitmap.size + Protocol.FEEDBACK_HMAC_LEN)
        System.arraycopy(head, 0, out, 0, head.size)
        System.arraycopy(fb.bitmap, 0, out, head.size, fb.bitmap.size)
        val mac = Crypto.hmacSha256(ctrlKeyC2S, out, 0, head.size + fb.bitmap.size)
        System.arraycopy(mac, 0, out, head.size + fb.bitmap.size, Protocol.FEEDBACK_HMAC_LEN)
        if (out.size > Protocol.FEEDBACK_MAX_PACKET) throw ProtocolException("反馈包超过 512B")
        return out
    }

    // ---- NACK bitmap：bit i=1 表示第 i 片缺失 ----
    /** 规范 §7.2：bitmap 长度 = ceil(fragCount/8) */
    fun bitmapBytesForFragments(fragCount: Int): Int = (fragCount + 7) / 8

    fun buildNackBitmap(fragCount: Int, missingFragIndices: IntArray): ByteArray {
        require(fragCount in 1..Protocol.MAX_FRAG_COUNT) { "fragCount 非法: $fragCount" }
        val bytes = ByteArray(bitmapBytesForFragments(fragCount))
        for (idx in missingFragIndices) {
            if (idx in 0 until fragCount) bytes[idx / 8] = (bytes[idx / 8].toInt() or (1 shl (idx % 8))).toByte()
        }
        return bytes
    }

    /** 校验 bitmap 长度是否与 fragCount 一致（不足一字节的尾部补 0 也算合法） */
    fun validateNackBitmap(fragCount: Int, bitmap: ByteArray): Boolean =
        fragCount in 1..Protocol.MAX_FRAG_COUNT && bitmap.size == bitmapBytesForFragments(fragCount)

    /** 解析 bitmap 中缺失分片的索引列表 */
    fun parseMissingIndices(bitmap: ByteArray): IntArray {
        val out = ArrayList<Int>()
        for (byteIdx in bitmap.indices) {
            var bits = bitmap[byteIdx].toInt()
            for (bit in 0 until 8) {
                if (bits and 1 != 0) out.add(byteIdx * 8 + bit)
                bits = bits shr 1
            }
        }
        return out.toIntArray()
    }
}
