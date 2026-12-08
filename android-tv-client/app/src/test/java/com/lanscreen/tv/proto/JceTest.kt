package com.lanscreen.tv.proto

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * JCE Provider 解析测试（配对卡点回归）。
 *
 * 背景：Android 上 AndroidKeyStore 的 KeyFactory SPI 对任何 KeySpec 都抛
 * InvalidKeySpecException("To generate a key pair in Android Keystore, ...")，
 * 而它在很多机型上排在 Provider 列表第一位。
 * 一旦被选中，身份密钥生成的三级回退（默认 KPG / 其它 Provider / 纯标量）
 * 会全部失败 → identityKeyPair() 抛异常 → HELLO 发不出去 → 配对永远卡住，
 * 且 files/secure/ 下既没有 store.bin 也没有 software.key。
 *
 * 这里验证解析器会跳过"不可用"的候选，只挑真正能处理普通 EC spec 的实现。
 */
class JceTest {

    /** 候选：good 表示可用（等价于能处理普通 EC spec 的软件 Provider） */
    private data class Candidate(val name: String, val usable: Boolean)

    @Test
    fun pickFirstUsableSkipsUnusableCandidate() {
        val candidates = listOf(Candidate("AndroidKeyStore", false), Candidate("Conscrypt", true))
        val picked = Jce.pickFirstUsable(candidates) { it.usable }
        // 必须跳过"AndroidKeyStore 式"的实现
        assertEquals("Conscrypt", picked.name)
    }

    @Test
    fun pickFirstUsableThrowsWhenAllCandidatesUnusable() {
        var caught = false
        try {
            Jce.pickFirstUsable(listOf(Candidate("AndroidKeyStore", false))) { it.usable }
        } catch (e: IllegalStateException) {
            caught = true
        }
        assertTrue("全部候选都不可用时必须抛异常", caught)
    }

    @Test
    fun pickKeyFactoryReportsFailureDetailWhenNoneUsable() {
        // 空候选列表：必须抛出带诊断信息的异常，便于真机日志定位
        var message = ""
        try {
            Jce.pickKeyFactory(emptyList())
        } catch (e: IllegalStateException) {
            message = e.message ?: ""
        }
        assertTrue("异常信息必须说明原因: $message", message.contains("没有可用的软件 EC KeyFactory"))
        assertTrue("异常信息必须点名 AndroidKeyStore: $message", message.contains("AndroidKeyStore"))
    }

    @Test
    fun resolvedKeyFactoryHandlesPlainEcSpec() {
        val kf = Jce.ecKeyFactory()
        val params = Jce.ecParams()
        val pub = kf.generatePublic(java.security.spec.ECPublicKeySpec(params.generator, params))
        assertNotNull(pub)
        assertEquals("EC", pub.algorithm)
    }

    @Test
    fun identityKeyPairUsesSoftwareFactory() {
        val kp = Crypto.generateIdentityKeyPair()
        // 软件密钥必须可导出（否则无法持久化，也无法推导公钥）
        assertNotNull("私钥必须可导出", kp.private.encoded)
        val raw65 = Crypto.encodePublicKey(kp.public)
        assertEquals(65, raw65.size)
        assertEquals(0x04, raw65[0].toInt() and 0xFF)
        // 公钥推导必须与生成器一致
        assertTrue(raw65.contentEquals(Crypto.encodePublicKey(EcKeys.publicFromPrivate(kp.private))))
    }

    @Test
    fun pkcs8RoundTripUsesResolvedFactory() {
        val kp = Crypto.generateIdentityKeyPair()
        val pkcs8 = Crypto.encodePrivateKeyPkcs8(kp.private)
        val restored = Crypto.decodePrivateKeyPkcs8(pkcs8)
        assertTrue(
            Crypto.encodePublicKey(EcKeys.publicFromPrivate(restored))
                .contentEquals(Crypto.encodePublicKey(kp.public))
        )
    }

    @Test
    fun ecdhUsesResolvedAgreementProvider() {
        val a = Crypto.generateIdentityKeyPair()
        val b = Crypto.generateIdentityKeyPair()
        val s1 = Ecdh.sharedSecret(a.private, b.public)
        val s2 = Ecdh.sharedSecret(b.private, a.public)
        assertTrue("ECDH 两侧必须一致", s1.contentEquals(s2))
    }
}
