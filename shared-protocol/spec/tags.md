# TLV 标签表（v1.1）

编码 `u16 tag || u16 len || value`；整数 LE；字符串 UTF-8 无 NUL。`multi` 表示允许出现多次（否则取第一个，其余忽略）。`container` 表示 value 为嵌套 TLV 序列（≤4 层）。`max` 是 value 的最大字节数，实现必须在 **decode 与 encode 两侧** 都校验。编码字段顺序以 `vectors/*.json` 为准，解码不得依赖顺序。

## 1. 身份 / 握手 / 会话

| tag | 名称 | 类型 | max | 标志 | 说明 |
|---|---|---|---|---|---|
| 0x0001 | proto_min | u16 | 2 | | 支持的最低协议版本 |
| 0x0002 | proto_max | u16 | 2 | | 支持的最高协议版本 |
| 0x0003 | device_id / server_id | bytes | 16 | | 固定 16 B 随机 ID |
| 0x0004 | device_name / alias | str | 64 | | 可配置别名；发现广播中 ≤32 |
| 0x0005 | model | str | 64 | | TV 型号（仅加密通道） |
| 0x0006 | app_version | str | 32 | | 例 "1.0.0" |
| 0x0007 | android_sdk | u16 | 2 | | API level |
| 0x0008 | eph_pub | bytes | 65 | | 临时 ECDH 公钥（非压缩点） |
| 0x0009 | nonce | bytes | 16 | | 随机数；AUTH_REQ=nonceC2，RESUME_REQ=nonceC3，RESUME_OK=nonceS2 |
| 0x000A | caps | u64 | 8 | | 能力位（§12） |
| 0x000B | trusted | u8 | 1 | | 1=服务端已信任该设备 |
| 0x000C | consent | u8 | 1 | | 1=新设备需 Windows 确认 |
| 0x000D | pairing_policy | u8 | 1 | | 1=SAS，2=PIN |
| 0x000E | sas_ack | u8 | 1 | | TV 确认已比对 6 位码 |
| 0x000F | proof | bytes | 32 | | HMAC 证明（proofC/proofS/proofAuth） |
| 0x0010 | session_id | u32 | 4 | | 会话 ID |
| 0x0011 | session_tag | u32 | 4 | | 媒体会话标签，单调递增 |
| 0x0012 | resume_token | bytes | 16 | | 一次性恢复令牌 |
| 0x0013 | heartbeat_ms | u16 | 2 | | 默认 2000 |
| 0x0014 | server_time_ms | u64 | 8 | | 服务端单调时钟 |
| 0x0015 | media_port / tcp_port | u16 | 2 | | 控制面 HELLO/AUTH_REQ：TV 接收视频的 UDP 端口；发现 ANNOUNCE：Windows 控制 TCP 端口（§9.1） |
| 0x0016 | error_code | u16 | 2 | | §13 |
| 0x0017 | error_text | str | 512 | | 面向用户的中文/英文说明 |
| 0x0018 | retry_after_ms | u32 | 4 | | 建议重试间隔 |
| 0x0019 | max_bitrate_kbps | u32 | 4 | | 服务端能力上限 |
| 0x001A | caps_granted | u64 | 8 | | 服务端实际授予能力 |
| 0x001B | idr_pending | u8 | 1 | | 1=随后会发 IDR |
| 0x001C | identity_pub | bytes | 65 | | 长期身份公钥 |
| 0x001D | identity_sig | bytes | 64 | | ECDSA `r||s` |
| 0x001E | fingerprint | bytes | 32 | | SHA-256(identity_pub) |
| 0x001F | feedback_port | u16 | 2 | | 服务端反馈 UDP 端口 |
| 0x002B | display_mode | bytes | 6 | multi=否 | TV 显示模式（HELLO 可选）：u16 宽 \|\| u16 高 \|\| u16 刷新率（LE）；屏幕支持的最高档位，旧端省略 |

## 2. 流配置

