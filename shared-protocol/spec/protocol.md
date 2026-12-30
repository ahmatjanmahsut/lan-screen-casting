# LanScreen 私有二进制协议 v1.1（权威规范）

本文件是 `shared-protocol` 的单一事实来源（single source of truth）。所有实现（C++ `lsc_protocol`、Kotlin `com.lanscreen.protocol`）必须以本文件为准；`spec/tags.md` 是 TLV 标签的完整清单，`spec/ports.md` 是端口与回退规则，`spec/licensing.md` 是许可门禁。测试向量 `vectors/*.json` 用十六进制字节把这套规范锁死；规范与本文件不一致时，以本文件为准并同时修改向量。

- 协议版本：1（`version = 1`）。版本协商见 §12。
- 数值约定：**所有定长整数 little-endian**；字符串 UTF-8 且不带 NUL 结尾；布尔用 u8（0/1）。
- 长度上限：单条控制消息 body ≤ 1 MiB；TLV 条目 ≤ 128 个；TLV 嵌套 ≤ 4 层；媒体 UDP 载荷 ≤ 1200 B。

---

## 1. 传输、端口与方向

| 用途 | 传输 | 默认端口 | 发起方 | 说明 |
|---|---|---|---|---|
| 发现 | UDP | 47820 | TV→广播/组播；PC→单播 | 固定端口，不做回退（见 ports.md） |
| 控制 | TCP | 47821（冲突回退 47825-47830） | TV→PC | 端口由发现的 ANNOUNCE 通告 |
| 视频 | UDP | 47822 | PC→TV | 目标端口由 TV 在 HELLO/AUTH_REQ 的 `media_port` 通告 |
| 音频 | UDP | 47823 | PC→TV | 与视频同头，`payloadType=3` |
| 反馈 | UDP | 47824（冲突由 AUTH_OK 的 `feedback_port` 通告） | TV→PC | NACK / KEYFRAME_REQ / STATS_FAST |

分离理由：控制面要求可靠有序；媒体面要求低延迟且不能被 TCP 队头阻塞；NACK 在网络劣化时最紧迫，必须走独立 UDP 通道，不能与 PING/STATS 共用 TCP 队列。

## 2. 身份与信任模型

- 每个端点持有一对长期 **P-256 身份密钥**：Windows 为 `server_identity`，Android 为 `device_identity`。公钥编码为 65 B 非压缩点 `0x04 || X(32) || Y(32)`；私钥持久化由各端负责（Windows: DPAPI；Android: AndroidKeyStore）。
- 每次连接双方各生成 **临时 ECDH P-256 密钥**（`eph`），只用于本次连接的密钥派生；长期身份密钥只做签名与信任固定。
- Windows 信任锚：人工确认（ConsentDialog）+ `devices.json` 中的 TV `identity_pub` + 已存 PSK。
- Android 信任锚：首次连接 TOFU 确认 PC 指纹 `SHA-256(identity_pubS)`；此后每次 `HELLO_ACK` 验签并比对 `server_id` 与指纹，不匹配 → `0x100D` 硬阻断。
- `pairing_policy` 只由 Windows 决定：1=SAS 比对（默认），2=PIN 输入（管理员显式开启）。TV 不能请求或覆盖；不支持时回 `0x100C`。
- "始终允许"(autoAllow) 只对 `device_id + TV identity_pub + PSK` 三者一致时生效；TV 身份公钥变化必须重新配对。

### 2.1 ECDH 共享秘密的字节序（实测约束）

Windows CNG `BCryptDeriveKey(..., BCRYPT_KDF_RAW_SECRET, ...)` 返回的共享秘密是 **小端序** 的 X 坐标（本次实测：与 JCA `KeyAgreement.generateSecret()` 的 32 B 大端结果逐字节相反）。因此 C++ 侧必须先反转为大端再参与 `HKDF`。Kotlin/JCA 直接使用 `generateSecret()`（大端）。这条约定被向量 `handshake.json` 锁定。

## 3. 控制帧（16 B 定长头 + 可选 GCM）

| 偏移 | 字段 | 类型 | 说明 |
|---|---|---|---|
| 0 | magic | u16 | 0x4C53（ASCII "LS"） |
| 2 | version | u8 | 1 |
| 3 | type | u8 | 消息类型（§7） |
| 4 | bodyLen | u32 | TLV 字节数；**加密后 = 密文长度 + 16（GCM tag）** |
| 8 | seq | u32 | 每个密钥/方向独立，从 1 递增；用于 nonce 与重放检测 |
| 12 | flags | u8 | bit0 ENCRYPTED(0x01)，bit1 ACK_REQ(0x02)，bit2 REPLY(0x04)；bit3-7 保留必须为 0 |
| 13 | reserved | u8 | 0 |
| 14 | status | u16 | 0=OK；REPLY/ERROR 时为错误码（§13） |

实测约束：CNG 的 ECDSA 输出已是 64 B `r||s`（P1363），JCA 输出 DER，Kotlin 侧必须做 DER↔raw 转换；加密体与 JCA `AES/GCM/NoPadding` 完全互通（本次实测 tag 与密文逐字节一致）。

### 3.1 加密

- 算法：AES-256-GCM，tag 16 B，**tag 追加在密文之后**，`bodyLen` 包含 tag。
- nonce（12 B）= `dirSalt(4 B) || u64(seq) 小端`。
- AAD = 完整的 16 B 头（此时 flags 已置 ENCRYPTED，bodyLen 已填最终值）。
- 每个"密钥 epoch + 方向"的 `seq` 从 1 开始递增；`seq` 回绕（达到 2^32-1）前必须重新握手。
- 重放窗口 64（控制面）：`seq` 落在窗口外或已见过一律丢弃；重复的 `seq` 不再解密（先查窗口再解密，避免 GCM 反复失败成为攻击面）。
- 接收端 GCM 校验失败：丢弃该帧、计数、不断连接；连续 8 次失败视为协议攻击，断开（ERROR `0x1005` AUTH_FAILED，与实现一致）。

