package com.lanscreen.tv.ui

import android.content.Intent
import android.app.AlertDialog
import android.os.Bundle
import android.text.InputType
import android.view.LayoutInflater
import android.view.View
import android.view.ViewGroup
import android.widget.EditText
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.TextView
import android.widget.Toast
import androidx.activity.result.contract.ActivityResultContracts
import androidx.appcompat.app.AppCompatActivity
import androidx.core.content.ContextCompat
import androidx.lifecycle.lifecycleScope
import androidx.recyclerview.widget.DiffUtil
import androidx.recyclerview.widget.LinearLayoutManager
import androidx.recyclerview.widget.ListAdapter
import androidx.recyclerview.widget.RecyclerView
import com.lanscreen.tv.R
import com.lanscreen.tv.discovery.DiscoveryRepository
import com.lanscreen.tv.proto.DeviceInfo
import com.lanscreen.tv.proto.Crypto
import com.lanscreen.tv.proto.Protocol
import com.lanscreen.tv.security.KeystoreAeadStore
import com.lanscreen.tv.security.ServerPinStore
import com.lanscreen.tv.settings.QualityActivity
import com.lanscreen.tv.settings.SettingsActivity
import com.lanscreen.tv.settings.SettingsStore
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch

/**
 * P-A1 设备列表（§7.1）：
 * 形态由 FormResolver 判定（§5.1），按变体 page_devices_{compact,rail,tv} setContentView；
 * ListView → RecyclerView + ListAdapter + DiffUtil（G4）；底部 Tab 仅 Compact（§7.3）。
 * TV 焦点顺序（§7.1）：C04 设备 → C08 扫描 → C06 首项 → … → C04 设置。
 */
