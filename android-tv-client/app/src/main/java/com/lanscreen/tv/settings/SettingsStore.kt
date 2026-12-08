package com.lanscreen.tv.settings

import android.content.Context
import com.lanscreen.tv.proto.Codec

/**
 * 用户设置（SharedPreferences，非敏感项）：
 * 解码优先级 / 音频开关 / 自动连接 / 统计浮层 / 上次画质档。
 */
class SettingsStore(context: Context) {

    private val prefs = context.getSharedPreferences("lanscreen_settings", Context.MODE_PRIVATE)

    companion object {
        private const val K_CODEC_PREF = "codec_pref"          // auto/h264/h265
        private const val K_AUDIO = "audio_enabled"
        private const val K_AUTO_CONNECT = "auto_connect"
        private const val K_SHOW_STATS = "show_stats"
        private const val K_QUALITY_PRESET = "quality_preset"  // 档位 id
        private const val K_LAST_DEVICE_ID = "last_device_id"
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

    fun audioEnabled(): Boolean = prefs.getBoolean(K_AUDIO, false)
    fun setAudioEnabled(v: Boolean) = prefs.edit().putBoolean(K_AUDIO, v).apply()

    fun autoConnect(): Boolean = prefs.getBoolean(K_AUTO_CONNECT, true)
    fun setAutoConnect(v: Boolean) = prefs.edit().putBoolean(K_AUTO_CONNECT, v).apply()

    fun showStats(): Boolean = prefs.getBoolean(K_SHOW_STATS, true)
    fun setShowStats(v: Boolean) = prefs.edit().putBoolean(K_SHOW_STATS, v).apply()

    fun qualityPresetId(): String = prefs.getString(K_QUALITY_PRESET, "hd") ?: "hd"
    fun setQualityPresetId(id: String) = prefs.edit().putString(K_QUALITY_PRESET, id).apply()

    fun lastDeviceId(): String? = prefs.getString(K_LAST_DEVICE_ID, null)
    fun setLastDeviceId(id: String) = prefs.edit().putString(K_LAST_DEVICE_ID, id).apply()
}
