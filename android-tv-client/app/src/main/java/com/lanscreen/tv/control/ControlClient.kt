package com.lanscreen.tv.control

import android.os.SystemClock
import android.util.Log
import com.lanscreen.tv.proto.ControlFrame
import com.lanscreen.tv.proto.Crypto
import com.lanscreen.tv.proto.DeviceInfo
import com.lanscreen.tv.proto.EcKeys
import com.lanscreen.tv.proto.HandshakeState
import com.lanscreen.tv.proto.Protocol
import com.lanscreen.tv.proto.ProtocolException
import com.lanscreen.tv.proto.StreamConfig
import com.lanscreen.tv.proto.Tlv
import com.lanscreen.tv.proto.asBool
import com.lanscreen.tv.proto.asInt
import com.lanscreen.tv.proto.asLong
import com.lanscreen.tv.proto.asString
import com.lanscreen.tv.proto.tvCaps
import com.lanscreen.tv.security.ServerPinStore
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.cancel
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableSharedFlow
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.SharedFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import java.security.SecureRandom

/**
 * 控制通道客户端（A06）：
 * TCP 连接 → HELLO → HELLO_ACK（验签 + 指纹比对）→ [配对] → AUTH_REQ → AUTH_OK
 * 之后所有消息 GCM 加密；心跳 2s PING；消息由 receiveLoop 分发为 ControlEvent。
 *
 * 媒体接收端口：TV 在 HELLO 里通告 media_port（本机 UDP 47822），PC 向该端口推视频/音频。
 */
