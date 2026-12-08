package com.lanscreen.tv.proto

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.ByteArrayOutputStream

/**
 * 协议层单元测试：TLV 编解码、密钥派生长度、GCM 往返、重放窗口。
 */
class ProtocolTest {

    // ---- TLV 编解码 ----
    @Test
    fun tlvRoundTrip() {
        val out = ByteArrayOutputStream()
        Tlv.u16(out, Protocol.TAG_PROTO_MIN, 1)
        Tlv.u32(out, Protocol.TAG_BITRATE_KBPS, 16000)
        Tlv.str(out, Protocol.TAG_DEVICE_NAME, "测试电脑")
        Tlv.write(out, Protocol.TAG_DEVICE_ID, ByteArray(16) { it.toByte() })
        Tlv.u8(out, Protocol.TAG_TRUSTED, 1)
        Tlv.u64(out, Protocol.TAG_CAPS, Long.MAX_VALUE)

        val entries = Tlv.parse(out.toByteArray())
        val m = Tlv.toMap(entries)
        assertEquals(1, m[Protocol.TAG_PROTO_MIN]!!.asInt())
        assertEquals(16000, m[Protocol.TAG_BITRATE_KBPS]!!.asInt())
        assertEquals("测试电脑", m[Protocol.TAG_DEVICE_NAME]!!.asString())
        assertTrue(m[Protocol.TAG_DEVICE_ID]!!.value.contentEquals(ByteArray(16) { it.toByte() }))
        assertTrue(m[Protocol.TAG_TRUSTED]!!.asBool())
        assertEquals(Long.MAX_VALUE, m[Protocol.TAG_CAPS]!!.asLong())
    }

    @Test(expected = ProtocolException::class)
    fun tlvRejectsTruncated() {
        // 头 4B 声明 len=10 但只有 2B value
        val bad = byteArrayOf(0x03, 0x00, 0x0A, 0x00, 1, 2)
        Tlv.parse(bad)
    }

    @Test
    fun tlvEmptyValue() {
        val out = ByteArrayOutputStream()
        Tlv.write(out, 0x7FFF, ByteArray(0))
        val entries = Tlv.parse(out.toByteArray())
        assertEquals(0x7FFF, entries[0].tag)
        assertEquals(0, entries[0].value.size)
    }

    @Test
    fun tlvDuplicateTagKeepsFirst() {
        val out = ByteArrayOutputStream()
        Tlv.write(out, Protocol.TAG_DEVICE_ID, ByteArray(16) { 1 })
        Tlv.write(out, Protocol.TAG_DEVICE_ID, ByteArray(16) { 2 })
        val m = Tlv.toMap(Tlv.parse(out.toByteArray()))
        assertTrue(m[Protocol.TAG_DEVICE_ID]!!.value.all { it == 1.toByte() })
    }

    @Test
    fun tlvWheelIsSigned() {
        val out = ByteArrayOutputStream()
        Tlv.i16(out, Protocol.TAG_WHEEL, -1)
        val e = Tlv.toMap(Tlv.parse(out.toByteArray()))[Protocol.TAG_WHEEL]!!
        assertEquals(-1, e.asInt())
        assertEquals(-1, e.asI16())
    }

    @Test(expected = ProtocolException::class)
    fun tlvRejectsOverlongField() {
        // error_text max=512；手工构造 len=513 的原始 TLV
        val raw = ByteArray(4 + 513)
        raw[0] = (Protocol.TAG_ERROR_TEXT and 0xFF).toByte()
        raw[1] = ((Protocol.TAG_ERROR_TEXT shr 8) and 0xFF).toByte()
        raw[2] = (513 and 0xFF).toByte()
        raw[3] = ((513 shr 8) and 0xFF).toByte()
        Tlv.parse(raw)
    }

    // ---- 控制帧编码/解析 ----
    @Test
    fun controlFrameRoundTrip() {
        val body = Tlv.buildTlv { Tlv.u16(it, Protocol.TAG_PROTO_MIN, 1) }
        val frame = ControlFrame(Protocol.MSG_HELLO, 42, 0, 0, body)
        val bytes = ControlCodec.encode(frame)
        assertEquals(Protocol.CTRL_HEADER_LEN + body.size, bytes.size)
        val parsed = ControlCodec.parseFrame(bytes, bytes.size)
        assertEquals(Protocol.MSG_HELLO, parsed.type)
        assertEquals(42, parsed.seq)
        assertFalse(parsed.isEncrypted())
        assertTrue(parsed.body.contentEquals(body))
    }

