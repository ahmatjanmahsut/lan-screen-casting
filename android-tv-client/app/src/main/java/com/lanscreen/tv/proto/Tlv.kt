package com.lanscreen.tv.proto

import java.io.ByteArrayOutputStream
import java.nio.ByteBuffer
import java.nio.ByteOrder

/**
 * TLV 读写工具。
 * 编码：u16 tag + u16 len + value[len]，全小端。
 * 纯 JVM 实现（不依赖 Android 平台类），便于单测覆盖与 C++ 端对拍。
 */
object Tlv {

    /**
     * 各 tag 的 value 最大字节数（spec/tags.md 的 max 列）。
     * 0 表示未知 tag → 不校验（前向兼容）。
     */
    private val TAG_MAX: Map<Int, Int> = mapOf(
        0x0001 to 2, 0x0002 to 2, 0x0003 to 16, 0x0004 to 64, 0x0005 to 64, 0x0006 to 32,
        0x0007 to 2, 0x0008 to 65, 0x0009 to 16, 0x000A to 8, 0x000B to 1, 0x000C to 1,
        0x000D to 1, 0x000E to 1, 0x000F to 32, 0x0010 to 4, 0x0011 to 4, 0x0012 to 16,
        0x0013 to 2, 0x0014 to 8, 0x0015 to 2, 0x0016 to 2, 0x0017 to 512, 0x0018 to 4,
        0x0019 to 4, 0x001A to 8, 0x001B to 1, 0x001C to 65, 0x001D to 64, 0x001E to 32,
        0x001F to 2,
        0x0020 to 1, 0x0021 to 2, 0x0022 to 2, 0x0023 to 1, 0x0024 to 4, 0x0025 to 2,
        0x0026 to 1, 0x0027 to 1, 0x0028 to 1, 0x0029 to 1, 0x002A to 2,
        0x0030 to 4, 0x0031 to 1024, 0x0032 to 1,
        0x0040 to 1, 0x0041 to 1, 0x0042 to 2, 0x0043 to 2, 0x0044 to 2, 0x0045 to 2,
        0x0046 to 1, 0x0047 to 2, 0x0048 to 1, 0x0049 to 256, 0x004A to 4, 0x004B to 4,
        0x0050 to 64, 0x0051 to 4, 0x0052 to 4, 0x0053 to 4, 0x0054 to 4, 0x0055 to 1,
        0x0056 to 4, 0x0057 to 16, 0x0058 to 1, 0x0059 to 1,
        0x0060 to 2, 0x0061 to 4, 0x0062 to 4, 0x0063 to 4, 0x0064 to 2, 0x0065 to 2,
        0x0066 to 2, 0x0067 to 2, 0x0068 to 2, 0x0069 to 2, 0x006A to 4, 0x006B to 2,
        0x006C to 2,
        0x0070 to 64, 0x0071 to 262144, 0x0072 to 8, 0x0073 to 8, 0x0074 to 8, 0x0075 to 1,
        0x0076 to 2, 0x0077 to 4, 0x0079 to 1,
    )

    /** 单字段上限（0 = 未知 tag，不限制） */
    fun maxValueLen(tag: Int): Int = TAG_MAX[tag] ?: 0

    /** 写一个 TLV 到输出流；写入侧镜像 decode 侧的单字段上限（spec §4）。 */
    fun write(out: ByteArrayOutputStream, tag: Int, value: ByteArray) {
        require(value.size <= 0xFFFF) { "TLV value too long: ${value.size}" }
        val max = maxValueLen(tag)
        require(max == 0 || value.size <= max) { "TLV 0x${Integer.toHexString(tag)} 超长: ${value.size} > $max" }
        out.write(tag and 0xFF)
        out.write((tag shr 8) and 0xFF)
        out.write(value.size and 0xFF)
        out.write((value.size shr 8) and 0xFF)
        out.write(value)
    }

    // ---- 便捷写入 ----
    fun u16(out: ByteArrayOutputStream, tag: Int, v: Int) =
        write(out, tag, byteArrayOf((v and 0xFF).toByte(), ((v shr 8) and 0xFF).toByte()))

    fun u32(out: ByteArrayOutputStream, tag: Int, v: Int) = u32(out, tag, v.toLong() and 0xFFFFFFFFL)

    fun u32(out: ByteArrayOutputStream, tag: Int, v: Long) {
        val b = ByteArray(4)
        b[0] = (v and 0xFF).toByte(); b[1] = ((v shr 8) and 0xFF).toByte()
        b[2] = ((v shr 16) and 0xFF).toByte(); b[3] = ((v shr 24) and 0xFF).toByte()
        write(out, tag, b)
    }

    fun u64(out: ByteArrayOutputStream, tag: Int, v: Long) {
        val b = ByteArray(8)
        for (i in 0 until 8) b[i] = ((v shr (8 * i)) and 0xFF).toByte()
        write(out, tag, b)
    }

    fun u8(out: ByteArrayOutputStream, tag: Int, v: Int) =
        write(out, tag, byteArrayOf((v and 0xFF).toByte()))

    fun i16(out: ByteArrayOutputStream, tag: Int, v: Int) = u16(out, tag, v and 0xFFFF)
    fun i32(out: ByteArrayOutputStream, tag: Int, v: Int) = u32(out, tag, v)

