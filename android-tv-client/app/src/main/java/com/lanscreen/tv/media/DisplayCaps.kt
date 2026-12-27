package com.lanscreen.tv.media

import android.content.Context
import android.media.MediaCodecInfo
import android.media.MediaCodecList
import android.os.Build
import android.util.Log
import android.view.WindowManager

/**
 * 显示模式 + 硬解能力探测（4K 投屏）。
 * - displayMode：屏幕支持的最高分辨率模式（像素数优先，其次刷新率），HELLO 0x002B 上报。
 * - hardwareSupports：硬解是否支持指定 分辨率@帧率（HEVC 优先，AVC 兜底），
 *   驱动 CAP_RES_2160P / CAP_UHD_60 能力位。
 * 进程启动时 [init] 注入应用上下文（与 AppLog.init 同一模式）；
 * 选择/过滤逻辑拆为纯函数，JVM 单测覆盖。
 */
object DisplayCaps {
    private const val TAG = "DisplayCaps"

    data class Mode(val width: Int, val height: Int, val hz: Int)

    @Volatile private var appContext: Context? = null

    fun init(context: Context) {
        appContext = context.applicationContext
    }

    /** 从模式列表选最高档：像素数优先，同像素取高刷新率（纯函数，单测覆盖） */
    fun pickBestMode(modes: List<Mode>): Mode? =
        modes.filter { it.width >= 16 && it.height >= 16 }
            .maxWithOrNull(compareBy({ it.width.toLong() * it.height }, { it.hz }))

    /** 屏幕支持的最高显示模式；探测失败返回 null（HELLO 省略 0x002B） */
    fun displayMode(): Mode? {
        val context = appContext ?: return null
        return try {
            val wm = context.getSystemService(Context.WINDOW_SERVICE) as WindowManager
            @Suppress("DEPRECATION")
            val display = wm.defaultDisplay
            val modes = display.supportedModes.map {
                Mode(it.physicalWidth, it.physicalHeight, Math.round(it.refreshRate))
            }
            pickBestMode(modes) ?: run {
                val metrics = android.util.DisplayMetrics()
                @Suppress("DEPRECATION")
                display.getRealMetrics(metrics)
                Mode(metrics.widthPixels, metrics.heightPixels, Math.round(display.refreshRate))
            }
        } catch (e: Exception) {
            Log.w(TAG, "显示模式探测失败: ${e.message}")
            null
        }
    }

    /**
     * 是否有**硬件**解码器支持 width x height @ fps（HEVC 优先，AVC 兜底）。
     * 用 MediaCodecInfo.VideoCapabilities.areSizeAndRateSupported 精确判定，
     * 而不是只看 supportedTypes（旧 probeHardwareDecoder 的粒度不足以判 4K60）。
     */
    fun hardwareSupports(width: Int, height: Int, fps: Int): Boolean {
        val list = MediaCodecList(MediaCodecList.REGULAR_CODECS)
        for (mime in listOf("video/hevc", "video/avc")) {
            for (info in list.codecInfos) {
                if (info.isEncoder || !info.supportedTypes.contains(mime)) continue
                if (!isHardware(info)) continue
                try {
                    val caps = info.getCapabilitiesForType(mime).videoCapabilities ?: continue
                    if (caps.areSizeAndRateSupported(width, height, fps.toDouble())) return true
                } catch (_: Exception) {
                    // 个别 ROM 的 getCapabilitiesForType 会抛异常：跳过该解码器
                }
            }
        }
        return false
    }

    private fun isHardware(info: MediaCodecInfo): Boolean {
        if (Build.VERSION.SDK_INT >= 29) return info.isHardwareAccelerated
        return VideoDecoder.isLikelyHardwareCodecName(info.name)
    }
}