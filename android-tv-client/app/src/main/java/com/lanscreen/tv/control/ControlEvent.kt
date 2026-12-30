package com.lanscreen.tv.control

import com.lanscreen.tv.proto.DeviceInfo
import com.lanscreen.tv.proto.Tlv
import kotlinx.coroutines.flow.MutableSharedFlow
import kotlinx.coroutines.flow.SharedFlow

/**
 * 控制事件（UI 层订阅；SessionController 负责把内部帧翻译成这些事件）。
 */
sealed interface ControlEvent {
    /** PC 指纹待确认（首次 TOFU），fingerprint 为分组显示格式 */
    data class TrustPrompt(val fingerprint: String, val device: DeviceInfo) : ControlEvent
    /** 配对码（SAS 比对两端显示 / PIN 在 PC 显示 TV 校验） */
    data class PairingCode(val digits: String, val policy: Int) : ControlEvent
    /** 配对成功（PC 回 PAIR_RESULT） */
    data class PairResult(val trusted: Boolean) : ControlEvent
    /** 认证成功（AUTH_OK）；resumeToken 供断线恢复使用 */
    data class AuthOk(
        val sessionTag: Int, val feedbackPort: Int, val resumeToken: ByteArray = ByteArray(0)
    ) : ControlEvent
    /** 流配置确认（以服务端 STREAM_CONFIG_ACK 实际值为准；audio=服务端实际是否启用音频） */
    data class StreamConfigAck(
        val codec: Int, val width: Int, val height: Int, val fps: Int, val bitrateKbps: Int,
        val audio: Boolean = false,
    ) : ControlEvent
    /** 流开始（STREAM_START，等待 IDR） */
    data class StreamStart(val sessionTag: Int) : ControlEvent
    /**
     * V2 流参数更新（STREAM_CONFIG_ACK / STREAM_START 携带 width/height 时发出）。
     * qosAction: 0 normal / 1 bitrate_only / 2 degrade_fps / 3 degrade_resolution；
     * statsIntervalMs: 0 表示未携带（保持当前值），否则 [50,2000]。
     */
    data class StreamParamsUpdate(
        val sessionTag: Int,
        val codec: Int,
        val width: Int,
        val height: Int,
        val fps: Int,
        val bitrateKbps: Int,
        val audio: Boolean,
        val qosAction: Int = 0,
        val statsIntervalMs: Int = 0,
    ) : ControlEvent
    /** 布局/源状态更新（LAYOUT_UPDATE：0 STARTING/1 ACTIVE/2 SUSPENDED/3 FALLBACK/4 LOST） */
    data class LayoutUpdate(val sourceState: Int, val reason: Int) : ControlEvent
    /** 统计快照（PC 端 STATS_SNAPSHOT） */
    data class StatsSnapshot(val map: Map<Int, Tlv.Entry>) : ControlEvent
    /** 心跳 RTT 更新 */
    data class Pong(val rttMs: Int) : ControlEvent
    /** 心跳健康度：0 OK / 1 DEGRADED（6s 无 PONG）/ 2 SUSPENDED（10s 无 PONG） */
    data class Heartbeat(val level: Int) : ControlEvent
    /** 服务端/协议错误（ERROR / AUTH_FAIL / 握手异常） */
    data class Error(val code: Int, val text: String) : ControlEvent
    /** 连接断开 */
    data object Disconnected : ControlEvent
}
