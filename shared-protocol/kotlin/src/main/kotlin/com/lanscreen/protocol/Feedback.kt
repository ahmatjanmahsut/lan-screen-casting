// LanScreen 协议库 — UDP 反馈通道（spec/protocol.md §8）
package com.lanscreen.protocol

object Feedback {
    const val HEADER_SIZE = 20
    const val HMAC_SIZE = 8
    const val MAX_SIZE = 512
    const val MAX_BITMAP_LEN = MAX_SIZE - HEADER_SIZE - HMAC_SIZE  // 484 B ≈ 3872 分片
}

enum class FeedbackType(val code: Int) {
    NACK(1), KEYFRAME_REQUEST(2), STATS_FAST(3);

    companion object {
        fun fromCode(code: Int): FeedbackType? = entries.firstOrNull { it.code == code }
    }
}

data class FeedbackPacket(
    val type: FeedbackType,
    val sessionTag: Long,
    val feedbackSeq: Long,
    val frameId: Long,
    val reason: Int = 0,
    val bitmap: ByteArray = ByteArray(0),
    val version: Int = Protocol.VERSION,
)

fun bitmapBytesForFragments(fragCount: Int): Int = (fragCount + 7) / 8

fun bitmapBit(bitmap: ByteArray, index: Int): Boolean {
    val byteIndex = index / 8
    if (byteIndex >= bitmap.size) return false
    return (bitmap[byteIndex].toInt() and (1 shl (index % 8))) != 0
}

fun setBitmapBit(bitmap: ByteArray, index: Int) {
    val byteIndex = index / 8
    if (byteIndex >= bitmap.size) return
    bitmap[byteIndex] = (bitmap[byteIndex].toInt() or (1 shl (index % 8))).toByte()
}

/** 编码并追加 HMAC（key 为 ctrlKeyC2S，截断前 8 B）。 */
fun encodeFeedbackPacket(packet: FeedbackPacket, hmacKey: ByteArray): ByteArray {
    if (packet.version != Protocol.PROTO_V1 && packet.version != Protocol.PROTO_V2) {
        fail(Status.BAD_VERSION)
    }
    if (packet.bitmap.size > Feedback.MAX_BITMAP_LEN) fail(Status.OUT_OF_RANGE)
    val isNack = packet.type == FeedbackType.NACK
    if (isNack && packet.bitmap.isEmpty()) fail(Status.OUT_OF_RANGE)
    if (packet.type == FeedbackType.KEYFRAME_REQUEST && packet.bitmap.isNotEmpty()) {
        fail(Status.OUT_OF_RANGE)
    }
    if (packet.type == FeedbackType.STATS_FAST && packet.bitmap.isNotEmpty() &&
        packet.bitmap.size != 18
    ) {
        fail(Status.BAD_LENGTH)
    }
    // spec §8：NACK reason 填 0；KEYFRAME_REQ reason ∈ 1..5
    if (isNack && packet.reason != 0) fail(Status.OUT_OF_RANGE)
    if (packet.type == FeedbackType.KEYFRAME_REQUEST && packet.reason !in 1..5) fail(Status.OUT_OF_RANGE)

    val writer = ByteWriter()
    writer.u16(Protocol.FEEDBACK_MAGIC)
    writer.u8(packet.version)
    writer.u8(packet.type.code)
    writer.u32(packet.sessionTag)
    writer.u32(packet.feedbackSeq)
    writer.u32(packet.frameId)
    writer.u16(packet.bitmap.size)
    writer.u16(packet.reason)
    writer.bytes(packet.bitmap)
    val body = writer.toByteArray()
    val mac = Crypto.hmacSha256(hmacKey, body)
    return concat(body, mac.copyOfRange(0, Feedback.HMAC_SIZE))
}

fun decodeFeedbackPacket(datagram: ByteArray, hmacKey: ByteArray): FeedbackPacket {
    if (datagram.size < Feedback.HEADER_SIZE + Feedback.HMAC_SIZE) fail(Status.TRUNCATED)
    if (datagram.size > Feedback.MAX_SIZE) fail(Status.BAD_LENGTH)

    val payloadLength = datagram.size - Feedback.HMAC_SIZE
    val expected = Crypto.hmacSha256(hmacKey, datagram.copyOfRange(0, payloadLength))
    val mac = datagram.copyOfRange(payloadLength, datagram.size)
    if (!Crypto.constantTimeEqualsPrefix(expected, mac, Feedback.HMAC_SIZE)) {
        fail(Status.AUTH_FAILED)
    }

    val reader = ByteReader(datagram)
    if (reader.u16() != Protocol.FEEDBACK_MAGIC) fail(Status.BAD_MAGIC)
    val version = reader.u8()
    if (version != Protocol.PROTO_V1 && version != Protocol.PROTO_V2) fail(Status.BAD_VERSION)
    val type = FeedbackType.fromCode(reader.u8()) ?: fail(Status.BAD_TYPE)
    val sessionTag = reader.u32()
    val feedbackSeq = reader.u32()
    val frameId = reader.u32()
    val bitmapLen = reader.u16()
    val reason = reader.u16()
    val bodyLength = datagram.size - Feedback.HEADER_SIZE - Feedback.HMAC_SIZE
    if (bitmapLen != bodyLength) fail(Status.BAD_LENGTH)
    if (bitmapLen > Feedback.MAX_BITMAP_LEN) fail(Status.BAD_LENGTH)
    val bitmap = if (bitmapLen == 0) ByteArray(0) else reader.bytes(bitmapLen)

    if (type == FeedbackType.NACK && bitmap.isEmpty()) fail(Status.BAD_LENGTH)
    if (type == FeedbackType.KEYFRAME_REQUEST && bitmap.isNotEmpty()) fail(Status.BAD_LENGTH)
    if (type == FeedbackType.STATS_FAST && bitmap.isNotEmpty() && bitmap.size != 18) {
        fail(Status.BAD_LENGTH)
    }
    return FeedbackPacket(type, sessionTag, feedbackSeq, frameId, reason, bitmap, version)
}
