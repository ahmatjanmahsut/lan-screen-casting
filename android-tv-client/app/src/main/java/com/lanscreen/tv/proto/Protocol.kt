package com.lanscreen.tv.proto

/**
 * LanScreen 私有二进制协议 —— 常量定义
 * 与 shared-protocol/spec/protocol.md v1.1 保持一致。
 * 所有定长整数 little-endian；字符串 UTF-8；布尔 u8。
 */
object Protocol {
    // ---- 协议版本 ----
    // PROTO_V1/PROTO_V2 = 具体版本；PROTO_MIN/PROTO_MAX = 支持范围（用于 HELLO TLV 协商）。
    const val PROTO_V1: Int = 1
    const val PROTO_V2: Int = 2
    const val PROTO_MIN: Int = 1
    const val PROTO_MAX: Int = 2

    // ---- 端口（见 spec/ports.md）----
    const val PORT_DISCOVERY = 47820   // UDP 发现
    const val PORT_CONTROL = 47821     // TCP 控制
    const val PORT_VIDEO = 47822       // UDP 视频（PC→TV，TV 通告 media_port）
    const val PORT_AUDIO = 47823       // UDP 音频
    const val PORT_FEEDBACK = 47824    // UDP 反馈 NACK/关键帧

    // ---- 控制帧 ----
    const val CTRL_MAGIC: Int = 0x4C53           // ASCII "LS"
    const val CTRL_HEADER_LEN = 16
    const val MAX_CTRL_BODY = 1 shl 20           // 单消息 1 MiB
    const val REPLAY_WINDOW = 64                 // 控制 seq 滑窗

    // 控制帧 flags
    const val FLAG_ENCRYPTED = 1
    const val FLAG_ACK_REQ = 2
    const val FLAG_REPLY = 4

    // ---- 媒体包 ----
    const val MEDIA_MAGIC: Int = 0x5653          // ASCII "VS"
    const val MEDIA_HEADER_LEN = 24
    const val MEDIA_MAX_PAYLOAD = 1440           // 避免IP分片（24B 头 + 16B GCM）
    const val FRAG_SIZE = 1400                   // 单分片载荷上限（1500 MTU 留余量）
    const val VIDEO_REPLAY_WINDOW = 8192         // 视频重放窗口（包）
    const val AUDIO_REPLAY_WINDOW = 2048         // 音频重放窗口（包）
    const val FRAME_REORDER_WINDOW = 64          // 帧重排窗口
    const val MAX_FRAG_COUNT = 8192              // 单帧上限 8MB

    // 媒体 flags
    const val MFLAG_KEYFRAME = 1
    const val MFLAG_CONFIG = 2
    const val MFLAG_MARKER = 4
    const val MFLAG_RETRANSMIT = 8
    const val MFLAG_ENCRYPTED = 16
    // bit7：FEC parity 包（载荷不是媒体分片，见协议 V2 §5）
    const val MFLAG_FEC = 0x80
    // bits5-6 payloadType（bit7 为 FEC，不能并入 payloadType 位域）
    const val MFLAG_PAYLOAD_SHIFT = 5
    const val MFLAG_PAYLOAD_MASK = 0x03
    const val PAYLOAD_H264 = 1
    const val PAYLOAD_H265 = 2
    const val PAYLOAD_OPUS = 3

    // ---- 反馈包（UDP 47824）----
    const val FEEDBACK_MAGIC: Int = 0x4C46       // ASCII "LF"
    const val FEEDBACK_HEADER_LEN = 20
    const val FEEDBACK_HMAC_LEN = 8
    const val FEEDBACK_MAX_PACKET = 512
    const val FEEDBACK_TYPE_NACK = 1
    const val FEEDBACK_TYPE_KEYFRAME = 2
    const val FEEDBACK_TYPE_STATS = 3

    // ---- 发现包（UDP 47820）----
    const val DISC_MAGIC = 0x4C534431L           // "LSD1"
    const val DISC_HEADER_LEN = 12
    const val DISC_TYPE_PROBE = 1
    const val DISC_TYPE_ANNOUNCE = 2
    const val DISC_TYPE_BYE = 3

    // ---- 控制消息类型 ----
    const val MSG_HELLO = 0x01
    const val MSG_HELLO_ACK = 0x02
    const val MSG_PAIR_CONFIRM = 0x03
    const val MSG_PAIR_RESULT = 0x04
    const val MSG_AUTH_REQ = 0x05
    const val MSG_AUTH_OK = 0x06
    const val MSG_AUTH_FAIL = 0x07
    const val MSG_STREAM_CONFIG = 0x10
    const val MSG_STREAM_CONFIG_ACK = 0x11
    const val MSG_STREAM_START = 0x12
    const val MSG_STREAM_STOP = 0x13
    const val MSG_KEYFRAME_REQ = 0x14
    const val MSG_NACK = 0x15
    const val MSG_STATS_REPORT = 0x16
    const val MSG_STATS_SNAPSHOT = 0x17
    const val MSG_INPUT_EVENT = 0x18
    const val MSG_INPUT_ACK = 0x19
    const val MSG_CLIPBOARD = 0x1A
    const val MSG_LAYOUT_UPDATE = 0x1B
    const val MSG_LAYOUT_ACK = 0x1C
    const val MSG_PING = 0x20
    const val MSG_PONG = 0x21
    const val MSG_RESUME_REQ = 0x22
    const val MSG_RESUME_OK = 0x23
    const val MSG_DISCONNECT = 0x24
    const val MSG_ERROR = 0x7F

