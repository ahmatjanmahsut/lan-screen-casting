package com.lanscreen.tv.proto

import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.security.KeyFactory
import java.security.KeyPair
import java.security.KeyPairGenerator
import java.security.MessageDigest
import java.security.PrivateKey
import java.security.PublicKey
import java.security.Signature
import java.security.interfaces.ECPublicKey
import java.security.spec.ECGenParameterSpec
import java.security.spec.ECPoint
import java.security.spec.ECPublicKeySpec
import java.security.spec.PKCS8EncodedKeySpec
import java.security.spec.X509EncodedKeySpec
import javax.crypto.Mac
import javax.crypto.SecretKeyFactory
import javax.crypto.spec.PBEKeySpec
import javax.crypto.spec.SecretKeySpec

/**
 * 密码学套件：纯 JVM 实现（JCA）。
 * - SHA-256 摘要 / transcript
 * - HMAC-SHA256（proof、反馈 HMAC）
 * - HKDF-SHA256（PSK / pair / session 密钥派生）
 * - P-256 ECDSA 身份签名（raw r||s 64B）
 * - P-256 ECDH（临时密钥协商）
 */
object Crypto {

    // ---- 摘要 ----
    fun sha256(vararg chunks: ByteArray): ByteArray {
        val md = MessageDigest.getInstance("SHA-256")
        for (c in chunks) md.update(c)
        return md.digest()
    }

    // ---- HMAC-SHA256 ----
    fun hmacSha256(key: ByteArray, vararg chunks: ByteArray): ByteArray {
        val mac = Mac.getInstance("HmacSHA256")
        mac.init(SecretKeySpec(key, "HmacSHA256"))
        for (c in chunks) mac.update(c)
        return mac.doFinal()
    }

    /** HMAC-SHA256 对单缓冲的 [offset, offset+len) 区间计算 */
    fun hmacSha256(key: ByteArray, data: ByteArray, offset: Int, len: Int): ByteArray {
        val mac = Mac.getInstance("HmacSHA256")
        mac.init(SecretKeySpec(key, "HmacSHA256"))
        mac.update(data, offset, len)
        return mac.doFinal()
    }

    /** 常量时间比较（防时序侧信道） */
    fun constTimeEquals(a: ByteArray, b: ByteArray): Boolean {
        if (a.size != b.size) return false
        var diff = 0
        for (i in a.indices) diff = diff or (a[i].toInt() xor b[i].toInt())
        return diff == 0
    }

    // ---- HKDF-SHA256（RFC 5869）----
    fun hkdfSha256(ikm: ByteArray, salt: ByteArray, info: ByteArray, length: Int): ByteArray {
        // extract
        val prk = hmacSha256(if (salt.isEmpty()) ByteArray(32) else salt, ikm)
        // expand
        val out = ByteArray(length)
        var prev = ByteArray(0)
        var pos = 0
        var counter = 1
        while (pos < length) {
            val mac = Mac.getInstance("HmacSHA256")
            mac.init(SecretKeySpec(prk, "HmacSHA256"))
            mac.update(prev)
            mac.update(info)
            mac.update(byteArrayOf(counter.toByte()))
            prev = mac.doFinal()
            val n = minOf(prev.size, length - pos)
            System.arraycopy(prev, 0, out, pos, n)
            pos += n
            counter++
        }
        return out
    }

    // ---- transcript ----
    /**
     * transcript = SHA256("LanScreen/1" || proto u16 || server_id || device_id ||
     *   identity_pubS || identity_pubC || eph_pubS || eph_pubC || nonceS || nonceC || pairing_policy)
     */
    fun transcript(
        protoVersion: Int,
        serverId: ByteArray,
        deviceId: ByteArray,
        identityPubS: ByteArray,
        identityPubC: ByteArray,
        ephPubS: ByteArray,
        ephPubC: ByteArray,
        nonceS: ByteArray,
        nonceC: ByteArray,
        pairingPolicy: Int,
    ): ByteArray {
        val protoBytes = ByteArray(2)
        protoBytes[0] = (protoVersion and 0xFF).toByte()
        protoBytes[1] = ((protoVersion shr 8) and 0xFF).toByte()
        return sha256(
            Protocol.TRANSCRIPT_PREFIX.toByteArray(Charsets.UTF_8),
            protoBytes, serverId, deviceId,
            identityPubS, identityPubC, ephPubS, ephPubC, nonceS, nonceC,
            byteArrayOf(pairingPolicy.toByte()),
        )
    }