### 3.2 明文与密文阶段

- 明文：`HELLO`、`HELLO_ACK`、`AUTH_FAIL`（无 PSK 时）、`DISCOVERY` 系列。
- 加密：`PAIR_CONFIRM`、`PAIR_RESULT`、`AUTH_REQ`、`AUTH_OK` 及认证之后的所有消息。
- `PAIR_CONFIRM` 用 `pairKeyC2S` + `pairSaltC2S`，`seq=1`；`PAIR_RESULT` 用 `pairKeyS2C` + `pairSaltS2C`，`seq=1`；`AUTH_REQ` 用 `pairKeyC2S`，`seq=2`；`AUTH_OK` 起改用会话密钥，`seq=1`（新 epoch）。
- 明文帧（HELLO/HELLO_ACK/早期 AUTH_FAIL）的 `seq` 恒为 0，且不参与任何加密序号计数；加密帧的 `seq` 才是 nonce/重放窗口使用的值。
- 已派生 PSK 时的 `AUTH_FAIL` 用 `pairKeyS2C`；HELLO 阶段失败则明文且只允许包含 `0x0016/0x0017`。
- `RESUME_REQ`/`RESUME_OK`（恢复握手）在新 epoch 密钥建立前以明文发送：客户端尚不知道 `nonceS2`，无法解密新密钥加密的 `RESUME_OK`；明文 `RESUME_OK` 携带 `nonceS2`，双方随后按 `nonceC3||nonceS2` 派生并启用会话密钥。

## 4. TLV 编码

编码：`u16 tag || u16 len || value[len]`（tag、len 均 little-endian）。

- 未知 tag 必须跳过（前向兼容）；tag 永久不复用。
- `len` 必须与实际字节数一致；`len` 超出剩余字节 → `0x1002`。
- 同一 tag 重复出现：除显式允许多值的 tag（`tags.md` 标注 `multi`）外，取第一个，其余忽略。
- 容器（`tags.md` 标注 `container`）的 value 本身是一个 TLV 序列；嵌套层数 ≤ 4。
- 实现必须同时执行：条目数 ≤ 128、总长 ≤ 1 MiB、单字段长度上限（`tags.md` 的 max 列）。

## 5. 消息类型与载荷

编码顺序：下表按“逻辑分组”列出，**不代表字节顺序**；编码器按实现既定顺序写出（实际以 `vectors/*.json` 为准），解码器**不得依赖字段顺序**（未知 tag 跳过、已知 tag 按 tag 查找）。字段的必需/可选以下表与 `spec/tags.md` 为准：必需字段缺失 → `0x1002`；`?` 表示可选。

| type | 名称 | 方向/加密 | 载荷 |
|---|---|---|---|
| 0x01 | HELLO | C→S 明文 | 0001,0002,0003,0008,0009,0015,001C,000A?（能力位，前向兼容可选）,002B?（显示模式） |
| 0x02 | HELLO_ACK | S→C 明文 | 0001,0002,0003,0008,0009,000D,001C,001D,001E,001F? |
| 0x03 | PAIR_CONFIRM | C→S 配对密钥 | 0003,0004,0005,0006,0007,000A,000E,000F |
| 0x04 | PAIR_RESULT | S→C 配对密钥 | 0003,0004,0005,000A,000B,000F |
| 0x05 | AUTH_REQ | C→S 配对密钥 | 0003,0009（nonceC2）,000A,0015,000F |
| 0x06 | AUTH_OK | S→C 会话密钥 | 0010,0011,001A,0012,0013,0014,0019,001F |
| 0x07 | AUTH_FAIL | S→C 配对密钥/明文 | 0016,0017?,0018? |
| 0x10 | STREAM_CONFIG | 双向 | 0020-002A |
| 0x11 | STREAM_CONFIG_ACK | 双向 | 0020-002A,0016?,0017? |
| 0x12 | STREAM_START | S→C | 0011,0020-002A |
| 0x13 | STREAM_STOP | 双向 | 0032? |
| 0x14 | KEYFRAME_REQ | C→S（TCP 回退） | 0032 |
| 0x15 | NACK | C→S（TCP 回退） | 0030,0031 |
| 0x16 | STATS_REPORT | C→S | 0060-0069 |
| 0x17 | STATS_SNAPSHOT | S→C | 0060,0066,006A,006B,006C,0068,0062 |
| 0x18 | INPUT_EVENT | C→S | 0040-004B |
| 0x19 | INPUT_ACK | S→C | 004B,0062? |
| 0x1A | CLIPBOARD | 双向 | 0070,0071,0075 |
| 0x1B | LAYOUT_UPDATE | S→C | 0050-0059 |
| 0x1C | LAYOUT_ACK | C→S | 0050,0051-0054 |
| 0x20 | PING | 双向 | 0072 |
| 0x21 | PONG | 双向 | 0072,0073,0074 |
| 0x22 | RESUME_REQ | C→S | 0012,0009（nonceC3） |
| 0x23 | RESUME_OK | S→C 新会话密钥 | 0010,0011,0009（nonceS2）,0020-002A,001B,001F |
| 0x24 | DISCONNECT | 双向 | 0032?,0016?,0017? |
| 0x7F | ERROR | 双向 | 0016,0017? |

必需字段缺失 → `0x1002`；字段值越界 → `0x1002`（结构非法）或按字段规则钳制（由应用层决定，协议库只负责校验与报告）。`?` 表示可选。

对于上表未标 `?` 但 `tags.md` 给出默认值的配置字段（如 `STREAM_CONFIG` 的 `0x0025 gop_ms`、`0x0026 rc_mode`、`0x0027 quality`、`0x0028 audio`、`0x0029 scale_mode`、`0x002A rotation`），缺失时取各自默认值（2000/0/3/0/0/0）并在执行 `STREAM_CONFIG_ACK` 时回填实际生效值；实现不得把这类字段当作“缺失即拒收”。

