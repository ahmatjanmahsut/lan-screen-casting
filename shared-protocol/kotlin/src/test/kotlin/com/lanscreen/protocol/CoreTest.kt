// 基础字节与 TLV 测试
package com.lanscreen.protocol

import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertFalse
import kotlin.test.assertNotNull
import kotlin.test.assertNull
import kotlin.test.assertTrue

class CoreTest {
    @Test
    fun leRoundtrip() {
        val writer = ByteWriter()
        writer.u8(0x7F)
        writer.u16(0x1234)
        writer.u32(0x89ABCDEFL)
        writer.u64(0x0102030405060708L)
        writer.i16(-2)
        writer.i32(-123456)
        writer.str("abc")
        val bytes = writer.toByteArray()
        assertEquals(24, bytes.size)
        assertBytesEquals(
            byteArrayOf(
                0x7F, 0x34, 0x12, 0xEF.toByte(), 0xCD.toByte(), 0xAB.toByte(), 0x89.toByte(),
                0x08, 0x07, 0x06, 0x05, 0x04, 0x03, 0x02, 0x01,
                0xFE.toByte(), 0xFF.toByte(),
                0xC0.toByte(), 0x1D, 0xFE.toByte(), 0xFF.toByte(),
                0x61, 0x62, 0x63,
            ),
            bytes,
        )

        val reader = ByteReader(bytes)
        assertEquals(0x7F, reader.u8())
        assertEquals(0x1234, reader.u16())
        assertEquals(0x89ABCDEFL, reader.u32())
        assertEquals(0x0102030405060708L, reader.u64())
        assertEquals(-2, reader.i16())
        assertEquals(-123456, reader.i32())
        assertEquals("abc", Utf8.decode(reader.rest()))
    }

    @Test
    fun readerTruncation() {
        val reader = ByteReader(byteArrayOf(0x01, 0x02))
        assertEquals(0x0201, reader.u16())
        assertThrowsStatus(Status.TRUNCATED) { reader.u8() }
        assertThrowsStatus(Status.TRUNCATED) { reader.u32() }
        assertThrowsStatus(Status.TRUNCATED) { ByteReader(byteArrayOf(0x01)).u16() }
    }

    @Test
    fun hexRoundtrip() {
        val data = byteArrayOf(0x00, 0x01, 0xDE.toByte(), 0xAD.toByte(), 0xBE.toByte(), 0xFF.toByte())
        assertEquals("0001deadbeff", hex(data))
        assertBytesEquals(data, unhex("0001DEADBEFF")!!)
        assertNull(unhex("abc"))
        assertNull(unhex("zz"))
        assertEquals(0, unhex("")!!.size)
    }

    @Test
    fun utf8Strict() {
        assertTrue(Utf8.isValid("中文测试".toByteArray()))
        assertTrue(Utf8.isValid("😀".toByteArray()))
        assertFalse(Utf8.isValid(byteArrayOf(0xC0.toByte(), 0x80.toByte())))
        assertFalse(Utf8.isValid(byteArrayOf(0x80.toByte())))
        assertFalse(Utf8.isValid(byteArrayOf(0xED.toByte(), 0xA0.toByte(), 0x80.toByte())))
        assertFalse(Utf8.isValid(byteArrayOf(0xE4.toByte(), 0xB8.toByte())))
        assertEquals("客厅电视", Utf8.decode(Utf8.encode("客厅电视")))
    }

    @Test
    fun tlvRoundtrip() {
        val writer = TlvWriter()
        writer.putU8(Tag.CODEC, 2)
        writer.putU16(Tag.WIDTH, 1920)
        writer.putI16(Tag.WHEEL, -120)
        writer.putU32(Tag.BITRATE_KBPS, 16000)
        writer.putU64(Tag.CAPS, 0x0000000000010003L)
        writer.putBytes(Tag.PROOF, byteArrayOf(0xAA.toByte(), 0xBB.toByte()))
        writer.putString(Tag.DEVICE_NAME, "客厅电视")
        assertEquals(7, writer.count())

        val body = writer.toByteArray()
        val reader = TlvReader(body)
        assertEquals(7, reader.entries.size)
        assertEquals(2, reader.u8(Tag.CODEC))
        assertEquals(1920, reader.u16(Tag.WIDTH))
        assertEquals(-120, reader.i16(Tag.WHEEL))
        assertEquals(16000L, reader.u32(Tag.BITRATE_KBPS))
        assertEquals(0x0000000000010003L, reader.u64(Tag.CAPS))
        assertBytesEquals(byteArrayOf(0xAA.toByte(), 0xBB.toByte()), reader.bytes(Tag.PROOF, 32)!!)
        assertEquals("客厅电视", reader.string(Tag.DEVICE_NAME, 64))
        assertNull(reader.u8(Tag.QUALITY))

        // 实际编码字节：tag 0x0020、len 1、value 2
        assertEquals(0x20, body[0].toInt() and 0xFF)
        assertEquals(0x00, body[1].toInt() and 0xFF)
        assertEquals(1, body[2].toInt() and 0xFF)
        assertEquals(0, body[3].toInt() and 0xFF)
    }