    // ---- TLV 标签 ----
    // 身份/握手
    const val TAG_PROTO_MIN = 0x0001
    const val TAG_PROTO_MAX = 0x0002
    const val TAG_DEVICE_ID = 0x0003
    const val TAG_DEVICE_NAME = 0x0004
    const val TAG_MODEL = 0x0005
    const val TAG_APP_VERSION = 0x0006
    const val TAG_ANDROID_SDK = 0x0007
    const val TAG_EPH_PUB = 0x0008
    const val TAG_NONCE = 0x0009
    const val TAG_CAPS = 0x000A
    const val TAG_TRUSTED = 0x000B
    const val TAG_CONSENT = 0x000C
    const val TAG_PAIRING_POLICY = 0x000D
    const val TAG_SAS_ACK = 0x000E
    const val TAG_PROOF = 0x000F
    const val TAG_SESSION_ID = 0x0010
    const val TAG_SESSION_TAG = 0x0011
    const val TAG_RESUME_TOKEN = 0x0012
    const val TAG_HEARTBEAT_MS = 0x0013
    const val TAG_SERVER_TIME_MS = 0x0014
    const val TAG_MEDIA_PORT = 0x0015
    const val TAG_ERROR_CODE = 0x0016
    const val TAG_ERROR_TEXT = 0x0017
    const val TAG_RETRY_AFTER_MS = 0x0018
    const val TAG_MAX_BITRATE = 0x0019
    const val TAG_CAPS_GRANTED = 0x001A
    const val TAG_IDR_PENDING = 0x001B
    const val TAG_IDENTITY_PUB = 0x001C
    const val TAG_IDENTITY_SIG = 0x001D
    const val TAG_FINGERPRINT = 0x001E
    const val TAG_FEEDBACK_PORT = 0x001F
    // TV 显示模式（HELLO 可选）：u16 宽 || u16 高 || u16 刷新率（LE，6B）
    const val TAG_DISPLAY_MODE = 0x002B
    // 流配置
    const val TAG_CODEC = 0x0020
    const val TAG_WIDTH = 0x0021
    const val TAG_HEIGHT = 0x0022
    const val TAG_FPS = 0x0023
    const val TAG_BITRATE_KBPS = 0x0024
    const val TAG_GOP_MS = 0x0025
    const val TAG_RC_MODE = 0x0026
    const val TAG_QUALITY = 0x0027
    const val TAG_AUDIO = 0x0028
    const val TAG_SCALE_MODE = 0x0029
    const val TAG_ROTATION = 0x002A
    // NACK
    const val TAG_FRAME_ID = 0x0030
    const val TAG_FRAG_BITMAP = 0x0031
    const val TAG_REASON = 0x0032
    // 输入
    const val TAG_INPUT_KIND = 0x0040
    const val TAG_INPUT_ACTION = 0x0041
    const val TAG_KEY_CODE = 0x0042
    const val TAG_SCAN_CODE = 0x0043
    const val TAG_X_NORM = 0x0044
    const val TAG_Y_NORM = 0x0045
    const val TAG_BUTTONS = 0x0046
    const val TAG_WHEEL = 0x0047
    const val TAG_MODIFIERS = 0x0048
    const val TAG_TEXT = 0x0049
    const val TAG_CLIENT_TS = 0x004A
    const val TAG_INPUT_SEQ = 0x004B
    // 布局/源
    const val TAG_TARGET_ID = 0x0050
    const val TAG_RECT_X = 0x0051
    const val TAG_RECT_Y = 0x0052
    const val TAG_RECT_W = 0x0053
    const val TAG_RECT_H = 0x0054
    const val TAG_SOURCE_KIND = 0x0055
    const val TAG_SOURCE_ID = 0x0056
    const val TAG_SOURCE_RECT = 0x0057
    const val TAG_SOURCE_STATE = 0x0058
    const val TAG_SOURCE_REASON = 0x0059
    // 统计
    const val TAG_INTERVAL_MS = 0x0060
    const val TAG_RECV_PACKETS = 0x0061
    const val TAG_LOST_PACKETS = 0x0062
    const val TAG_RECOVERED_PACKETS = 0x0063
    const val TAG_DECODE_MS_AVG = 0x0064
    const val TAG_DECODE_MS_MAX = 0x0065
    const val TAG_RENDER_FPS = 0x0066
    const val TAG_JITTER_MS = 0x0067
    const val TAG_RTT_MS = 0x0068
    const val TAG_BUFFER_MS = 0x0069
    const val TAG_SEND_KBPS = 0x006A
    const val TAG_ENCODER_MS = 0x006B
    const val TAG_QUEUE_MS = 0x006C
    // 杂项
    const val TAG_MIME = 0x0070
    const val TAG_DATA = 0x0071
    const val TAG_T0_US = 0x0072
    const val TAG_T1_US = 0x0073
    const val TAG_T2_US = 0x0074
    const val TAG_CLIPBOARD_MODE = 0x0075
    // V2：STATS_REPORT 周期 / 编码器实际输出码率 / 流内动态降级标志
    const val TAG_STATS_INTERVAL_MS = 0x0076
    const val TAG_ENCODER_OUT_KBPS = 0x0077
    const val TAG_QOS_ACTION = 0x0079