### 5.1 字段取值约束（协议库强制）

- `codec` ∈ {0 auto,1 h264,2 hevc}；`rc_mode` ∈ {0 CBR,1 VBR}；`scale_mode` ∈ {0 Fit,1 Fill,2 Stretch}。
- `width` ∈ [640,3840]，`height` ∈ [360,2160]，`fps` ∈ [24,60]，`bitrate_kbps` ∈ [1000,50000]，`gop_ms` ∈ [0,10000]，`quality` ∈ [1,5]，`rotation` ∈ {0,90,180,270}。超过 2560x1440 的档位仅当 TV 声明 RES_2160P 时生效（应用层闸门，见 §12）；未声明 UHD_60 时 4K 限 30fps。
- `x_norm`,`y_norm` ∈ [0,65535]；`wheel` 为 i16；`buttons`/`modifiers` 为位图。
- `source_state` ∈ {0 STARTING,1 ACTIVE,2 SUSPENDED,3 FALLBACK,4 LOST}；`source_kind` ∈ {0 mirror,1 window,2 region,3 virtual}。
- `target_id` UTF-8，≤ 64 B；`error_text` ≤ 512 B；`text`（输入）≤ 256 B；`mime` ≤ 64 B；`data`（剪贴板）≤ 256 KiB。
- 剪贴板 `clipboard_mode` ∈ {0 off,1 PC→TV,2 双向}。

## 6. 握手 / 配对 / 认证

### 6.1 时序（对应架构 §7.1）

```
TV                                         Windows
 |-- PROBE (UDP 47820) -------------------->|
 |<- ANNOUNCE (server_id/alias/port/fp/consent) --|
 |-- TCP connect(通告端口) --------------->|
 |-- HELLO(proto,device_id,ephPubC,idPubC,nonceC,mediaPort) -->|
 |<- HELLO_ACK(proto,server_id,ephPubS,idPubS,nonceS,policy,sig,fp,fbPort?) --|
 |   TV: 验签 identity_sig + 比对指纹（首次人工确认）
 |-- PAIR_CONFIRM（配对密钥加密，seq=1，含 proofC）-->|
 |<- PAIR_RESULT（配对密钥加密，seq=1，含 proofS）----|
 |-- AUTH_REQ（配对密钥加密，seq=2，含 proofAuth）--->|
 |<- AUTH_OK（会话密钥加密）----------------------|
 |-- STREAM_CONFIG … STREAM_START / IDR … ------>|
```

### 6.2 transcript（字节级定义，必须逐字节一致）

```
transcript = SHA-256(
    "LanScreen/1"            // 11 B ASCII，无 NUL
 || u16(proto)               // LE
 || server_id[16]
 || device_id[16]
 || identity_pubS[65]
 || identity_pubC[65]
 || eph_pubS[65]
 || eph_pubC[65]
 || nonceS[16]
 || nonceC[16]
 || u8(pairing_policy)
)
```

输入总长 = 11 + 2 + 16 + 16 + 65 + 65 + 65 + 65 + 16 + 16 + 1 = 338 B。

### 6.3 6 位码

`code = decimal(be32(transcript[0..4]) % 1000000)`，左侧补零到 6 位。SAS：两端显示同一码并各自确认；PIN：PC 显示、TV 输入并与本地派生码比对。**code 永不上网**。

### 6.4 身份签名

`identity_sig = ECDSA-P256-SHA256(server_identity_priv, transcript)`，编码为 64 B `r||s`（各 32 B 大端）。TV 用 `identity_pubS` 验签；验签失败 → `0x1005`。

### 6.5 密钥派生（HKDF-SHA256，RFC 5869）

- `shared` = ECDH P-256 共享秘密的 X 坐标（32 B 大端）。
- 首次配对：`pairing_secret = HKDF(ikm=shared, salt=transcript, info="LanScreen-PSK-v1", L=32)`；`psk = pairing_secret`。
- 已配对：`psk = HKDF(ikm=stored_psk(32) || pairing_secret(32), salt=transcript, info="LanScreen-PSK-Combine-v1", L=32)`。
- 配对密钥：`HKDF(ikm=psk, salt=transcript, info="LanScreen-Pair-v1", L=72)`：
  - `[0,32)` `pairKeyC2S`；`[32,64)` `pairKeyS2C`；`[64,68)` `pairSaltC2S`；`[68,72)` `pairSaltS2C`。
- 会话密钥：`HKDF(ikm=psk, salt=nonceC(client) || nonceS(server), info="LanScreen-Session-v1", L=144)`（AUTH 阶段用 `nonceC2||nonceS`；RESUME 用 `nonceC3||nonceS2`）：
  - `[0,32)` `ctrlKeyC2S`；`[32,64)` `ctrlKeyS2C`；`[64,96)` `videoKey`；`[96,128)` `audioKey`；
  - `[128,132)` `ctrlSaltC2S`；`[132,136)` `ctrlSaltS2C`；`[136,140)` `videoSalt`；`[140,144)` `audioSalt`。
- 每个密钥 epoch 的 `seq` 独立从 1 开始；音视频各用独立 key/salt/seq，**绝不复用 nonce 空间**。

### 6.6 证明（HMAC-SHA256）

- `proofC = HMAC(psk, "LSPAIR1/client" || transcript || u8(0x03) || u16(len(bodyNoProof)) || bodyNoProof)`
- `proofS = HMAC(psk, "LSPAIR1/server" || transcript || u8(0x04) || u16(len(bodyNoProof)) || bodyNoProof)`
- `proofAuth = HMAC(psk, "LSAUTH1" || device_id[16] || nonceC2[16] || nonceS[16])`

`bodyNoProof` = 消息的完整 TLV body，**去掉 tag 0x000F 的那一条**（保留其余顺序）。校验方必须从原始 body 中剔除 0x000F 后重算，不得依赖"proof 一定在末尾"的假设（虽然编码器把它放在末尾）。

