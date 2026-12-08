// LanScreen 协议库 — 密码学套件（JCA 实现）
//
// 只用标准 JCA 原语：SHA-256、HMAC-SHA256、HKDF(RFC 5869)、P-256 ECDH/ECDSA、AES-256-GCM。
// 与 C++/CNG 的互通要点（已由向量锁定）：
//   * ECDH 两侧都输出 X 坐标的 32 B 大端；
//   * JCA ECDSA 输出 DER，线上要求 64 B r||s，必须显式互转。
package com.lanscreen.protocol

import java.math.BigInteger
import java.security.AlgorithmParameters
import java.security.KeyFactory
import java.security.KeyPair
import java.security.KeyPairGenerator
import java.security.MessageDigest
import java.security.PrivateKey
import java.security.PublicKey
import java.security.SecureRandom
import java.security.Signature
import java.security.interfaces.ECPrivateKey
import java.security.interfaces.ECPublicKey
import java.security.spec.ECGenParameterSpec
import java.security.spec.ECParameterSpec
import java.security.spec.ECPoint
import java.security.spec.ECPrivateKeySpec
import java.security.spec.ECPublicKeySpec
import javax.crypto.AEADBadTagException
import javax.crypto.Cipher
import javax.crypto.KeyAgreement
import javax.crypto.Mac
import javax.crypto.spec.GCMParameterSpec
import javax.crypto.spec.SecretKeySpec

object Crypto {
    const val SHA256_SIZE = 32
    const val HMAC_SIZE = 32
    const val P256_PUBLIC_SIZE = 65
    const val P256_PRIVATE_SIZE = 32
    const val P256_SIGNATURE_SIZE = 64
    const val AES256_KEY_SIZE = 32
    const val MAX_HKDF_LENGTH = 255 * SHA256_SIZE

    private val random = SecureRandom()

    private val ecParams: ECParameterSpec by lazy {
        val parameters = AlgorithmParameters.getInstance("EC")
        parameters.init(ECGenParameterSpec("secp256r1"))
        parameters.getParameterSpec(ECParameterSpec::class.java)
    }

    fun randomBytes(size: Int): ByteArray {
        val out = ByteArray(size)
        if (size > 0) random.nextBytes(out)
        return out
    }

    fun sha256(data: ByteArray): ByteArray = MessageDigest.getInstance("SHA-256").digest(data)

    fun hmacSha256(key: ByteArray, data: ByteArray): ByteArray {
        val mac = Mac.getInstance("HmacSHA256")
        mac.init(SecretKeySpec(key, "HmacSHA256"))
        return mac.doFinal(data)
    }

    /** RFC 5869 HKDF-SHA256；salt 为空时按规范使用 32 B 零盐。 */
    fun hkdfSha256(ikm: ByteArray, salt: ByteArray, info: ByteArray, length: Int): ByteArray {
        if (length < 0 || length > MAX_HKDF_LENGTH) fail(Status.OUT_OF_RANGE)
        val effectiveSalt = if (salt.isEmpty()) ByteArray(SHA256_SIZE) else salt
        val prk = hmacSha256(effectiveSalt, ikm)
        val out = ByteArray(length)
        var previous = ByteArray(0)
        var counter = 1
        var offset = 0
        while (offset < length) {
            previous = hmacSha256(prk, concat(previous, info, byteArrayOf(counter.toByte())))
            val take = minOf(previous.size, length - offset)
            System.arraycopy(previous, 0, out, offset, take)
            offset += take
            counter = (counter + 1) and 0xFF
        }
        secureZero(prk)
        secureZero(previous)
        return out
    }

    fun constantTimeEquals(a: ByteArray, b: ByteArray): Boolean {
        if (a.size != b.size) return false
        var diff = 0
        for (i in a.indices) diff = diff or (a[i].toInt() xor b[i].toInt())
        return diff == 0
    }

    fun constantTimeEqualsPrefix(a: ByteArray, b: ByteArray, count: Int): Boolean {
        if (a.size < count || b.size < count) return false
        var diff = 0
        for (i in 0 until count) diff = diff or (a[i].toInt() xor b[i].toInt())
        return diff == 0
    }

    data class AeadResult(val ciphertext: ByteArray, val tag: ByteArray)

