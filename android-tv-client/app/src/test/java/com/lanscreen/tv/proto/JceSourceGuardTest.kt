package com.lanscreen.tv.proto

import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File

/**
 * 源码级回归门禁：proto 层不得再出现"不带 provider"的 JCE 查找。
 *
 * 背景：Android 上 `KeyFactory.getInstance("EC")` 命中的可能是 AndroidKeyStore 的 SPI，
 * 它对任何 KeySpec 都抛 InvalidKeySpecException；而 AndroidKeyStore 在很多机型上排在
 * Provider 列表第一位。协议/密码学层（纯 JVM、可单测）必须显式解析到软件 Provider。
 *
 * 这条门禁的作用：任何人把 `KeyFactory.getInstance("EC")` 之类的写法改回来时，
 * 单测会直接失败，而不是等到真机（特定 ROM）上才暴露"配对发不出 HELLO"。
 */
class JceSourceGuardTest {

    private fun protoSourceDir(): File {
        // Gradle 单测的工作目录是模块目录（app/）
        val candidates = listOf(
            File("src/main/java/com/lanscreen/tv/proto"),
            File("app/src/main/java/com/lanscreen/tv/proto"),
        )
        return candidates.firstOrNull { it.isDirectory }
            ?: error("找不到 proto 源码目录（工作目录=${File(".").absolutePath}）")
    }

    @Test
    fun noBareJceLookupsInProtoLayer() {
        val dir = protoSourceDir()
        // 精确匹配"不带 provider"的写法；带 provider 的形式（getInstance("EC", p)）是允许的
        val banned = listOf(
            "KeyFactory.getInstance(\"EC\")",
            "KeyAgreement.getInstance(\"ECDH\")",
        )
        val offenders = ArrayList<String>()
        dir.listFiles { f -> f.name.endsWith(".kt") }?.forEach { f ->
            // Jce.kt 是解析层本身：它必须能拿到"默认实现"来探测，
            // 并且对每个候选做真实往返校验后再选用。
            if (f.name == "Jce.kt") return@forEach
            val text = f.readText()
            banned.forEach { pattern ->
                if (text.contains(pattern)) {
                    offenders.add("${f.name}: $pattern")
                }
            }
        }
        assertTrue(
            "proto 层出现不带 provider 的 JCE 查找（AndroidKeyStore 陷阱）: $offenders",
            offenders.isEmpty()
        )
    }

    @Test
    fun jceHelperIsUsedByCryptoAndEcdh() {
        val dir = protoSourceDir()
        val crypto = File(dir, "Crypto.kt").readText()
        val ecdh = File(dir, "Ecdh.kt").readText()
        val ecKeys = File(dir, "EcKeys.kt").readText()
        assertTrue("Crypto 必须走 Jce 解析的软件 KeyFactory", crypto.contains("Jce.ecKeyFactory()"))
        assertTrue("Ecdh 必须走 Jce 解析的软件 KeyAgreement", ecdh.contains("Jce.newEcKeyAgreement()"))
        assertTrue(
            "EcKeys 必须走 Jce 解析的软件 KeyFactory",
            ecKeys.contains("Jce.ecKeyFactory()")
        )
    }
}