GCM 提供机密性与完整性（AAD 覆盖完整 16 B 头）；HMAC 提供显式密钥确认，覆盖 `trusted`/`0x000B` 等除 16 B 头之外的全部 TLV 字段（头字段由 GCM AAD 覆盖）。

### 6.7 配对失败与超时

- Windows 端用户拒绝/60 s 超时 → `AUTH_FAIL 0x1003`（无 PSK 时明文）。
- TV 侧指纹不匹配 → 本地硬阻断，不发 PAIR_CONFIRM，可发 `DISCONNECT(0x100D)`。
- 6 位码错误（PIN 模式）→ TV 本地拒绝，`AUTH_FAIL 0x1004` 由 PC 发（TV 计数 3 次后断开）。
- 握手总超时 10 s。

## 7. 媒体包（UDP 47822/47823）

24 B 定长头：

| 偏移 | 字段 | 类型 | 说明 |
|---|---|---|---|
| 0 | magic | u16 | 0x5653（"VS"） |
| 2 | version | u8 | 1 |
| 3 | flags | u8 | bit0 KEYFRAME，bit1 CONFIG，bit2 MARKER，bit3 RETRANSMIT，bit4 ENCRYPTED，bits5-7 payloadType |
| 4 | sessionTag | u32 | 会话标签，单调递增 |
| 8 | packetSeq | u32 | 在 sessionTag 生命周期内按 payloadType 单调递增，**绝不复位** |
| 12 | frameId | u32 | 帧号，单调递增 |
| 16 | fragIndex | u16 | 从 0 开始 |
| 18 | fragCount | u16 | 本帧总分片数 |
| 20 | sendTsUs | u32 | 发送时间戳（微秒，单调时钟低 32 位） |

`payloadType`：1=H264，2=H265，3=Opus（0/4-7 保留，收到即丢弃并计数）。

- 加密：`nonce = 4B salt || u64(packetSeq) 小端`；AAD = 24 B 头；tag 16 B 追加；总载荷 ≤ 1200 B（24 + 密文 ≤ 1160 + 16）。
- **明文媒体（性能模式）**：发送端可对高码率会话（4K 或 ≥30Mbps）关闭媒体加密——不置 ENCRYPTED 标志、载荷即原始分片。接收端**必须**按包级 ENCRYPTED 标志分流：置位走 GCM 解密，未置位直通。控制通道的加密/认证不受影响。该模式为局域网性能取舍（用户授权），不改变会话密钥派生与反馈 HMAC。
- 分片：`fragCount = ceil(frameBytes / 1160)`，`fragIndex` 从 0；`MARKER` 标最后一片；单帧 ≤ 8 MiB 且 `fragCount ≤ 8192`。
- config 包：`flags = CONFIG|KEYFRAME|MARKER`，payload 为 Annex-B 的 VPS/SPS/PPS；发送端在 IDR 前连发 3 次**相同 packetSeq** 的同一包；接收端只在尚未应用该 config 时接受，已应用则按重复丢弃。
- 音频（`payloadType=3` Opus，实现约定，不改线格式）：单包一帧（`fragCount=1`、`fragIndex=0`、`MARKER=1`，不带 `KEYFRAME/CONFIG`）；48 kHz 立体声约 128 kbps，每 20 ms 一包，发送端无采集数据时补静音以保持时间线连续；音频不参与 NACK/重传。接收端按 §7.1 音频重放窗口（2048）去重后按 `frameId` 交 Opus 解码器，单包可含多帧（静音包由编码器合并）。
- `sendTsUs` 用于抖动/延迟趋势，不参与鉴权语义。

### 7.1 重放窗口与重传规则

每个 `payloadType` 独立维护：`highestSeq` + 位图，窗口大小：视频 8192，音频 2048。

| 条件 | 动作 |
|---|---|
| `sessionTag` ≠ 当前 tag | 丢弃（`DropOldSession`），计数 |
| `seq > highestSeq` | 接受，推进 highest，位图左移 |
| `seq` 在窗口内且未见过 | 接受（正常乱序） |
| `seq` 在窗口内、已见过，且带 `RETRANSMIT` 或 `CONFIG`，且该分片在当前帧组装中仍缺失，且 `frameId ∈ [highestFrameId-64, highestFrameId]` | 接受并去重 |
| `seq` 已见过但不满足上一条 | 丢弃（`DropDuplicate`） |
| `seq` 在窗口外（`highestSeq - seq >= window`） | 丢弃（`DropOutOfWindow`） |
| GCM 校验失败 | 先丢弃并计数，不再参与窗口推进 |

窗口覆盖（1.16 KB/包）：16 Mbps ≈ 1724 包/s，8192 包 ≈ 4.75 s；50 Mbps ≈ 5388 包/s ≈ 1.52 s。重传缓存 1 s/16 MB、帧组装窗口 64 帧（60 fps ≈ 1.07 s）与之一致。

### 7.2 NACK 与关键帧请求（TCP 回退路径）

- `NACK`：`frame_id` + `frag_bitmap`（`ceil(fragCount/8)` 字节，bit i=1 表示第 i 片缺失）。TCP 回退路径不受 UDP 512 B 限制，但仍受 TLV 单字段 1024 B 上限约束；`fragCount > 8192` 已由媒体层禁止。
- `KEYFRAME_REQ`：`reason` ∈ {1 启动,2 丢包,3 解码错误,4 配置变更,5 恢复}。
- 服务端 1 s / 16 MB 缓存，最多重发 3 次，重发保持相同 `packetSeq` 并置 `RETRANSMIT`。

