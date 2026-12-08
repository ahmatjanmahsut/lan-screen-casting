// 密码学套件测试（JCA）
package com.lanscreen.protocol

import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertFalse
import kotlin.test.assertTrue

class CryptoTest {
    private fun repeatByte(count: Int, value: Int) = ByteArray(count) { value.toByte() }

    private fun increasing(from: Int, to: Int) = ByteArray(to - from + 1) { (from + it).toByte() }

    @Test
    fun hkdfRfc5869Case1() {
        val okm = Crypto.hkdfSha256(
            repeatByte(22, 0x0b),
            unhex("000102030405060708090a0b0c")!!,
            unhex("f0f1f2f3f4f5f6f7f8f9")!!,
            42,
        )
        assertBytesEquals(
            unhex(
                "3cb25f25faacd57a90434f64d0362f2a" +
                    "2d2d0a90cf1a5a4c5db02d56ecc4c5bf" +
                    "34007208d5b887185865",
            )!!,
            okm,
        )
    }

    @Test
    fun hkdfRfc5869Case2() {
        val okm = Crypto.hkdfSha256(increasing(0x00, 0x4f), increasing(0x60, 0xaf),
            increasing(0xb0, 0xff), 82)
        assertBytesEquals(
            unhex(
                "b11e398dc80327a1c8e7f78c596a4934" +
                    "4f012eda2d4efad8a050cc4c19afa97c" +
                    "59045a99cac7827271cb41c65e590e09" +
                    "da3275600c2f09b8367793a9aca3db71" +
                    "cc30c58179ec3e87c14c01d5c1f3434f" +
                    "1d87",
            )!!,
            okm,
        )
    }

    @Test
    fun hkdfRfc5869Case3EmptySaltInfo() {
        val okm = Crypto.hkdfSha256(repeatByte(22, 0x0b), ByteArray(0), ByteArray(0), 42)
        assertBytesEquals(
            unhex(
                "8da4e775a563c18f715f802a063c5a31" +
                    "b8a11f5c5ee1879ec3454e5f3c738d2d" +
                    "9d201395faa4b61a96c8",
            )!!,
            okm,
        )
    }

    @Test
    fun aesGcmKnownVectorFromJca() {
        val key = increasing(0x01, 0x20)
        val nonce = unhex("101112130000000000000001")!!
        val aad = increasing(0x00, 0x0f)
        val sealed = Crypto.aesGcmEncrypt(key, nonce, aad, "hello-gcm".toByteArray())
        assertBytesEquals(unhex("3882e208cd14a844b0")!!, sealed.ciphertext)
        assertBytesEquals(unhex("2a57909de77af1d70cb379d71f3e72ef")!!, sealed.tag)
        assertBytesEquals(
            "hello-gcm".toByteArray(),
            Crypto.aesGcmDecrypt(key, nonce, aad, sealed.ciphertext, sealed.tag),
        )
    }

    @Test
    fun aesGcmTamperDetection() {
        val key = repeatByte(32, 0x42)
        val nonce = repeatByte(12, 0x07)
        val aad = byteArrayOf(1, 2, 3, 4)
        val sealed = Crypto.aesGcmEncrypt(key, nonce, aad, byteArrayOf(0xDE.toByte(), 0xAD.toByte()))

        val badTag = sealed.tag.copyOf().also { it[0] = (it[0].toInt() xor 0x80).toByte() }
        assertThrowsStatus(Status.AUTH_FAILED) {
            Crypto.aesGcmDecrypt(key, nonce, aad, sealed.ciphertext, badTag)
        }
        assertThrowsStatus(Status.AUTH_FAILED) {
            Crypto.aesGcmDecrypt(key, nonce, byteArrayOf(1, 2, 3, 5), sealed.ciphertext, sealed.tag)
        }
        assertThrowsStatus(Status.OUT_OF_RANGE) {
            Crypto.aesGcmEncrypt(repeatByte(16, 0x01), nonce, aad, ByteArray(1))
        }
    }

    @Test
    fun ecdhSymmetryAndImport() {
        val alice = EcdhKeyPair.generate()
        val bob = EcdhKeyPair.generate()
        assertEquals(65, alice.publicKey.size)
        assertEquals(0x04, alice.publicKey[0].toInt() and 0xFF)
        assertEquals(32, alice.privateRaw().size)

        val secretA = alice.agree(bob.publicKey)
        val secretB = bob.agree(alice.publicKey)
        assertEquals(32, secretA.size)
        assertBytesEquals(secretA, secretB)

        val restored = EcdhKeyPair.fromPrivate(alice.privateRaw(), alice.publicKey)
        assertBytesEquals(alice.publicKey, restored.publicKey)
        assertBytesEquals(secretA, restored.agree(bob.publicKey))

        val bad = ByteArray(65) { 0 }
        bad[0] = 0x02
        assertThrowsStatus(Status.OUT_OF_RANGE) { alice.agree(bad) }
    }

    @Test
    fun ecdsaSignVerify() {
        val key = EcdsaKeyPair.generate()
        val message = "lanscreen-identity-transcript".toByteArray()
        val signature = key.sign(message)
        assertEquals(64, signature.size)
        assertTrue(EcdsaKeyPair.verify(key.publicKey, message, signature))
        assertFalse(EcdsaKeyPair.verify(key.publicKey, "lanscreen-identity-transcripT".toByteArray(), signature))

        val tampered = signature.copyOf().also { it[10] = (it[10].toInt() xor 1).toByte() }
        assertFalse(EcdsaKeyPair.verify(key.publicKey, message, tampered))

        val restored = EcdsaKeyPair.fromPrivate(key.privateRaw(), key.publicKey)
        assertBytesEquals(key.publicKey, restored.publicKey)
        assertTrue(EcdsaKeyPair.verify(key.publicKey, message, restored.sign(message)))
    }

    @Test
    fun derRawConversionRoundTrips() {
        val key = EcdsaKeyPair.generate()
        val message = "der-roundtrip".toByteArray()
        val raw = key.sign(message)
        val der = Crypto.rawToDer(raw)
        assertBytesEquals(raw, Crypto.derToRaw(der))
        assertEquals(64, Crypto.derToRaw(der).size)
        assertThrowsStatus(Status.OUT_OF_RANGE) { Crypto.rawToDer(ByteArray(63)) }
    }

    @Test
    fun constantTimeCompare() {
        val a = byteArrayOf(1, 2, 3, 4)
        assertTrue(Crypto.constantTimeEquals(a, byteArrayOf(1, 2, 3, 4)))
        assertFalse(Crypto.constantTimeEquals(a, byteArrayOf(1, 2, 3, 5)))
        assertFalse(Crypto.constantTimeEquals(a, byteArrayOf(1, 2, 3)))
        assertTrue(Crypto.constantTimeEqualsPrefix(a, byteArrayOf(1, 2, 3, 5), 3))
        assertFalse(Crypto.constantTimeEqualsPrefix(a, byteArrayOf(1, 2, 3, 5), 4))
    }

    @Test
    fun randomBytes() {
        val first = Crypto.randomBytes(32)
        val second = Crypto.randomBytes(32)
        assertEquals(32, first.size)
        assertFalse(first.contentEquals(second))
        assertTrue(first.any { it.toInt() != 0 })
        assertEquals(0, Crypto.randomBytes(0).size)
    }
}