    /** 6 位配对码 = decimal(be32(transcript[0..4]) % 1000000)，前导零补齐 */
    fun pairingCode(transcript: ByteArray): String {
        val code = ((transcript[0].toLong() and 0xFF) shl 24 or
                ((transcript[1].toLong() and 0xFF) shl 16) or
                ((transcript[2].toLong() and 0xFF) shl 8) or
                (transcript[3].toLong() and 0xFF)) % 1000000L
        return String.format("%06d", code)
    }

    // ---- P-256 身份密钥 ----

    /** 最近一次生成实际走过的路径（诊断日志用；无法在纯 JVM 测试里用 android.util.Log） */
    @Volatile
    var lastGenerationPath: String = ""
        private set

    /**
     * 生成 P-256 EC 密钥对。绝不因单个 Provider 异常而直接失败：
     * 1) 默认 Provider；
     * 2) 逐个尝试其它 JCA Provider（跳过 AndroidKeyStore —— 其密钥不可导出、encoded 为 null）；
     * 3) 纯标量兜底：随机 d，Q = d·G（EcKeys 纯 BigInteger 实现），再用 KeyFactory 构造。
     * 某些 ROM 上 KeyPairGenerator("EC") 可能抛 NoSuchAlgorithm/ProviderException，
     * 甚至 ExceptionInInitializerError/NoClassDefFoundError（Throwable）。
     */
    fun generateIdentityKeyPair(): KeyPair {
        val failures = StringBuilder()
        // 1) 默认 Provider
        try {
            val gen = KeyPairGenerator.getInstance("EC")
            gen.initialize(ECGenParameterSpec("secp256r1"))
            val kp = gen.generateKeyPair()
            lastGenerationPath = "default(EC)"
            return kp
        } catch (t: Throwable) {
            failures.append("default=").append(t.javaClass.simpleName).append(':').append(t.message).append("; ")
        }
        // 2) 其它 Provider（AndroidKeyStore 密钥不可导出，必须跳过）
        for (p in java.security.Security.getProviders()) {
            if (p.name.equals("AndroidKeyStore", ignoreCase = true)) continue
            try {
                val gen = KeyPairGenerator.getInstance("EC", p)
                gen.initialize(ECGenParameterSpec("secp256r1"))
                val kp = gen.generateKeyPair()
                lastGenerationPath = "provider(${p.name})"
                return kp
            } catch (t: Throwable) {
                failures.append(p.name).append('=').append(t.javaClass.simpleName).append("; ")
            }
        }
        // 3) 纯标量兜底：不依赖 KeyPairGenerator
        try {
            val params = ecParams()
            val order = params.order
            var d: java.math.BigInteger
            do {
                val raw = ByteArray(32)
                java.security.SecureRandom().nextBytes(raw)
                d = java.math.BigInteger(1, raw)
            } while (d.signum() == 0 || d >= order)
            val priv = KeyFactory.getInstance("EC")
                .generatePrivate(java.security.spec.ECPrivateKeySpec(d, params))
            val pub = EcKeys.publicFromPrivate(priv)
            lastGenerationPath = "scalar-fallback"
            return KeyPair(pub, priv)
        } catch (t: Throwable) {
            failures.append("scalar=").append(t.javaClass.name).append(':').append(t.message)
            throw IllegalStateException("P-256 EC 密钥生成失败（所有回退均失败）: $failures", t)
        }
    }