| tag | 名称 | 类型 | max | 取值 |
|---|---|---|---|---|
| 0x0020 | codec | u8 | 1 | 0 auto / 1 h264 / 2 hevc |
| 0x0021 | width | u16 | 2 | 640-3840 |
| 0x0022 | height | u16 | 2 | 360-2160 |
| 0x0023 | fps | u8 | 1 | 24-60 |
| 0x0024 | bitrate_kbps | u32 | 4 | 1000-50000 |
| 0x0025 | gop_ms | u16 | 2 | 0-10000 |
| 0x0026 | rc_mode | u8 | 1 | 0 CBR / 1 VBR |
| 0x0027 | quality | u8 | 1 | 1-5 |
| 0x0028 | audio | u8 | 1 | 0/1 |
| 0x0029 | scale_mode | u8 | 1 | 0 Fit / 1 Fill / 2 Stretch |
| 0x002A | rotation | u16 | 2 | 0/90/180/270 |

## 3. NACK / 关键帧

| tag | 名称 | 类型 | max | 说明 |
|---|---|---|---|---|
| 0x0030 | frame_id | u32 | 4 | 目标帧号 |
| 0x0031 | frag_bitmap | bytes | 1024 | bit i=1 表示第 i 片缺失；长度必须 = ceil(fragCount/8) |
| 0x0032 | reason | u8 | 1 | NACK 填 0；KEYFRAME 1-5；STREAM_STOP：1 用户停止/2 配置变更/3 错误；DISCONNECT：1 正常关闭/2 超时或网络错误/3 协议错误 |

## 4. 输入

| tag | 名称 | 类型 | max | 说明 |
|---|---|---|---|---|
| 0x0040 | input_kind | u8 | 1 | 1 key / 2 mouse / 3 wheel / 4 text / 5 gamepad / 6 release |
| 0x0041 | action | u8 | 1 | 0 down / 1 up / 2 move / 3 click / 4 release |
| 0x0042 | key_code | u16 | 2 | Android KeyCode |
| 0x0043 | scan_code | u16 | 2 | Windows scan code（0 表示由 VK 推导） |
| 0x0044 | x_norm | u16 | 2 | 0-65535 |
| 0x0045 | y_norm | u16 | 2 | 0-65535 |
| 0x0046 | buttons | u8 | 1 | bit0 左/bit1 右/bit2 中 |
| 0x0047 | wheel | i16 | 2 | 有符号滚轮增量 |
| 0x0048 | modifiers | u8 | 1 | bit0 Shift/bit1 Ctrl/bit2 Alt/bit3 Meta |
| 0x0049 | text | str | 256 | IME 文本 |
| 0x004A | client_ts_us | u32 | 4 | 客户端时间戳 |
| 0x004B | input_seq | u32 | 4 | 输入序号（ACK 用） |

## 5. 布局 / 源

| tag | 名称 | 类型 | max | 说明 |
|---|---|---|---|---|
| 0x0050 | target_id | str | 64 | ScreenTarget ID |
| 0x0051 | rect_x | i32 | 4 | 布局画布 X |
| 0x0052 | rect_y | i32 | 4 | 布局画布 Y |
| 0x0053 | rect_w | u32 | 4 | 1-7680 |
| 0x0054 | rect_h | u32 | 4 | 1-4320 |
| 0x0055 | source_kind | u8 | 1 | 0 mirror/1 window/2 region/3 virtual |
| 0x0056 | source_id | u32 | 4 | 显示器/窗口/区域标识 |
| 0x0057 | source_rect | 4×i32 | 16 | x,y,w,h |
| 0x0058 | source_state | u8 | 1 | 0 STARTING/1 ACTIVE/2 SUSPENDED/3 FALLBACK/4 LOST |
| 0x0059 | source_reason | u8 | 1 | 1 最小化/2 关闭/3 拓扑变化/4 采集丢失/5 权限 |

## 6. 统计