class ControlClient(
    private val pinStore: ServerPinStore,
    private val localVideoPort: Int = Protocol.PORT_VIDEO,
) {
    companion object {
        private const val TAG = "ControlClient"
        private const val HEARTBEAT_DEGRADED_MS = 6_000L
        private const val HEARTBEAT_SUSPENDED_MS = 10_000L
        private const val MAX_CONSECUTIVE_GCM_FAILURES = 8

        /**
         * 握手阶段的读超时必须覆盖“两端人工确认”的等待：
         * 电脑端 ConsentDialog 默认 60s，TV 端还要等用户点指纹确认。
         * 若仍用 10s，用户在任一端稍慢就会 SocketTimeout→Disconnected，
         * 表现为配对永远失败。AUTH_OK 之后恢复常规 10s（PING 2s 保活）。
         */
        private const val PAIRING_READ_TIMEOUT_MS = 65_000
        private const val SESSION_READ_TIMEOUT_MS = 10_000
    }

    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.IO)
    private val _events = MutableSharedFlow<ControlEvent>(extraBufferCapacity = 64)
    val events: SharedFlow<ControlEvent> = _events

    private val _connected = MutableStateFlow(false)
    val connected: StateFlow<Boolean> get() = _connected

    private val conn = ControlConnection()
    private val crypto = ControlCrypto()
    private var hs = HandshakeState()

    /** 会话密钥只读访问（媒体通道解密/反馈 HMAC 用） */
    fun sessionKeys(): com.lanscreen.tv.proto.SessionKeys? = hs.sessionKeys

    /** 协商后的会话协议版本（HELLO_ACK 后为 1 或 2；RESUME 沿用传入的已保存值） */
    fun protoVersion(): Int = hs.protoVersion

    /** 当前主机（反馈通道 retarget 用） */
    fun currentHost(): String = currentDevice?.host ?: ""

    private var receiveJob: Job? = null
    private var heartbeatJob: Job? = null
    private var watchdogJob: Job? = null

    @Volatile private var closedByUs = false
    @Volatile private var currentDevice: DeviceInfo? = null
    @Volatile private var consecutiveGcmFailures = 0
    @Volatile private var lastPongElapsedMs = 0L
    @Volatile private var heartbeatLevel = 0

    /** 服务端配对策略（1 SAS / 2 PIN） */
    @Volatile var serverPolicy: Int = Protocol.POLICY_SAS; private set

    /** 发现层预置的指纹（来自 ANNOUNCE/mDNS）：仅作交叉校验，不能替代 TOFU 人工确认 */
    @Volatile var expectedFingerprint: ByteArray? = null

    // TV 能力（构造时探测）
    val caps: Long by lazy {
        // A2：解码位必须按**硬解**过滤（VideoDecoder.probeHardwareDecoder 已排除 OMX.google /
        // c2.android.* 软件编解码器）。旧实现 hasDecoder 只看 supportedTypes，软 HEVC 也会
        // 通告 CAP_H265_DEC，PC 据此推 4K H.265 → TV 无硬解必黑屏。
        // 输入类能力位（gamepad/mouse）维持原语义恒定通告（复核回归项：不得顺带删除）。
        // 4K 能力位按硬解 areSizeAndRateSupported 精确判定（DisplayCaps）。
        val uhd = com.lanscreen.tv.media.DisplayCaps.hardwareSupports(3840, 2160, 30)
        val uhd60 = uhd && com.lanscreen.tv.media.DisplayCaps.hardwareSupports(3840, 2160, 60)
        tvCaps(
            h265 = hwH265Supported(),
            h264 = hwH264Supported(),
            gamepad = true,
            wideRes = hwH265Supported(),
            lowLatency = true,
            mouse = true,
            audio = com.lanscreen.tv.media.AudioPlayer.probeOpusDecoder(),
            uhd = uhd,
            uhd60 = uhd60,
        )
    }

    /** 最高可投屏输出模式（HELLO 0x002B 上报；硬解 4K 优先于 UI 帧缓冲模式） */
    private val displayMode: com.lanscreen.tv.media.DisplayCaps.Mode? by lazy {
        com.lanscreen.tv.media.DisplayCaps.castMode()
    }

    private fun hwH264Supported(): Boolean = probeHardware("video/avc")
    private fun hwH265Supported(): Boolean = probeHardware("video/hevc")

    /** 复用 VideoDecoder 的硬解探测（static，已按 hw 过滤）；不持有 VideoDecoder 实例 */
    private fun probeHardware(mime: String): Boolean =
        com.lanscreen.tv.media.VideoDecoder.probeHardwareDecoder(mime)

    // ================= 建立连接与握手 =================

    /**
     * 发起连接并走完整握手到 AUTH_OK（或停在需要 UI 确认的节点）。
     * 需要用户确认（指纹/配对码）时返回 pending 标记；调用方通过事件与 confirm* 方法交互。
     */
    suspend fun start(device: DeviceInfo, videoPort: Int = localVideoPort) {
        closedByUs = false
        consecutiveGcmFailures = 0
        currentDevice = device
        Log.i(TAG, "start: connect 前 → ${device.host}:${device.controlPort}")
        conn.connect(device.host, device.controlPort)
        Log.i(TAG, "start: connect 后 成功")
        conn.setSoTimeout(PAIRING_READ_TIMEOUT_MS)   // 覆盖人工确认等待（PC 弹窗 60s + TV 指纹确认）
        _connected.value = true

        // --- HELLO（明文帧 seq=0，与规范/向量一致）---
        Log.i(TAG, "start: identityKeyPair 前")
        val identityPair = pinStore.identityKeyPair()
        Log.i(TAG, "start: identityKeyPair 后 privAlg=${identityPair.private.algorithm} ephemeral=${pinStore.isEphemeral()}")
        // 公钥 65B 非压缩编码同时用于日志与 HELLO，避免二次推导
        val identityPub65 = Crypto.encodePublicKey(EcKeys.publicFromPrivate(identityPair.private))
        Log.i(TAG, "start: 身份公钥编码后 pubLen=${identityPub65.size}")

        hs = HandshakeState()
        hs.initHello(pinStore.deviceId(), identityPair.private, videoPort)
        Log.i(TAG, "start: initHello 后 deviceIdLen=${hs.deviceId.size} ephPubLen=${hs.ephPub65.size} nonceLen=${hs.nonceC.size}")
        crypto.hs = hs
        crypto.beginPairEpoch()
        Log.i(TAG, "start: beginPairEpoch 后")

        val helloBody = Tlv.buildTlv {
            Tlv.u16(it, Protocol.TAG_PROTO_MIN, Protocol.PROTO_MIN)
            Tlv.u16(it, Protocol.TAG_PROTO_MAX, Protocol.PROTO_MAX)
            Tlv.write(it, Protocol.TAG_DEVICE_ID, hs.deviceId)
            Tlv.write(it, Protocol.TAG_EPH_PUB, hs.ephPub65)
            Tlv.write(it, Protocol.TAG_NONCE, hs.nonceC)
            Tlv.u16(it, Protocol.TAG_MEDIA_PORT, videoPort)
            Tlv.write(it, Protocol.TAG_IDENTITY_PUB, identityPub65)
            Tlv.u64(it, Protocol.TAG_CAPS, caps)
            // 显示模式（0x002B，可选）：u16 宽 || u16 高 || u16 刷新率（LE）
            displayMode?.let { m ->
                val mode = java.nio.ByteBuffer.allocate(6).order(java.nio.ByteOrder.LITTLE_ENDIAN)
                mode.putShort(m.width.toShort()).putShort(m.height.toShort()).putShort(m.hz.toShort())
                Tlv.write(it, Protocol.TAG_DISPLAY_MODE, mode.array())
            }
        }
        Log.i(TAG, "start: writeFrame 前 type=0x${Integer.toHexString(Protocol.MSG_HELLO)} bodyLen=${helloBody.size}")
        conn.writeFrame(ControlFrame(Protocol.MSG_HELLO, 0, 0, 0, helloBody, Protocol.PROTO_V1))
        Log.i(TAG, "start: writeFrame 后 成功")
        Log.i(TAG, "HELLO 已发送 → ${device.host}:${device.controlPort}")

        receiveLoop()
    }

    /**
     * 会话恢复：新 TCP 连接上直接发 RESUME_REQ（明文，因为新 epoch 密钥尚未建立）。
     * 服务端回 RESUME_OK（明文，携带 nonceS2），随后双方按 nonceC3||nonceS2 派生新会话密钥。
     */
    suspend fun startResume(device: DeviceInfo, token: ByteArray, nonceC3: ByteArray,
                            videoPort: Int = localVideoPort,
                            protoVersion: Int = Protocol.PROTO_V1): Boolean {
        val psk = (if (device.id.isNotEmpty() && !device.id.startsWith("manual-"))
            pinStore.loadPsk(device.id) else null) ?: pinStore.loadPsk()
        if (psk == null || token.size != 16 || nonceC3.size != 16) return false
        closedByUs = false
        consecutiveGcmFailures = 0
        currentDevice = device
        conn.connect(device.host, device.controlPort)
        conn.setSoTimeout(10_000)
        _connected.value = true

        hs = HandshakeState()
        // RESUME 沿用已保存的会话版本（默认 1）；RESUME_REQ/RESUME_OK 明文头版本与后续密钥派生都按它
        hs.initResume(pinStore.deviceId(), psk, nonceC3, videoPort, protoVersion)
        crypto.hs = hs
        crypto.beginPairEpoch()
        crypto.beginSessionEpoch()

        val body = Tlv.buildTlv {
            Tlv.write(it, Protocol.TAG_RESUME_TOKEN, token)
            Tlv.write(it, Protocol.TAG_NONCE, nonceC3)
        }
        conn.writeFrame(ControlFrame(Protocol.MSG_RESUME_REQ, 0, 0, 0, body, hs.protoVersion))
        Log.i(TAG, "RESUME_REQ 已发送 → ${device.host}:${device.controlPort}")
        receiveLoop()
        return true
    }

    // ================= 接收循环 =================

    private fun receiveLoop() {
        receiveJob?.cancel()
        receiveJob = scope.launch {
            try {
                while (isActive && _connected.value) {
                    val frame = try {
                        conn.readFrame()
                    } catch (e: Exception) {
                        if (!closedByUs) {
                            Log.w(TAG, "接收循环读帧失败: ${e.javaClass.name}: ${e.message}")
                            _events.emit(ControlEvent.Disconnected)
                        }
                        break
                    }
                    handleFrame(frame)
                }
            } catch (e: Exception) {
                Log.w(TAG, "接收循环异常", e)
                if (!closedByUs) _events.emit(ControlEvent.Disconnected)
            }
        }
    }

    private suspend fun handleFrame(frame: ControlFrame) {
        when (frame.type) {
            Protocol.MSG_HELLO_ACK -> onHelloAck(frame)
            Protocol.MSG_PAIR_RESULT -> onPairResult(frame)
            Protocol.MSG_AUTH_FAIL -> onAuthFail(frame)
            Protocol.MSG_AUTH_OK -> onAuthOk(frame)
            Protocol.MSG_STREAM_CONFIG_ACK -> onStreamConfigAck(frame)
            Protocol.MSG_STREAM_START -> {
                val m = parsePlain(plainOf(frame))
                val tag = m[Protocol.TAG_SESSION_TAG]?.asInt() ?: hs.sessionTag
                _events.emit(ControlEvent.StreamStart(tag))
                emitStreamParamsUpdate(m, tag)
            }
            Protocol.MSG_LAYOUT_UPDATE -> {
                val m = parsePlain(plainOf(frame))
                val state = m[Protocol.TAG_SOURCE_STATE]?.asInt() ?: 1
                val reason = m[Protocol.TAG_SOURCE_REASON]?.asInt() ?: 0
                _events.emit(ControlEvent.LayoutUpdate(state, reason))
            }
            Protocol.MSG_STATS_SNAPSHOT -> _events.emit(ControlEvent.StatsSnapshot(parsePlain(plainOf(frame))))
            Protocol.MSG_PING -> onPing(frame)
            Protocol.MSG_PONG -> onPong(frame)
            Protocol.MSG_RESUME_OK -> onResumeOk(frame)
            Protocol.MSG_ERROR -> {
                // 错误帧可能出现在任意相位：AUTH_OK 前用配对密钥加密，之后用会话密钥。
                // 不能一律走 plainOf（会话密钥），否则配对阶段的服务端错误无法解出，只剩 Disconnected。
                val plain = try {
                    when {
                        !frame.isEncrypted() -> frame.body
                        hs.sessionKeys == null -> crypto.decryptPair(frame)
                        else -> crypto.decryptCtrl(frame)
                    }
                } catch (t: Exception) {
                    Log.w(TAG, "ERROR 帧解密失败（相位=${hs.sessionKeys != null}）: ${t.javaClass.name}: ${t.message}")
                    frame.body
                }
                // 解不开时 plain 是原始密文，TLV 解析会越界；必须容错，
                // 否则一条畸形/加密的 ERROR 帧会把接收循环整个带崩（真机现象：连接断开）。
                val m = try {
                    parsePlain(plain)
                } catch (t: Exception) {
                    Log.w(TAG, "ERROR 帧 TLV 解析失败（可能为密文或畸形）: ${t.message}")
                    emptyMap<Int, com.lanscreen.tv.proto.Tlv.Entry>()
                }
                val code = m[Protocol.TAG_ERROR_CODE]?.asInt() ?: 0
                val text = m[Protocol.TAG_ERROR_TEXT]?.asString() ?: ""
                Log.e(TAG, "收到服务器 ERROR code=0x${Integer.toHexString(code)}: $text")
                _events.emit(ControlEvent.Error(code, text))
            }
            else -> {
                // 未知消息跳过（协议允许前向兼容）
                Log.d(TAG, "未处理消息 type=0x${Integer.toHexString(frame.type)}")
            }
        }
    }

    /** 认证后消息一律密文；未加密帧只在明文阶段允许。解密失败按 GCM 失败计数处理。 */
    private suspend fun plainOf(frame: ControlFrame): ByteArray {
        if (!frame.isEncrypted()) return frame.body
        return try {
            val p = crypto.decryptCtrl(frame)
            consecutiveGcmFailures = 0
            p
        } catch (e: Exception) {
            consecutiveGcmFailures += 1
            Log.w(TAG, "控制帧解密失败 (${consecutiveGcmFailures}/${MAX_CONSECUTIVE_GCM_FAILURES}) type=0x${Integer.toHexString(frame.type)}")
            if (consecutiveGcmFailures >= MAX_CONSECUTIVE_GCM_FAILURES) {
                // 规范 §3.1：连续 8 次 GCM 失败视为协议攻击 → 断开（0x1005 AUTH_FAILED）
                try { sendPlainError(Protocol.ERR_AUTH_FAILED, "连续 GCM 校验失败") } catch (_: Exception) {}
                close()
            }
            throw ProtocolException("控制帧解密失败")
        }
    }

    /** STREAM_CONFIG_ACK：以服务端实际生效值为准 */
    private suspend fun onStreamConfigAck(frame: ControlFrame) {
        val plain = try {
            plainOf(frame)
        } catch (e: Exception) {
            _events.emit(ControlEvent.Error(Protocol.ERR_MALFORMED, "CONFIG_ACK 解密失败")); return
        }
        val m = parsePlain(plain)
        val codec = m[Protocol.TAG_CODEC]?.asInt() ?: 0
        val width = m[Protocol.TAG_WIDTH]?.asInt() ?: 0
        val height = m[Protocol.TAG_HEIGHT]?.asInt() ?: 0
        val fps = m[Protocol.TAG_FPS]?.asInt() ?: 0
        val bitrate = m[Protocol.TAG_BITRATE_KBPS]?.asInt() ?: 0
        val audio = (m[Protocol.TAG_AUDIO]?.asInt() ?: 0) != 0
        _events.emit(
            ControlEvent.StreamConfigAck(
                codec = codec, width = width, height = height, fps = fps,
                bitrateKbps = bitrate, audio = audio,
            )
        )
        emitStreamParamsUpdate(m, hs.sessionTag)
    }

    /** 从 STREAM_CONFIG_ACK / STREAM_START 的 TLV 中提取流参数并发出 V2 StreamParamsUpdate。 */
    private suspend fun emitStreamParamsUpdate(m: Map<Int, Tlv.Entry>, sessionTag: Int) {
        val width = m[Protocol.TAG_WIDTH]?.asInt() ?: 0
        val height = m[Protocol.TAG_HEIGHT]?.asInt() ?: 0
        if (width <= 0 || height <= 0) return
        _events.emit(
            ControlEvent.StreamParamsUpdate(
                sessionTag = sessionTag,
                codec = m[Protocol.TAG_CODEC]?.asInt() ?: 0,
                width = width,
                height = height,
                fps = m[Protocol.TAG_FPS]?.asInt() ?: 0,
                bitrateKbps = m[Protocol.TAG_BITRATE_KBPS]?.asInt() ?: 0,
                audio = (m[Protocol.TAG_AUDIO]?.asInt() ?: 0) != 0,
                qosAction = m[Protocol.TAG_QOS_ACTION]?.asInt() ?: 0,
                statsIntervalMs = m[Protocol.TAG_STATS_INTERVAL_MS]?.asInt() ?: 0,
            )
        )
    }

    // ---- HELLO_ACK：验签 + 指纹比对 + 派生 PSK ----
    private suspend fun onHelloAck(frame: ControlFrame) {
        val m = parsePlain(frame.body)
        // 缺省保守按 V1：旧对端/精简实现若省略 0x0002，绝不能静默协商成 V2
        val protoMin = m[Protocol.TAG_PROTO_MIN]?.asInt() ?: Protocol.PROTO_V1
        val protoMax = m[Protocol.TAG_PROTO_MAX]?.asInt() ?: Protocol.PROTO_V1
        if (protoMax < Protocol.PROTO_MIN || protoMin > Protocol.PROTO_MAX) {
            _events.emit(ControlEvent.Error(Protocol.ERR_UNSUPPORTED_VERSION, "协议版本不匹配"))
            return
        }
        // 规范 §12：取最高共同版本，而不是直接用服务端 protoMax
        val protoNegotiated = minOf(protoMax, Protocol.PROTO_MAX)
        val serverId = m[Protocol.TAG_DEVICE_ID]?.value ?: run {
            _events.emit(ControlEvent.Error(Protocol.ERR_MALFORMED, "HELLO_ACK 缺 server_id")); return
        }
        val serverEph = m[Protocol.TAG_EPH_PUB]?.value ?: run {
            _events.emit(ControlEvent.Error(Protocol.ERR_MALFORMED, "HELLO_ACK 缺 eph_pub")); return
        }
        val serverNonce = m[Protocol.TAG_NONCE]?.value ?: run {
            _events.emit(ControlEvent.Error(Protocol.ERR_MALFORMED, "HELLO_ACK 缺 nonce")); return
        }
        val policy = m[Protocol.TAG_PAIRING_POLICY]?.asInt() ?: Protocol.POLICY_SAS
        val serverIdentityPub65 = m[Protocol.TAG_IDENTITY_PUB]?.value ?: run {
            _events.emit(ControlEvent.Error(Protocol.ERR_MALFORMED, "HELLO_ACK 缺 identity_pub")); return
        }
        val sig64 = m[Protocol.TAG_IDENTITY_SIG]?.value ?: run {
            _events.emit(ControlEvent.Error(Protocol.ERR_MALFORMED, "HELLO_ACK 缺 identity_sig")); return
        }
        if (serverId.size != 16 || serverEph.size != 65 || serverNonce.size != 16 || serverIdentityPub65.size != 65) {
            _events.emit(ControlEvent.Error(Protocol.ERR_MALFORMED, "HELLO_ACK 字段长度非法")); return
        }
        serverPolicy = policy
        if (policy != Protocol.POLICY_SAS && policy != Protocol.POLICY_PIN) {
            // 规范 §2：不支持的服务端策略回 0x100C
            sendError(Protocol.ERR_POLICY_UNSUPPORTED, "不支持的配对策略")
            close()
            _events.emit(ControlEvent.Error(Protocol.ERR_POLICY_UNSUPPORTED, "不支持的配对策略"))
            return
        }

        // 1) 服务器临时公钥
        hs.setServerEphemeral(serverEph)

        // 2) transcript + 验签（ECDSA over transcript）
        val serverPub = try {
            Crypto.decodePublicKey(serverIdentityPub65)
        } catch (e: Exception) {
            _events.emit(ControlEvent.Error(Protocol.ERR_IDENTITY_MISMATCH, "服务器公钥非法")); return
        }
        hs.onHelloAck(serverId, serverPub, serverIdentityPub65, serverEph, serverNonce, policy, protoNegotiated)
        val sigOk = Crypto.verify(serverPub, hs.transcript, sig64)
        if (!sigOk) {
            _events.emit(ControlEvent.Error(Protocol.ERR_IDENTITY_MISMATCH, "服务器签名验证失败"))
            return
        }

        // 3) 指纹 = SHA-256(identity_pubS)。绝不信任报文自报的指纹：
        //    报文里若带 0x001E，必须与本地计算值一致；固定时也只保存本地计算值。
        val fpComputed = Crypto.fingerprint(serverIdentityPub65)
        val fpClaimed = m[Protocol.TAG_FINGERPRINT]?.value
        if (fpClaimed != null && !Crypto.constTimeEquals(fpClaimed, fpComputed)) {
            _events.emit(ControlEvent.Error(Protocol.ERR_IDENTITY_MISMATCH, "HELLO_ACK 自报指纹与身份公钥不符"))
            return
        }
        // 发现层预置指纹（ANNOUNCE/mDNS）交叉校验：不一致即阻断
        val expected = expectedFingerprint
        if (expected != null && expected.size == 32 && !Crypto.constTimeEquals(expected, fpComputed)) {
            _events.emit(ControlEvent.Error(Protocol.ERR_IDENTITY_MISMATCH, "电脑指纹与发现结果不一致"))
            return
        }

        // 4) TV 端信任锚：按 server_id 查找该 PC 的固定指纹；多 PC 各自独立
        val serverIdHex = Crypto.toHex(serverId)
        val pinnedFp = pinStore.pinnedPcFingerprint(serverIdHex)
            ?: pinStore.pinnedPcFingerprint()?.takeIf { pinStore.pinnedPcId() == serverIdHex }
        if (pinnedFp != null) {
            if (!Crypto.constTimeEquals(pinnedFp, fpComputed)) {
                _events.emit(ControlEvent.Error(Protocol.ERR_IDENTITY_MISMATCH, "电脑指纹不匹配"))
                return
            }
            // 指纹固定值只来自本地计算（pinPc 传入 fpComputed），server_id 已用于索引
            continueAfterTrust(serverId, fpComputed)
            return
        }

        // 首次连接（或首次连接这台 PC）：发事件等用户确认（继续流程由 confirmTrust 驱动）
        // 注意：配对页 C13 需要 FP-FULL（64 位 hex，8 组×8），不能传 fingerprintShort。
        _events.emit(ControlEvent.TrustPrompt(Crypto.toHex(fpComputed), currentDevice!!))
        Log.i(TAG, "HELLO_ACK 验签通过 → TrustPrompt fp=${Crypto.toHex(fpComputed).take(8)}…")
        pendingTrustFp = fpComputed
        pendingTrustServerId = serverId
        pendingTrustServerIdHex = serverIdHex
    }

    private var pendingTrustFp: ByteArray? = null
    private var pendingTrustServerId: ByteArray? = null
    private var pendingTrustServerIdHex: String = ""

    /** 用户确认指纹后继续：派生 PSK →（首次需配对 / 已配对直接 AUTH_REQ） */
    fun confirmTrust() {
        val fp = pendingTrustFp ?: return
        val serverId = pendingTrustServerId ?: return
        // 用户已确认：立刻固定**本地计算**的指纹（不是报文自报值）
        pinStore.pinPc(serverId, fp, currentDevice?.name ?: "PC")
        scope.launch { continueAfterTrust(serverId, fp) }
    }

    fun rejectTrust() {
        scope.launch {
            sendPlainError(Protocol.ERR_IDENTITY_MISMATCH, "TV 拒绝信任该电脑")
            close()
        }
    }

    private suspend fun continueAfterTrust(serverId: ByteArray, fp: ByteArray) {
        // 派生 PSK（已配对 PC 且指纹匹配时 combine 旧 PSK；否则首次配对）
        val serverIdHex = Crypto.toHex(serverId)
        val storedPsk = pinStore.loadPsk(serverIdHex)
        val pskForCombine = if (pinStore.hasPinnedPc(serverIdHex) &&
            Crypto.constTimeEquals(pinStore.pinnedPcFingerprint(serverIdHex) ?: ByteArray(0), fp)) storedPsk else null
        try {
            hs.derivePsk(pskForCombine)
            crypto.beginPairEpoch()
        } catch (e: Exception) {
            _events.emit(ControlEvent.Error(Protocol.ERR_AUTH_FAILED, "密钥派生失败: ${e.message}"))
            return
        }

        /// 规范 §6.3：6 位码永不上网，只在两端显示。SAS 两端比对；PIN 由 PC 显示、TV 输入。
        _events.emit(ControlEvent.PairingCode(hs.pairingCode(), hs.serverPolicy))

        if (pskForCombine == null) {
            // 首次配对
            if (hs.serverPolicy == Protocol.POLICY_PIN) {
                // PIN 模式：等待用户在 UI 输入并与本地派生码比对，收到后调 submitPin()
                return
            }
            // SAS：直接发 PAIR_CONFIRM（TV 已显示 6 位码供用户与 PC 屏幕比对）
            sendPairConfirm(sasAck = true)
        } else {
            // 已配对：直接 AUTH_REQ（规范 §3.2：仍使用配对密钥 C2S seq=2）
            crypto.prepareAuthReqSeq()
            sendAuthReq()
        }
    }

    /** PIN 模式：用户输入的 6 位码与本地派生码比对；一致才发 PAIR_CONFIRM。 */
    fun submitPin(pin: String) {
        val expected = hs.pairingCode()
        if (!expected.equals(pin.trim(), ignoreCase = false)) {
            // 本地拒绝，不发 PAIR_CONFIRM（规范 §6.7）
            scope.launch {
                _events.emit(ControlEvent.Error(Protocol.ERR_PAIRING_TIMEOUT, "PIN 码不一致，已拒绝配对"))
                sendPlainError(Protocol.ERR_PAIRING_TIMEOUT, "PIN 码不一致")
                close()
            }
            return
        }
        sendPairConfirm(sasAck = false)
    }

    // ---- PAIR_CONFIRM（配对密钥加密，C2S seq=1）----
    private fun sendPairConfirm(sasAck: Boolean) {
        // bodyWithoutProof：0003/0004/0005/0006/0007/000A/000E
        val bodyNoProof = Tlv.buildTlv {
            Tlv.write(it, Protocol.TAG_DEVICE_ID, hs.deviceId)
            Tlv.str(it, Protocol.TAG_DEVICE_NAME, android.os.Build.MODEL ?: "TV")
            Tlv.str(it, Protocol.TAG_MODEL, android.os.Build.MANUFACTURER ?: "")
            Tlv.str(it, Protocol.TAG_APP_VERSION, "1.0.0")
            Tlv.u16(it, Protocol.TAG_ANDROID_SDK, android.os.Build.VERSION.SDK_INT)
            Tlv.u64(it, Protocol.TAG_CAPS, caps)
            Tlv.u8(it, Protocol.TAG_SAS_ACK, if (sasAck) 1 else 0)
        }
        val proof = hs.pairProofC(bodyNoProof)
        val fullBody = bodyNoProof + Tlv.buildTlv { Tlv.write(it, Protocol.TAG_PROOF, proof) }
        writeSealed(Protocol.MSG_PAIR_CONFIRM, crypto.encryptPair(Protocol.MSG_PAIR_CONFIRM, fullBody))
    }

    // ---- PAIR_RESULT ----
    private suspend fun onPairResult(frame: ControlFrame) {
        if (!frame.isEncrypted()) {
            _events.emit(ControlEvent.Error(Protocol.ERR_AUTH_FAILED, "PAIR_RESULT 未加密")); return
        }
        val plain = try {
            crypto.decryptPair(frame)
        } catch (e: Exception) {
            _events.emit(ControlEvent.Error(Protocol.ERR_AUTH_FAILED, "PAIR_RESULT 解密失败")); return
        }
        val m = parsePlain(plain)
        // 验证 proofS（覆盖 body_without_proof）：从尾部剥离最后的 PROOF TLV（tag 0x000F, len 32）
        val proofEntry = m[Protocol.TAG_PROOF]
        val bodyWithoutProof = stripLastProof(plain)
        if (proofEntry == null || bodyWithoutProof == null ||
            !hs.verifyPairProofS(bodyWithoutProof, proofEntry.value)) {
            _events.emit(ControlEvent.Error(Protocol.ERR_AUTH_FAILED, "PAIR_RESULT proof 无效")); return
        }
        val trusted = m[Protocol.TAG_TRUSTED]?.asBool() ?: false
        // 保存 PSK；指纹与 server_id 已在 HELLO_ACK 阶段用本地计算值固定
        pinStore.savePsk(hs.psk, Crypto.toHex(hs.serverId))
        _events.emit(ControlEvent.PairResult(trusted))
        // 配对成功 → AUTH_REQ
        sendAuthReq()
    }

    // ---- AUTH_REQ（配对密钥加密，C2S seq=2）----
    private fun sendAuthReq() {
        val nonceC2 = ByteArray(16).also { SecureRandom().nextBytes(it) }
        pendingNonceC2 = nonceC2
        val body = Tlv.buildTlv {
            Tlv.write(it, Protocol.TAG_DEVICE_ID, hs.deviceId)
            Tlv.write(it, Protocol.TAG_NONCE, nonceC2)
            Tlv.u64(it, Protocol.TAG_CAPS, caps)
            Tlv.u16(it, Protocol.TAG_MEDIA_PORT, localVideoPort)
            Tlv.write(it, Protocol.TAG_PROOF, hs.authProof(nonceC2))
        }
        writeSealed(Protocol.MSG_AUTH_REQ, crypto.encryptPair(Protocol.MSG_AUTH_REQ, body))
    }
    private var pendingNonceC2: ByteArray? = null

    // ---- AUTH_FAIL ----
    private suspend fun onAuthFail(frame: ControlFrame) {
        // 有 PSK 时应加密；无 PSK 时明文。两种都尝试。
        val plain = if (frame.isEncrypted()) {
            try { crypto.decryptPair(frame) }
            catch (e: Exception) { frame.body }
        } else frame.body
        val m = parsePlain(plain)
        val code = m[Protocol.TAG_ERROR_CODE]?.asInt() ?: 0
        val text = m[Protocol.TAG_ERROR_TEXT]?.asString() ?: ""
        _events.emit(ControlEvent.Error(code, text))
    }

    // ---- AUTH_OK（会话密钥加密，S2C seq=1 新 epoch）----
    private suspend fun onAuthOk(frame: ControlFrame) {
        if (!frame.isEncrypted()) {
            _events.emit(ControlEvent.Error(Protocol.ERR_AUTH_FAILED, "AUTH_OK 未加密")); return
        }
        // ★ 必须先派生会话密钥，再用它解 AUTH_OK：AUTH_OK 就是新 epoch 的第一帧。
        try {
            hs.deriveSessionKeys(pendingNonceC2 ?: throw ProtocolException("缺少 nonceC2"))
            crypto.beginSessionEpoch()
        } catch (e: Exception) {
            _events.emit(ControlEvent.Error(Protocol.ERR_AUTH_FAILED, "会话密钥派生失败: ${e.message}")); return
        }
        val plain = try {
            crypto.decryptCtrl(frame)
        } catch (e: Exception) {
            _events.emit(ControlEvent.Error(Protocol.ERR_AUTH_FAILED, "AUTH_OK 解密失败")); return
        }
        val m = parsePlain(plain)
        val sessionId = m[Protocol.TAG_SESSION_ID]?.asInt() ?: 0
        val sessionTag = m[Protocol.TAG_SESSION_TAG]?.asInt() ?: 0
        val resumeToken = m[Protocol.TAG_RESUME_TOKEN]?.value ?: ByteArray(0)
        val feedbackPort = m[Protocol.TAG_FEEDBACK_PORT]?.asInt() ?: Protocol.PORT_FEEDBACK
        val heartbeatMs = m[Protocol.TAG_HEARTBEAT_MS]?.asInt() ?: 2000
        val capsGranted = m[Protocol.TAG_CAPS_GRANTED]?.asLong() ?: 0L

        hs.onAuthOk(sessionId, sessionTag, resumeToken, feedbackPort, heartbeatMs, capsGranted)

        lastPongElapsedMs = SystemClock.elapsedRealtime()
        heartbeatLevel = 0
        conn.setSoTimeout(SESSION_READ_TIMEOUT_MS)   // 配对完成，恢复常规读超时
        _events.emit(ControlEvent.AuthOk(sessionTag, feedbackPort, resumeToken))
        startHeartbeat(heartbeatMs)
    }

    // ---- RESUME_OK（明文，携带 nonceS2；随后派生新会话密钥）----
    private suspend fun onResumeOk(frame: ControlFrame) {
        if (frame.isEncrypted()) {
            _events.emit(ControlEvent.Error(Protocol.ERR_RESUME_EXPIRED, "RESUME_OK 应为明文（新密钥尚未建立）"))
            return
        }
        val m = parsePlain(frame.body)
        val nonceS2 = m[Protocol.TAG_NONCE]?.value
        if (nonceS2 == null || nonceS2.size != 16) {
            _events.emit(ControlEvent.Error(Protocol.ERR_RESUME_EXPIRED, "RESUME_OK 缺 nonceS2"))
            return
        }
        val newTag = m[Protocol.TAG_SESSION_TAG]?.asInt() ?: 0
        val feedbackPort = m[Protocol.TAG_FEEDBACK_PORT]?.asInt() ?: Protocol.PORT_FEEDBACK
        try {
            hs.deriveResumeSessionKeys(nonceS2)
            crypto.beginSessionEpoch()
        } catch (e: Exception) {
            _events.emit(ControlEvent.Error(Protocol.ERR_RESUME_EXPIRED, "恢复密钥派生失败"))
            return
        }
        hs.onAuthOk(m[Protocol.TAG_SESSION_ID]?.asInt() ?: 0, newTag, ByteArray(0),
            feedbackPort, m[Protocol.TAG_HEARTBEAT_MS]?.asInt() ?: 2000,
            m[Protocol.TAG_CAPS_GRANTED]?.asLong() ?: 0L)
        lastPongElapsedMs = SystemClock.elapsedRealtime()
        heartbeatLevel = 0
        conn.setSoTimeout(SESSION_READ_TIMEOUT_MS)
        _events.emit(ControlEvent.AuthOk(newTag, feedbackPort, ByteArray(0)))
        startHeartbeat(m[Protocol.TAG_HEARTBEAT_MS]?.asInt() ?: 2000)
    }

    // ---- 心跳：PING 2s；6s 无 PONG → DEGRADED；10s → SUSPENDED ----
    private suspend fun onPing(frame: ControlFrame) {
        // PING: 0x72 t0 → 回 PONG: t0/t1/t2（单调时钟微秒）
        val m = parsePlain(plainOf(frame))
        val t0 = m[Protocol.TAG_T0_US]?.asLong() ?: 0L
        val t1 = SystemClock.elapsedRealtimeNanos() / 1000
        val body = Tlv.buildTlv {
            Tlv.u64(it, Protocol.TAG_T0_US, t0)
            Tlv.u64(it, Protocol.TAG_T1_US, t1)
            Tlv.u64(it, Protocol.TAG_T2_US, SystemClock.elapsedRealtimeNanos() / 1000)
        }
        sendEncrypted(Protocol.MSG_PONG, body)
    }

    private suspend fun onPong(frame: ControlFrame) {
        val m = parsePlain(plainOf(frame))
        val t0 = m[Protocol.TAG_T0_US]?.asLong() ?: 0L
        val t1 = m[Protocol.TAG_T1_US]?.asLong() ?: 0L
        val t2 = m[Protocol.TAG_T2_US]?.asLong() ?: 0L
        val nowUs = SystemClock.elapsedRealtimeNanos() / 1000
        // RTT = (now - t0) - (t2 - t1)，全部使用单调时钟
        val rtt = ((nowUs - t0) - (t2 - t1)).coerceAtLeast(0) / 1000L
        lastPongElapsedMs = SystemClock.elapsedRealtime()
        if (heartbeatLevel != 0) {
            heartbeatLevel = 0
            _events.emit(ControlEvent.Heartbeat(0))
        }
        _events.emit(ControlEvent.Pong(rtt.toInt().coerceIn(0, 0xFFFF)))
    }

    private fun startHeartbeat(intervalMs: Int) {
        heartbeatJob?.cancel()
        heartbeatJob = scope.launch {
            while (isActive && _connected.value) {
                delay(intervalMs.toLong().coerceIn(1000, 5000))
                val t0 = SystemClock.elapsedRealtimeNanos() / 1000
                val body = Tlv.buildTlv { Tlv.u64(it, Protocol.TAG_T0_US, t0) }
                try {
                    sendEncrypted(Protocol.MSG_PING, body)
                } catch (e: Exception) {
                    break
                }
            }
        }
        watchdogJob?.cancel()
        watchdogJob = scope.launch {
            while (isActive && _connected.value) {
                delay(500)
                val silent = SystemClock.elapsedRealtime() - lastPongElapsedMs
                val level = when {
                    silent >= HEARTBEAT_SUSPENDED_MS -> 2
                    silent >= HEARTBEAT_DEGRADED_MS -> 1
                    else -> 0
                }
                if (level != heartbeatLevel) {
                    heartbeatLevel = level
                    _events.emit(ControlEvent.Heartbeat(level))
                }
            }
        }
    }

    // ================= 上行消息 API =================

    /** STREAM_CONFIG：请求画质 */
    fun sendStreamConfig(config: StreamConfig) {
        val body = Tlv.buildTlv { config.encodeTlv(it) }
        sendEncrypted(Protocol.MSG_STREAM_CONFIG, body)
    }

    /** STATS_REPORT：TV→PC 统计（0060-0069） */
    fun sendStatsReport(intervalMs: Int, recv: Long, lost: Long, recovered: Long,
                        decodeAvg: Int, decodeMax: Int, fps: Int, jitterMs: Int, rttMs: Int, bufferMs: Int) {
        val body = Tlv.buildTlv {
            Tlv.u16(it, Protocol.TAG_INTERVAL_MS, intervalMs)
            Tlv.u32(it, Protocol.TAG_RECV_PACKETS, recv)
            Tlv.u32(it, Protocol.TAG_LOST_PACKETS, lost)
            Tlv.u32(it, Protocol.TAG_RECOVERED_PACKETS, recovered)
            Tlv.u16(it, Protocol.TAG_DECODE_MS_AVG, decodeAvg)
            Tlv.u16(it, Protocol.TAG_DECODE_MS_MAX, decodeMax)
            Tlv.u16(it, Protocol.TAG_RENDER_FPS, fps)
            Tlv.u16(it, Protocol.TAG_JITTER_MS, jitterMs)
            Tlv.u16(it, Protocol.TAG_RTT_MS, rttMs)
            Tlv.u16(it, Protocol.TAG_BUFFER_MS, bufferMs)
        }
        sendEncrypted(Protocol.MSG_STATS_REPORT, body)
    }

    /** INPUT_EVENT（遥控器/鼠标/手柄回传） */
    fun sendInputEvent(kind: Int, action: Int, keyCode: Int, scanCode: Int,
                       xNorm: Int = 0xFFFF, yNorm: Int = 0xFFFF,
                       buttons: Int = 0, wheel: Int = 0, modifiers: Int = 0,
                       text: String = "", clientTsUs: Long = 0, inputSeq: Int = 0) {
        val body = Tlv.buildTlv {
            Tlv.u8(it, Protocol.TAG_INPUT_KIND, kind)
            Tlv.u8(it, Protocol.TAG_INPUT_ACTION, action)
            Tlv.u16(it, Protocol.TAG_KEY_CODE, keyCode)
            Tlv.u16(it, Protocol.TAG_SCAN_CODE, scanCode)
            Tlv.u16(it, Protocol.TAG_X_NORM, xNorm)
            Tlv.u16(it, Protocol.TAG_Y_NORM, yNorm)
            Tlv.u8(it, Protocol.TAG_BUTTONS, buttons)
            Tlv.i16(it, Protocol.TAG_WHEEL, wheel)
            Tlv.u8(it, Protocol.TAG_MODIFIERS, modifiers)
            if (text.isNotEmpty()) Tlv.str(it, Protocol.TAG_TEXT, text)
            Tlv.u32(it, Protocol.TAG_CLIENT_TS, clientTsUs)
            Tlv.u32(it, Protocol.TAG_INPUT_SEQ, inputSeq)
        }
        sendEncrypted(Protocol.MSG_INPUT_EVENT, body)
    }

    /** KEYFRAME_REQ TCP 回退 */
    fun sendKeyframeReq(reason: Int) {
        val body = Tlv.buildTlv { Tlv.u8(it, Protocol.TAG_REASON, reason) }
        sendEncrypted(Protocol.MSG_KEYFRAME_REQ, body)
    }

    /** NACK TCP 回退 */
    fun sendNack(frameId: Int, bitmap: ByteArray) {
        val body = Tlv.buildTlv {
            Tlv.u32(it, Protocol.TAG_FRAME_ID, frameId)
            Tlv.write(it, Protocol.TAG_FRAG_BITMAP, bitmap)
        }
        sendEncrypted(Protocol.MSG_NACK, body)
    }

    /** RESUME_REQ（重连恢复）：新 epoch 密钥尚未建立，必须明文发送（token 一次性、≤30s）。 */
    fun sendResumeReq(token: ByteArray, nonceC3: ByteArray) {
        val body = Tlv.buildTlv {
            Tlv.write(it, Protocol.TAG_RESUME_TOKEN, token)
            Tlv.write(it, Protocol.TAG_NONCE, nonceC3)
        }
        conn.writeFrame(ControlFrame(Protocol.MSG_RESUME_REQ, 0, 0, 0, body, hs.protoVersion))
    }

    /** DISCONNECT（reason 取值见 spec/tags.md；0 未定义，默认用 0x2003 网络错误） */
    fun sendDisconnect(reason: Int = Protocol.ERR_NETWORK, text: String = "") {
        val body = Tlv.buildTlv {
            Tlv.u8(it, Protocol.TAG_REASON, reason)
            if (text.isNotEmpty()) Tlv.str(it, Protocol.TAG_ERROR_TEXT, text)
        }
        try { sendEncrypted(Protocol.MSG_DISCONNECT, body) } catch (_: Exception) {}
    }

    /** ERROR（TV→PC；会话密钥未就绪时明文，status 携带错误码） */
    fun sendError(code: Int, text: String) {
        try {
            if (hs.sessionKeys != null) sendEncrypted(Protocol.MSG_ERROR, Tlv.buildTlv {
                Tlv.u16(it, Protocol.TAG_ERROR_CODE, code)
                Tlv.str(it, Protocol.TAG_ERROR_TEXT, text)
            }, status = code)
            else sendPlainError(code, text)
        } catch (_: Exception) {}
    }

    private fun sendPlainError(code: Int, text: String) {
        val body = Tlv.buildTlv {
            Tlv.u16(it, Protocol.TAG_ERROR_CODE, code)
            Tlv.str(it, Protocol.TAG_ERROR_TEXT, text)
        }
        // HELLO/HELLO_ACK 之后所有控制帧 version = 会话协商版本（未协商时 default 1）
        conn.writeFrame(ControlFrame(Protocol.MSG_ERROR, 0, 0, code, body, hs.protoVersion))
    }

    private fun sendEncrypted(type: Int, tlvBody: ByteArray, status: Int = 0) {
        writeSealed(type, crypto.encryptCtrl(type, tlvBody, status))
    }

    /** 用 Sealed 中的真实 seq/flags/status/version 写出帧（与加密时的 AAD 完全一致）。 */
    private fun writeSealed(type: Int, sealed: ControlCrypto.Sealed) {
        conn.writeFrame(ControlFrame(type, sealed.seq, sealed.flags, sealed.status, sealed.body, sealed.version))
    }

    // ================= 工具 =================

    /** 解析 TLV body（明文） */
    private fun parsePlain(body: ByteArray): Map<Int, Tlv.Entry> =
        Tlv.toMap(Tlv.parse(body))

    /** 从完整 body 中剥离 PROOF TLV（证明覆盖 body_without_proof） */
    private fun stripLastProof(body: ByteArray): ByteArray? {
        // PROOF 是最后一个 TLV：tag u16=0x000F，len u16=32
        if (body.size < 4 + 32) return null
        val tail = body.size - 4 - 32
        val tag = (body[tail].toInt() and 0xFF) or ((body[tail + 1].toInt() and 0xFF) shl 8)
        val len = (body[tail + 2].toInt() and 0xFF) or ((body[tail + 3].toInt() and 0xFF) shl 8)
        return if (tag == Protocol.TAG_PROOF && len == 32) body.copyOfRange(0, tail) else null
    }

    fun close() {
        closedByUs = true
        _connected.value = false
        try { conn.close() } catch (_: Exception) {}
        receiveJob?.cancel()
        heartbeatJob?.cancel()
        watchdogJob?.cancel()
        // 释放协程作用域，避免每次重连泄漏 IO scope + 永不结束的 collect
        scope.cancel()
    }
}
