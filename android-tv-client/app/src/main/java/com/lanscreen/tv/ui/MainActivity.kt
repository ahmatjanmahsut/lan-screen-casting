package com.lanscreen.tv.ui

import android.content.Intent
import android.os.Bundle
import android.view.LayoutInflater
import android.view.View
import android.view.ViewGroup
import android.widget.ImageView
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
import kotlinx.coroutines.launch

/**
 * P-A1 设备列表（§7.1）：
 * 形态由 FormResolver 判定（§5.1），按变体 page_devices_{compact,rail,tv} setContentView；
 * ListView → RecyclerView + ListAdapter + DiffUtil（G4）；底部 Tab 仅 Compact（§7.3）。
 * TV 焦点顺序（§7.1）：C04 设备 → C08 扫描 → C06 首项 → … → C04 设置。
 */
class MainActivity : AppCompatActivity() {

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
        // TV 强制深色（§2.6/G14）：setContentView 之前
        // TV 强制深色由 LanApp（Application）统一处理（G14 收敛 1 处）
        setContentView(FormResolver.layoutId(this, "page_devices"))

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
        if (dev.trusted) {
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

    /** 选设备 → 进播放页（配对流程在播放页内完成） */
    private fun openPlayback(dev: DeviceInfo) {
        discovery.stopScan()
        // 记住上次连接的电脑（自动连接用）
        if (dev.id.isNotEmpty() && !dev.id.startsWith("manual-")) {
            settings.setLastDeviceId(dev.id)
        }
        val i = Intent(this, PlaybackActivity::class.java)
        i.putExtra(PlaybackActivity.EXTRA_DEVICE_HOST, dev.host)
        i.putExtra(PlaybackActivity.EXTRA_DEVICE_PORT, dev.controlPort)
        i.putExtra(PlaybackActivity.EXTRA_DEVICE_NAME, dev.name)
        i.putExtra(PlaybackActivity.EXTRA_DEVICE_ID, dev.id)
        i.putExtra(PlaybackActivity.EXTRA_NEED_CONSENT, dev.needConsent)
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
}