    /** 公钥 → 65B 非压缩（0x04||X||Y），与 C++ CNG 格式一致 */
    fun encodePublicKey(pub: PublicKey): ByteArray {
        val ecPub = pub as ECPublicKey
        val point: ECPoint = ecPub.w
        val x = point.affineX.toByteArray()   // 可能带符号位前导 0
        val y = point.affineY.toByteArray()
        val out = ByteArray(65)
        out[0] = 0x04
        // 右对齐拷贝 32B
        System.arraycopy(x, maxOf(0, x.size - 32), out, 1 + (32 - minOf(32, x.size)), minOf(32, x.size))
        System.arraycopy(y, maxOf(0, y.size - 32), out, 33 + (32 - minOf(32, y.size)), minOf(32, y.size))
        return out
    }

    /** 65B 非压缩公钥 → JCA PublicKey */
    fun decodePublicKey(raw65: ByteArray): PublicKey {
        require(raw65.size == 65 && raw65[0] == 0x04.toByte()) { "公钥格式非法" }
        val x = BigIntegerOf(raw65, 1, 32)
        val y = BigIntegerOf(raw65, 33, 32)
        val point = ECPoint(x, y)
        val spec = ECPublicKeySpec(point, ecParams())
        val kf = KeyFactory.getInstance("EC")
        return kf.generatePublic(spec)
    }

    private fun BigIntegerOf(buf: ByteArray, offset: Int, len: Int): java.math.BigInteger =
        java.math.BigInteger(1, buf.copyOfRange(offset, offset + len))

    private var cachedParams: java.security.spec.ECParameterSpec? = null

    private fun ecParams(): java.security.spec.ECParameterSpec {
        cachedParams?.let { return it }
        // 优先 AlgorithmParameters（不生成密钥，避免与 KeyPairGenerator 同一故障点耦合）
        try {
            val ap = java.security.AlgorithmParameters.getInstance("EC")
            ap.init(ECGenParameterSpec("secp256r1"))
            val spec = ap.getParameterSpec(java.security.spec.ECParameterSpec::class.java)
            cachedParams = spec
            return spec
        } catch (_: Throwable) {
            // 回退：从一次生成的密钥里取参数
        }
        val gen = KeyPairGenerator.getInstance("EC")
        gen.initialize(ECGenParameterSpec("secp256r1"))
        val kp = gen.generateKeyPair()
        val spec = (kp.public as ECPublicKey).params
        cachedParams = spec
        return spec
    }

    /** ECDSA-P256-SHA256 签名，输出 64B raw r||s（与 C++ 端一致） */
    fun sign(identityPriv: PrivateKey, data: ByteArray): ByteArray {
        val sig = Signature.getInstance("SHA256withECDSA")
        sig.initSign(identityPriv)
        sig.update(data)
        val der = sig.sign()
        // DER SEQUENCE { r INTEGER, s INTEGER } → raw 64B
        return derToRaw(der)
    }

    /** 验签（64B raw r||s） */
    fun verify(identityPub: PublicKey, data: ByteArray, raw64: ByteArray): Boolean {
        require(raw64.size == 64) { "签名长度应为 64B" }
        return try {
            val sig = Signature.getInstance("SHA256withECDSA")
            sig.initVerify(identityPub)
            sig.update(data)
            sig.verify(rawToDer(raw64))
        } catch (e: Exception) {
            false
        }
    }

    private fun derToRaw(der: ByteArray): ByteArray {
        // 简易 DER 解析：SEQ { INT r, INT s }
        var i = 2  // 跳过 0x30 len
        val rLen = der[i + 1].toInt() and 0xFF
        val r = der.copyOfRange(i + 2, i + 2 + rLen)
        i += 2 + rLen
        val sLen = der[i + 1].toInt() and 0xFF
        val s = der.copyOfRange(i + 2, i + 2 + sLen)
        val out = ByteArray(64)
        System.arraycopy(r, maxOf(0, r.size - 32), out, 32 - minOf(32, r.size), minOf(32, r.size))
        System.arraycopy(s, maxOf(0, s.size - 32), out, 64 - minOf(32, s.size), minOf(32, s.size))
        return out
    }

