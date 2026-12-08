package com.lanscreen.tv.discovery

import java.net.Inet4Address
import java.net.InetSocketAddress
import java.net.NetworkInterface
import java.net.Socket
import java.net.SocketTimeoutException
import java.util.concurrent.ConcurrentHashMap
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.TimeoutCancellationException
import kotlinx.coroutines.coroutineScope
import kotlinx.coroutines.ensureActive
import kotlinx.coroutines.launch
import kotlinx.coroutines.sync.Semaphore
import kotlinx.coroutines.sync.withPermit
import kotlinx.coroutines.withTimeout

/**
 * 网段扫描兜底（issue #1 问题 2）：
 * Wi-Fi 下 mDNS/UDP 广播常被省电或 AP 隔离拦掉，此时用 TCP connect 直连 47821 逐台探测 /24。
 * 网段数学（[cidrToSlash24]/[ipv4ToPrefix24]/[hostRange24]）是纯 JVM 实现，testDebugUnitTest 直接验证；
 * 扫描本体全程 Dispatchers.IO、信号量限并发、可由外部协程取消、总时长 ≤ [SCAN_TOTAL_MS]。
 */
object SubnetScanner {

    /** 命中结果：TCP connect 成功的候选设备（名称未知，UI 显示 IP） */
    data class Hit(val host: String, val port: Int)

    /** 探测的控制端口（= Protocol.PORT_CONTROL，常量内联避免依赖 Android 侧类） */
    const val PORT_CONTROL = 47821
    /** 单地址 TCP connect 超时 */
    const val CONNECT_TIMEOUT_MS = 300
    /** 并发上限 */
    const val PARALLELISM = 32
    /** 扫描总时长上限 */
    const val SCAN_TOTAL_MS = 8_000L

    // ================= 网段推导（纯 JVM，可单测）=================

    /** 从网卡当前 IPv4 地址推导本机 /24 网段前缀（掩码简化为 24 位，见 DiscoveryRepository 注释）；无可用地址返回 null */
    fun localSubnet24(): List<Int>? = firstLocalIpv4()?.let { ipv4ToPrefix24(it) }

    /**
     * 首个可用 IPv4 地址（4 字节）；优先 wlan* 网卡（Wi-Fi 场景），无则取任意非回环 IPv4。
     */
    fun firstLocalIpv4(): ByteArray? {
        try {
            var fallback: ByteArray? = null
            val nis = NetworkInterface.getNetworkInterfaces()
            while (nis.hasMoreElements()) {
                val ni = nis.nextElement()
                if (!ni.isUp || ni.isLoopback || ni.isPointToPoint) continue
                val ias = ni.inetAddresses
                while (ias.hasMoreElements()) {
                    val ia = ias.nextElement()
                    if (ia is Inet4Address && !ia.isLoopbackAddress) {
                        val b = ia.address
                        if (fallback == null) fallback = b
                        if (ni.name.startsWith("wlan")) return b
                    }
                }
            }
            return fallback
        } catch (_: Exception) {
            return null
        }
    }

    /** IPv4 字节 → /24 网段前缀三字节（如 192.168.100.193 → [192,168,100]） */
    fun ipv4ToPrefix24(addr: ByteArray): List<Int> {
        require(addr.size == 4) { "IPv4 地址必须是 4 字节" }
        return listOf(addr[0].toInt() and 0xFF, addr[1].toInt() and 0xFF, addr[2].toInt() and 0xFF)
    }

    /** /24 前缀 → 该网段全部 254 个主机地址字符串（不含网络地址 .0 与广播 .255） */
    fun hostRange24(prefix: List<Int>): List<String> {
        require(prefix.size == 3) { "前缀必须为 3 字节" }
        val p = prefix.map { it and 0xFF }
        return (1..254).map { n -> "${p[0]}.${p[1]}.${p[2]}.$n" }
    }

    /**
     * CIDR → /24 网段（供单测与外部工具调用）。
     * prefix ≥ 24（/24 与更细）：返回包含该地址的 /24；
     * prefix < 24（更宽）：CIDR 网络起点本身就是 /24 对齐的，返回网络所在第一个 /24。
     * 如 "192.168.100.193/24" → "192.168.100.0/24"；"10.0.5.77/23" → "10.0.4.0/24"。
     */
    fun cidrToSlash24(cidr: String): String {
        val parts = cidr.trim().split("/")
        require(parts.size == 2) { "需要 a.b.c.d/nn 格式：$cidr" }
        val octets = parts[0].trim().split(".").map { s ->
            val v = s.toIntOrNull() ?: throw IllegalArgumentException("非法八位组: $s")
            require(v in 0..255) { "非法八位组: $s" }
            v
        }
        require(octets.size == 4) { "非法 IPv4: ${parts[0]}" }
        val prefix = parts[1].trim().toIntOrNull()
        require(prefix != null && prefix in 8..32) { "非法掩码: ${parts[1]}" }
        val base = (octets[0].toLong() shl 24) or (octets[1].toLong() shl 16) or
            (octets[2].toLong() shl 8) or octets[3].toLong()
        val blockStart: Long = when {
            prefix >= 24 -> base / 256L * 256L
            else -> base / (1L shl (32 - prefix)) * (1L shl (32 - prefix))
        }
        return "${(blockStart shr 24) and 0xFFL}.${(blockStart shr 16) and 0xFFL}." +
            "${(blockStart shr 8) and 0xFFL}.${blockStart and 0xFFL}/24"
    }

    // ================= 扫描执行 =================

    /**
     * 扫描 /24 网段：信号量限并发 [PARALLELISM]，每地址 TCP connect [CONNECT_TIMEOUT_MS]。
     * 在 [Dispatchers.IO] 上执行；外部协程取消立即停止；总时长 ≤ [SCAN_TOTAL_MS]
     * （超时不算错误，返回已命中的列表）。命中经 [onHit] 实时回调（收到即显示）。
     */
    suspend fun scan24(
        prefixOverride: List<Int>? = null,
        onHit: (Hit) -> Unit = {},
    ): List<Hit> {
        val prefix = prefixOverride ?: localSubnet24() ?: return emptyList()
        val hosts = hostRange24(prefix)
        val hits = ConcurrentHashMap.newKeySet<Hit>()
        val gate = Semaphore(PARALLELISM)
        try {
            withTimeout(SCAN_TOTAL_MS) {
                coroutineScope {
                    for (host in hosts) {
                        launch(Dispatchers.IO) {
                            gate.withPermit {
                                ensureActive()
                                if (probeHost(host, PORT_CONTROL, CONNECT_TIMEOUT_MS)) {
                                    val hit = Hit(host, PORT_CONTROL)
                                    if (hits.add(hit)) onHit(hit)
                                }
                            }
                        }
                    }
                }
            }
        } catch (_: TimeoutCancellationException) {
            // 8s 上限到点：不算错误，返回已命中的候选
        }
        return hits.sortedBy { it.host }
    }

    /** 单地址探测：TCP connect 成功即认为 47821 有监听（connect 后立即关闭，不收发数据） */
    fun probeHost(host: String, port: Int, timeoutMs: Int): Boolean {
        val sock = Socket()
        return try {
            sock.connect(InetSocketAddress(host, port), timeoutMs)
            true
        } catch (_: SocketTimeoutException) {
            false
        } catch (_: Exception) {
            false
        } finally {
            try { sock.close() } catch (_: Exception) {}
        }
    }
}
