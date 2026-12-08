package com.lanscreen.tv.discovery

import android.content.Context
import android.net.nsd.NsdManager
import android.net.nsd.NsdServiceInfo
import android.net.wifi.WifiManager
import com.lanscreen.tv.proto.Crypto
import com.lanscreen.tv.proto.DeviceInfo
import com.lanscreen.tv.proto.DiscoveryCodec
import com.lanscreen.tv.proto.Protocol
import com.lanscreen.tv.security.ServerPinStore
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.cancel
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import java.net.DatagramPacket
import java.net.DatagramSocket
import java.net.Inet4Address
import java.net.InetAddress
import java.net.InetSocketAddress
import java.net.NetworkInterface
import java.net.SocketTimeoutException
import java.util.concurrent.ConcurrentHashMap

/**
 * 发现仓库（A02）：
 * 1. NsdManager 浏览 _lanscreen._tcp（mDNS）
 * 2. UDP 47820 广播/组播 PROBE
 * 3. 兜底 /24 单播扫描（仅本机网卡子网）
 * 4. 手动 IP 探测
 * 按 server_id 去重 + TTL 淘汰；consent=1 显示"需确认"徽标，绝不自动连接。
 */
class DiscoveryRepository(
    private val context: Context,
    private val pinStore: ServerPinStore? = null,
) {

    companion object {
        private const val SERVICE_TYPE = "_lanscreen._tcp."
        private const val TTL_MS = 15_000L          // 列表条目存活
        private val PROBE_RETRIES_MS = longArrayOf(0, 200, 500, 1000)
        private const val SCAN_TIMEOUT_MS = 30      // /24 扫描单批收包窗口
        private const val SCAN_PARALLEL = 32        // 每批并发地址数
        private const val SCAN_TOTAL_MS = 10_000L   // 扫描会话最长 10s
    }

    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.IO)
    private val devices = ConcurrentHashMap<String, DeviceInfo>()
    private val _devices = MutableStateFlow<List<DeviceInfo>>(emptyList())
    private val _scanning = MutableStateFlow(false)
    private val _lastError = MutableStateFlow<String?>(null)

    val devicesFlow: StateFlow<List<DeviceInfo>> get() = _devices
    val scanningFlow: StateFlow<Boolean> get() = _scanning
    val lastError: StateFlow<String?> get() = _lastError

    @Volatile private var running = false
    private var probeSocket: DatagramSocket? = null
    private var multicastLock: WifiManager.MulticastLock? = null
    private var nsdDiscovery: NsdManager.DiscoveryListener? = null
    private var scanJob: Job? = null
    private var ttlJob: Job? = null

    /** 刷新列表（TTL 淘汰后发布）；manual- 前缀（手动添加的持久条目）不受 TTL 淘汰 */
    private fun publish() {
        val now = System.currentTimeMillis()
        devices.entries.removeIf { !it.key.startsWith("manual-") && now - it.value.lastSeenMs >= TTL_MS }
        val list = devices.values
            .sortedWith(compareByDescending<DeviceInfo> { it.trusted }.thenBy { it.name })
        _devices.value = list
    }

    /** 依据已固定指纹/ID 标记“已配对”，让列表徽标真实可见。 */
    private fun trustedOf(serverIdHex: String, fp: ByteArray?): Boolean {
        val store = pinStore ?: return false
        val pinnedId = store.pinnedPcId() ?: return false
        if (!pinnedId.equals(serverIdHex, ignoreCase = true)) return false
        val pinnedFp = store.pinnedPcFingerprint() ?: return false
        return fp != null && Crypto.constTimeEquals(pinnedFp, fp)
    }

    /** 添加/更新一台设备 */
    private fun upsert(info: DeviceInfo) {
        devices[info.id] = info
        publish()
    }

    // ================= 扫描入口 =================

    fun startScan() {
        if (running) return
        running = true
        _scanning.value = true
        // 单 socket 同时发包/收包：ANNOUNCE 回填 requestId 并单播回 PROBE 的源端口
        val socket = DatagramSocket(null).apply {
            reuseAddress = true
            broadcast = true
            bind(InetSocketAddress(0))
        }
        probeSocket = socket
        val wifi = context.applicationContext.getSystemService(Context.WIFI_SERVICE) as? WifiManager
        multicastLock = wifi?.createMulticastLock("lanscreen-disc")?.apply {
            setReferenceCounted(false)
            acquire()
        }
        scanJob = scope.launch { runUdpDiscovery(socket) }
        scope.launch { runNsdDiscovery() }
        // 周期性 TTL 清理：没有新包时列表也必须淘汰已下线设备
        ttlJob = scope.launch {
            while (isActive && running) {
                delay(2_000)
                publish()
            }
        }
    }

    fun stopScan() {
        running = false
        _scanning.value = false
        scanJob?.cancel(); scanJob = null
        ttlJob?.cancel(); ttlJob = null
        try { probeSocket?.close() } catch (_: Exception) {}
        probeSocket = null
        multicastLock?.let { if (it.isHeld) it.release() }
        multicastLock = null
        nsdDiscovery?.let {
            try { (context.getSystemService(Context.NSD_SERVICE) as NsdManager).stopServiceDiscovery(it) } catch (_: Exception) {}
        }
        nsdDiscovery = null
    }

    /** 页面销毁：停止扫描并释放整个协程作用域（避免每次重建泄漏协程）。 */
    fun close() {
        stopScan()
        scope.cancel()
    }

    fun clearList() {
        devices.clear()
        publish()
    }

    /** 直播流外置候选入口（issue #1 问题 2）：网段扫描命中、手动 IP 探测的未配对候选直接进列表 */
    fun addCandidate(host: String, controlPort: Int, name: String? = null) {
        upsert(
            DeviceInfo(
                id = "manual-$host",
                name = name ?: host,   // 名称未知时直接显示 IP
                host = host,
                controlPort = controlPort,
                needConsent = true,    // 未经发现协议确认身份 → 一律走配对确认
                viaNsd = false,
                lastSeenMs = System.currentTimeMillis(),
            )
        )
    }

    // ================= mDNS（NsdManager）=================

    private fun runNsdDiscovery() {
        val nsd = context.getSystemService(Context.NSD_SERVICE) as NsdManager
        val listener = object : NsdManager.DiscoveryListener {
            override fun onDiscoveryStarted(regType: String) {}
            override fun onStartDiscoveryFailed(serviceType: String, errorCode: Int) {
                _lastError.value = "mDNS 启动失败: $errorCode"
            }
            override fun onServiceFound(serviceInfo: NsdServiceInfo) {
                nsd.resolveService(serviceInfo, object : NsdManager.ResolveListener {
                    override fun onResolveFailed(info: NsdServiceInfo, errorCode: Int) {}
                    override fun onServiceResolved(info: NsdServiceInfo) {
                        handleNsdResolved(info)
                    }
                })
            }
            override fun onServiceLost(serviceInfo: NsdServiceInfo) {
                // 不主动删除：TTL 到期自然淘汰
            }
            override fun onDiscoveryStopped(serviceType: String) {}
            override fun onStopDiscoveryFailed(serviceType: String, errorCode: Int) {}
        }
        nsdDiscovery = listener
        try {
            nsd.discoverServices(SERVICE_TYPE, NsdManager.PROTOCOL_DNS_SD, listener)
        } catch (e: Exception) {
            _lastError.value = "mDNS 异常: ${e.message}"
        }
    }

    private fun handleNsdResolved(info: NsdServiceInfo) {
        try {
            val attrs = info.attributes
            fun attr(key: String): String? = attrs[key]?.let { String(it, Charsets.UTF_8) }
            val id = attr("id") ?: return
            val alias = attr("alias") ?: info.serviceName
            val fpHex = attr("fp") ?: return
            val port = attr("port")?.toIntOrNull() ?: Protocol.PORT_CONTROL
            val consent = attr("consent") == "1"
            val host = info.host?.hostAddress ?: return
            val fp = Crypto.fromHex(fpHex)
            upsert(
                DeviceInfo(
                    id = id, name = alias, host = host, controlPort = port,
                    pcFingerprint = fp,
                    trusted = trustedOf(id, fp),
                    needConsent = consent, viaNsd = true,
                    lastSeenMs = System.currentTimeMillis(),
                )
            )
        } catch (e: Exception) {
            // 单条解析失败不影响其它记录
        }
    }

    // ================= UDP 47820 PROBE =================

    private suspend fun runUdpDiscovery(socket: DatagramSocket) {
        try {
            val probe = DiscoveryCodec.encodeProbe(((System.nanoTime() and 0x7FFFFFFFL).toInt()))
            // 目标：受限广播 + 各网卡定向广播 + 组播 224.0.0.167
            val targets = buildProbeTargets()

            var round = 0
            val stopAt = System.currentTimeMillis() + SCAN_TOTAL_MS
            val buf = ByteArray(2048)
            val recv = DatagramPacket(buf, buf.size)

            while (running && System.currentTimeMillis() < stopAt) {
                // 第 0 轮立即发（0/200/500/1000ms 节奏）
                for (t in targets) {
                    try {
                        socket.send(DatagramPacket(probe, probe.size, t, Protocol.PORT_DISCOVERY))
                    } catch (e: Exception) {
                        _lastError.value = "PROBE 发送失败: ${e.message}"
                    }
                }
                // 在等待窗口内用同一 socket 收 ANNOUNCE（应答回到 PROBE 源端口）
                val waitMs = when (round) {
                    0 -> 200L
                    else -> (PROBE_RETRIES_MS[round.coerceAtMost(PROBE_RETRIES_MS.size - 1)] -
                            PROBE_RETRIES_MS[(round - 1).coerceAtMost(PROBE_RETRIES_MS.size - 1)]).coerceIn(20, 1500)
                }
                socket.soTimeout = waitMs.toInt()
                try {
                    while (running) {
                        try {
                            socket.receive(recv)
                            handleAnnounce(recv)
                        } catch (e: SocketTimeoutException) {
                            break
                        }
                    }
                } catch (e: Exception) {
                    if (!running) break
                }
                round++
                if (round >= PROBE_RETRIES_MS.size) {
                    // 广播无应答：兜底 /24 单播扫描（一次性，复用同一 socket）
                    runSubnetScan(socket)
                    break
                }
            }
        } catch (e: Exception) {
            _lastError.value = "UDP 发现异常: ${e.message}"
        }
    }

    private fun buildProbeTargets(): List<InetAddress> {
        val list = mutableListOf<InetAddress>()
        try {
            list.add(InetAddress.getByName("255.255.255.255"))
        } catch (_: Exception) {}
        try {
            val nis = NetworkInterface.getNetworkInterfaces()
            while (nis.hasMoreElements()) {
                val ni = nis.nextElement()
                if (!ni.isUp || ni.isLoopback || ni.isPointToPoint) continue
                for (ia in ni.inetAddresses) {
                    if (ia is Inet4Address) {
                        val b = ia.address
                        // /24 定向广播（简化；局域网副屏场景子网一般为 /24）
                        val dirBytes = byteArrayOf(b[0], b[1], b[2], 0xFF.toByte())
                        try {
                            list.add(InetAddress.getByAddress(dirBytes))
                        } catch (_: Exception) {}
                    }
                }
                // 组播地址
                try {
                    list.add(InetAddress.getByName("224.0.0.167"))
                } catch (_: Exception) {}
            }
        } catch (_: Exception) {}
        return list.distinctBy { it.hostAddress }
    }

    private fun handleAnnounce(p: DatagramPacket) {
        try {
            val pkt = DiscoveryCodec.parse(p.data, p.length)
            if (pkt.type != Protocol.DISC_TYPE_ANNOUNCE) return
            val serverId = pkt.serverId ?: return
            val host = p.address.hostAddress ?: return
            val alias = pkt.alias ?: "PC"
            val idHex = Crypto.toHex(serverId)
            val fp = pkt.fingerprint
            upsert(
                DeviceInfo(
                    id = idHex,
                    name = alias,
                    host = host,
                    controlPort = pkt.controlPort,
                    pcFingerprint = fp,
                    trusted = trustedOf(idHex, fp),
                    needConsent = pkt.needConsent,
                    viaNsd = false,
                    lastSeenMs = System.currentTimeMillis(),
                )
            )
        } catch (e: Exception) {
            // 畸形包忽略
        }
    }

    // ================= /24 兜底单播扫描 =================

    private suspend fun runSubnetScan(send: DatagramSocket) {
        val localSubnet = localSubnetPrefix() ?: return
        val probe = DiscoveryCodec.encodeProbe(((System.nanoTime() and 0x7FFFFFFFL).toInt()))
        val buf = ByteArray(2048)
        val deadline = System.currentTimeMillis() + SCAN_TOTAL_MS
        // 32 地址/批：把 1..254 分成 8 批，每批同时发出、30ms 窗口收
        for (batchStart in 1..254 step SCAN_PARALLEL) {
            if (!running || System.currentTimeMillis() > deadline) break
            val endpoints = (batchStart until minOf(batchStart + SCAN_PARALLEL, 255)).map { n ->
                InetAddress.getByAddress(byteArrayOf(localSubnet[0], localSubnet[1], localSubnet[2], n.toByte()))
            }
            // 批量发送
            for (ep in endpoints) {
                try {
                    send.send(DatagramPacket(probe, probe.size, ep, Protocol.PORT_DISCOVERY))
                } catch (_: Exception) {}
            }
            // 短窗口收包
            val recv = DatagramPacket(buf, buf.size)
            val until = System.currentTimeMillis() + SCAN_TIMEOUT_MS
            send.soTimeout = 5
            while (System.currentTimeMillis() < until) {
                try {
                    send.receive(recv)
                    handleAnnounce(recv)
                } catch (e: SocketTimeoutException) {
                    continue
                } catch (e: Exception) {
                    break
                }
            }
        }
    }

    private fun localSubnetPrefix(): ByteArray? {
        return try {
            val nis = NetworkInterface.getNetworkInterfaces()
            while (nis.hasMoreElements()) {
                val ni = nis.nextElement()
                if (!ni.isUp || ni.isLoopback || ni.isPointToPoint) continue
                for (ia in ni.inetAddresses) {
                    if (ia is Inet4Address && !ia.isLoopbackAddress) {
                        val b = ia.address
                        return byteArrayOf(b[0], b[1], b[2], 0)
                    }
                }
            }
            null
        } catch (e: Exception) {
            null
        }
    }

    // ================= 手动 IP =================

    /**
     * 手动指定 IP：先 UDP PROBE 单播，2s 无应答再 TCP 探测控制端口。
     * 成功则插入列表（fingerprint 未知 → needConsent=true 让用户确认）。
     */
    suspend fun probeManualIp(host: String, controlPort: Int = Protocol.PORT_CONTROL): DeviceInfo? {
        // 1) UDP PROBE 单播
        try {
            val addr = InetAddress.getByName(host)
            val probe = DiscoveryCodec.encodeProbe(((System.nanoTime() and 0x7FFFFFFFL).toInt()))
            DatagramSocket(null).use { s ->
                s.reuseAddress = true
                s.bind(InetSocketAddress(0))
                s.send(DatagramPacket(probe, probe.size, addr, Protocol.PORT_DISCOVERY))
                s.soTimeout = 2000
                val buf = ByteArray(2048)
                val recv = DatagramPacket(buf, buf.size)
                try {
                    s.receive(recv)
                    handleAnnounce(recv)
                    return devices.values.firstOrNull { it.host == host }
                } catch (e: SocketTimeoutException) {
                    // fallthrough TCP
                }
            }
        } catch (e: Exception) {
            // fallthrough TCP
        }
        // 2) TCP 探测控制端口
        return try {
            val sock = java.net.Socket()
            sock.connect(InetSocketAddress(host, controlPort), 3000)
            sock.close()
            val info = DeviceInfo(
                id = "manual-$host",
                name = "手动设备 $host",
                host = host,
                controlPort = controlPort,
                needConsent = true,
                viaNsd = false,
                lastSeenMs = System.currentTimeMillis(),
            )
            upsert(info)
            info
        } catch (e: Exception) {
            _lastError.value = "手动连接失败: ${e.message}"
            null
        }
    }
}
