package com.lanscreen.tv.proto

import java.security.AlgorithmParameters
import java.security.KeyFactory
import java.security.KeyPair
import java.security.KeyPairGenerator
import java.security.Provider
import java.security.Security
import java.security.interfaces.ECPublicKey
import java.security.spec.ECGenParameterSpec
import java.security.spec.ECParameterSpec
import java.security.spec.ECPublicKeySpec
import javax.crypto.KeyAgreement

/**
 * JCE Provider 解析（Android 兼容关键点，配对卡点修复）。
 *
 * ## 根因
 * Android 的 JCE Provider 列表里 **AndroidKeyStore 通常排在第一位**（部分 OEM ROM 更是把它插在最前）。
 * 而 AndroidKeyStore 的 KeyFactory SPI（`AndroidKeyStoreKeyFactorySpi`）对**任何** KeySpec 都直接抛：
 *
 * ```
 * InvalidKeySpecException: To generate a key pair in Android Keystore, use KeyPairGenerator
 *                           initialized with android.security.keystore.KeyGenParameterSpec
 * ```
 *
 * 因此**不带 provider** 的 `KeyFactory.getInstance("EC")` 在这类机型上拿到的是 AndroidKeyStore 实现，
 * `generatePublic` / `generatePrivate` 必然失败。
 *
 * ## 影响
 * 身份密钥链路 `Crypto.generateIdentityKeyPair()` 的三级回退全部撞在同一堵墙上：
 * 1. 默认 `KeyPairGenerator("EC")` → AndroidKeyStore 生成**不可导出**的 keystore 密钥 → 公钥推导失败；
 * 2. 其它 Provider 生成软件密钥 → `EcKeys.publicFromPrivate()` 里的 `KeyFactory("EC")` 仍然失败；
 * 3. 纯标量兜底 → `KeyFactory("EC").generatePrivate()` 同样失败。
 *
 * 结果：`identityKeyPair()` 抛异常 → **HELLO 永远发不出去**；
 * 且异常发生在任何写盘之前，`files/secure/` 下既没有 `store.bin` 也没有 `software.key`
 * —— 与真机观测到的现象完全吻合（服务端只看到"接受控制连接"，没有"HELLO 接受"）。
 *
 * ## 做法
 * 解析出"能用普通 EC spec 工作"的软件 Provider：
 * - 显式排除 AndroidKeyStore；
 * - 用真实往返（`generatePublic` / `generatePrivate` / 真实 ECDH）**探测**可用性，失败自动换下一个；
 * - 解析结果缓存，运行时只解析一次；
 * - 仍失败时抛出信息完整的异常，便于上层直接展示给用户。
 *
 * 说明：本文件属于纯 JVM 层，刻意不使用 `android.util.Log`（原因同 `Crypto.lastGenerationPath`），
 * 解析结果通过 [lastResolution] 暴露给上层写日志。
 */
object Jce {

    /** AndroidKeyStore 不支持普通 EC spec，必须排除 */
    private const val ANDROID_KEYSTORE = "AndroidKeyStore"
    private const val CURVE = "secp256r1"

    /** 最近一次解析诊断（供上层写日志；proto 层刻意不用 android.util.Log） */
    @Volatile
    var lastResolution: String = ""
        private set

    @Volatile private var factory: KeyFactory? = null
    @Volatile private var agreementProviderName: String? = null
    @Volatile private var params: ECParameterSpec? = null

    // ================= EC 参数 =================

    /** P-256 曲线参数（AlgorithmParameters 优先，回退到软件密钥对的公钥参数） */
    fun ecParams(): ECParameterSpec {
        params?.let { return it }
        synchronized(this) {
            params?.let { return it }
            // ① AlgorithmParameters：AndroidKeyStore 未注册该算法，取到的是软件实现
            try {
                val ap = AlgorithmParameters.getInstance("EC")
                ap.init(ECGenParameterSpec(CURVE))
                val spec = ap.getParameterSpec(ECParameterSpec::class.java)
                if (spec != null) {
                    params = spec
                    return spec
                }
            } catch (_: Throwable) {
                // 落到 ②
            }
            // ② 回退：从软件密钥对的公钥里取参数
            val kp = generateSoftwareKeyPair()
            val spec = (kp.public as ECPublicKey).params
            params = spec
            return spec
        }
    }

    // ================= 软件 KeyFactory =================

    /** 能处理普通 EC spec 的 KeyFactory（AndroidKeyStore 会在探测阶段被淘汰） */
    fun ecKeyFactory(): KeyFactory {
        factory?.let { return it }
        synchronized(this) {
            factory?.let { return it }
            val picked = pickKeyFactory(keyFactoryCandidates())
            factory = picked
            lastResolution = "KeyFactory=" + (picked.provider?.name ?: "default")
            return picked
        }
    }

