package com.lanscreen.tv.receiver

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.Service
import android.content.Context
import android.content.Intent
import android.net.wifi.WifiManager
import android.os.Build
import android.os.IBinder
import android.provider.Settings
import android.util.Log
import com.lanscreen.tv.BuildConfig
import com.lanscreen.tv.proto.Crypto
import com.lanscreen.tv.security.KeystoreAeadStore
import com.lanscreen.tv.security.ServerPinStore
import com.lanscreen.tv.ui.PlaybackActivity
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.cancel
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import java.net.DatagramPacket
import java.net.DatagramSocket
import java.net.InetAddress
import java.net.InetSocketAddress
import java.net.SocketTimeoutException

/**
 * 副屏接收常驻监听（PC 主动发现并触发投送）：
 *
 * - UDP [CastProtocol.RECEIVER_PORT]（47825）IPv4 any 常驻监听；收 tv-probe 单播回 tv-info；
 *   收 tv-cast 校验后回 tv-cast-ack 并把 PC 参数经 EXTRA_* 拉起 [PlaybackActivity]。
 * - 以前台服务运行（Android 8+ 通知渠道；connectedDevice 类型），保证主界面/播放页期间仍在监听；
 *   FGS 启动失败时由调用方兜底为 Application 层的进程内监听（见 [CastReceiverLauncher]）。
 * - 报文解析/构造全部委托纯 JVM 的 [CastProtocol]：坏报文安全丢弃、绝不崩溃。
 *
 * 单线程模型：socket 收包循环在 IO 协程（网络线程，不阻塞主线程）；
 * - ack 回包直接在收包线程 send（UDP 无阻塞风险）；
 * - 拉起 Activity 经主线程 Handler。
 */
class CastReceiverService : Service() {

    companion object {
        private const val TAG = "CastReceiverService"

        /** 通知渠道（低重要性：不响铃不横幅，只出现在状态栏） */
        private const val CHANNEL_ID = "lsc_receiver"
        private const val NOTIFICATION_ID = 47825

        /** 是否已在本进程启动过监听（Service 或 Application 兜底路径共用） */
        @Volatile
        var listenerRunning: Boolean = false
            internal set

        /**
         * Application 层兜底监听（无 Service 上下文也能收包/回包）。
         * Service 路径成功时为 null；FGS 失败时由 Launcher 创建并持有，防止被 GC。
         * Service 后来成功启动时会被 [takeOverFromFallback] 关闭并置回 null。
         */
        @Volatile
        var fallbackListener: CastUdpListener? = null
            internal set

        /** 兜底监听所用的 CoroutineScope（随兜底监听一起 cancel，避免泄漏） */
        @Volatile
        var fallbackScope: CoroutineScope? = null
            internal set

        /**
         * tv-cast → 拉起播放页的唯一实现（Service 与 Application 兜底共用）：
         * 主线程 NEW_TASK|SINGLE_TOP，带 EXTRA_*；全部异常收敛不崩溃。
         */
        internal fun launchPlaybackFrom(appContext: Context, cast: CastProtocol.CastMessage.Cast) {
            android.os.Handler(android.os.Looper.getMainLooper()).post {
                try {
                    val i = Intent(appContext, PlaybackActivity::class.java)
                        .putExtra(PlaybackActivity.EXTRA_DEVICE_HOST, cast.host)
                        .putExtra(PlaybackActivity.EXTRA_DEVICE_PORT, cast.port)
                        .putExtra(PlaybackActivity.EXTRA_DEVICE_NAME, cast.name)
                        .putExtra(PlaybackActivity.EXTRA_DEVICE_ID, cast.id)
                        .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_SINGLE_TOP)
                    appContext.startActivity(i)
                    com.lanscreen.tv.diagnostics.AppLog.event(
                        "receiver", "tv-cast → 已拉起播放页 host=${cast.host} port=${cast.port}")
                } catch (t: Throwable) {
                    Log.e(TAG, "拉起播放页失败", t)
                    com.lanscreen.tv.diagnostics.AppLog.event(
                        "receiver", "tv-cast 拉起播放页失败: ${t.javaClass.simpleName}: ${t.message}")
                }
            }
        }

