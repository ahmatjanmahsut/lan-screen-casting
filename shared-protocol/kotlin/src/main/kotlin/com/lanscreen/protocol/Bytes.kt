// LanScreen 协议库 — 字节工具、状态码与 UTF-8 严格编解码
//
// 与 C++ 侧保持逐字节一致；所有定长整数为 little-endian。
package com.lanscreen.protocol

import java.io.ByteArrayOutputStream
import java.nio.ByteBuffer
import java.nio.charset.CharacterCodingException
import java.nio.charset.CodingErrorAction

/** 解析/校验层状态，与 C++ `lsc::protocol::Status` 一一对应。 */
enum class Status {
    OK,
    TRUNCATED,
    BAD_MAGIC,
    BAD_VERSION,
    BAD_TYPE,
    BAD_LENGTH,
    TOO_MANY_FIELDS,
    DEPTH_EXCEEDED,
    MISSING_FIELD,
    OUT_OF_RANGE,
    INVALID_ENCODING,
    AUTH_FAILED,
    CRYPTO_FAILED,
    REPLAY,
    BAD_SESSION,
    UNSUPPORTED,
    INTERNAL,
}

/** 协议库统一异常：携带可映射到线上错误码的状态。 */
class ProtocolException(
    val status: Status,
    message: String = status.name,
) : Exception(message)

internal fun fail(status: Status, detail: String = ""): Nothing =
    throw ProtocolException(status, if (detail.isEmpty()) status.name else "${status.name}: $detail")

object Protocol {
    const val VERSION = 1
    const val PROTO_V1 = 1
    const val PROTO_V2 = 2
    const val PROTO_MIN = 1
    const val PROTO_MAX = 2
    const val CONTROL_MAGIC = 0x4C53
    const val MEDIA_MAGIC = 0x5653
    const val FEEDBACK_MAGIC = 0x4C46
    const val DISCOVERY_MAGIC = 0x4C534431L

    const val CONTROL_HEADER_SIZE = 16
    const val GCM_TAG_SIZE = 16
    const val NONCE_SIZE = 12
    const val MAX_CONTROL_BODY = 1 shl 20
    const val MAX_TLV_COUNT = 128
    const val MAX_TLV_DEPTH = 4
    const val CONTROL_REPLAY_WINDOW = 64

    const val DEFAULT_CONTROL_PORT = 47821
    const val DEFAULT_MEDIA_PORT = 47822
    const val DEFAULT_AUDIO_PORT = 47823
    const val DEFAULT_FEEDBACK_PORT = 47824
    const val DISCOVERY_PORT = 47820
}

// ---------- 小端读写 ----------

class ByteWriter {
    private val out = ByteArrayOutputStream()

    fun u8(value: Int) {
        out.write(value and 0xFF)
    }

    fun u16(value: Int) {
        u8(value and 0xFF)
        u8((value ushr 8) and 0xFF)
    }

    fun i16(value: Int) = u16(value and 0xFFFF)

    fun u32(value: Long) {
        for (i in 0 until 4) out.write(((value ushr (8 * i)) and 0xFF).toInt())
    }

    fun i32(value: Int) = u32(value.toLong() and 0xFFFFFFFFL)

    fun u64(value: Long) {
        for (i in 0 until 8) out.write(((value ushr (8 * i)) and 0xFF).toInt())
    }

    fun bytes(value: ByteArray) {
        out.write(value)
    }

    fun str(value: String) {
        out.write(Utf8.encode(value))
    }

    fun size(): Int = out.size()

    fun toByteArray(): ByteArray = out.toByteArray()
}

class ByteReader(private val data: ByteArray, var pos: Int = 0) {
    val remaining: Int get() = data.size - pos

    fun atEnd(): Boolean = pos == data.size

    fun need(count: Int) {
        if (remaining < count) fail(Status.TRUNCATED)
    }

    fun u8(): Int {
        need(1)
        return data[pos++].toInt() and 0xFF
    }

    fun u16(): Int = u8() or (u8() shl 8)

    fun i16(): Int = u16().toShort().toInt()