    @Test
    fun controlFrameEncryptedFlag() {
        val frame = ControlFrame(Protocol.MSG_AUTH_OK, 1, Protocol.FLAG_ENCRYPTED, 0, ByteArray(48))
        val bytes = ControlCodec.encode(frame)
        val parsed = ControlCodec.parseFrame(bytes, bytes.size)
        assertTrue(parsed.isEncrypted())
        assertEquals(48, parsed.body.size)   // bodyLen 含 16B tag
    }

    // ---- 媒体包 ----
    @Test
    fun mediaHeaderLayout() {
        // 手工构造 24B 头验证字段偏移
        val head = ByteArray(24)
        head[0] = 0x53; head[1] = 0x56          // magic "VS" little-endian
        head[2] = 1                             // version
        head[3] = (Protocol.MFLAG_KEYFRAME or (Protocol.PAYLOAD_H264 shl Protocol.MFLAG_PAYLOAD_SHIFT)).toByte()
        // sessionTag=0x01020304
        head[4] = 4; head[5] = 3; head[6] = 2; head[7] = 1
        // packetSeq=1000
        val seq = 1000
        head[8] = (seq and 0xFF).toByte(); head[9] = ((seq shr 8) and 0xFF).toByte()
        head[10] = 0; head[11] = 0
        // frameId=5, fragIndex=2, fragCount=10, sendTsUs=123456
        head[12] = 5; head[13] = 0; head[14] = 0; head[15] = 0
        head[16] = 2; head[17] = 0
        head[18] = 10; head[19] = 0
        head[20] = 0x40; head[21] = 0xE2.toByte(); head[22] = 1; head[23] = 0

        val pkt = MediaCodec.parse(head, 24)
        assertTrue(pkt.keyframe)
        assertEquals(Protocol.PAYLOAD_H264, pkt.payloadType)
        assertEquals(0x01020304, pkt.sessionTag)
        assertEquals(1000, pkt.packetSeq)
        assertEquals(5, pkt.frameId)
        assertEquals(2, pkt.fragIndex)
        assertEquals(10, pkt.fragCount)
    }

    @Test(expected = ProtocolException::class)
    fun mediaRejectsBadMagic() {
        val head = ByteArray(24)
        head[0] = 0; head[1] = 0
        MediaCodec.parse(head, 24)
    }

    // ---- GCM 往返 ----
    @Test
    fun gcmRoundTrip() {
        val key = ByteArray(32) { it.toByte() }
        val nonce = Crypto.gcmNonce(byteArrayOf(1, 2, 3, 4), 0x1122334455667788L)
        assertEquals(12, nonce.size)
        val aad = ByteArray(16) { 0xAB.toByte() }
        val plain = "Hello LanScreen 中文".toByteArray()
        val ct = Gcm.encrypt(key, nonce, aad, plain)
        assertEquals(plain.size + 16, ct.size)
        val pt = Gcm.decrypt(key, nonce, aad, ct)
        assertTrue(plain.contentEquals(pt))
    }

    @Test(expected = Exception::class)
    fun gcmTamperedFails() {
        val key = ByteArray(32)
        val nonce = Crypto.gcmNonce(byteArrayOf(0, 0, 0, 1), 1)
        val ct = Gcm.encrypt(key, nonce, ByteArray(0), "data".toByteArray())
        ct[0] = (ct[0] + 1).toByte()
        Gcm.decrypt(key, nonce, ByteArray(0), ct)
    }

    // ---- HKDF / transcript / 配对码 ----
    @Test
    fun hkdfDeterministic() {
        val ikm = ByteArray(32) { 7 }
        val salt = "salt".toByteArray()
        val info = "LanScreen-PSK-v1".toByteArray()
        val a = Crypto.hkdfSha256(ikm, salt, info, 144)
        val b = Crypto.hkdfSha256(ikm, salt, info, 144)
        assertEquals(144, a.size)
        assertTrue(a.contentEquals(b))
    }

    @Test
    fun pairingCodeFormat() {
        // 已知 transcript → code 为 6 位数字
        val t = Crypto.sha256("test".toByteArray())
        val code = Crypto.pairingCode(t)
        assertEquals(6, code.length)
        assertTrue(code.all { it.isDigit() })
    }