class MainActivity : AppCompatActivity(),
    com.lanscreen.tv.ui.DangerConfirmDialog.Listener,
    com.lanscreen.tv.ui.ExitDialog.Listener,
    com.lanscreen.tv.update.UpdateDialog.Listener,
    com.lanscreen.tv.update.UpdateFlow.Host {

    private lateinit var discovery: DiscoveryRepository
    private lateinit var pinStore: ServerPinStore
    private lateinit var settings: SettingsStore
    /**
     * 必须晚初始化：DeviceAdapter 内部要按形态解析 item 布局（依赖 Context.resources）。
     * Activity 的字段初始化发生在 attachBaseContext 之前 —— 此时 base Context 为 null，
     * getResources() 必然抛 NullPointerException（"Unable to instantiate activity" 启动崩溃）。
     * 因此只能在 onCreate() 里（此时 Activity 已 attach）构造，这里用 lateinit 占位。
     */
    private lateinit var adapter: DeviceAdapter
    private var autoOpened = false
    private var pendingDevice: DeviceInfo? = null

    private var deviceList: RecyclerView? = null
    private var statusText: TextView? = null
    private var btnScan: View? = null
    private var emptyState: View? = null
    private var scanningRow: View? = null
    private var btnStopScan: View? = null
    private var scanProgressPill: PillView? = null
    private var subnetJob: kotlinx.coroutines.Job? = null
    /** v3：首批设备入场动画只播一次 */
    private var listAnimated = false

    /** 首次配对：先走 PairingActivity，成功后进入播放页 */
    private val pairLauncher = registerForActivityResult(ActivityResultContracts.StartActivityForResult()) { result ->
        val dev = pendingDevice
        pendingDevice = null
        if (result.resultCode == RESULT_OK && dev != null) {
            openPlayback(dev)
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        // Daylight v3：TV 强制浅色由 LanApp（Application）统一处理（G14 收敛 1 处）
        setContentView(FormResolver.layoutId(this, "page_devices"))

        // v3 操作逻辑：返回键先弹退出确认，不再一按就退出整个应用。
        // 确认后 finishAffinity()；副屏接收前台服务不受影响，电脑仍可投送。
        onBackPressedDispatcher.addCallback(this, object : androidx.activity.OnBackPressedCallback(true) {
            override fun handleOnBackPressed() {
                if (supportFragmentManager.findFragmentByTag("exit_confirm") != null) return
                ExitDialog.newInstance(
                    getString(R.string.exit_title),
                    getString(R.string.exit_body),
                ).show(supportFragmentManager, "exit_confirm")
            }
        })

        // 副屏接收常驻监听（PC 主动投送）：幂等；FGS 失败自动 Application 兜底，不崩溃
        com.lanscreen.tv.receiver.CastReceiverLauncher.ensureStarted(applicationContext)
        // Android 13+ 通知运行时权限：首次进入按需申请（未授权只影响常驻通知显示，
        // 不影响 FGS 监听与投送；用户拒绝后下次启动会因"已拒绝"系统不再弹，不骚扰）
        com.lanscreen.tv.receiver.CastReceiverLauncher
            .requestNotificationPermissionIfNeeded(this)

        // 晚初始化（见字段注释）：此处 Activity 已 attach，Context.getResources() 可用
        adapter = DeviceAdapter()

        val store = KeystoreAeadStore.getInstance(applicationContext)
        pinStore = ServerPinStore(store)
        settings = SettingsStore(this)
        discovery = DiscoveryRepository(applicationContext, pinStore)

        // 调试直达（仅 debug 构建）：模拟器 NAT 下发现层只能拿到 10.0.2.2（会撞上宿主机其它
        // 监听 47821 的进程），用该入口指定宿主机 LAN IP 直达配对页，验证真实握手链路。
        // adb shell am start -n com.lanscreen.tv/.ui.MainActivity --es debug_host 192.168.100.104
        // release 包 debuggable=false，此入口不生效。
        val debuggable = (applicationInfo.flags and android.content.pm.ApplicationInfo.FLAG_DEBUGGABLE) != 0
        if (debuggable) {
            val dbgHost = intent.getStringExtra("debug_host")
            if (!dbgHost.isNullOrBlank()) {
                val dev = DeviceInfo(
                    id = "manual-$dbgHost",
                    name = intent.getStringExtra("debug_name") ?: "手动设备 $dbgHost",
                    host = dbgHost,
                    controlPort = intent.getIntExtra("debug_port", Protocol.PORT_CONTROL),
                    needConsent = true,
                    viaNsd = false,
                    lastSeenMs = System.currentTimeMillis(),
                )
                openDevice(dev)
                return
            }
        }

        deviceList = findViewById(R.id.device_list)
        statusText = findViewById(R.id.status_text)
        btnScan = findViewById(R.id.btn_scan)
        emptyState = findViewById(R.id.empty_state)
        scanningRow = findViewById(R.id.scanning_row)
        btnStopScan = findViewById(R.id.btn_stop_scan)
        scanProgressPill = findViewById(R.id.scan_progress_pill)

        // v3：扫描指示环旋转（可见时转、不可见自动暂停）
        findViewById<View?>(R.id.scanning_loader)?.let { Motion.spin(it) }
        // v3：副屏接收状态提示（设备页头部常驻）
        updateReceiverChip()

        val form = FormResolver.resolve(this)
        deviceList?.apply {
            layoutManager = LinearLayoutManager(this@MainActivity)
            adapter = this@MainActivity.adapter
            // Expanded 双列判定：内容宽 ≥720dp（§5.4）；Medium/TV/Compact 恒 1 列
            if (form == Form.EXPANDED) {
                val rail = resources.getDimensionPixelSize(R.dimen.rail_width)
                val margins = resources.getDimensionPixelSize(R.dimen.page_margin_h) * 2
                val contentW = resources.configuration.screenWidthDp * resources.displayMetrics.density.toInt() - rail - margins
                if (contentW >= resources.displayMetrics.density * 720) {
                    layoutManager = androidx.recyclerview.widget.GridLayoutManager(this@MainActivity, 2)
                }
            }
        }

        btnScan?.setOnClickListener { toggleScan() }
        btnStopScan?.setOnClickListener { discovery.stopScan() }
        // issue #1 问题 2：双通道扫描入口（mDNS/UDP + 网段 TCP 兜底）与手动添加
        findViewById<View?>(R.id.btn_rescan_full)?.setOnClickListener { rescanWithSubnet() }
        findViewById<View?>(R.id.btn_add_manual)?.setOnClickListener { showAddManualDialog() }
        // 清除配对（放在设备页，不必进设置）：清掉本机保存的 PC 凭据与"上次设备"，
        // 下次连接必须重新走"人工确认 + 6 位码比对"。
        findViewById<View?>(R.id.btn_clear_pairing)?.setOnClickListener {
            DangerConfirmDialog.newInstance(
                tag = "clear_pairing",
                title = getString(R.string.danger_clear_title),
                body = getString(R.string.danger_clear_body),
                confirm = getString(R.string.danger_clear_confirm),
            ).show(supportFragmentManager, "danger_clear_pairing")
        }

        // TV 焦点表现（§1.3）：设备行此前已挂 TvFocus，但 4 个按钮从未挂载，
        // 导致 D-pad 移到按钮上没有任何焦点环（审计缺口 2，tv_ui_dump 中 focused=true 为 0）。
        listOf(R.id.btn_scan, R.id.btn_stop_scan, R.id.btn_rescan_full, R.id.btn_add_manual,
            R.id.btn_clear_pairing)
            .forEach { id -> findViewById<View?>(id)?.let { TvFocus.apply(it) } }
        // TV 初始焦点：没有它 D-pad 首次按键不生效，用户看不出当前焦点在哪。
        btnScan?.requestFocus()

        restoreManualEntries()

        // 导航（§7.3）：底部 Tab 仅 Compact；rail/tv 由 SideRail
        val bottomTab = findViewById<BottomTabBar?>(R.id.bottom_tab)
        bottomTab?.onTabSelected = { idx -> navigate(idx) }
        val sideRail = findViewById<SideRail?>(R.id.side_rail)
        sideRail?.onItemSelected = { idx -> navigate(idx) }
        // 一级页 = 设备（index 0）
        bottomTab?.select(0, notify = false)
        sideRail?.select(0, notify = false)

        // 观察设备列表与扫描状态
        lifecycleScope.launch {
            discovery.devicesFlow.collect { list ->
                adapter.submitList(list)
                val empty = list.isEmpty()
                emptyState?.visibility = if (empty && !discovery.scanningFlow.value) View.VISIBLE else View.GONE
                // v3：首批设备入场阶梯动画（只播一次，后续 DiffUtil 增删自带项动画）
                if (!list.isEmpty() && !listAnimated) {
                    listAnimated = true
                    deviceList?.let { Motion.staggerIn(it) }
                }
                maybeAutoConnect(list)
            }
        }
        lifecycleScope.launch {
            discovery.scanningFlow.collect { scanning ->
                btnScan?.visibility = if (scanning) View.GONE else View.VISIBLE
                scanningRow?.visibility = if (scanning) View.VISIBLE else View.GONE
                statusText?.setText(if (scanning) R.string.status_scanning else R.string.status_idle)
            }
        }
        lifecycleScope.launch {
            discovery.lastError.collect { err ->
                if (err != null) Toast.makeText(this@MainActivity, err, Toast.LENGTH_SHORT).show()
            }
        }

        // 一次性启动检查更新：子线程检查，结果回主线程；有更新才弹 UpdateDialog，
        // 失败/无更新静默不打断当前操作（UpdateChecker.check 内部收敛全部异常）。
        // MainActivity 必须实现 UpdateDialog.Listener：UpdateDialog 通过
        // parentFragment/activity 拿回调，否则用户点「立即更新」会无动作。
        if (savedInstanceState == null) {
            lifecycleScope.launch(Dispatchers.IO) {
                val outcome = com.lanscreen.tv.update.UpdateChecker.check(
                    com.lanscreen.tv.BuildConfig.VERSION_NAME)
                if (outcome is com.lanscreen.tv.update.UpdateChecker.CheckOutcome.Available) {
                    launch(Dispatchers.Main) {
                        com.lanscreen.tv.update.UpdateDialog
                            .newInstance(outcome.version, outcome.apkUrl)
                            .show(supportFragmentManager, "update_confirm")
                    }
                }
            }
        }
    }

    /** UpdateDialog 确认回调：走共享 UpdateFlow（下载 → 校验 → PackageInstaller） */
    override fun onUpdateConfirmed(version: String, apkUrl: String) {
        com.lanscreen.tv.update.UpdateFlow.start(this, applicationContext, this, apkUrl)
    }

    // ---- UpdateFlow.Host（回调已在主线程；Toast 反馈，启动场景不打断当前页面文案） ----

    override fun onDownloadStarted() {
        Toast.makeText(this, R.string.update_downloading, Toast.LENGTH_SHORT).show()
    }

    override fun onDownloadProgress(percent: Int) {
        // 主页不展示进度条（Pill 被扫描状态占用）；偶尔 Toast 会被节流覆盖，静默即可
    }

    override fun onDownloadFailed() {
        com.lanscreen.tv.update.UpdateFlow.markDone()
        Toast.makeText(this, R.string.update_download_failed, Toast.LENGTH_LONG).show()
    }

    override fun onSessionCommitted() {
        com.lanscreen.tv.update.UpdateFlow.markDone()
    }

    override fun onNeedUnknownSourcePermission() {
        com.lanscreen.tv.update.UpdateFlow.markDone()
        Toast.makeText(this, R.string.update_need_unknown_source, Toast.LENGTH_LONG).show()
        com.lanscreen.tv.update.UpdateInstaller(applicationContext).openUnknownSourceSettings()
    }

    override fun onFailed(message: String) {
        com.lanscreen.tv.update.UpdateFlow.markDone()
        Toast.makeText(this,
            getString(R.string.update_install_failed, message), Toast.LENGTH_LONG).show()
    }

    /** 安装状态广播路由：本页在前台时由 manifest receiver 分发到这里 */
    override fun onStart() {
        super.onStart()
        com.lanscreen.tv.update.UpdateInstallRouter.register(this)
    }

    override fun onStop() {
        com.lanscreen.tv.update.UpdateInstallRouter.unregister(this)
        super.onStop()
    }

    /**
     * 每次回前台重试副屏接收监听（复核 III-3）：UDP 47825 曾绑定失败（端口临时被占）
     * 时，用户停留在本页即可自动恢复 —— ensureStarted 幂等，Service 已监听则无操作；
     * Service 存活但未监听则经 onStartCommand → startListening 重新绑定。
     */
    override fun onResume() {
        super.onResume()
        com.lanscreen.tv.receiver.CastReceiverLauncher.ensureStarted(applicationContext)
        // v3：回前台刷新副屏接收状态；服务启动是异步的，1.5s 后再核对一次
        updateReceiverChip()
        deviceList?.postDelayed({ updateReceiverChip() }, 1500)
    }

    /** v3：副屏接收状态提示 —— 就绪（绿点）/ 启动中（黄点）。服务/兜底监听任一在跑即就绪。 */
    private fun updateReceiverChip() {
        val text = findViewById<TextView?>(R.id.receiver_chip_text) ?: return
        val dot = findViewById<View?>(R.id.receiver_chip_dot)
        val ready = com.lanscreen.tv.receiver.CastReceiverService.listenerRunning ||
            com.lanscreen.tv.receiver.CastReceiverService.fallbackListener != null
        text.setText(if (ready) R.string.receiver_ready else R.string.receiver_starting)
        dot?.backgroundTintList = android.content.res.ColorStateList.valueOf(
            ContextCompat.getColor(this, if (ready) R.color.ok else R.color.warn)
        )
    }

    /** v3：退出确认回调 —— 确认后才真正退出（副屏接收前台服务继续运行） */
    override fun onExitConfirmed() {
        finishAffinity()
    }

    /** 一级导航跳转（§7.3）：设备/画面/设置 */
    private fun navigate(index: Int) {
        when (index) {
            0 -> return // 当前页
            1 -> startActivity(Intent(this, PlaybackActivity::class.java))
            2 -> startActivity(Intent(this, SettingsActivity::class.java))
        }
    }

    override fun onDestroy() {
        subnetJob?.cancel()
        discovery.close()
        super.onDestroy()
    }

    /** 自动连接上次电脑：仅当设置开启、指纹匹配且设备标记为已配对时。 */
    private fun maybeAutoConnect(list: List<DeviceInfo>) {
        if (autoOpened || !settings.autoConnect()) return
        val lastId = settings.lastDeviceId() ?: return
        val dev = list.firstOrNull { it.id == lastId && it.trusted } ?: return
        autoOpened = true
        openDevice(dev)
    }

    /** 已配对 → 直接播放；未配对 → 进入配对页（指纹确认 + SAS/PIN）。 */
    private fun openDevice(dev: DeviceInfo) {
        // 判据不能只看 DeviceInfo.trusted：发现列表里的 trusted 来自上次扫描缓存，
        // 清过数据/重装后可能为 false，而本地其实已存有该 PC 的 PSK（PC 侧也显示已配对）。
        // 这种情况再走配对页会与播放会话并行，出现"流已在推、页面卡在 6 位码"的死循环。
        val pinned = try {
            com.lanscreen.tv.security.ServerPinStore(
                com.lanscreen.tv.security.KeystoreAeadStore.getInstance(applicationContext)
            ).let { s -> s.hasPinnedPc(dev.id) || s.hasPinnedPc() }
        } catch (_: Throwable) {
            false
        }
        if (dev.trusted || pinned) {
            openPlayback(dev)
            return
        }
        discovery.stopScan()
        pendingDevice = dev
        val i = Intent(this, com.lanscreen.tv.pairing.PairingActivity::class.java)
        i.putExtra(com.lanscreen.tv.pairing.PairingActivity.EXTRA_HOST, dev.host)
        i.putExtra(com.lanscreen.tv.pairing.PairingActivity.EXTRA_PORT, dev.controlPort)
        i.putExtra(com.lanscreen.tv.pairing.PairingActivity.EXTRA_NAME, dev.name)
        i.putExtra(com.lanscreen.tv.pairing.PairingActivity.EXTRA_ID, dev.id)
        pairLauncher.launch(i)
    }

    private fun toggleScan() {
        if (discovery.scanningFlow.value) {
            discovery.stopScan()
        } else {
            discovery.clearList()
            discovery.startScan()
        }
    }

    // ================= 网段扫描兜底（issue #1 问题 2） =================

    /** 双通道扫描：清列表 → mDNS/UDP + SubnetScanner(TCP 47821) 并行，结束显示「发现 N 台」 */
    private fun rescanWithSubnet() {
        if (subnetJob?.isActive == true) return
        discovery.clearList()
        discovery.startScan()
        var hitCount = 0
        showScanPill(getString(R.string.status_scanning))
        subnetJob = lifecycleScope.launch {
            try {
                // 拿不到本机网段 → 网段通道不可用，直接报告失败（mDNS/UDP 通道已独立运行）
                if (com.lanscreen.tv.discovery.SubnetScanner.localSubnet24() == null) {
                    discovery.stopScan()
                    Toast.makeText(this@MainActivity, R.string.subnet_failed, Toast.LENGTH_SHORT).show()
                    showScanPill(null)
                    return@launch
                }
                val hits = com.lanscreen.tv.discovery.SubnetScanner.scan24 { hit ->
                    discovery.addCandidate(hit.host, hit.port)   // 实时入列，名称未知显示 IP
                    hitCount++
                    runOnUiThread { showScanPill(getString(R.string.subnet_progress, hitCount)) }
                }
                discovery.stopScan()
                showScanPill(getString(R.string.subnet_done, maxOf(hitCount, hits.size)), resultOnly = true)
            } catch (_: kotlinx.coroutines.CancellationException) {
                showScanPill(null)
            } catch (_: Exception) {
                discovery.stopScan()
                Toast.makeText(this@MainActivity, R.string.subnet_failed, Toast.LENGTH_SHORT).show()
                showScanPill(null)
            }
        }
    }

    /** 进度胶囊：text=null 隐藏；resultOnly=true 表示已完成、短暂展示后自动消失 */
    private fun showScanPill(text: String?, resultOnly: Boolean = false) {
        val pill = scanProgressPill ?: return
        if (text == null) {
            pill.visibility = View.GONE
            return
        }
        pill.visibility = View.VISIBLE
        pill.setState(
            if (resultOnly) PillView.State.CONNECTED else PillView.State.SCANNING,
            text,
        )
        if (resultOnly) {
            pill.removeCallbacks(hideScanPill)
            pill.postDelayed(hideScanPill, 4000)
        }
    }

    private val hideScanPill = Runnable { scanProgressPill?.visibility = View.GONE }

    // ================= 手动添加（issue #1 问题 2） =================

    /** 手动添加输入框：IP + 端口（默认 47821），探测成功进列表并持久化；遥控器可用 */
    private fun showAddManualDialog() {
        val ctx = this
        val ip = EditText(ctx).apply {
            hint = getString(R.string.add_manual_ip_hint)
            // 文本类型：TV 输入法的数字键盘会把 . 吞掉，必须允许文本输入
            inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_VARIATION_URI
            // 点号/数字输入：TYPE_CLASS_PHONE 在 TV 上允许数字与 .；限长防误输
            filters = arrayOf(android.text.InputFilter.LengthFilter(15))
            setText(settings.lastManualHost() ?: "")
        }
        val port = EditText(ctx).apply {
            hint = getString(R.string.add_manual_port_hint)
            inputType = InputType.TYPE_CLASS_NUMBER
            filters = arrayOf(android.text.InputFilter.LengthFilter(5))
            setText(Protocol.PORT_CONTROL.toString())
        }
        val box = LinearLayout(ctx).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(48, 24, 48, 0)
            addView(ip)
            addView(port)
        }
        AlertDialog.Builder(ctx)
            .setTitle(getString(R.string.add_manual_title))
            .setView(box)
            .setPositiveButton(getString(R.string.add_manual_ok), null)
            .setNegativeButton(getString(R.string.action_cancel), null)
            .show()
            .also { dialog ->
                // setPositiveButton 的回调里拿不到 Dialog：用手动 listener 才能 dismiss
                dialog.getButton(AlertDialog.BUTTON_POSITIVE)?.setOnClickListener {
                    val raw = ip.text.toString().trim()
                    // 容错：纯 12 位数字自动插点（电视遥控器输入不含 .）
                    val host = if (raw.length == 12 && raw.all { it.isDigit() })
                        raw.chunked(3).joinToString(".") else raw
                    val portNum = port.text.toString().trim().toIntOrNull() ?: Protocol.PORT_CONTROL
                    if (host.isEmpty() || !isValidIpv4(host)) {
                        ip.error = getString(R.string.net_error_hint)
                        return@setOnClickListener
                    }
                    probeManualAndAdd(dialog, host, portNum)
                }
            }
    }

    private fun probeManualAndAdd(dialog: AlertDialog, host: String, port: Int) {
        Toast.makeText(this, getString(R.string.add_manual_probing, host), Toast.LENGTH_SHORT).show()
        lifecycleScope.launch(Dispatchers.IO) {
            val dev = discovery.probeManualIp(host, port)
            launch(Dispatchers.Main) {
                if (dev == null) {
                    Toast.makeText(
                        this@MainActivity,
                        getString(R.string.add_manual_fail, host),
                        Toast.LENGTH_SHORT,
                    ).show()
                } else {
                    // 持久化（键 = host:port）：下次启动 restoreManualEntries() 一键重连
                    settings.addManualEntry("$host:$port", dev.name)
                    Toast.makeText(
                        this@MainActivity,
                        getString(R.string.add_manual_success, host),
                        Toast.LENGTH_SHORT,
                    ).show()
                    dialog.dismiss()
                }
            }
        }
    }

    /** 恢复手动添加过的电脑：列表置顶（trusted 优先已覆盖），供一键重连 */
    private fun restoreManualEntries() {
        for ((key, name) in settings.manualEntries()) {
            val idx = key.lastIndexOf(':')
            if (idx <= 0) continue
            val host = key.substring(0, idx)
            val port = key.substring(idx + 1).toIntOrNull() ?: Protocol.PORT_CONTROL
            // 已在列表的条目（本轮扫描命中）不覆盖
            if (discovery.devicesFlow.value.none { it.host == host && it.controlPort == port }) {
                discovery.addCandidate(host, port, name)
            }
        }
    }

    private fun isValidIpv4(s: String): Boolean {
        val parts = s.split(".")
        if (parts.size != 4) return false
        return parts.all {
            val n = it.toIntOrNull() ?: return false
            n in 0..255 && it.length in 1..3 && !(it.length > 1 && it.startsWith("0"))
        }
    }

    /** 选设备 → 进播放页（配对流程在播放页内完成） */
    private fun openPlayback(dev: DeviceInfo) {
        discovery.stopScan()
        // 本地已有该 PC 的 PSK 时不要再走"首次配对确认"：PC 广播的 needConsent 表示
        // "这台电脑需要人工授权"，与"本机是否已配对"无关。混用会导致已配对设备每次
        // 连接都弹 6 位码（真机复现：流已在推、屏幕上是配对码浮层）。
        val pinned = try {
            com.lanscreen.tv.security.ServerPinStore(
                com.lanscreen.tv.security.KeystoreAeadStore.getInstance(applicationContext)
            ).let { s -> s.hasPinnedPc(dev.id) || s.hasPinnedPc() }
        } catch (_: Throwable) {
            false
        }
        // 记住上次连接的电脑（自动连接用）
        if (dev.id.isNotEmpty() && !dev.id.startsWith("manual-")) {
            settings.setLastDeviceId(dev.id)
        }
        val i = Intent(this, PlaybackActivity::class.java)
        i.putExtra(PlaybackActivity.EXTRA_DEVICE_HOST, dev.host)
        i.putExtra(PlaybackActivity.EXTRA_DEVICE_PORT, dev.controlPort)
        i.putExtra(PlaybackActivity.EXTRA_DEVICE_NAME, dev.name)
        i.putExtra(PlaybackActivity.EXTRA_DEVICE_ID, dev.id)
        i.putExtra(PlaybackActivity.EXTRA_NEED_CONSENT, dev.needConsent && !pinned)
        dev.pcFingerprint?.let { i.putExtra(PlaybackActivity.EXTRA_DEVICE_FP, com.lanscreen.tv.proto.Crypto.toHex(it)) }
        startActivity(i)
    }

    /**
     * 设备列表适配器（§9 G4）：ListAdapter + DiffUtil；按形态选 item_device_{compact,rail,tv}。
     * C06 行规格（§6.6）：状态胶囊 7 态唯一枚举（§6.7）；FP-COMPACT 身份列（§6.13）。
     */
    inner class DeviceAdapter :
        ListAdapter<DeviceInfo, DeviceAdapter.DeviceHolder>(DIFF) {

        // 注意：这里不能再写 `private val form = FormResolver.resolve(...)`。
        // 适配器构造早于 Activity attach 时，任何 FormResolver 调用（内部读 Context.resources）
        // 都会 NPE。形态判定改为在 onCreateViewHolder 里用已 attach 的 parent.context 现取现用。

        override fun onCreateViewHolder(parent: ViewGroup, viewType: Int): DeviceHolder {
            val v = LayoutInflater.from(parent.context)
                .inflate(FormResolver.itemLayoutId(parent.context, "item_device"), parent, false)
            return DeviceHolder(v)
        }

        override fun onBindViewHolder(holder: DeviceHolder, position: Int) {
            val dev = getItem(position)
            val ctx = holder.itemView.context
            holder.name.text = dev.name
            // 副标题：IP · 身份（FP-COMPACT 前缀，§6.13）
            val fp = dev.pcFingerprint?.let { FingerprintCompat.compact(Crypto.toHex(it)) }
            holder.info.text = buildString {
                append(dev.host)
                append(" : ")
                append(dev.controlPort)
                if (!fp.isNullOrBlank()) {
                    append(" · ")
                    append(fp)
                }
            }
            // 胶囊状态：needConsent=待确认（pending_confirm）；trusted=已连接；else 离线
            when {
                dev.needConsent -> holder.pill.setState(
                    PillView.State.PENDING_CONFIRM, ctx.getString(R.string.pill_pending_confirm))
                dev.trusted -> holder.pill.setState(
                    PillView.State.CONNECTED, ctx.getString(R.string.pill_connected))
                else -> holder.pill.setState(
                    PillView.State.OFFLINE, ctx.getString(R.string.pill_offline))
            }
            holder.icon.setImageResource(R.drawable.ic_device_pc)
            holder.itemView.setOnClickListener { openDevice(dev) }
            holder.itemView.tag = dev
            TvFocus.apply(holder.itemView)
        }

        inner class DeviceHolder(v: View) : RecyclerView.ViewHolder(v) {
            val name: TextView = v.findViewById(R.id.device_name)
            val info: TextView = v.findViewById(R.id.device_info)
            val pill: PillView = v.findViewById(R.id.device_pill)
            val icon: ImageView = v.findViewById(R.id.device_icon)
        }
    }

    private companion object {
        val DIFF = object : DiffUtil.ItemCallback<DeviceInfo>() {
            override fun areItemsTheSame(a: DeviceInfo, b: DeviceInfo): Boolean = a.id == b.id
            override fun areContentsTheSame(a: DeviceInfo, b: DeviceInfo): Boolean =
                a.name == b.name && a.host == b.host && a.controlPort == b.controlPort &&
                    a.trusted == b.trusted && a.needConsent == b.needConsent &&
                    java.util.Arrays.equals(a.pcFingerprint, b.pcFingerprint)
        }
    }

    /** 危险操作确认（C17）：目前只有设备页的"清除配对"。 */
    override fun onDangerConfirmed(tag: String) {
        if (tag != "clear_pairing") return
        // 清掉本机保存的全部 PC 凭据与"上次设备"，并清空列表里的 trusted 缓存，
        // 保证下次连接一定重新配对（与 PC 端"配对不跨重启"策略对齐）。
        try { pinStore.forgetPc() } catch (_: Throwable) {}
        try { settings.clearLastDeviceId() } catch (_: Throwable) {}
        try {
            discovery.stopScan()
            discovery.clearList()
        } catch (_: Throwable) {}
        android.widget.Toast.makeText(
            this,
            getString(R.string.cleared_pairing_toast),
            android.widget.Toast.LENGTH_LONG
        ).show()
        // 可见反馈：Toast 在 TV 上很短，再把状态文案钉在页面上，避免用户以为按钮没反应
        try { showScanPill(getString(R.string.cleared_pairing_toast), resultOnly = true) } catch (_: Throwable) {}
        // 不自动重扫：否则扫描状态会立刻覆盖上面的提示，用户又会以为没反应
    }}