    @Test
    fun tlvUnknownTagSkipped() {
        val body = ByteWriter()
        body.u16(0x0099)
        body.u16(3)
        body.bytes(byteArrayOf(1, 2, 3))
        body.u16(0x0020)
        body.u16(1)
        body.u8(1)
        val reader = TlvReader(body.toByteArray())
        assertEquals(2, reader.entries.size)
        assertEquals(1, reader.u8(Tag.CODEC))
    }

    @Test
    fun tlvTruncated() {
        val body = ByteWriter()
        body.u16(0x0020)
        body.u16(4)
        body.u8(1)
        assertThrowsStatus(Status.TRUNCATED) { TlvReader(body.toByteArray()) }

        val shortHeader = byteArrayOf(0x20, 0x00, 0x01)
        assertThrowsStatus(Status.TRUNCATED) { TlvReader(shortHeader) }
    }

    @Test
    fun tlvTooManyFields() {
        val writer = TlvWriter()
        assertThrowsStatus(Status.TOO_MANY_FIELDS) {
            repeat(129) { writer.putU8(Tag.QUALITY, 1) }
        }
        val ok = TlvWriter()
        repeat(128) { ok.putU8(Tag.QUALITY, 1) }
        val reader = TlvReader(ok.toByteArray())
        assertEquals(128, reader.entries.size)
    }

    @Test
    fun tlvNestingDepth() {
        // 6 层嵌套：第 5 次 sub() 必须抛 DEPTH_EXCEEDED（规范上限 4 层）
        var payload = ByteWriter().apply {
            u16(0x0071)
            u16(0)
        }.toByteArray()
        repeat(5) {
            payload = ByteWriter().apply {
                u16(0x0071)
                u16(payload.size)
                bytes(payload)
            }.toByteArray()
        }
        var current = TlvReader(payload)          // 第 1 层，depth 0
        current = current.sub(Tag.DATA)!!          // depth 1
        current = current.sub(Tag.DATA)!!          // depth 2
        current = current.sub(Tag.DATA)!!          // depth 3
        current = current.sub(Tag.DATA)!!          // depth 4（允许）
        assertThrowsStatus(Status.DEPTH_EXCEEDED) { current.sub(Tag.DATA) }
    }

    @Test
    fun tlvStringValidation() {
        val writer = TlvWriter()
        assertThrowsStatus(Status.INVALID_ENCODING) {
            writer.putString(Tag.DEVICE_NAME, String(charArrayOf('\uD800')))
        }

        val body = ByteWriter()
        body.u16(Tag.DEVICE_NAME.code)
        body.u16(2)
        body.bytes(byteArrayOf(0xC0.toByte(), 0x80.toByte()))
        val reader = TlvReader(body.toByteArray())
        assertThrowsStatus(Status.INVALID_ENCODING) { reader.string(Tag.DEVICE_NAME, 64) }
    }

    @Test
    fun tlvFixedLengthValidation() {
        val body = ByteWriter()
        body.u16(Tag.WIDTH.code)
        body.u16(1)
        body.u8(1)
        val reader = TlvReader(body.toByteArray())
        assertThrowsStatus(Status.BAD_LENGTH) { reader.u16(Tag.WIDTH) }
    }

    @Test
    fun tlvStripTag() {
        val writer = TlvWriter()
        writer.putBytes(Tag.DEVICE_ID, ByteArray(16) { 0x11 })
        writer.putBytes(Tag.PROOF, ByteArray(32) { 0x22 })
        writer.putU8(Tag.SAS_ACK, 1)
        val body = writer.toByteArray()
        val stripped = stripTlv(body, Tag.PROOF)!!
        val reader = TlvReader(stripped)
        assertEquals(2, reader.entries.size)
        assertFalse(reader.has(Tag.PROOF))
        assertNull(stripTlv(body, Tag.TRUSTED))
    }
}