        /**
         * Service 成功启动监听后接管：关闭并清掉兜底监听（同一进程双 socket 会争抢
         * 47825 的广播包），保证只剩 Service 路径一个监听载体。
         */
        private fun takeOverFromFallback() {
            val f = fallbackListener ?: return
            try {
                f.stop()
                com.lanscreen.tv.diagnostics.AppLog.event(
                    "receiver", "Service 监听已就绪 → 关闭兜底监听")
            } catch (t: Throwable) {
                Log.w(TAG, "关闭兜底监听失败: ${t.message}")
            } finally {
                fallbackListener = null
                fallbackScope?.cancel()
                fallbackScope = null
            }
        }
    }

    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.IO)
    private var listener: CastUdpListener? = null
    private val retryHandler = android.os.Handler(android.os.Looper.getMainLooper())
    private val retryStart = Runnable {
        if (listener == null) startListening()
    }

    override fun onCreate() {
        super.onCreate()
        createChannel()
        // 初始通知为"就绪"：onStartCommand → startListening 绑定结果出来后由
        // notifyListeningState 刷新（失败时改"暂不可用"）
        startForeground(NOTIFICATION_ID, buildNotification(listening = true))
    }

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        startListening()
        // START_STICKY：被系统杀后尽量重建（重建后会重新走 onCreate/startForeground）
        return START_STICKY
    }

    override fun onBind(intent: Intent?): IBinder? = null

    // ================= 监听 =================

    private fun startListening() {
        if (listener != null) return   // 幂等：已有监听则不重复绑端口
        val l = CastUdpListener(
            appContext = applicationContext,
            scope = scope,
            onCast = { cast -> launchPlaybackFrom(applicationContext, cast) },
        )
        val ok = l.start()
        if (!ok) {
            Log.w(TAG, "UDP ${CastProtocol.RECEIVER_PORT} 绑定失败（可能被占用）→ 下次回前台由 Launcher 经 onStartCommand 重试")
            com.lanscreen.tv.diagnostics.AppLog.event(
                "receiver", "副屏接收 UDP 端口绑定失败 port=${CastProtocol.RECEIVER_PORT}")
            // 通知文案与实际状态对齐（复核 III-3）：此时没有监听，不能再显示"接收就绪"
            notifyListeningState(false)
            // 文案承诺"自动重试"：绑定失败后每 5s 重试一次（直到成功或 Service 销毁）
            retryHandler.removeCallbacks(retryStart)
            retryHandler.postDelayed(retryStart, 5000)
            return
        }
        retryHandler.removeCallbacks(retryStart)
        listener = l
        listenerRunning = true
        Log.i(TAG, "副屏接收监听已启动 port=${CastProtocol.RECEIVER_PORT}")
        com.lanscreen.tv.diagnostics.AppLog.event(
            "receiver", "副屏接收监听已启动（Service 路径）port=${CastProtocol.RECEIVER_PORT}")
        notifyListeningState(true)
        // Service 就绪后接管：关闭兜底监听（避免同进程双 socket 争抢广播包）
        takeOverFromFallback()
    }

    override fun onDestroy() {
        Log.i(TAG, "onDestroy: 停止副屏接收监听")
        retryHandler.removeCallbacks(retryStart)
        // Service 销毁不代表进程退出（TV 上 Activity 常驻）：先起兜底监听补位，再关
        // Service 监听，避免 47825 出现短暂无人监听的窗口（两者都设 SO_REUSEADDR）。
        if (fallbackListener == null) {
            com.lanscreen.tv.receiver.CastReceiverLauncher.startFallbackInternal(applicationContext)
        }
        listener?.stop()
        listener = null
        if (fallbackListener == null) {
            // 兜底启动失败（极少见）：关掉 Service 监听后再试一次
            com.lanscreen.tv.receiver.CastReceiverLauncher.startFallbackInternal(applicationContext)
            if (fallbackListener != null) {
                com.lanscreen.tv.diagnostics.AppLog.event(
                    "receiver", "Service 销毁 → 兜底监听已补位")
            }
        }
        if (fallbackListener == null) {
            listenerRunning = false   // 无任何监听载体存活
        }
        scope.cancel()
        super.onDestroy()
    }

    // ================= 通知 =================

    private fun createChannel() {
        val nm = getSystemService(Context.NOTIFICATION_SERVICE) as NotificationManager
        val ch = NotificationChannel(
            CHANNEL_ID,
            getString(com.lanscreen.tv.R.string.receiver_channel_name),
            NotificationManager.IMPORTANCE_LOW,   // 低重要性：无声音/无横幅
        )
        ch.description = getString(com.lanscreen.tv.R.string.receiver_channel_desc)
        ch.setShowBadge(false)
        nm.createNotificationChannel(ch)
    }

    private fun buildNotification(listening: Boolean): Notification {
        val b = if (Build.VERSION.SDK_INT >= 26) {
            android.app.Notification.Builder(this, CHANNEL_ID)
        } else {
            @Suppress("DEPRECATION")
            android.app.Notification.Builder(this)
        }
        // 文案与实际监听状态对齐（复核 III-3）：绑定失败时显示"暂不可用"而非"接收就绪"
        b.setSmallIcon(com.lanscreen.tv.R.drawable.ic_cast_receiver)
            .setContentTitle(getString(
                if (listening) com.lanscreen.tv.R.string.receiver_notif_title
                else com.lanscreen.tv.R.string.receiver_notif_title_unavailable))
            .setContentText(getString(
                if (listening) com.lanscreen.tv.R.string.receiver_notif_text
                else com.lanscreen.tv.R.string.receiver_notif_text_unavailable))
            .setOngoing(true)
            .setContentIntent(null)   // 点击不跳转（TV 上通知交互弱，保持静默）
        return b.build()
    }

    /** 监听状态变化后刷新常驻通知（失败→"暂不可用"，恢复→"接收就绪"） */
    private fun notifyListeningState(listening: Boolean) {
        try {
            val nm = getSystemService(Context.NOTIFICATION_SERVICE) as NotificationManager
            nm.notify(NOTIFICATION_ID, buildNotification(listening))
        } catch (t: Throwable) {
            Log.w(TAG, "刷新通知失败: ${t.message}")
        }
    }
}