    // ---- TLV 解析上限 ----
    const val MAX_TLV_COUNT = 128
    const val MAX_TLV_NESTING = 4

    // ---- 错误码 ----
    const val ERR_UNSUPPORTED_VERSION = 0x1001
    const val ERR_MALFORMED = 0x1002
    const val ERR_CONSENT_DENIED = 0x1003
    const val ERR_PAIRING_TIMEOUT = 0x1004
    const val ERR_AUTH_FAILED = 0x1005
    const val ERR_DEVICE_BLOCKED = 0x1006
    const val ERR_SERVER_BUSY = 0x1007
    const val ERR_UNSUPPORTED_CODEC = 0x1008
    const val ERR_INVALID_STATE = 0x1009
    const val ERR_RATE_LIMITED = 0x100A
    const val ERR_RESUME_EXPIRED = 0x100B
    const val ERR_POLICY_UNSUPPORTED = 0x100C
    const val ERR_IDENTITY_MISMATCH = 0x100D
    const val ERR_CAPTURE_FAILED = 0x2001
    const val ERR_ENCODER_FAILED = 0x2002
    const val ERR_NETWORK = 0x2003
    const val ERR_DECODER_FAILED = 0x2004
    const val ERR_SOURCE_LOST = 0x2005
    const val ERR_INPUT_DENIED = 0x2006
    const val ERR_CAPACITY = 0x2007
    const val ERR_PORT_CONFLICT = 0x2008

    // ---- 能力位 ----
    const val CAP_H264_DEC = 1L shl 0
    const val CAP_H265_DEC = 1L shl 1
    const val CAP_AUDIO_OPUS = 1L shl 4
    const val CAP_INPUT_GAMEPAD = 1L shl 5
    const val CAP_STATS_OVERLAY = 1L shl 7
    const val CAP_RES_1440P = 1L shl 8
    const val CAP_RES_2160P = 1L shl 9
    const val CAP_LOW_LATENCY_DEC = 1L shl 10
    const val CAP_MOUSE_MODE = 1L shl 11
    const val CAP_UHD_60 = 1L shl 12
    const val CAP_PIN_PAIRING = 1L shl 16
    /** V2 传输特性：FEC / STATS_FAST / RETRANSMIT 掩码 AAD / sendTs 64 位扩展 */
    const val CAP_V2_FEATURES = 1L shl 17

    // ---- 配对策略 ----
    const val POLICY_SAS = 1
    const val POLICY_PIN = 2

    // ---- HKDF info 串（与 C++ 端一致）----
    const val TRANSCRIPT_PREFIX = "LanScreen/1"
    const val INFO_PSK = "LanScreen-PSK-v1"
    const val INFO_PSK_COMBINE = "LanScreen-PSK-Combine-v1"
    const val INFO_PAIR = "LanScreen-Pair-v1"
    const val INFO_SESSION = "LanScreen-Session-v1"
    const val INFO_SESSION_V2 = "LanScreen-Session-v2"
    const val HMAC_PAIR_CONTEXT_CLIENT = "LSPAIR1/client"
    const val HMAC_PAIR_CONTEXT_SERVER = "LSPAIR1/server"
    const val HMAC_AUTH_CONTEXT = "LSAUTH1"

    // ---- 会话密钥布局（HKDF 输出 144B）----
    const val SESSION_KEY_LEN = 144
    const val KEY_CTRL_C2S_OFF = 0
    const val KEY_CTRL_S2C_OFF = 32
    const val KEY_VIDEO_OFF = 64
    const val KEY_AUDIO_OFF = 96
    const val SALT_CTRL_C2S_OFF = 128
    const val SALT_CTRL_S2C_OFF = 132
    const val SALT_VIDEO_OFF = 136
    const val SALT_AUDIO_OFF = 140
    // V2 追加 64B（仅协商版本 >= 2 使用）
    const val SESSION_KEY_LEN_V2 = 208
    const val FEC_KEY_OFF = 144
    const val FEC_KEY_LEN = 32
    const val FEC_SALT_OFF = 176
    const val FEC_SALT_LEN = 4
}
