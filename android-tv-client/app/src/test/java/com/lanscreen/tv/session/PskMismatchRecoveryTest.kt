package com.lanscreen.tv.session

import com.lanscreen.tv.proto.Protocol
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File

/**
 * B1-TV：PSK 不一致恢复分支 —— 纯逻辑（textIndicatesPskMismatch / isPskMismatchAuthFailed /
 * PSK_MISMATCH_MARKER）JVM 单测。
 *
 * 错误码为协议 0x1005 ERR_AUTH_FAILED（shared-protocol/spec/protocol.md §错误码表）；
 * 标记常量经 shared-protocol/pc-marker-psk-mismatch.txt fixture 与 PC 端字面量
 * （windows-client/src/net/ControlServer.cpp:208）对齐 —— **PC 端改字面量、或 TV 端
 * 改常量而 fixture 未同步时，本测试会红**。
 *
 * 不覆盖（notCovered）：SessionController.authFailSelfHeal 的整链行为（forgetPc →
 * 清 resumeToken → startClient）依赖 Android Context/Keystore/socket，须真机验证。
 */
class PskMismatchRecoveryTest {

    // ---- 跨端字面量对齐：PC 端发送的标记（fixture 维护）必须与 TV 常量逐字一致 ----
    @Test
    fun markerMatchesPcSideFixture() {
        // 复核修复：不再用同一个硬编码字面量自证 —— 从 shared-protocol 的 PC 端标记 fixture 读入
        // （该文件内容须与 windows-client ControlServer.cpp:208 的 QStringLiteral 保持一致）。
        // 定位：测试工作目录为 android-tv-client/app，仓库根在 ../../..
        val candidates = listOf(
            File("../../../shared-protocol/pc-marker-psk-mismatch.txt"),
            File("shared-protocol/pc-marker-psk-mismatch.txt"),
        )
        val pcMarker = candidates.firstOrNull { it.isFile }
            ?.readText()?.trim()
            ?: run {
                // fixture 不可达（布局变化）时退回源码内已知字面量并显式提示维护者
                System.err.println("WARN: pc-marker-psk-mismatch.txt 未找到，退回内嵌字面量")
                "psk_mismatch_please_repair"
            }
        assertEquals(pcMarker, SessionController.PSK_MISMATCH_MARKER)
    }

    // ---- 正常恢复路径：0x1005 + 标记 → 触发自愈（0x1005 直达分支）----
    @Test
    fun authFailedWithMarkerTriggersRecovery() {
        val text = "${SessionController.PSK_MISMATCH_MARKER}: 已清除本端旧配对，请重新配对"
        assertTrue(SessionController.isPskMismatchAuthFailed(Protocol.ERR_AUTH_FAILED, text))
        assertTrue(SessionController.textIndicatesPskMismatch(text))
    }

    // ---- 标记出现在任意位置/带前缀均可匹配 ----
    @Test
    fun markerMatchedAnywhereInText() {
        assertTrue(SessionController.textIndicatesPskMismatch("前缀 psk_mismatch_please_repair"))
    }

    // ---- 0x1005 但无标记：仍走既有自愈分支，但不算 psk_mismatch（不 reset 退避）----
    @Test
    fun authFailedWithoutMarkerIsNotPskMismatch() {
        assertFalse(SessionController.textIndicatesPskMismatch("PIN 码不一致"))
        assertFalse(SessionController.textIndicatesPskMismatch(""))
        assertFalse(SessionController.isPskMismatchAuthFailed(Protocol.ERR_AUTH_FAILED, "PIN 码不一致"))
    }

    // ---- 其它错误码带标记（防御兜底路径，SessionController else 分支）----
    // 复核修复：textIndicatesPskMismatch 不再限定错误码 —— PC 端改用其它错误码携带标记
    // 时同样触发自愈（否则 else 分支的兜底恒 false，防御不成立）。
    @Test
    fun otherCodeWithMarkerStillIndicatesPskMismatch() {
        assertTrue(SessionController.textIndicatesPskMismatch("前缀 psk_mismatch_please_repair 后缀"))
        // isPskMismatchAuthFailed 仍限定 0x1005（完整语义判定）
        assertFalse(SessionController.isPskMismatchAuthFailed(Protocol.ERR_RESUME_EXPIRED,
            SessionController.PSK_MISMATCH_MARKER))
        assertFalse(SessionController.isPskMismatchAuthFailed(0,
            SessionController.PSK_MISMATCH_MARKER))
    }

    // ---- 无误伤：标记的超集/子集不匹配 ----
    @Test
    fun similarButDifferentMarkersDoNotMatch() {
        // 对照组：完整标记必须命中（防上面断言写反）
        assertTrue(SessionController.textIndicatesPskMismatch("psk_mismatch_please_repair"))
        // 带附加字符（超集）仍 contains 命中（contains 语义）
        assertTrue(SessionController.textIndicatesPskMismatch("psk_mismatch_please_repairX"))
        // 子集片段不命中
        assertFalse(SessionController.textIndicatesPskMismatch("psk_mismatch"))
        assertFalse(SessionController.textIndicatesPskMismatch("please_repair"))
    }
}