> **评估（2026-12-25，尚未实施）：把 RETRANSMIT 移出 AAD。**
> 现状 AAD 覆盖完整 24 B 头（含 bit3 RETRANSMIT），而重传复用同一 `packetSeq`（即同一 nonce）：
> 原始包与重传包明文相同、AAD 不同，同一 key+nonce 下产生两组不同的 (AAD, tag) —— 属 GCM
> 「forbidden attack」暴露面，截获两包者可推导 GHASH 子key 进而伪造任意包。功能上目前无碍
> （接收端以收到的头原样作 AAD，两端一致），这是密码学卫生问题而非现行故障。
> 建议修法：密封/接收计算 AAD 时掩掉 flags 字节的 bit3（线头不变，RETRANSMIT 语义保留），
> 重传包与原包仅差头里一个 bit，密文+tag 逐字节相同，nonce 复用退化为「同一消息重复」（无害）。
> 代价：属线级语义变更，需三份实现（Windows `src/protocol`+`src/security`、Android `proto`、
> `shared-protocol` cpp/kotlin）与本规范、vectors 同步改；混版期间新旧端之间的重传包会认证
> 失败（fail-closed，无安全漏洞，但丢包链路的重传在双端都更新前失效）。建议随下一次协议
> 版本 bump / 收敛到 shared-protocol 一并实施，不单方面改。

## 8. UDP 反馈通道（47824）

20 B 定长头 + 可选 bitmap + 8 B HMAC：

| 偏移 | 字段 | 类型 | 说明 |
|---|---|---|---|
| 0 | magic | u16 | 0x4C46（"LF"） |
| 2 | version | u8 | 1 |
| 3 | type | u8 | 1=NACK，2=KEYFRAME_REQ，3=STATS_FAST |
| 4 | sessionTag | u32 | 必须是当前会话 |
| 8 | feedbackSeq | u32 | 从 1 递增，用于幂等 |
| 12 | frameId | u32 | 目标帧 |
| 16 | bitmapLen | u16 | NACK 时为 bitmap 字节数，其它为 0 |
| 18 | reason | u16 | KEYFRAME reason；NACK 填 0 |
| 20 | bitmap | bytes | 仅 NACK |
| 尾部 | hmac | 8 B | `HMAC-SHA256(ctrlKeyC2S, header||bitmap)` 截断前 8 B |

- 包长 ≤ 512 B；服务端必须校验 `sessionTag` 与 HMAC，失败即丢弃并计数。
- **bitmap 上限**：头 20 B + HMAC 8 B 后只剩 484 B，即可覆盖 `484×8 = 3872` 个分片。`fragCount > 3872` 的帧（大 IDR）不做逐片 NACK，客户端直接发 `KEYFRAME_REQ`；服务端对超长 bitmap 的包一律丢弃（`0x1002`）。
- 同一 `feedbackSeq` 在 100 ms 内幂等（重复包不重复触发重发）。
- 发送策略（客户端侧）：NACK 每 10 ms 聚合一次，同包重发 3 次；KEYFRAME_REQ 立即发，100 ms 无 IDR 再发 2 次，仍无则回退 TCP `0x14`。

## 9. 发现协议

### 9.1 UDP 47820

12 B 头：

| 偏移 | 字段 | 类型 | 说明 |
|---|---|---|---|
| 0 | magic | u32 | 0x4C534431（"LSD1"） |
| 4 | version | u8 | 1 |
| 5 | type | u8 | 1=PROBE，2=ANNOUNCE，3=BYE |
| 6 | bodyLen | u16 | TLV 字节数 |
| 8 | requestId | u32 | 随机；ANNOUNCE 回填同一值 |

body TLV：`0x0003` server_id、`0x0004` alias、`0x0001`/`0x0002` proto、`0x0015` tcp_port、`0x001E` fingerprint、`0x000C` consent。

约束：
- ANNOUNCE **不发送**主机名、型号、完整 caps、设备名；alias 可配置，默认 `PC-<6 位随机>`。
- `consent=1` 表示新设备需 Windows 确认；TV 只显示"需确认"徽标，绝不自动连接。
- "允许被发现"关闭：停止 ANNOUNCE 与 mDNS，仅保留手动 IP；控制端口仍监听。
- TV 探针节奏：0/200/500/1000 ms 重试；1.2 s 仍无应答启动 /24 单播扫描（32 并发、30 ms 超时、仅本机网卡子网、会话 ≤ 10 s）。

### 9.2 mDNS

- 服务类型：`_lanscreen._tcp.local.`；实例名：`LanScreen-<id前8位十六进制>`；TTL 120 s。
- TXT 键（全部为 UTF-8 字符串）：
  - `v` = "1"
  - `id` = server_id 的 32 位十六进制
  - `alias` = 可配置别名（≤ 32 B）
  - `fp` = `SHA-256(identity_pubS)` 的 64 位十六进制（小写）
  - `port` = 十进制 TCP 端口
  - `consent` = "0" | "1"
- SRV：port = 通告 TCP 端口，target = `<hostname>.local.`；A/AAAA 提供地址。
- **DNS 字节序**：DNS/mDNS 报文（header 计数、TYPE、CLASS、TTL、RDLENGTH、SRV 的 priority/weight/port）全部是**大端（网络字节序）**，与本协议其它部分的小端约定不同；实现时必须显式区分（C++ 用 `writeU16Be/readU16Be`，Kotlin 用 `u16be/u32be`）。
- 实现要求：编码时不使用名字压缩（简单可靠），解析时必须支持压缩指针（NsdManager/AVAHI 会压缩）。
- 发现协议对应 `lsc/protocol/discovery.h`（C++）与 `Discovery.kt`（Kotlin）。

## 10. 心跳、挂起与恢复