/**
 * UDP 监听实现（Service 与 Application 兜底共用；唯一 socket 持有者）。
 *
 * - IPv4 any（0.0.0.0:47825），广播/单播均可收；
 * - 单接收协程阻塞式 recvfrom（缓冲 2048，恰好为单报文上限）；
 * - 回复直接在接收线程 send（UDP 非阻塞写）；
 * - stop() 关 socket → recvfrom 抛 SocketException → 循环退出；
 * - 线程内所有异常都收敛，绝不上抛导致进程崩溃。
 *
 * onCast 必须由调用方提供：合法 tv-cast 回 ok:true 后若 onCast 为 null，PC 收到成功 ACK
 * 却不会有任何后续动作（投送失效）——因此不设默认值，Service 与兜底路径都必须接线。
 */
class CastUdpListener(
    private val appContext: Context,
    private val scope: CoroutineScope,
    private val onCast: (CastProtocol.CastMessage.Cast) -> Unit,
) {

    companion object {
        private const val TAG = "CastUdpListener"
        private const val RECV_BUFFER = CastProtocol.MAX_PACKET_BYTES
        private const val RECV_TIMEOUT_MS = 1000
    }

    @Volatile private var socket: DatagramSocket? = null

    // 来源限流与 tv-cast 去重（S1/S2）
    private val rateLock = Any()
    private val lastPacketAt = HashMap<String, Long>()
    private val castDedupe = HashMap<String, Long>()

    /** 多播锁：部分电视 ROM 需要，广播才能收到（无 WifiManager 时 best-effort 跳过） */
    private var multicastLock: WifiManager.MulticastLock? = null

    /** 设备身份（启动时一次性生成；tv-info 用） */
    private val identity: Identity = try {
        val store = KeystoreAeadStore.getInstance(appContext)
        Identity(
            deviceIdHex = Crypto.toHex(ServerPinStore(store).deviceId()),
        )
    } catch (t: Throwable) {
        Log.w(TAG, "身份信息获取失败 → tv-probe 不回复（PC 要求 deviceId 为 32 位 hex）", t)
        com.lanscreen.tv.diagnostics.AppLog.event(
            "receiver", "副屏接收身份获取失败: ${t.javaClass.simpleName}: ${t.message}")
        Identity(deviceIdHex = "")
    }

    private class Identity(val deviceIdHex: String)

    /** 启动监听；端口绑定失败返回 false（不抛异常；失败时已构造的 socket 一律关闭） */
    fun start(): Boolean {
        if (socket != null) return true   // 已在监听
        var s: DatagramSocket? = null
        try {
            s = DatagramSocket(null)
            s.reuseAddress = true
            s.broadcast = true
            s.bind(InetSocketAddress(InetAddress.getByName("0.0.0.0"), CastProtocol.RECEIVER_PORT))
            // 1s 超时：让循环有机会感知 stop()（关闭 socket 也会触发，双保险）
            s.soTimeout = RECV_TIMEOUT_MS
        } catch (t: Throwable) {
            // bind/reuseAddress/broadcast/soTimeout 任一失败：关闭已构造的 socket（防泄漏）再返回
            try { s?.close() } catch (_: Throwable) {}
            Log.w(TAG, "UDP 绑定失败 port=${CastProtocol.RECEIVER_PORT}: ${t.message}")
            com.lanscreen.tv.diagnostics.AppLog.event(
                "receiver", "UDP ${CastProtocol.RECEIVER_PORT} 绑定失败: ${t.javaClass.simpleName}")
            return false
        }
        socket = s
        acquireMulticastLock()
        scope.launch {
            Log.i(TAG, "副屏接收收包循环开始 port=${CastProtocol.RECEIVER_PORT}")
            com.lanscreen.tv.diagnostics.AppLog.event(
                "receiver", "收包循环开始 port=${CastProtocol.RECEIVER_PORT} deviceId=${identity.deviceIdHex.take(8)}…")
            val buf = ByteArray(RECV_BUFFER)
            val pkt = DatagramPacket(buf, buf.size)
            while (scope.isActive) {
                try {
                    pkt.length = buf.size
                    s.receive(pkt)
                    handlePacket(buf, pkt.length, pkt.address?.hostAddress ?: "?", pkt.port)
                } catch (_: SocketTimeoutException) {
                    // 周期唤醒，检查 scope.isActive
                } catch (_: java.net.SocketException) {
                    break   // socket 已关闭 → 退出
                } catch (t: Throwable) {
                    Log.w(TAG, "收包异常（继续）: ${t.javaClass.simpleName}: ${t.message}")
                    // 防持续性异常导致无休眠空转刷日志
                    try { Thread.sleep(10) } catch (_: InterruptedException) { break }
                }
            }
            Log.i(TAG, "副屏接收收包循环退出")
        }
        return true
    }

    /** 停止监听并关闭 socket（幂等） */
    fun stop() {
        val s = socket ?: return
        socket = null
        try { s.close() } catch (_: Throwable) {}
        releaseMulticastLock()
        com.lanscreen.tv.diagnostics.AppLog.event("receiver", "副屏接收监听已停止")
    }

    // ================= 报文处理 =================

    private fun handlePacket(buf: ByteArray, len: Int, fromHost: String, fromPort: Int) {
        if (len <= 0 || len > CastProtocol.MAX_PACKET_BYTES) return
        val now = System.currentTimeMillis()
        // per-source 限流（同一来源 20ms 内只处理 1 包，避免探测/触发风暴打满接收线程）
        synchronized(rateLock) {
            val last = lastPacketAt[fromHost] ?: 0L
            if (now - last < 20L) return
            lastPacketAt[fromHost] = now
            if (lastPacketAt.size > 64) {
                val cutoff = now - 60_000L
                lastPacketAt.entries.removeAll { it.value < cutoff }
            }
        }
        // 只取实际长度（buf 是复用的）
        val data = ByteArray(len)
        System.arraycopy(buf, 0, data, 0, len)
        val text = String(data, Charsets.UTF_8)
        val msg = try {
            CastProtocol.parse(text)
        } catch (_: Throwable) { null }

        when (msg) {
            is CastProtocol.CastMessage.Probe -> {
                Log.i(TAG, "tv-probe from=$fromHost:$fromPort nonceLen=${msg.nonce.length}")
                com.lanscreen.tv.diagnostics.AppLog.event(
                    "receiver", "tv-probe from=$fromHost:$fromPort")
                // Windows 端 parseLanScreenTvInfo 要求 deviceId 为 32 位 hex：身份获取失败时
                // 回复会被 PC 直接丢弃且无反馈 —— 不如不发，TV 不进发现列表（明确留日志）。
                if (identity.deviceIdHex.isEmpty()) {
                    Log.w(TAG, "deviceId 缺失（身份获取失败）→ 不回复 tv-probe")
                    com.lanscreen.tv.diagnostics.AppLog.event(
                        "receiver", "tv-probe 收到但 deviceId 缺失 → 不回复")
                    return
                }
                val reply = CastProtocol.buildInfo(
                    nonce = msg.nonce,
                    deviceName = deviceName(),
                    model = Build.MODEL ?: "",
                    deviceIdHex = identity.deviceIdHex,
                    appVersion = BuildConfig.VERSION_NAME,
                )
                sendReply(reply, fromHost, fromPort)
            }
            is CastProtocol.CastMessage.Cast -> {
                // S1：tv-cast 的 host 必须与 UDP 来源地址一致，防止任意局域网设备诱导
                // TV 主动连接任意内网 IP:端口。
                if (msg.host != fromHost) {
                    Log.w(TAG, "tv-cast 拒绝：host=${msg.host} 与来源 $fromHost 不一致")
                    com.lanscreen.tv.diagnostics.AppLog.event(
                        "receiver", "tv-cast 拒绝：host 与来源地址不一致 from=$fromHost")
                    sendReply(CastProtocol.buildCastAck(msg.nonce, ok = false,
                        error = "host 与来源地址不一致"), fromHost, fromPort)
                    return
                }
                // S2/H14：同一 nonce 3s 内重复到达（PC 250ms 补发）只重发 ACK，不重建会话
                val dedupeKey = fromHost + "|" + msg.nonce
                val duplicate = synchronized(rateLock) {
                    val prev = castDedupe[dedupeKey] ?: 0L
                    val dup = now - prev < 3000L
                    castDedupe[dedupeKey] = now
                    if (castDedupe.size > 64) {
                        val cutoff = now - 10_000L
                        castDedupe.entries.removeAll { it.value < cutoff }
                    }
                    dup
                }
                Log.i(TAG, "tv-cast from=$fromHost:$fromPort host=${msg.host}:${msg.port} " +
                    "id=${msg.id.take(8)}… name=${msg.name.take(24)} duplicate=$duplicate")
                com.lanscreen.tv.diagnostics.AppLog.event(
                    "receiver", "tv-cast from=$fromHost:$fromPort host=${msg.host}:${msg.port}" +
                        if (duplicate) " duplicate=1" else "")
                // 字段合法性已由 CastProtocol.parse 完成（host/port/长度上限/hex id）；
                // id 缺失时 PC 端会话仍可用（PlaybackActivity 会按 host 重新配对），不拦截。
                val ack = CastProtocol.buildCastAck(msg.nonce, ok = true)
                sendReply(ack, fromHost, fromPort)
                if (ack != null && !duplicate) {
                    // onCast 是必传参数（无默认 null）：Service 与兜底路径都会接线，
                    // 保证 ok:true ACK 之后一定拉起播放页，PC 不会误以为投送成功而无后续。
                    onCast(msg)
                }
            }
            null -> {
                // 信封可读但字段非法 → 立即回 ok:false + error（PC 端能拿到失败原因）；
                // 信封本身不合法（无法安全回包）→ 静默丢弃。
                val (nonce, why) = CastProtocol.parseCastForAckError(text) ?: return
                Log.w(TAG, "tv-cast 字段非法 from=$fromHost:$fromPort: $why")
                com.lanscreen.tv.diagnostics.AppLog.event(
                    "receiver", "tv-cast 字段非法 from=$fromHost:$fromPort: $why")
                sendReply(CastProtocol.buildCastAck(nonce, ok = false, error = why),
                    fromHost, fromPort)
            }
        }
    }

    /** 发送单播回复；reply 为 null（构造失败）时静默跳过 */
    private fun sendReply(reply: String?, host: String, port: Int) {
        if (reply == null) return
        val s = socket ?: return
        try {
            val data = reply.toByteArray(Charsets.UTF_8)
            val addr = InetAddress.getByName(host)
            s.send(DatagramPacket(data, data.size, addr, port))
        } catch (t: Throwable) {
            Log.w(TAG, "回复发送失败 → $host:$port: ${t.message}")
            com.lanscreen.tv.diagnostics.AppLog.event(
                "receiver", "回复发送失败 → $host:$port: ${t.javaClass.simpleName}")
        }
    }

    /**
     * 设备名：Settings.Global.DEVICE_NAME（Android 11+ 可读，部分 TV ROM 返回 null/空）
     * → 回退 Build.MODEL。绝不返回空串（PC 端列表显示需要）。
     */
    private fun deviceName(): String {
        val global = try {
            Settings.Global.getString(appContext.contentResolver, Settings.Global.DEVICE_NAME)
        } catch (_: Throwable) { null }
        val name = global?.trim().takeUnless { it.isNullOrEmpty() } ?: Build.MODEL ?: "Android TV"
        return name.take(CastProtocol.MAX_NAME_LEN)
    }

    private fun acquireMulticastLock() {
        try {
            val wm = appContext.getSystemService(Context.WIFI_SERVICE) as? WifiManager ?: return
            multicastLock = wm.createMulticastLock("lsc-receiver").apply {
                setReferenceCounted(false)
                acquire()
            }
        } catch (t: Throwable) {
            Log.w(TAG, "多播锁获取失败（广播接收可能受限）: ${t.message}")
        }
    }

    private fun releaseMulticastLock() {
        try {
            multicastLock?.let { if (it.isHeld) it.release() }
        } catch (_: Throwable) {}
        multicastLock = null
    }
}

