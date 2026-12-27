package com.lanscreen.tv.settings

import android.content.Context
import com.lanscreen.tv.proto.Codec

/**
 * 用户设置（SharedPreferences，非敏感项）：
 * 解码优先级 / 音频开关 / 自动连接 / 统计浮层 / 上次画质档 / 手动添加的电脑（一键重连）。
 */
class SettingsStore(context: Context) {

    private val prefs = context.getSharedPreferences("lanscreen_settings", Context.MODE_PRIVATE)

    companion object {
        private const val K_CODEC_PREF = "codec_pref"          // auto/h264/h265
        private const val K_AUDIO = "audio_enabled"
        private const val K_AUTO_CONNECT = "auto_connect"
        private const val K_SHOW_STATS = "show_stats"
        private const val K_QUALITY_PRESET = "quality_preset"  // 档位 id（auto=按能力自动）
        private const val K_QUALITY_MIGRATED_4K = "quality_migrated_4k"  // hd→auto 一次性迁移标记
        private const val K_LAST_DEVICE_ID = "last_device_id"
        // 手动添加的电脑（issue #1 问题 2）：host:port → 展示名
        private const val K_MANUAL_PREFIX = "manual_host_"     // + host:port
        private const val K_MANUAL_ORDER = "manual_order"      // host:port 列表，保持添加顺序
        private const val MANUAL_MAX = 8                       // 上限：过多手动条目列表会失控
    }

    fun codecPref(): Codec = when (prefs.getString(K_CODEC_PREF, "auto")) {
        "h264" -> Codec.H264
        "h265" -> Codec.H265
        else -> Codec.AUTO
    }

    fun setCodecPref(c: Codec) {
        prefs.edit().putString(K_CODEC_PREF, when (c) {
            Codec.H264 -> "h264"
            Codec.H265 -> "h265"
            Codec.AUTO -> "auto"
        }).apply()
    }

    /** 音频（副屏模式恒开）：设置页开关已禁用；此 API 保留供历史数据读取/诊断，不再驱动播放 */
    fun audioEnabled(): Boolean = prefs.getBoolean(K_AUDIO, true)
    fun setAudioEnabled(v: Boolean) = prefs.edit().putBoolean(K_AUDIO, v).apply()

    fun autoConnect(): Boolean = prefs.getBoolean(K_AUTO_CONNECT, true)
    fun setAutoConnect(v: Boolean) = prefs.edit().putBoolean(K_AUTO_CONNECT, v).apply()

    fun showStats(): Boolean = prefs.getBoolean(K_SHOW_STATS, true)
    fun setShowStats(v: Boolean) = prefs.edit().putBoolean(K_SHOW_STATS, v).apply()

    /**
     * 画质档 id。默认 "auto"（按本机屏幕+硬解能力自动选最高档，4K 屏→原画 4K60）。
     * 一次性迁移：旧版本默认/推荐档是 "hd"，未显式选过其它档的老用户升级到 auto，
     * 让 4K 电视自动吃到 4K 档；显式选过 fluent/balanced/uhd 等的用户不受影响。
     */
    fun qualityPresetId(): String {
        val v = prefs.getString(K_QUALITY_PRESET, "auto") ?: "auto"
        if (v == "hd" && !prefs.getBoolean(K_QUALITY_MIGRATED_4K, false)) {
            prefs.edit().putString(K_QUALITY_PRESET, "auto")
                .putBoolean(K_QUALITY_MIGRATED_4K, true).apply()
            return "auto"
        }
        return v
    }
    fun setQualityPresetId(id: String) = prefs.edit().putString(K_QUALITY_PRESET, id).apply()

    fun lastDeviceId(): String? = prefs.getString(K_LAST_DEVICE_ID, null)
    fun setLastDeviceId(id: String) = prefs.edit().putString(K_LAST_DEVICE_ID, id).apply()
    /** 清除"上次设备"：配合"清除配对"使用，避免启动后自动连一台已需重配的电脑 */
    fun clearLastDeviceId() = prefs.edit().remove(K_LAST_DEVICE_ID).apply()

    /** 手动添加输入框默认值：最近一次成功探测的 IP（order 尾部为最新） */
    fun lastManualHost(): String? {
        val order = prefs.getString(K_MANUAL_ORDER, "") ?: ""
        val last = order.substringAfterLast(',').ifBlank { return null }
        return last.substringBefore(':')
    }

    // ---- 手动添加的电脑（issue #1 问题 2：持久化，下次启动一键重连）----

    /** 全部手动条目（按添加顺序）：键为 "host:port" */
    fun manualEntries(): List<Pair<String, String>> {
        val order = prefs.getString(K_MANUAL_ORDER, "") ?: ""
        return order.split(",").filter { it.isNotBlank() }.mapNotNull { key ->
            prefs.getString(K_MANUAL_PREFIX + key, null)?.let { key to it }
        }
    }

    /** 添加/更新一条手动记录；键已存在时只改名字、不动顺序；超上限丢弃最旧 */
    fun addManualEntry(hostPort: String, name: String) {
        val order = (prefs.getString(K_MANUAL_ORDER, "") ?: "")
            .split(",").filter { it.isNotBlank() }.toMutableList()
        order.remove(hostPort)
        order.add(hostPort)
        while (order.size > MANUAL_MAX) {
            val oldest = order.removeAt(0)
            prefs.edit().remove(K_MANUAL_PREFIX + oldest).apply()
        }
        prefs.edit()
            .putString(K_MANUAL_ORDER, order.joinToString(","))
            .putString(K_MANUAL_PREFIX + hostPort, name)
            .apply()
    }

    fun removeManualEntry(hostPort: String) {
        val order = (prefs.getString(K_MANUAL_ORDER, "") ?: "")
            .split(",").filter { it.isNotBlank() && it != hostPort }
        val e = prefs.edit().remove(K_MANUAL_PREFIX + hostPort)
        e.putString(K_MANUAL_ORDER, order.joinToString(",")).apply()
    }
}