- `PING` 每 2 s（`t0_us`）；`PONG` 回 `t0/t1/t2`；`RTT = (now - t0) - (t2 - t1)`。
- 6 s 无 PONG → DEGRADED；10 s → SUSPENDED（停止编码，会话保留 30 s）。
- `RESUME_REQ(token, nonceC3)`；服务端校验 token 一次性、绑定 deviceId、≤ 30 s，回 `RESUME_OK`（新 sessionId/tag、nonceS2、config、idr_pending=1、feedback_port）。
- 幂等：服务端缓存 `(token, nonceC3) → RESUME_OK` 5 s；同 nonce 重试返回同一结果；同 token 不同 nonce 视为二次消费 → `0x100B`。
- `RESUME_OK` 发出即作废旧 tag/旧密钥、关闭旧 TCP；`sessionTag` 单调递增；旧 tag 迟到包在接收端直接丢弃。
- 会话密钥重派生：`salt = nonceC3(client) || nonceS2(server)`（替代 AUTH 阶段的 `nonceC2||nonceS`）。

## 11. 输入与剪贴板（协议层约束）

- `INPUT_EVENT` 仅在 `STREAMING` 且 InputGrant ≠ NONE 时接受；否则回 `INPUT_ACK`（dropped 计数）。
- 输入限流 500 events/s；超限丢弃并计数，不报错。
- `CLIPBOARD`：默认关闭；启用后默认 `mode=1`（PC→TV）；`mode=2`（双向）需单独开关。
- MIME 白名单：`text/plain`、`text/html`、`image/png`；`data` ≤ 256 KiB；带来源标记防回环。

## 12. 版本与能力协商

- `HELLO` 带 `proto_min`/`proto_max`；服务端选最高共同版本；无交集 → `0x1001`。
- 能力位（u64）：
  - bit0 H264_DEC，bit1 H265_DEC，bit2 H264_ENC，bit3 H265_ENC，bit4 AUDIO_OPUS，bit5 INPUT_GAMEPAD，bit6 CLIPBOARD，bit7 STATS_OVERLAY，bit8 RES_1440P，bit9 RES_2160P（硬解 3840x2160@30+，原预留名 RES_4K），bit10 LOW_LATENCY_DEC，bit11 MOUSE_MODE，bit12 UHD_60（硬解 3840x2160@60；原预留 WOL 从未实现，复用该位），bit13 MULTI_TARGET，bit14 HDR10，bit15 10BIT_DEC，bit16 PIN_PAIRING。
- HELLO 可选携带 `display_mode`（0x002B，6B：u16 宽 || u16 高 || u16 刷新率）：TV 最高可投屏输出模式——硬解支持 3840x2160@60/@30 时优先上报 4K（Android TV 的 UI 帧缓冲常固定 1080p，视频 overlay 平面可独立输出 4K），否则取屏幕支持模式最高档。Windows 据此在用户开启副屏时把虚拟显示器设置为 TV 支持的最高分辨率（上限 3840x2160@60）。
- 未知 TLV 必须跳过；新增字段必须可选，旧端忽略后仍可工作。

## 13. 错误码

| 码 | 名称 | 含义 |
|---|---|---|
| 0x1001 | UNSUPPORTED_VERSION | 无共同协议版本 |
| 0x1002 | MALFORMED_MESSAGE | TLV/长度/字段非法 |
| 0x1003 | CONSENT_DENIED | Windows 用户拒绝或超时 |
| 0x1004 | PAIRING_TIMEOUT | 配对超时/6 位码错误 |
| 0x1005 | AUTH_FAILED | HMAC/证明/签名失败 |
| 0x1006 | DEVICE_BLOCKED | 设备被拉黑 |
| 0x1007 | SERVER_BUSY | 并发会话/握手超限 |
| 0x1008 | UNSUPPORTED_CODEC | 编解码能力不匹配 |
| 0x1009 | INVALID_STATE | 当前状态不接受该消息 |
| 0x100A | RATE_LIMITED | 触发限流 |
| 0x100B | RESUME_EXPIRED | resume token 过期/二次消费 |
| 0x100C | PAIRING_POLICY_UNSUPPORTED | TV 不支持服务端策略 |
| 0x100D | IDENTITY_MISMATCH | PC 指纹不匹配 |
| 0x2001 | CAPTURE_FAILED | 采集失败 |
| 0x2002 | ENCODER_FAILED | 编码失败且无回退 |
| 0x2003 | NETWORK_ERROR | 网络不可达/超时 |
| 0x2004 | DECODER_FAILED | 解码失败 |
| 0x2005 | SOURCE_LOST | 源失效且无回退 |
| 0x2006 | INPUT_DENIED | 输入未授权/前台校验失败 |
| 0x2007 | CAPACITY_EXCEEDED | GPU 编码会话容量不足 |
| 0x2008 | PORT_CONFLICT | 关键端口占用 |

## 14. 状态机（协议层视角）

协议库本身不实现状态机（状态机属 W14/A07），但提供每个消息的"允许前置状态"表 `spec/tags.md` 附表，供上层做 `0x1009` 判定。

## 15. 一致性测试与向量

`vectors/*.json` 是双端 conformance 的唯一裁决数据：

| 文件 | 内容 | 权威来源 |
|---|---|---|
| `crypto_hkdf.json` | RFC 5869 Test Case 1/2/3（SHA-256） | RFC 文本 |
| `handshake.json` | 固定输入 → transcript/code/pairing_secret/pair keys/session keys/proofC/proofS/proofAuth | `tools/GenVectors.java`（生成）+ `tools/VerifyVectors.java`（独立 JCA 复核） |
| `control_frames.json` | 明文帧 + 加密帧（固定 key/salt/seq）的完整十六进制与期望字段 | Python 参考实现 + Java JCA（加密部分） |
| `media_packets.json` | 头部字段、分片、加密包 | 同上 |
| `feedback_packets.json` | NACK/KEYFRAME_REQ 的完整字节与 HMAC | 同上 |
| `discovery.json` | PROBE/ANNOUNCE/BYE、TXT、DNS 记录字节 | Python 参考实现 |

规则：任何实现必须能（a）解码向量并得到期望字段；（b）重新编码得到逐字节相同的十六进制；（c）对篡改字节拒绝。变更规范必须同步重生向量并在提交信息中说明。

向量生成与复核（本机实测可执行）：