    /** 候选顺序：默认实现 → 各 Provider（跳过 AndroidKeyStore） */
    private fun keyFactoryCandidates(): List<KeyFactory> {
        val out = ArrayList<KeyFactory>()
        try {
            out.add(KeyFactory.getInstance("EC"))
        } catch (_: Throwable) {
            // 默认实现不可用时逐个 Provider 兜底
        }
        for (p in Security.getProviders()) {
            if (p.name.equals(ANDROID_KEYSTORE, ignoreCase = true)) continue
            try {
                out.add(KeyFactory.getInstance("EC", p))
            } catch (_: Throwable) {
                // 该 Provider 不支持 EC
            }
        }
        return out
    }

    /**
     * 选出第一个能处理普通 EC spec 的 KeyFactory。
     * AndroidKeyStore 的实现会在探测时抛 `InvalidKeySpecException`，自动被跳过。
     */
    internal fun pickKeyFactory(candidates: List<KeyFactory>): KeyFactory {
        val failures = StringBuilder()
        val picked = try {
            pickFirstUsable(candidates) { kf ->
                try {
                    val p = ecParams()
                    kf.generatePublic(ECPublicKeySpec(p.generator, p))
                    true
                } catch (t: Throwable) {
                    failures.append(kf.provider?.name ?: "default").append('=')
                        .append(t.javaClass.simpleName).append(": ").append(t.message).append("; ")
                    false
                }
            }
        } catch (e: IllegalStateException) {
            throw IllegalStateException(
                "没有可用的软件 EC KeyFactory（AndroidKeyStore 不支持普通 EC spec）: $failures", e
            )
        }
        return picked
    }

    /**
     * 返回第一个通过探测的候选；全部不可用时抛 [IllegalStateException]。
     * 抽成独立接缝是为了能在纯 JVM 单测里覆盖"坏候选被跳过"的语义
     * （Android 的 mockable android.jar 不允许在测试里覆写 KeyFactory 的 SPI）。
     */
    internal fun <T> pickFirstUsable(candidates: List<T>, probe: (T) -> Boolean): T {
        for (c in candidates) {
            if (probe(c)) return c
        }
        throw IllegalStateException("没有可用的候选")
    }

    // ================= 软件 KeyPairGenerator =================

    /**
     * 生成**可导出**的 P-256 软件密钥对。
     * 显式跳过 AndroidKeyStore：它的密钥不可导出（`encoded == null`），无法持久化也无法推导公钥。
     */
    fun generateSoftwareKeyPair(): KeyPair {
        val failures = StringBuilder()
        for (p in Security.getProviders()) {
            if (p.name.equals(ANDROID_KEYSTORE, ignoreCase = true)) continue
            try {
                val gen = KeyPairGenerator.getInstance("EC", p)
                gen.initialize(ECGenParameterSpec(CURVE))
                val kp = gen.generateKeyPair()
                if (kp.private.encoded != null) return kp
                failures.append(p.name).append("=不可导出; ")
            } catch (t: Throwable) {
                failures.append(p.name).append('=').append(t.javaClass.simpleName).append("; ")
            }
        }
        // 兜底：默认实现（若默认恰好不是 AndroidKeyStore 也能用）
        try {
            val gen = KeyPairGenerator.getInstance("EC")
            gen.initialize(ECGenParameterSpec(CURVE))
            val kp = gen.generateKeyPair()
            if (kp.private.encoded != null) return kp
            failures.append("default=不可导出; ")
        } catch (t: Throwable) {
            failures.append("default=").append(t.javaClass.simpleName).append("; ")
        }
        throw IllegalStateException("没有可用的软件 EC KeyPairGenerator: $failures")
    }

    // ================= ECDH =================

    /** 每次返回新实例（KeyAgreement 不是线程安全的） */
    fun newEcKeyAgreement(): KeyAgreement {
        val name = agreementProviderName ?: resolveAgreementProvider()
        return try {
            KeyAgreement.getInstance("ECDH", name)
        } catch (_: Throwable) {
            KeyAgreement.getInstance("ECDH")
        }
    }

    /** 解析一个能对**软件密钥**完成 ECDH 往返的 Provider（AndroidKeyStore 会被探测淘汰） */
    private fun resolveAgreementProvider(): String {
        synchronized(this) {
            agreementProviderName?.let { return it }
            val failures = StringBuilder()
            val candidates = ArrayList<Provider>()
            try {
                candidates.add(KeyAgreement.getInstance("ECDH").provider)
            } catch (_: Throwable) {
                // 逐个 Provider 兜底
            }
            for (p in Security.getProviders()) {
                if (p.name.equals(ANDROID_KEYSTORE, ignoreCase = true)) continue
                candidates.add(p)
            }
            val probe = generateSoftwareKeyPair()
            for (p in candidates.distinctBy { it.name }) {
                try {
                    val ka = KeyAgreement.getInstance("ECDH", p)
                    ka.init(probe.private)
                    ka.doPhase(probe.public, true)
                    ka.generateSecret()
                    agreementProviderName = p.name
                    lastResolution = "KeyAgreement=" + p.name
                    return p.name
                } catch (t: Throwable) {
                    failures.append(p.name).append('=').append(t.javaClass.simpleName).append("; ")
                }
            }
            throw IllegalStateException("没有可用的软件 ECDH KeyAgreement: $failures")
        }
    }
}
