// LanScreen 协议库 — TLV 读写（spec/protocol.md §4）
package com.lanscreen.protocol

/**
 * TLV 写入器：编码为 u16 tag || u16 len || value。
 *
 * 与 C++ 版不同，Kotlin 侧超过限值直接抛异常（fail-fast），
 * 便于调用方在构造消息时立刻发现越界，而不是把错误带到线上。
 */
class TlvWriter {
    private val writer = ByteWriter()
    private var count = 0

    fun putU8(tag: Tag, value: Int) {
        begin(tag, 1)
        writer.u8(value)
    }

    fun putBool(tag: Tag, value: Boolean) = putU8(tag, if (value) 1 else 0)

    fun putU16(tag: Tag, value: Int) {
        begin(tag, 2)
        writer.u16(value)
    }

    fun putI16(tag: Tag, value: Int) = putU16(tag, value and 0xFFFF)

    fun putU32(tag: Tag, value: Long) {
        begin(tag, 4)
        writer.u32(value)
    }

    fun putI32(tag: Tag, value: Int) = putU32(tag, value.toLong() and 0xFFFFFFFFL)

    fun putU64(tag: Tag, value: Long) {
        begin(tag, 8)
        writer.u64(value)
    }

    fun putBytes(tag: Tag, value: ByteArray) {
        begin(tag, value.size)
        writer.bytes(value)
    }

    fun putString(tag: Tag, value: String) {
        val encoded = Utf8.encode(value)
        begin(tag, encoded.size)
        writer.bytes(encoded)
    }

    fun count(): Int = count

    fun toByteArray(): ByteArray = writer.toByteArray()

    private fun begin(tag: Tag, length: Int) {
        if (count >= Protocol.MAX_TLV_COUNT) fail(Status.TOO_MANY_FIELDS)
        if (length > 0xFFFF) fail(Status.BAD_LENGTH)
        if (writer.size() + 4 + length > Protocol.MAX_CONTROL_BODY) fail(Status.BAD_LENGTH)
        val max = maxLenOf(tag)
        if (max != 0 && length > max) fail(Status.OUT_OF_RANGE)
        writer.u16(tag.code)
        writer.u16(length)
        count++
    }

    /** 编码侧镜像 spec/tags.md 的 max 列（0 = 不限制） */
    private fun maxLenOf(tag: Tag): Int = when (tag) {
        Tag.DEVICE_ID, Tag.NONCE, Tag.RESUME_TOKEN -> 16
        Tag.DEVICE_NAME, Tag.MODEL, Tag.TARGET_ID, Tag.MIME -> 64
        Tag.APP_VERSION -> 32
        Tag.EPH_PUB, Tag.IDENTITY_PUB -> 65
        Tag.IDENTITY_SIG -> 64
        Tag.PROOF -> 32
        Tag.FINGERPRINT -> 32
        Tag.ERROR_TEXT -> 512
        Tag.TEXT -> 256
        Tag.FRAG_BITMAP -> 1024
        Tag.DATA -> 262144
        Tag.STATS_INTERVAL_MS -> 2
        Tag.ENCODER_OUT_KBPS -> 4
        Tag.QOS_ACTION -> 1
        else -> 0
    }
}

/** 单条 TLV；未知 tag 保留 rawTag 供前向兼容使用。 */
data class TlvEntry(val rawTag: Int, val tag: Tag?, val value: ByteArray, val offset: Int)

class TlvReader(body: ByteArray, private val depth: Int = 0) {
    val entries: MutableList<TlvEntry> = ArrayList()
    val ok: Boolean get() = true

    init {
        if (depth > Protocol.MAX_TLV_DEPTH) fail(Status.DEPTH_EXCEEDED)
        val reader = ByteReader(body)
        while (!reader.atEnd()) {
            if (entries.size >= Protocol.MAX_TLV_COUNT) fail(Status.TOO_MANY_FIELDS)
            val offset = reader.pos
            val rawTag = reader.u16()
            val length = reader.u16()
            val value = reader.bytes(length)
            entries.add(TlvEntry(rawTag, Tag.fromCode(rawTag), value, offset))
        }
    }

    fun has(tag: Tag): Boolean = entries.any { it.rawTag == tag.code }

    fun find(tag: Tag): ByteArray? = entries.firstOrNull { it.rawTag == tag.code }?.value

    fun sub(tag: Tag): TlvReader? {
        val value = find(tag) ?: return null
        return TlvReader(value, depth + 1)
    }

    fun require(tag: Tag): ByteArray = find(tag) ?: fail(Status.MISSING_FIELD, tag.name)

    fun requireSize(tag: Tag, size: Int): ByteArray {
        val value = require(tag)
        if (value.size != size) fail(Status.BAD_LENGTH, tag.name)
        return value
    }

    fun u8(tag: Tag): Int? {
        val value = find(tag) ?: return null
        if (value.size != 1) fail(Status.BAD_LENGTH, tag.name)
        return value[0].toInt() and 0xFF
    }

    fun u16(tag: Tag): Int? {
        val value = find(tag) ?: return null
        if (value.size != 2) fail(Status.BAD_LENGTH, tag.name)
        return (value[0].toInt() and 0xFF) or ((value[1].toInt() and 0xFF) shl 8)
    }

    fun i16(tag: Tag): Int? = u16(tag)?.toShort()?.toInt()

    fun u32(tag: Tag): Long? {
        val value = find(tag) ?: return null
        if (value.size != 4) fail(Status.BAD_LENGTH, tag.name)
        var out = 0L
        for (i in 0 until 4) out = out or ((value[i].toLong() and 0xFF) shl (8 * i))
        return out
    }

    fun i32(tag: Tag): Int? = u32(tag)?.toInt()

    fun u64(tag: Tag): Long? {
        val value = find(tag) ?: return null
        if (value.size != 8) fail(Status.BAD_LENGTH, tag.name)
        var out = 0L
        for (i in 0 until 8) out = out or ((value[i].toLong() and 0xFF) shl (8 * i))
        return out
    }

    fun bool(tag: Tag): Boolean? {
        val value = u8(tag) ?: return null
        if (value > 1) fail(Status.INVALID_ENCODING, tag.name)
        return value == 1
    }

    fun string(tag: Tag, maxLength: Int): String? {
        val value = find(tag) ?: return null
        if (value.size > maxLength) fail(Status.BAD_LENGTH, tag.name)
        if (!Utf8.isValid(value)) fail(Status.INVALID_ENCODING, tag.name)
        return Utf8.decode(value)
    }

    fun bytes(tag: Tag, maxLength: Int): ByteArray? {
        val value = find(tag) ?: return null
        if (value.size > maxLength) fail(Status.BAD_LENGTH, tag.name)
        return value
    }

    /** 容器字段：解析为子读取器（深度 +1）。 */
    fun container(tag: Tag): TlvReader? = sub(tag)
}

/** 去掉第一条指定 tag 的 TLV，返回新 body；不存在返回 null。 */
fun stripTlv(body: ByteArray, tag: Tag): ByteArray? {
    var offset = 0
    while (offset < body.size) {
        val reader = ByteReader(body, offset)
        val rawTag = reader.u16()
        val length = reader.u16()
        val value = reader.bytes(length)
        if (rawTag == tag.code) {
            val out = ByteArray(body.size - (4 + value.size))
            System.arraycopy(body, 0, out, 0, offset)
            System.arraycopy(body, reader.pos, out, offset, body.size - reader.pos)
            return out
        }
        offset = reader.pos
    }
    return null
}