```
javac -encoding UTF-8 -d out tools/GenVectors.java
java -cp out GenVectors vectors
javac -encoding UTF-8 -d out tools/VerifyVectors.java
java -cp out VerifyVectors vectors      # 独立 JCA 复核 transcript / PSK / proof / ECDSA
```

`handshake.json` 中 `inputs.auth_nonce_c2` 是 AUTH_REQ 阶段新生成的 `nonceC2`，与 HELLO 的 `device_nonce` **不同**；计算 `proof_auth` 必须使用它（早期实现曾误用 `device_nonce`，导致 proof 不一致）。

## 16. 安全注意与威胁边界

- 只使用标准原语（P-256 ECDH/ECDSA、HKDF-SHA256、HMAC-SHA256、AES-256-GCM），不发明算法。
- 所有比较（HMAC、tag、指纹）必须常量时间。
- 密钥材料用后清零（`SecureBytes`/`wipe`）；日志不得输出密钥、PSK、proof、token、剪贴板正文。
- 限流：HELLO 5/min/IP；认证失败 5 次 ban 30 s；并发握手 8；单消息 1 MiB；输入 500/s；剪贴板 256 KiB；反馈 ≤ 512 B/包。
- 默认只接受 RFC1918/链路本地源地址（可配置）。
- DPAPI CurrentUser 只防其他用户/离线读取，不防同一用户下的恶意软件；被攻陷的 TV 应用可以伪造本地 UI，但无法伪造 Windows 端人工确认或 server 身份签名。
- 残余风险：LAN 内 DoS 无法完全消除；DRM/安全桌面黑屏；HEVC 专利需商业评估；47820-47824 未在 IANA 注册，可能与既有服务冲突（启动检测）。

---

## 17. 协议 V2（向后兼容扩展）

> 本章为 V2 新增规则。**协商版本为 1 时，§1–§16 的 V1 行为与线上字节完全不变**（`kProtocolVersion = 1` 仍是默认版本常量）。V2 向量位于 `vectors/v2/*.json`，V1 向量保持不变。

### 17.1 版本协商与帧头 version

- 常量：`PROTO_V1 = 1`、`PROTO_V2 = 2`、`PROTO_MIN = 1`、`PROTO_MAX = 2`。新增能力位 **bit17 `V2_FEATURES`**（`1ULL << 17` / `1L shl 17`），声明支持 FEC、STATS_FAST 快反馈、V2 RETRANSMIT 掩码 AAD。
- `negotiatedVersion = min(client.protoMax, server.protoMax)`（`protoMin` 用于交集检查）。
- **HELLO 与 HELLO_ACK 的帧头 version 固定写 `1`**（保证旧端一定能解析），协商版本通过 TLV `0x0001 proto_min = 1` / `0x0002 proto_max = 2` 传递。旧端只看到 `proto_max = 1` 时协商结果为 1。
- HELLO/HELLO_ACK 之后的所有控制帧、媒体帧、反馈帧的帧头 `version` 字节 = 本会话协商版本（1 或 2）。
- 解析接受范围：控制/媒体/反馈帧头接受 `version ∈ {1, 2}`（拒绝 0 与 >2）。会话层在协商后可按会话版本严格校验。
- transcript 前缀仍是 `"LanScreen/1"`（11 B 不变）；`u16(proto)` 字段填**协商版本**（V2 会话为 2），不是写死 1。
- V2 启用条件（协议库层面）：媒体头 `version >= 2`（即协商版本 2）时启用 AAD 掩码；`version == 1` 保持 V1 行为。

### 17.2 会话密钥 HKDF（V2）

- 协商版本 1：`HKDF(ikm=psk, salt=nonceC||nonceS, info="LanScreen-Session-v1", L=144)`，与 V1 逐字节一致。
- 协商版本 2：`HKDF(ikm=psk, salt=nonceC||nonceS, info="LanScreen-Session-v2", L=208)`：
  - `[0,144)` 前 144 B 切分布局与 V1 完全相同（ctrlKeyC2S/ctrlKeyS2C/videoKey/audioKey 与 4 个 4B salt）。
  - `[144,176)` `fecKey`（32 B）；`[176,180)` `fecSalt`（4 B）；`[180,184)` 保留 4 B；`[184,208)` 保留 24 B。
- 配对密钥 `pair`、PSK `pairing_secret` / `combine`、proofC/proofS/proofAuth 的 HKDF info 与 HMAC 标签完全不变。

### 17.3 控制面（V2）

- `ControlHeader.version` 默认 1，编码写自身 `version` 字段；HELLO/HELLO_ACK 明文帧恒为 1；加密控制帧写会话协商版本（V2 为 2）。
- 控制帧 GCM AAD 仍是 16 B 完整控制头（**不做任何掩码**），nonce 与重放规则不变。
- V2 新增 TLV（详见 `spec/tags.md`）：
  - `0x0076 stats_interval_ms`（u16，2B，默认 500，合法 `[50,2000]`）：出现在 `STREAM_CONFIG` / `STREAM_CONFIG_ACK` / `STREAM_START`。
  - `0x0077 encoder_out_kbps`（u32，4B，默认 0）：`STATS_SNAPSHOT` 可选诊断字段。
  - `0x0079 qos_action`（u8，1B，默认 0，合法 `0..3`）：`STREAM_START` / `STREAM_CONFIG_ACK` 可选流内动态降级标志。
  - **编码规则：所有新增 TLV 仅在值非默认值时写出**（`stats_interval_ms != 500`、`qos_action != 0`、`encoder_out_kbps != 0`），保证 V1 `control_frames.json` 默认 `StreamConfig` 重编码逐字节一致。解码时越界值按默认值处理（`stats_interval_ms` 落回 500，`qos_action` 落回 0）。

### 17.4 媒体头 V2 与 GCM AAD 掩码