    fun aesGcmEncrypt(
        key: ByteArray,
        nonce: ByteArray,
        aad: ByteArray,
        plaintext: ByteArray,
    ): AeadResult {
        if (key.size != AES256_KEY_SIZE || nonce.size != Protocol.NONCE_SIZE) {
            fail(Status.OUT_OF_RANGE)
        }
        return try {
            val cipher = Cipher.getInstance("AES/GCM/NoPadding")
            cipher.init(Cipher.ENCRYPT_MODE, SecretKeySpec(key, "AES"),
                GCMParameterSpec(Protocol.GCM_TAG_SIZE * 8, nonce))
            if (aad.isNotEmpty()) cipher.updateAAD(aad)
            val sealed = cipher.doFinal(plaintext)
            val body = sealed.copyOfRange(0, sealed.size - Protocol.GCM_TAG_SIZE)
            val tag = sealed.copyOfRange(sealed.size - Protocol.GCM_TAG_SIZE, sealed.size)
            AeadResult(body, tag)
        } catch (ex: Exception) {
            fail(Status.CRYPTO_FAILED, ex.message ?: "AES-GCM 加密失败")
        }
    }

    fun aesGcmDecrypt(
        key: ByteArray,
        nonce: ByteArray,
        aad: ByteArray,
        ciphertext: ByteArray,
        tag: ByteArray,
    ): ByteArray {
        if (key.size != AES256_KEY_SIZE || nonce.size != Protocol.NONCE_SIZE ||
            tag.size != Protocol.GCM_TAG_SIZE
        ) {
            fail(Status.OUT_OF_RANGE)
        }
        return try {
            val cipher = Cipher.getInstance("AES/GCM/NoPadding")
            cipher.init(Cipher.DECRYPT_MODE, SecretKeySpec(key, "AES"),
                GCMParameterSpec(Protocol.GCM_TAG_SIZE * 8, nonce))
            if (aad.isNotEmpty()) cipher.updateAAD(aad)
            cipher.doFinal(concat(ciphertext, tag))
        } catch (ex: AEADBadTagException) {
            fail(Status.AUTH_FAILED, "GCM tag 校验失败")
        } catch (ex: Exception) {
            fail(Status.CRYPTO_FAILED, ex.message ?: "AES-GCM 解密失败")
        }
    }

    // ---------- P-256 工具 ----------

    internal fun fixed32(value: BigInteger): ByteArray {
        val raw = value.toByteArray()
        val out = ByteArray(32)
        val copy = minOf(raw.size, 32)
        System.arraycopy(raw, raw.size - copy, out, 32 - copy, copy)
        return out
    }

    internal fun encodePoint(point: ECPoint): ByteArray {
        val out = ByteArray(P256_PUBLIC_SIZE)
        out[0] = 0x04
        System.arraycopy(fixed32(point.affineX), 0, out, 1, 32)
        System.arraycopy(fixed32(point.affineY), 0, out, 33, 32)
        return out
    }

    internal fun decodePoint(publicKey: ByteArray): ECPoint {
        if (publicKey.size != P256_PUBLIC_SIZE || (publicKey[0].toInt() and 0xFF) != 0x04) {
            fail(Status.OUT_OF_RANGE, "只支持 65 B 非压缩 P-256 公钥")
        }
        return ECPoint(
            BigInteger(1, publicKey.copyOfRange(1, 33)),
            BigInteger(1, publicKey.copyOfRange(33, 65)),
        )
    }

    internal fun publicKeyOf(encoded: ByteArray): PublicKey =
        KeyFactory.getInstance("EC").generatePublic(ECPublicKeySpec(decodePoint(encoded), ecParams))

    internal fun privateKeyOf(scalar: ByteArray): PrivateKey {
        if (scalar.size != P256_PRIVATE_SIZE) fail(Status.OUT_OF_RANGE)
        return KeyFactory.getInstance("EC")
            .generatePrivate(ECPrivateKeySpec(BigInteger(1, scalar), ecParams))
    }

    internal fun keyPair(): KeyPair {
        val generator = KeyPairGenerator.getInstance("EC")
        generator.initialize(ECGenParameterSpec("secp256r1"), random)
        return generator.generateKeyPair()
    }

    // DER <-> 64B r||s

    fun derToRaw(der: ByteArray): ByteArray {
        try {
            var index = 0
            if ((der[index].toInt() and 0xFF) != 0x30) fail(Status.INVALID_ENCODING, "DER 缺少 SEQUENCE")
            index++
            var length = der[index].toInt() and 0xFF
            index++
            if (length and 0x80 != 0) {
                val count = length and 0x7F
                length = 0
                repeat(count) {
                    length = (length shl 8) or (der[index].toInt() and 0xFF)
                    index++
                }
            }
            val out = ByteArray(P256_SIGNATURE_SIZE)
            for (part in 0 until 2) {
                if ((der[index].toInt() and 0xFF) != 0x02) fail(Status.INVALID_ENCODING, "DER 缺少 INTEGER")
                index++
                val size = der[index].toInt() and 0xFF
                index++
                val value = der.copyOfRange(index, index + size)
                index += size
                var start = 0
                while (start < value.size - 1 && value[start].toInt() == 0) start++
                val trimmed = value.copyOfRange(start, value.size)
                if (trimmed.size > 32) fail(Status.INVALID_ENCODING, "r/s 超过 32 B")
                System.arraycopy(trimmed, 0, out, part * 32 + (32 - trimmed.size), trimmed.size)
            }
            return out
        } catch (ex: ProtocolException) {
            throw ex
        } catch (ex: Exception) {
            fail(Status.INVALID_ENCODING, ex.message ?: "DER 解析失败")
        }
    }