    fun str(out: ByteArrayOutputStream, tag: Int, s: String) {
        var bytes = s.toByteArray(Charsets.UTF_8)
        val max = maxValueLen(tag)
        if (max > 0 && bytes.size > max) {
            // 按 UTF-8 字符边界截断，避免写出半个多字节字符
            var cut = max
            while (cut > 0 && (bytes[cut].toInt() and 0xC0) == 0x80) cut--
            bytes = bytes.copyOfRange(0, cut)
        }
        write(out, tag, bytes)
    }

    fun bool(out: ByteArrayOutputStream, tag: Int, v: Boolean) = u8(out, tag, if (v) 1 else 0)

    // ---- 读取 ----

    /** 一条解析出的 TLV */
    data class Entry(val tag: Int, val value: ByteArray) {
        override fun equals(other: Any?): Boolean =
            other is Entry && other.tag == tag && other.value.contentEquals(value)
        override fun hashCode(): Int = tag * 31 + value.contentHashCode()
    }

    /**
     * 解析 TLV 序列。超出上限/长度非法时抛 ProtocolException。
     * @param nesting 当前嵌套层级（嵌套容器 value 也是 TLV 序列）
     */
    fun parse(buf: ByteArray, offset: Int = 0, length: Int = buf.size - offset, nesting: Int = 1): List<Entry> {
        if (nesting > Protocol.MAX_TLV_NESTING) throw ProtocolException("TLV 嵌套过深: $nesting")
        if (length < 0 || offset < 0 || offset + length > buf.size) throw ProtocolException("TLV 区间非法")
        if (length > Protocol.MAX_CTRL_BODY) throw ProtocolException("TLV 总长超限: $length")
        val list = ArrayList<Entry>()
        var i = offset
        val end = offset + length
        while (i < end) {
            val remain = end - i
            if (remain < 4) throw ProtocolException("TLV 头不完整: offset=$i remain=$remain")
            val tag = (buf[i].toInt() and 0xFF) or ((buf[i + 1].toInt() and 0xFF) shl 8)
            val len = (buf[i + 2].toInt() and 0xFF) or ((buf[i + 3].toInt() and 0xFF) shl 8)
            if (i + 4 + len > end) throw ProtocolException("TLV 长度越界: tag=$tag len=$len")
            val max = maxValueLen(tag)
            if (max != 0 && len > max) throw ProtocolException("TLV 0x${Integer.toHexString(tag)} 超长: $len > $max")
            list.add(Entry(tag, buf.copyOfRange(i + 4, i + 4 + len)))
            i += 4 + len
            if (list.size > Protocol.MAX_TLV_COUNT) throw ProtocolException("TLV 数量超限")
        }
        return list
    }

    // ---- Map 视图：消息解析后统一转 map 查询 ----
    fun toMap(entries: List<Entry>): Map<Int, Entry> {
        val m = LinkedHashMap<Int, Entry>()
        // 规范 §4：同一 tag 重复出现时取第一个，其余忽略（不做字段走私面）
        for (e in entries) if (!m.containsKey(e.tag)) m[e.tag] = e
        return m
    }

    /** 构造 TLV body（lambda 内调用 write/u16/... 组装） */
    fun buildTlv(build: (ByteArrayOutputStream) -> Unit): ByteArray {
        val out = ByteArrayOutputStream()
        build(out)
        if (out.size() > Protocol.MAX_CTRL_BODY) throw ProtocolException("TLV body 超过 1 MiB")
        return out.toByteArray()
    }
}

// ---- Entry 取值扩展（顶层，全局可用：entry.asInt() / asLong / asString / asBool）----

fun Tlv.Entry.asInt(): Int = when (value.size) {
    1 -> value[0].toInt() and 0xFF
    // 0x0047 wheel 是 i16，必须按有符号解释（负滚轮不能读成 65535）
    2 -> if (tag == 0x0047) {
        java.nio.ByteBuffer.wrap(value).order(java.nio.ByteOrder.LITTLE_ENDIAN).short.toInt()
    } else {
        java.nio.ByteBuffer.wrap(value).order(java.nio.ByteOrder.LITTLE_ENDIAN).short.toInt() and 0xFFFF
    }
    4 -> java.nio.ByteBuffer.wrap(value).order(java.nio.ByteOrder.LITTLE_ENDIAN).int
    8 -> java.nio.ByteBuffer.wrap(value).order(java.nio.ByteOrder.LITTLE_ENDIAN).long.toInt()
    else -> throw ProtocolException("整数长度非法: ${value.size}")
}

fun Tlv.Entry.asLong(): Long = when (value.size) {
    1 -> value[0].toLong() and 0xFF
    2 -> java.nio.ByteBuffer.wrap(value).order(java.nio.ByteOrder.LITTLE_ENDIAN).short.toLong() and 0xFFFF
    4 -> java.nio.ByteBuffer.wrap(value).order(java.nio.ByteOrder.LITTLE_ENDIAN).int.toLong() and 0xFFFFFFFFL
    8 -> java.nio.ByteBuffer.wrap(value).order(java.nio.ByteOrder.LITTLE_ENDIAN).long
    else -> throw ProtocolException("整数长度非法: ${value.size}")
}

fun Tlv.Entry.asString(): String = String(value, Charsets.UTF_8)
fun Tlv.Entry.asBool(): Boolean = value.isNotEmpty() && value[0].toInt() != 0

/** i16（如 0x0047 wheel）：按有符号解释，负滚轮不能被读成 65535。 */
fun Tlv.Entry.asI16(): Int = when (value.size) {
    2 -> java.nio.ByteBuffer.wrap(value).order(java.nio.ByteOrder.LITTLE_ENDIAN).short.toInt()
    else -> throw ProtocolException("i16 长度非法: ${value.size}")
}