- 24 B 定长头不变；`version` 字节 = 会话协商版本（1 或 2）。
- flags：bit0 KEYFRAME、bit1 CONFIG、bit2 MARKER、bit3 RETRANSMIT、bit4 ENCRYPTED 不变；bits5-6 `payloadType`（H264=1/H265=2/Opus=3）；**bit7 `0x80 = FEC`**（表示 FEC parity 包，载荷不是媒体分片）。`payloadType` 解析应忽略 bit7（`(flags >> 5) & 0x03`）。
- **AAD 掩码唯一判据：媒体头 `version >= 2`**：
  - 加密/解密时 AAD 使用 24 B 头的副本，**flags 字节（index 3）清除 bit3 RETRANSMIT（`aad[3] &= 0xF7`）**；线上头仍保留真实 RETRANSMIT 位。
  - `version == 1` 时 AAD = 原 24 B 头（与 V1 逐字节一致）。
  - 因此 V2 重传包与原包密文+tag 逐字节相同，仅线头 flags bit3 不同；V1 下重传仍按 V1 原样参与 AAD。
- `fragmentFrame` / `makeConfigPacket` 输出头的 `version` 默认 1，可按会话版本传 2。

### 17.5 FEC（RS(255,k)，GF(256)，Cauchy 矩阵）

- 线格式：parity 包复用 24 B 媒体头（`flags` 置 bit7 FEC，**ENCRYPTED 恒不置位**，即 parity 恒明文；`payloadType` 与所属视频相同；`packetSeq` 填所属组首数据分片的 `packetSeq`；`fragIndex = p`（0..m-1）；`fragCount = totalFragCount`；相对数据 `packetSeq` 连续无空洞）。
- parity payload = **12 B 前缀** + `shardLen` 字节 parity：
  - `[0] u8 fecVersion = 1`
  - `[1] u8 k`（1..127），`[2] u8 m`（0..100），`[3] u8 reserved = 0`
  - `[4..6] u16 baseFrag`（LE，组内首个数据分片 `fragIndex`）
  - `[6..8] u16 totalFragCount`（LE，本帧数据总分片数）
  - `[8..10] u16 shardLen`（LE，补齐后的分片长度，≤1160）
  - `[10..12] u16 lastShardLen`（LE，组内最后一个数据分片有效长度）
  - `[12..12+shardLen)` parity 字节
- 编码参数：本原多项式 `0x11D`，生成元 `α = 2`；`k ∈ [1,127]`、`m ∈ [0,100]`。
- Cauchy 系数：`c(p, j) = gfInv(p XOR (128 + j))`，`p ∈ [0,m)`，`j ∈ [0,k)`；生成矩阵前 k 行为单位阵，第 `k+p` 行为 Cauchy 行 `c(p,0..k-1)`。
- parity：`P_p[t] = XOR_{j=0}^{k-1} gfMul(c(p,j), D_j[t])`；短分片右侧补 0 到 `shardLen`（组尾分片真实长度 `lastShardLen`）。
- 恢复：给定 `k+m` 个分片中任意 k 个不同行号（数据行 `0..k-1`，parity 行 `k+p`），构造 k×k 子矩阵并用 GF(256) 高斯-约当求逆恢复全部 k 个数据分片；不足 k 个不同合法行号则拒绝。组尾分片按 `lastShardLen` 截断。
- 可选自适应比例：`fecParityPercentForLoss(lossPermille, isKeyframe)`：`≤10‰→5`，`≤30→10`，`≤80→15`，`≤150→20`，`>150→25`；关键帧至少 15；上限 30。

### 17.6 反馈通道 V2（UDP 47824）

- 20 B 定长头不变，`version ∈ {1,2}`；HMAC 范围仍为 `header || bitmap`（header 含 version）。
- `type=1 NACK`：bitmap 必须非空（沿用 V1）。
- `type=2 KEYFRAME_REQ`：bitmap 必须为空（沿用 V1）。
- `type=3 STATS_FAST`：bitmap（即扩展 payload）允许为空（V1 行为）或**恰好 18 B**；其它长度返回 `BadLength`。
- STATS_FAST 18 B payload 布局（全部小端）：

| 偏移 | 字段 | 类型 | 说明 |
|---|---|---|---|
| 0..2 | `loss_permille` | u16 | 统计间隔丢包率 ‰（0–1000） |
| 2..6 | `interval_lost` | u32 | 本间隔丢失包数 |
| 6..10 | `interval_recv` | u32 | 本间隔唯一接收包数 |
| 10..12 | `arrival_jitter_us` | u16 | 到达间隔抖动（单位 0.1 ms，值/10 = ms，封顶 65535） |
| 12..14 | `trend_delay_ms` | **i16** | 到达延迟趋势（有符号，LE；正=拥塞排队上升，负=排空） |
| 14..16 | `decode_ms_avg` | u16 | 近窗平均解码耗时 ms |
| 16..18 | `buffer_frames` | u16 | 当前 jitter 缓冲帧数 |

- V2 会话 STATS_FAST 包总长 = 20 + 18 + 8 = 46 B，`frameId` 填 TV 当前最高帧号，`reason` 填 0，`feedbackSeq` 会话内严格递增。

### 17.7 V2 参考向量

`vectors/v2/`：

| 文件 | 内容 |
|---|---|
| `handshake_v2.json` | proto=2 的 transcript、pair keys、208 B session material、fecKey/fecSalt、proofC/proofS/proofAuth |
| `control_frames_v2.json` | HELLO/HELLO_ACK（帧头 v1）+ V2 加密控制帧（帧头 v2，含 stats_interval_ms / qos_action） |
| `media_packets_v2.json` | version=2 分片、V2 加密包与原包/重传包密文一致性、FEC parity 包头示例 |
| `feedback_packets_v2.json` | V2 NACK/KEYFRAME_REQ/STATS_FAST（18 B）与 V1 空 STATS_FAST |
| `fec_cases.json` | GF(256) 用例、Cauchy 系数、编码与恢复用例 |
| `timestamp_wrap.json` | 32 位 sendTsUs 回绕单调展开样例 |