    private fun rawToDer(raw64: ByteArray): ByteArray {
        fun stripZeros(b: ByteArray): ByteArray {
            var start = 0
            while (start < b.size - 1 && b[start].toInt() == 0) start++
            return b.copyOfRange(start, b.size)
        }
        val r = stripZeros(raw64.copyOfRange(0, 32))
        val s = stripZeros(raw64.copyOfRange(32, 64))
        fun asInt(v: ByteArray): ByteArray {
            // 高位为 1 需前置 0x00
            return if (v[0].toInt() and 0x80 != 0) byteArrayOf(0) + v else v
        }
        val rI = asInt(r); val sI = asInt(s)
        val body = ByteArray(2 + rI.size + 2 + sI.size)
        body[0] = 0x02; body[1] = rI.size.toByte()
        System.arraycopy(rI, 0, body, 2, rI.size)
        body[2 + rI.size] = 0x02; body[3 + rI.size] = sI.size.toByte()
        System.arraycopy(sI, 0, body, 4 + rI.size, sI.size)
        val out = ByteArray(body.size + 2)
        out[0] = 0x30; out[1] = body.size.toByte()
        System.arraycopy(body, 0, out, 2, body.size)
        return out
    }

    // ---- 密钥持久化辅助（PKCS8/X509 → Base64 存储用）----
    /** 私钥 PKCS8 编码；无编码能力（如 AndroidKeyStore 不可导出密钥）时抛 IllegalStateException */
    fun encodePrivateKeyPkcs8(priv: PrivateKey): ByteArray =
        priv.encoded ?: throw IllegalStateException("私钥不支持 PKCS8 导出（${priv.algorithm}）")
    fun decodePrivateKeyPkcs8(bytes: ByteArray): PrivateKey {
        val kf = KeyFactory.getInstance("EC")
        return kf.generatePrivate(PKCS8EncodedKeySpec(bytes))
    }

    /** 32B 原始标量 → P-256 私钥（向量 handshake.json 的 *_eph_private 用） */
    fun decodePrivateKeyScalar(raw32: ByteArray): PrivateKey {
        require(raw32.size == 32) { "私钥标量应为 32B" }
        val kf = KeyFactory.getInstance("EC")
        return kf.generatePrivate(
            java.security.spec.ECPrivateKeySpec(java.math.BigInteger(1, raw32), ecParams())
        )
    }
    fun encodePublicKeyX509(pub: PublicKey): ByteArray = pub.encoded
    fun decodePublicKeyX509(bytes: ByteArray): PublicKey {
        val kf = KeyFactory.getInstance("EC")
        return kf.generatePublic(X509EncodedKeySpec(bytes))
    }

    // ---- 服务器指纹：SHA-256(identity_pub 65B) ----
    fun fingerprint(identityPub65: ByteArray): ByteArray = sha256(identityPub65)

    /** 指纹显示格式：前 8 字节逐字节十六进制，两字节分组 "XX-XX-XX-XX"（TV UI 用） */
    fun fingerprintShort(fp: ByteArray): String {
        val n = minOf(8, fp.size)
        val sb = StringBuilder()
        for (i in 0 until n) {
            if (i > 0) sb.append('-')
            sb.append(String.format("%02X", fp[i].toInt() and 0xFF))
        }
        return sb.toString()
    }

    fun toHex(b: ByteArray): String {
        val sb = StringBuilder(b.size * 2)
        for (x in b) sb.append(String.format("%02x", x))
        return sb.toString()
    }

    fun fromHex(s: String): ByteArray {
        require(s.length % 2 == 0) { "hex 长度非法" }
        val out = ByteArray(s.length / 2)
        for (i in out.indices) out[i] = s.substring(i * 2, i * 2 + 2).toInt(16).toByte()
        return out
    }

    // ---- 16B 随机 ID（device_id/server_id）----
    fun randomId16(): ByteArray {
        val b = ByteArray(16)
        java.security.SecureRandom().nextBytes(b)
        return b
    }

    // ---- GCM nonce：4B salt || u64(seq) LE = 12B ----
    fun gcmNonce(salt4: ByteArray, seq: Long): ByteArray {
        val n = ByteBuffer.allocate(12).order(ByteOrder.LITTLE_ENDIAN)
        n.put(salt4)
        n.putLong(seq)
        return n.array()
    }
}