/**
 * 启动器：封装"前台服务优先、Application 兜底"两段式启动逻辑。
 * MainActivity.onCreate / PlaybackActivity.onCreate 调用 [ensureStarted]（幂等）。
 */
object CastReceiverLauncher {

    private const val TAG = "CastReceiverLauncher"

    /**
     * 幂等启动副屏接收监听：
     * ① Service 监听已在跑 → 直接返回；
     * ② 兜底监听在跑：**每次调用仍重试一次 FGS**（后台启动限制只在无前台窗口时抛出；
     *    回到前台后重试可把监听升级回带通知的正式前台服务，成功后 Service 会接管并
     *    关闭兜底监听）；
     * ③ 无任何监听 → 尝试 FGS，失败 → Application 进程内兜底监听（onCast 与 Service
     *    同一实现：合法 tv-cast 一样回 ok:true 并拉起播放页）。
     * 全程捕获异常，绝不因启动失败导致调用方（Activity onCreate）崩溃。
     */
    fun ensureStarted(context: Context) {
        val app = context.applicationContext
        // ① Service 路径已在监听：无需任何动作
        if (CastReceiverService.listenerRunning && CastReceiverService.fallbackListener == null) return
        // ②/③：无 Service 监听 → 都先试 FGS（兜底存活时同样重试，成功即升级回前台服务）
        try {
            val i = Intent(app, CastReceiverService::class.java)
            if (Build.VERSION.SDK_INT >= 26) {
                app.startForegroundService(i)
            } else {
                app.startService(i)
            }
            Log.i(TAG, "副屏接收前台服务启动请求已发出")
            com.lanscreen.tv.diagnostics.AppLog.event(
                "receiver", if (CastReceiverService.fallbackListener != null)
                    "FGS 重试请求已发出（当前为兜底监听）" else "FGS 启动请求已发出")
            // FGS 请求已被系统接受；服务起来后 startListening 会接管/清理兜底。
            // 但请求成功 ≠ 服务一定跑起来（onDestroy 后 START_STICKY 重建也走 onStartCommand），
            // 兜底监听先保留，等 Service startListening 成功后再由 takeOverFromFallback 关闭。
            return
        } catch (t: Throwable) {
            // ForegroundServiceStartNotAllowedException（Android 12+）、
            // IllegalStateException（8.0-11 后台限制）、SecurityException 等统一走兜底
            Log.w(TAG, "前台服务启动失败 → Application 进程内兜底监听: " +
                "${t.javaClass.name}: ${t.message}")
            com.lanscreen.tv.diagnostics.AppLog.event(
                "receiver", "FGS 启动失败 → 兜底监听 (${t.javaClass.simpleName})")
        }
        startFallbackInternal(app)
        // 复核修复：Service 存活但 UDP 绑定失败（如端口曾被占、现已释放）时，上面的
        // startForegroundService 会再次走 onStartCommand → startListening()，端口释放后
        // 即自动恢复监听。本方法在 onCreate 与 onResume 都被调用（复核 III-3），
        // 用户停留在同一 Activity 时也能重试。
    }

