package com.lanscreen.tv.proto

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 密码学套件测试：P-256 身份密钥、ECDSA 签名往返、ECDH 对称性、公钥编码。
 */
class CryptoTest {

    @Test
    fun identityKeyGenerateAndEncode() {
        val kp = Crypto.generateIdentityKeyPair()
        val raw65 = Crypto.encodePublicKey(kp.public)
        assertEquals(65, raw65.size)
        assertEquals(0x04, raw65[0].toInt() and 0xFF)
        // 解码往返
        val pub2 = Crypto.decodePublicKey(raw65)
        val raw65b = Crypto.encodePublicKey(pub2)
        assertTrue(raw65.contentEquals(raw65b))
    }

    @Test
    fun ecdsaSignVerify() {
        val kp = Crypto.generateIdentityKeyPair()
        val msg = Crypto.sha256("transcript".toByteArray())
        val sig = Crypto.sign(kp.private, msg)
        assertEquals(64, sig.size)   // raw r||s
        assertTrue(Crypto.verify(kp.public, msg, sig))
        assertFalse(Crypto.verify(kp.public, "其他消息".toByteArray(), sig))
        // 篡改签名
        val bad = sig.copyOf().also { it[0] = (it[0] + 1).toByte() }
        assertFalse(Crypto.verify(kp.public, msg, bad))
    }

    @Test
    fun ecdhSymmetry() {
        val a = Crypto.generateIdentityKeyPair()
        val b = Crypto.generateIdentityKeyPair()
        val s1 = Ecdh.sharedSecret(a.private, b.public)
        val s2 = Ecdh.sharedSecret(b.private, a.public)
        assertEquals(32, s1.size)
        assertTrue(s1.contentEquals(s2))
    }

    @Test
    fun publicFromPrivateMatches() {
        val kp = Crypto.generateIdentityKeyPair()
        val pub = EcKeys.publicFromPrivate(kp.private)
        val raw1 = Crypto.encodePublicKey(kp.public)
        val raw2 = Crypto.encodePublicKey(pub)
        assertTrue(raw1.contentEquals(raw2))
    }

    @Test
    fun pkcs8RoundTrip() {
        val kp = Crypto.generateIdentityKeyPair()
        val encoded = Crypto.encodePrivateKeyPkcs8(kp.private)
        val decoded = Crypto.decodePrivateKeyPkcs8(encoded)
        // 同一私钥应推出同一公钥
        val pub1 = Crypto.encodePublicKey(kp.public)
        val pub2 = Crypto.encodePublicKey(EcKeys.publicFromPrivate(decoded))
        assertTrue(pub1.contentEquals(pub2))
    }

    @Test
    fun sessionKeyLayout() {
        // session HKDF 144B 布局切片
        val ikm = ByteArray(32) { 1 }
        val salt = ByteArray(32) { 2 }
        val s = Crypto.hkdfSha256(ikm, salt, Protocol.INFO_SESSION.toByteArray(), Protocol.SESSION_KEY_LEN)
        assertEquals(144, s.size)
        val keys = object {
            val ctrlKeyC2S = s.copyOfRange(0, 32)
            val ctrlKeyS2C = s.copyOfRange(32, 64)
            val videoKey = s.copyOfRange(64, 96)
            val audioKey = s.copyOfRange(96, 128)
            val ctrlSaltC2S = s.copyOfRange(128, 132)
        }
        // 各切片互不相同
        assertFalse(keys.videoKey.contentEquals(keys.audioKey))
        assertFalse(keys.ctrlKeyC2S.contentEquals(keys.ctrlKeyS2C))
        assertEquals(4, keys.ctrlSaltC2S.size)
    }

    @Test
    fun gcmNonceLittleEndian() {
        val n = Crypto.gcmNonce(byteArrayOf(0xAA.toByte(), 0xBB.toByte(), 0xCC.toByte(), 0xDD.toByte()), 0x0102030405060708L)
        assertEquals(12, n.size)
        assertEquals(0xAA.toByte(), n[0])
        // u64 LE：LSB 在前 —— n[4]=0x08（最低字节），n[11]=0x01（最高字节）
        assertEquals(0x08.toByte(), n[4])
        assertEquals(0x01.toByte(), n[11])
    }
}