    fun u32(): Long {
        var value = 0L
        for (i in 0 until 4) value = value or (u8().toLong() shl (8 * i))
        return value
    }

    fun i32(): Int = u32().toInt()

    fun u64(): Long {
        var value = 0L
        for (i in 0 until 8) value = value or (u8().toLong() shl (8 * i))
        return value
    }

    fun bytes(count: Int): ByteArray {
        need(count)
        val out = data.copyOfRange(pos, pos + count)
        pos += count
        return out
    }

    fun rest(): ByteArray = bytes(remaining)

    fun seek(offset: Int) {
        if (offset < 0 || offset > data.size) fail(Status.TRUNCATED)
        pos = offset
    }
}

// DNS 报文使用大端（网络字节序），与协议其余部分的小端约定不同。
fun ByteWriter.u16be(value: Int) {
    u8((value ushr 8) and 0xFF)
    u8(value and 0xFF)
}

fun ByteWriter.u32be(value: Long) {
    for (i in 3 downTo 0) u8(((value ushr (8 * i)) and 0xFF).toInt())
}

fun ByteReader.u16be(): Int {
    val hi = u8()
    return (hi shl 8) or u8()
}

fun ByteReader.u32be(): Long {
    var value = 0L
    repeat(4) { value = (value shl 8) or u8().toLong() }
    return value
}

fun hex(bytes: ByteArray): String {
    val symbols = "0123456789abcdef"
    val builder = StringBuilder(bytes.size * 2)
    for (b in bytes) {
        val v = b.toInt() and 0xFF
        builder.append(symbols[v ushr 4])
        builder.append(symbols[v and 0x0F])
    }
    return builder.toString()
}

fun unhex(text: String): ByteArray? {
    if (text.length % 2 != 0) return null
    val out = ByteArray(text.length / 2)
    for (i in out.indices) {
        val hi = Character.digit(text[2 * i], 16)
        val lo = Character.digit(text[2 * i + 1], 16)
        if (hi < 0 || lo < 0) return null
        out[i] = ((hi shl 4) or lo).toByte()
    }
    return out
}

/** 严格 UTF-8：非法序列直接抛 INVALID_ENCODING，避免静默替换。 */
object Utf8 {
    fun encode(text: String): ByteArray {
        return try {
            val encoder = Charsets.UTF_8.newEncoder()
                .onMalformedInput(CodingErrorAction.REPORT)
                .onUnmappableCharacter(CodingErrorAction.REPORT)
            val buffer = encoder.encode(java.nio.CharBuffer.wrap(text))
            ByteArray(buffer.remaining()).also { buffer.get(it) }
        } catch (ex: CharacterCodingException) {
            fail(Status.INVALID_ENCODING)
        }
    }

    fun decode(bytes: ByteArray): String {
        return try {
            val decoder = Charsets.UTF_8.newDecoder()
                .onMalformedInput(CodingErrorAction.REPORT)
                .onUnmappableCharacter(CodingErrorAction.REPORT)
            decoder.decode(ByteBuffer.wrap(bytes)).toString()
        } catch (ex: CharacterCodingException) {
            fail(Status.INVALID_ENCODING)
        }
    }

    fun isValid(bytes: ByteArray): Boolean {
        return try {
            val decoder = Charsets.UTF_8.newDecoder()
                .onMalformedInput(CodingErrorAction.REPORT)
                .onUnmappableCharacter(CodingErrorAction.REPORT)
            decoder.decode(ByteBuffer.wrap(bytes))
            true
        } catch (ex: CharacterCodingException) {
            false
        }
    }
}

/** 常量时间清零（供上层处理密钥材料时复用）。 */
fun secureZero(bytes: ByteArray) {
    java.util.Arrays.fill(bytes, 0)
}

fun concat(vararg parts: ByteArray): ByteArray {
    var total = 0
    for (p in parts) total += p.size
    val out = ByteArray(total)
    var offset = 0
    for (p in parts) {
        System.arraycopy(p, 0, out, offset, p.size)
        offset += p.size
    }
    return out
}