    /** Application 进程内兜底监听（无前台服务；协程跑在自建 IO scope；onCast 与 Service 共用） */
    internal fun startFallbackInternal(app: Context) {
        if (CastReceiverService.fallbackListener != null) return
        synchronized(CastReceiverLauncher) {
            if (CastReceiverService.fallbackListener != null) return
            // 兜底监听与 Service 使用同一 onCast 实现：ok:true ACK 后一定拉起播放页，
            // 否则 PC 收到成功 ACK 却无后续（投送失效）。
            val scope = CoroutineScope(SupervisorJob() + Dispatchers.IO)
            val l = CastUdpListener(
                appContext = app.applicationContext,
                scope = scope,
                onCast = { cast ->
                    CastReceiverService.launchPlaybackFrom(app.applicationContext, cast)
                },
            )
            val ok = try { l.start() } catch (t: Throwable) {
                Log.w(TAG, "兜底监听启动异常", t)
                false
            }
            if (ok) {
                CastReceiverService.fallbackListener = l
                CastReceiverService.fallbackScope = scope
                CastReceiverService.listenerRunning = true
                Log.i(TAG, "兜底监听已启动 port=${CastProtocol.RECEIVER_PORT}")
                com.lanscreen.tv.diagnostics.AppLog.event(
                    "receiver", "兜底监听已启动 port=${CastProtocol.RECEIVER_PORT}")
            } else {
                scope.cancel()
                Log.w(TAG, "兜底监听启动失败（端口被占）")
                com.lanscreen.tv.diagnostics.AppLog.event("receiver", "兜底监听启动失败（端口被占）")
            }
        }
    }