    @Test
    fun transcriptMatchesSpec() {
        // transcript = SHA256("LanScreen/1" || proto u16 || server_id || device_id ||
        //   idPubS || idPubC || ephS || ephC || nonceS || nonceC || policy)
        val serverId = "S".repeat(16).toByteArray()
        val deviceId = "D".repeat(16).toByteArray()
        val idS = "S".repeat(65).toByteArray()
        val idC = "C".repeat(65).toByteArray()
        val ephS = "S".repeat(65).toByteArray()
        val ephC = "C".repeat(65).toByteArray()
        val nS = "N".repeat(16).toByteArray()
        val nC = "M".repeat(16).toByteArray()
        val t = Crypto.transcript(1, serverId, deviceId, idS, idC, ephS, ephC, nS, nC, 1)
        assertEquals(32, t.size)
        // 手工复算
        val expect = Crypto.sha256(
            "LanScreen/1".toByteArray(),
            byteArrayOf(1, 0),
            serverId, deviceId, idS, idC, ephS, ephC, nS, nC,
            byteArrayOf(1),
        )
        assertTrue(t.contentEquals(expect))
    }

    // ---- 重放窗口 ----
    @Test
    fun replayWindowInOrder() {
        val w = ReplayWindow(64)
        assertTrue(w.accept(1))
        assertTrue(w.accept(2))
        assertTrue(w.accept(3))
        assertFalse(w.accept(2))   // 已见
    }

    @Test
    fun replayWindowReorder() {
        val w = ReplayWindow(64)
        assertTrue(w.accept(10))
        assertTrue(w.accept(8))    // 乱序未见过
        assertFalse(w.accept(8))   // 再收重复
        assertTrue(w.accept(11))
    }

    @Test
    fun replayWindowOutside() {
        val w = ReplayWindow(64)
        assertTrue(w.accept(100))
        assertFalse(w.accept(30))  // 窗口外（dist=70 > 64）
        assertTrue(w.accept(40))   // 窗口内
    }

    @Test
    fun replayWindowBigAdvance() {
        val w = ReplayWindow(8192)
        assertTrue(w.accept(100))
        assertTrue(w.accept(10000))   // 大幅推进
        assertFalse(w.accept(100))    // 旧包
    }

    // ---- HMAC / proof 布局 ----
    @Test
    fun hmacStable() {
        val key = ByteArray(32) { 3 }
        val a = Crypto.hmacSha256(key, "ctx".toByteArray(), ByteArray(32), byteArrayOf(3))
        val b = Crypto.hmacSha256(key, "ctx".toByteArray(), ByteArray(32), byteArrayOf(3))
        assertEquals(32, a.size)
        assertTrue(a.contentEquals(b))
        val c = Crypto.hmacSha256(key, "ctx".toByteArray(), ByteArray(32), byteArrayOf(4))
        assertFalse(a.contentEquals(c))
    }

    @Test
    fun constTimeEquals() {
        assertTrue(Crypto.constTimeEquals(byteArrayOf(1, 2, 3), byteArrayOf(1, 2, 3)))
        assertFalse(Crypto.constTimeEquals(byteArrayOf(1, 2, 3), byteArrayOf(1, 2, 4)))
        assertFalse(Crypto.constTimeEquals(byteArrayOf(1, 2), byteArrayOf(1, 2, 3)))
    }

    // ---- 指纹 ----
    @Test
    fun fingerprintShortFormat() {
        val fp = Crypto.fingerprint(ByteArray(65) { (it % 251).toByte() })
        assertEquals(32, fp.size)
        val s = Crypto.fingerprintShort(fp)
        // 前 8 字节逐字节十六进制 → 8 组 "XX-XX-XX-XX-XX-XX-XX-XX"
        assertTrue(s.matches(Regex("[0-9A-F]{2}(-[0-9A-F]{2}){7}")))
    }

    // ---- 反馈包 ----
    @Test
    fun feedbackEncoding() {
        val key = ByteArray(32) { 9 }
        val bitmap = MediaCodec.buildNackBitmap(80, intArrayOf(0, 7, 79))
        assertEquals(10, bitmap.size)   // ceil(80/8)
        // bit 0、7、79 置位
        assertEquals(0x81, bitmap[0].toInt() and 0xFF)
        assertEquals(0x80, bitmap[9].toInt() and 0xFF)
        val fb = MediaCodec.Feedback(Protocol.FEEDBACK_TYPE_NACK, 7, 1, 42, 0, bitmap)
        val packet = MediaCodec.encodeFeedback(fb, key)
        assertEquals(Protocol.FEEDBACK_HEADER_LEN + bitmap.size + Protocol.FEEDBACK_HMAC_LEN, packet.size)
        assertTrue(packet.size <= Protocol.FEEDBACK_MAX_PACKET)
    }

    @Test
    fun nackBitmapRoundTrip() {
        val missing = intArrayOf(0, 5, 17, 255)
        val bitmap = MediaCodec.buildNackBitmap(256, missing)
        val parsed = MediaCodec.parseMissingIndices(bitmap)
        assertTrue(missing.contentEquals(parsed))
    }
}