    fun rawToDer(raw: ByteArray): ByteArray {
        if (raw.size != P256_SIGNATURE_SIZE) fail(Status.OUT_OF_RANGE)
        val body = ByteWriter()
        for (part in 0 until 2) {
            val value = BigInteger(1, raw.copyOfRange(part * 32, (part + 1) * 32))
            val encoded = value.toByteArray()
            body.u8(0x02)
            body.u8(encoded.size)
            body.bytes(encoded)
        }
        val content = body.toByteArray()
        val out = ByteWriter()
        out.u8(0x30)
        out.u8(content.size)
        out.bytes(content)
        return out.toByteArray()
    }
}

/** 临时 ECDH 密钥对（P-256）。 */
class EcdhKeyPair private constructor(
    private val privateKey: PrivateKey,
    val publicKey: ByteArray,
) {
    fun privateRaw(): ByteArray = Crypto.fixed32((privateKey as ECPrivateKey).s)

    /** 与对端 65 B 公钥协商，返回 32 B 大端 X 坐标。 */
    fun agree(peerPublic: ByteArray): ByteArray {
        // 先校验公钥格式：非法输入应报告 OUT_OF_RANGE，而不是笼统的 CRYPTO_FAILED。
        val peer = Crypto.publicKeyOf(peerPublic)
        return try {
            val agreement = KeyAgreement.getInstance("ECDH")
            agreement.init(privateKey)
            agreement.doPhase(peer, true)
            agreement.generateSecret()
        } catch (ex: ProtocolException) {
            throw ex
        } catch (ex: Exception) {
            fail(Status.CRYPTO_FAILED, ex.message ?: "ECDH 协商失败")
        }
    }

    companion object {
        fun generate(): EcdhKeyPair {
            val pair = Crypto.keyPair()
            return EcdhKeyPair(pair.private, Crypto.encodePoint((pair.public as ECPublicKey).w))
        }

        fun fromPrivate(privateRaw: ByteArray, publicKey: ByteArray): EcdhKeyPair =
            EcdhKeyPair(Crypto.privateKeyOf(privateRaw), publicKey)
    }
}

/** 长期身份密钥（P-256 ECDSA）。 */
class EcdsaKeyPair private constructor(
    private val privateKey: PrivateKey,
    val publicKey: ByteArray,
) {
    fun privateRaw(): ByteArray = Crypto.fixed32((privateKey as ECPrivateKey).s)

    /** 对 message 做 SHA-256 后签名，输出 64 B r||s。 */
    fun sign(message: ByteArray): ByteArray {
        return try {
            val signer = Signature.getInstance("SHA256withECDSA")
            signer.initSign(privateKey)
            signer.update(message)
            Crypto.derToRaw(signer.sign())
        } catch (ex: ProtocolException) {
            throw ex
        } catch (ex: Exception) {
            fail(Status.CRYPTO_FAILED, ex.message ?: "ECDSA 签名失败")
        }
    }

    companion object {
        fun generate(): EcdsaKeyPair {
            val pair = Crypto.keyPair()
            return EcdsaKeyPair(pair.private, Crypto.encodePoint((pair.public as ECPublicKey).w))
        }

        fun fromPrivate(privateRaw: ByteArray, publicKey: ByteArray): EcdsaKeyPair =
            EcdsaKeyPair(Crypto.privateKeyOf(privateRaw), publicKey)

        /** 用 65 B 公钥验证 64 B r||s 签名。 */
        fun verify(publicKey: ByteArray, message: ByteArray, signature: ByteArray): Boolean {
            if (signature.size != Crypto.P256_SIGNATURE_SIZE) fail(Status.OUT_OF_RANGE)
            return try {
                val verifier = Signature.getInstance("SHA256withECDSA")
                verifier.initVerify(Crypto.publicKeyOf(publicKey))
                verifier.update(message)
                verifier.verify(Crypto.rawToDer(signature))
            } catch (ex: ProtocolException) {
                throw ex
            } catch (ex: Exception) {
                false
            }
        }
    }
}

fun fingerprintOf(publicKey: ByteArray): ByteArray = Crypto.sha256(publicKey)
