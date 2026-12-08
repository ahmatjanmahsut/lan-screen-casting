package com.lanscreen.tv.discovery

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 网段推导单测（issue #1 问题 2）：CIDR → /24、IPv4 → /24 前缀、主机区间。
 * SubnetMath 为纯 JVM 实现，testDebugUnitTest 直接覆盖。
 */
class SubnetMathTest {

    // ---- cidrToSlash24：主路径 ----

    @Test
    fun cidr24ReturnsNetworkAddress() {
        assertEquals("192.168.100.0/24", SubnetScanner.cidrToSlash24("192.168.100.193/24"))
        assertEquals("192.168.100.0/24", SubnetScanner.cidrToSlash24("192.168.100.1/24"))
        assertEquals("192.168.100.0/24", SubnetScanner.cidrToSlash24("192.168.100.254/24"))
    }

    @Test
    fun cidr24AcceptsWhitespace() {
        assertEquals("10.0.5.0/24", SubnetScanner.cidrToSlash24(" 10.0.5.77/24 "))
    }

    // ---- cidrToSlash24：更短掩码向上取整出所在 /24 块 ----

    @Test
    fun cidr23AlignsDownToEvenOctet() {
        // /23 块大小 = 2 个 /24：10.0.5.0/23 → 10.0.4.0/23 → 所在第一个 /24 = 10.0.4.0/24
        assertEquals("10.0.4.0/24", SubnetScanner.cidrToSlash24("10.0.5.77/23"))
        assertEquals("10.0.4.0/24", SubnetScanner.cidrToSlash24("10.0.4.0/23"))
    }

    @Test
    fun cidr16ReturnsThirdOctetBlock() {
        // /16 → 192.168.0.0/16 → 所在 /24 = 192.168.0.0/24
        assertEquals("192.168.0.0/24", SubnetScanner.cidrToSlash24("192.168.100.193/16"))
    }

    @Test
    fun cidr8ReturnsSecondOctetBlock() {
        // /8 → 10.0.0.0/8 → 所在 /24 = 10.0.0.0/24
        assertEquals("10.0.0.0/24", SubnetScanner.cidrToSlash24("10.123.45.67/8"))
    }

    @Test
    fun cidr32SameAsSingleAddress() {
        // /32 是最细掩码，地址本身就是块
        assertEquals("172.16.9.0/24", SubnetScanner.cidrToSlash24("172.16.9.9/32"))
    }

    @Test
    fun cidr28AlignsToFourthOctetBoundary() {
        // /28 块大小 16：.193 → .192；本机所在 /24 仍是 172.16.9.0/24
        assertEquals("172.16.9.0/24", SubnetScanner.cidrToSlash24("172.16.9.193/28"))
    }

    // ---- cidrToSlash24：非法输入必须抛 IllegalArgumentException ----

    @Test(expected = IllegalArgumentException::class)
    fun cidrRejectsMissingPrefix() {
        SubnetScanner.cidrToSlash24("192.168.1.1")
    }

    @Test(expected = IllegalArgumentException::class)
    fun cidrRejectsOctetOver255() {
        SubnetScanner.cidrToSlash24("192.168.999.1/24")
    }

    @Test(expected = IllegalArgumentException::class)
    fun cidrRejectsOctetBelow0() {
        SubnetScanner.cidrToSlash24("192.168.-1.1/24")
    }

    @Test(expected = IllegalArgumentException::class)
    fun cidrRejectsPrefixAbove32() {
        SubnetScanner.cidrToSlash24("192.168.1.1/33")
    }

    @Test(expected = IllegalArgumentException::class)
    fun cidrRejectsPrefixBelow8() {
        SubnetScanner.cidrToSlash24("192.168.1.1/7")
    }

    @Test(expected = IllegalArgumentException::class)
    fun cidrRejectsThreeOctets() {
        SubnetScanner.cidrToSlash24("192.168.1/24")
    }

    @Test(expected = IllegalArgumentException::class)
    fun cidrRejectsNonNumericOctet() {
        SubnetScanner.cidrToSlash24("192.168.a.1/24")
    }

    // ---- ipv4ToPrefix24 / hostRange24 ----

    @Test
    fun ipv4ToPrefix24TakesFirstThreeOctets() {
        val addr = byteArrayOf(192.toByte(), 168.toByte(), 100.toByte(), 193.toByte())
        assertEquals(listOf(192, 168, 100), SubnetScanner.ipv4ToPrefix24(addr))
    }

    @Test(expected = IllegalArgumentException::class)
    fun ipv4ToPrefix24RejectsNonFourBytes() {
        SubnetScanner.ipv4ToPrefix24(byteArrayOf(1, 2))
    }

    @Test
    fun hostRange24CoversOneTo254() {
        val hosts = SubnetScanner.hostRange24(listOf(192, 168, 100))
        assertEquals(254, hosts.size)
        assertEquals("192.168.100.1", hosts.first())
        assertEquals("192.168.100.254", hosts.last())
        assertFalse(hosts.contains("192.168.100.0"))
        assertFalse(hosts.contains("192.168.100.255"))
        assertTrue(hosts.contains("192.168.100.193"))
    }

    @Test
    fun hostRange24HandlesHighOctets() {
        val hosts = SubnetScanner.hostRange24(listOf(255, 254, 253))
        assertEquals("255.254.253.1", hosts.first())
        assertEquals("255.254.253.254", hosts.last())
    }

    // ---- 扫描常量契约（提示：与需求规格对齐） ----

    @Test
    fun scanConstantsMatchSpec() {
        assertEquals(47821, SubnetScanner.PORT_CONTROL)
        assertEquals(300, SubnetScanner.CONNECT_TIMEOUT_MS)
        assertEquals(32, SubnetScanner.PARALLELISM)
        assertEquals(8000L, SubnetScanner.SCAN_TOTAL_MS)
    }
}