| tag | 名称 | 类型 | max |
|---|---|---|---|
| 0x0060 | interval_ms | u16 | 2 |
| 0x0061 | recv_packets | u32 | 4 |
| 0x0062 | lost_packets | u32 | 4 |
| 0x0063 | recovered_packets | u32 | 4 |
| 0x0064 | decode_ms_avg | u16 | 2 |
| 0x0065 | decode_ms_max | u16 | 2 |
| 0x0066 | render_fps | u16 | 2 |
| 0x0067 | jitter_ms | u16 | 2 |
| 0x0068 | rtt_ms | u16 | 2 |
| 0x0069 | buffer_ms | u16 | 2 |
| 0x006A | send_kbps | u32 | 4 |
| 0x006B | encoder_ms | u16 | 2 |
| 0x006C | queue_ms | u16 | 2 |

## 7. 杂项

| tag | 名称 | 类型 | max | 说明 |
|---|---|---|---|---|
| 0x0070 | mime | str | 64 | text/plain, text/html, image/png |
| 0x0071 | data | bytes | 262144 | 剪贴板内容 |
| 0x0072 | t0_us | u64 | 8 | PING 发送时刻 |
| 0x0073 | t1_us | u64 | 8 | 服务端收到时刻 |
| 0x0074 | t2_us | u64 | 8 | 服务端回复时刻 |
| 0x0075 | clipboard_mode | u8 | 1 | 0 off/1 PC→TV/2 双向 |

## 8. 消息 → 允许前置状态（供 `0x1009` 判定）

| 消息 | 允许状态（Windows 服务端视角） |
|---|---|
| HELLO | LISTEN |
| PAIR_CONFIRM | CONSENT_PENDING / PAIRING |
| AUTH_REQ | HANDSHAKING / AUTH_PENDING |
| RESUME_REQ | SUSPENDED（或保留期内） |
| STREAM_CONFIG/START/STOP | AUTHENTICATED / STREAMING / RECONFIGURING |
| INPUT_EVENT | STREAMING（且 grant ≠ NONE） |
| CLIPBOARD | STREAMING（且 clipboard_mode ≠ 0） |
| NACK/KEYFRAME_REQ(TCP) | STREAMING / DEGRADED / SOURCE_DEGRADED |
| STATS_REPORT | AUTHENTICATED 之后任意 |
| PING/PONG/DISCONNECT | 任意 |

标签永久不复用；已废弃标签不得重新分配。

## 9. V2 新增标签（协议 V2 会话可用，V1 端忽略）

所有新增标签均为可选；**编码时仅在值非默认值时写出**，保证 V1 向量默认编码逐字节不变。

| tag | 名称（C++ / Kotlin） | 类型 | max | 默认 | 所在消息 | 说明 |
|---|---|---|---|---|---|---|
| 0x0076 | `StatsIntervalMs` / `TAG_STATS_INTERVAL_MS` | u16 | 2 | 500 | STREAM_CONFIG / STREAM_CONFIG_ACK / STREAM_START | 期望 TV 发送 STATS_REPORT 的周期 ms，合法 `[50,2000]`；解码越界按 500 |
| 0x0077 | `EncoderOutKbps` / `TAG_ENCODER_OUT_KBPS` | u32 | 4 | 0 | STATS_SNAPSHOT（可选） | PC 编码器近 1s 实际输出码率 kbps（0=未知）；仅非 0 写出 |
| 0x0078 | `StatsFastPayload`（保留，不使用） | bytes | — | — | — | 保留；STATS_FAST 直接放 UDP 反馈包 bitmap 区（protocol.md §17.6） |
| 0x0079 | `QosAction` / `TAG_QOS_ACTION` | u8 | 1 | 0 | STREAM_START / STREAM_CONFIG_ACK（可选） | 0 normal / 1 bitrate_only / 2 degrade_fps / 3 degrade_resolution；仅非 0 写出，解码 >3 按 0 |

能力位新增：bit17 `V2_FEATURES`（`1ULL << 17` / `1L shl 17`）。