    /**
     * Android 13+ 通知运行时权限（POST_NOTIFICATIONS）按需申请：
     * 返回 true = 已授权或无需申请；false = 已弹出系统对话框（用户操作后无需本组件跟进 ——
     * FGS 与监听不依赖该权限，未授权只是常驻通知不显示）。
     * 调用方须处于前台 Activity（onCreate），否则系统直接拒绝弹窗（记日志）。
     */
    fun requestNotificationPermissionIfNeeded(activity: android.app.Activity): Boolean {
        if (Build.VERSION.SDK_INT < 33) return true
        if (activity.checkSelfPermission(android.Manifest.permission.POST_NOTIFICATIONS) ==
            android.content.pm.PackageManager.PERMISSION_GRANTED) return true
        return try {
            activity.requestPermissions(
                arrayOf(android.Manifest.permission.POST_NOTIFICATIONS),
                REQUEST_NOTIFICATIONS_CODE,
            )
            com.lanscreen.tv.diagnostics.AppLog.event(
                "receiver", "POST_NOTIFICATIONS 运行时权限已请求（Android 13+）")
            false
        } catch (t: Throwable) {
            Log.w(TAG, "请求通知权限失败（不影响投送功能）: ${t.message}")
            com.lanscreen.tv.diagnostics.AppLog.event(
                "receiver", "POST_NOTIFICATIONS 请求失败: ${t.javaClass.simpleName}")
            true   // 失败视为"处理完毕"，不阻塞主流程
        }
    }

    private const val REQUEST_NOTIFICATIONS_CODE = 47825
}
