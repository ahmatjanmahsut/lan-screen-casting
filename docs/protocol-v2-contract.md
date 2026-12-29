# LanScreen 传输协议 V2 — 实施契约（冻结接口与目录归属）

本文件是协议 V2 并行开发的**单一契约**。所有子代理必须严格遵守：
1. **只改自己归属的文件/目录**（见 §9 目录归属表），绝不修改其他模块的文件、Gradle/CMake 全局配置、`shared-protocol/vectors/*.json`（V1 向量**逐字节不动**，必须继续通过）。
2. 新增 V2 向量已生成在 **`shared-protocol/vectors/v2/*.json`**，与 V1 向量并存。实现必须**同时通过 V1（会话协商版本=1）与 V2（协商版本=2）测试**。
3. 编码风格沿用周边代码，不引入新的第三方依赖（PC 不加 vcpkg 包、TV 不加 Gradle 依赖；FEC 的 GF(256) Reed-Solomon 用纯 C++17 / 纯 Kotlin 自实现，无需 JNI/Native）。
4. 每个模块必须为自己的纯逻辑新增单元测试，并确保现有测试全绿（不要删除/放宽既有测试；确因 V2 改动不适用的测试，改为测试 V1+V2 两种行为）。

---

## 1. 版本协商（向后兼容的硬前提）

- 版本号：协议 V2 = `2`，V1 = `1`。
- 新客户端（TV）和新服务端（PC）都支持 `[1, 2]`：`proto_min=1, proto_max=2`。
- 能力位新增 **bit17 = `CAP_LANSCREEN_V2_FEATURES`（`1ULL << 17`，Kotlin 为 `1L shl 17`）**：声明支持 FEC（RS 解码/编码）、STATS_FAST 快反馈、V2 帧头 RETRANSMIT 掩码 AAD。只有 `协商版本 == 2` **且** 双方 `caps`（客户端 `caps` 与服务端 `caps_granted`）都含 bit17 时，会话启用 V2 传输特性（FEC / STATS_FAST / 掩码 AAD / `send_ts` 64 位扩展）。若协商版本=2 但任一端缺 bit17，按 V1 媒体/反馈语义运行（仅帧头 version 字节为 2 或按协商版本填写）。
- **控制帧头 / 媒体头 / 反馈头的 `version` 字节（offset 2）**：
  - 握手前/HELLO 明文阶段：客户端发 `version = 1`（或 `proto_max`？**统一固定 `version = 1`** 更稳——不，见下条精确规则）。
  - **精确规则**：
    - `HELLO` 帧头 version = `1`（保证旧 PC 一定能解析 HELLO）。
    - PC `HELLO_ACK` 帧头 version = `1`（保证旧 TV 一定能解析 HELLO_ACK；TV 从 body TLV `proto_min`/`proto_max` 读协商版本）。
    - **会话协商版本 `negotiatedVersion = min(client.protoMax, server.protoMax)`**（`protoMin` 仅用于交集检查）。PC 会话保存 `m_protoVersion = negotiatedVersion`，TV 保存 `m_protoVersion`（在 `ControlClient` 与 `Handshake` 中都要保存，含 RESUME 路径：RESUME 沿用已保存的 PSK/配对时的 `m_protoVersion`，默认 1 若未知）。
    - `HELLO`/`HELLO_ACK` 之后的**所有控制帧、媒体帧、反馈帧**的 `version` 字节 = 本会话 `m_protoVersion`（1 或 2）。`PAIRT_` 配对密钥阶段同理（协商版本在 HELLO/HELLO_ACK 后已定）。
    - 帧头 `version` 解析接受范围：控制面/反馈面在握手早期接受 `1..2`（即 `{1,2}`，拒绝 0 或 >2）；握手完成后严格校验 `version == session.m_protoVersion`（媒体/反馈包额外容忍等于对端 `m_protoVersion`）。媒体 `version` 接受 `{1, 2}` 且必须等于 `sessionTag` 对应会话的 `m_protoVersion`（在 `StreamSender`/`StreamReceiver` 中以会话版本构造头并校验）。
- **transcript（§6.2）**：
  - 前缀仍是 `"LanScreen/1"`（11B ASCII，不改）。
  - `u16 proto` = **协商版本 `m_protoVersion`**（不是写死 1，也不是客户端 proto_max）。
  - PC：`ControlServer.cpp` 中 `ti.proto = m_protoVersion`；`HELLO_ACK` 的 TLV `0x0001 ProtoMin` 写 `1`、`0x0002 ProtoMax` 写 `2`（服务端支持范围）。
  - TV：`ControlClient.kt` `onHelloAck` 中 `protoNegotiated = minOf(protoMax, Protocol.PROTO_MAX)`（校验 `protoMax >= Protocol.PROTO_MIN && protoMin <= Protocol.PROTO_MAX`），传给 `hs.onHelloAck(..., protoNegotiated)`，并保存 `sessionProtoVersion = protoNegotiated` 供控制帧封包、媒体帧校验、RESUME 使用。
- **会话密钥 HKDF info（§6.5）**：
  - 协商版本 == 1：`info = "LanScreen-Session-v1"`，长度 144B（与现状逐字节一致）。
  - 协商版本 == 2：`info = "LanScreen-Session-v2"`，长度 **208B**：
    - 前 144B 布局完全不变：`[0,32)` ctrlKeyC2S、`[32,64)` ctrlKeyS2C、`[64,96)` videoKey、`[96,128)` audioKey、`[128,132)` ctrlSaltC2S、`[132,136)` ctrlSaltS2C、`[136,140)` videoSalt、`[140,144)` audioSalt。
    - 新增后 64B（仅 V2 使用）：
      - `[144,176)` `fecKey`（32B，用于 FEC parity 包若加密时派生或 HMAC；当前 parity 随视频会话加密策略走 `videoKey`/`videoSalt`，`fecKey` 预留给 parity 独立 HMAC/nonce 域，本期主要用于向量与密钥隔离）
      - `[176,180)` `fecSalt`（4B）
      - `[180,184)` 保留 4B（填 0 的 HKDF 输出原样字节，不用作其它用途）
      - 其余 `[184,208)` 24B 为保留段（当前不使用，确保未来扩展不改 key 派生长度）。
  - 配对密钥 `pair`、PSK `pairing_secret`/`combine`、proof（proofC/proofS/proofAuth）**完全不变**（与 V1 相同 HKDF info 和 HMAC 标签）。

---

## 2. 新增 TLV 标签（tags.md 扩展，编号永久不复用）

全部可选字段，未知 tag 跳过；旧端忽略。所有整数 LE。

| tag | 常量名（C++/Kotlin） | 类型 | 长度 | 所在消息 | 说明 |
|---|---|---|---|---|---|
| `0x0076` | `StatsIntervalMs` / `TAG_STATS_INTERVAL_MS` | u16 | 2 | `STREAM_CONFIG` (`0x10`) / `STREAM_CONFIG_ACK` (`0x11`) / `STREAM_START` (`0x12`) | 期望 TV 发送 `STATS_REPORT` 的周期 ms，范围 `[50, 2000]`，默认 `500`。V2 ABR 在会话建立后请求 `100`（50–1000 内），TV 收到 ACK/START 后按此周期上报 STATS_REPORT（不必重启会话，直接改上报定时器周期） |
| `0x0077` | `EncoderOutKbps` / `TAG_ENCODER_OUT_KBPS` | u32 | 4 | `STATS_SNAPSHOT` (`0x17`)（可选，PC→TV 诊断） | PC 编码器近 1s 实际输出码率 kbps（0 表示未知） |
| `0x0078` | `StatsFastPayload` / 不使用（反馈裸载荷见 §3） | bytes | ≤20 | — | 保留（STATS_FAST 直接放 UDP 反馈包 bitmap 区，不走 TLV） |
| `0x0079` | `QosAction` / `TAG_QOS_ACTION` | u8 | 1 | `STREAM_START` (`0x12`) 与 `STREAM_CONFIG_ACK` (`0x11`) 可选 | 流内动态降级标志：`0=normal`（默认），`1=bitrate_only`（仅码率变），`2=degrade_fps`（fps 降低），`3=degrade_resolution`（分辨率/fps 均变，编码器已重建）。TV 收到 `STREAM_START` 或 `STREAM_CONFIG_ACK` 且 width/height/fps 与当前实际渲染配置不同（且 sessionTag 不变）时，必须按新参数重建解码器/渲染尺寸，而不是忽略 |

> `STREAM_CONFIG` 解码侧（PC `decodeStreamConfig`、TV `ControlCodec`/`parseStreamConfig`、shared-protocol `StreamConfig`）都要解析 `0x0076 stats_interval_ms`（可选，默认 500）；PC `encodeStreamConfig` 当 `statsIntervalMs != 500` 或 V2 会话时写出 `0x0076`。TV 侧收到服务端主动发来的 `STREAM_CONFIG_ACK` 或 `STREAM_START` 时必须更新上报周期与视频参数（见 §9 TV 侧说明）。
> 注意：TV 目前只把 `STREAM_CONFIG_ACK` 当确认处理，`STREAM_START` 只取 `sessionTag`。**V2 TV 必须**：在 `STREAM_START` 与 `STREAM_CONFIG_ACK` 中若 TLV 含 `width(0x0021)`/`height(0x0022)`/`fps(0x0023)`（或 `0x0079 qos_action`），解析并通过 `ControlEvent`（如扩展现有事件或新增 `ControlEvent.StreamParamsChanged(width, height, fps, bitrateKbps, codec, qosAction, sessionTag)`）通知 `SessionController`/`PlaybackActivity` 更新编码参数并重建解码器（若宽高或 codec 变化）。保持 V1 行为：V1 会话无 `0x0079` 且无变化时不触发重建。

---

## 3. 反馈通道 V2（UDP 47824，20B 定长头不变）

20B 头：`magic(0x4C46) | version(1或2) | type | sessionTag u32 | feedbackSeq u32 | frameId u32 | bitmapLen u16 | reason u16`，后接 `bitmap[bitmapLen]`，尾部 8B `HMAC-SHA256(ctrlKeyC2S, header||bitmap)[:8]`。

- `bitmapLen` 上限仍 480（PC `parseFeedbackPacket` 与 `FeedbackReceiver` 的 480 检查保留）。
- **非 NACK 类型允许携带非空 bitmap 区作为扩展数据**：
  - `type = 3 (STATS_FAST)`：
    - 线格式固定 **20B 头 + 18B payload + 8B HMAC**（`bitmapLen = 18`，总包长 `46` B）。**当接收端版本/会话为 V1 或不带 payload（bitmapLen=0）时也必须兼容解析旧行为**（V1 STATS_FAST 可为 0B）。
    - 18B payload 布局（小端）：
      - `0..2` `loss_permille` u16（本统计间隔丢包率 ‰，0–1000）
      - `2..6` `interval_lost` u32（本间隔丢失包数）
      - `6..10` `interval_recv` u32（本间隔唯一接收包数，不含重传重复）
      - `10..12` `arrival_jitter_us` u16（到达间隔抖动均值 us/10 或 ms——**定义：单位 0.1ms，即 值/10 = ms**，封顶 65535）
      - `12..14` `trend_delay_ms` **i16**（有符号！到达延迟趋势估计 ms，正数=拥塞排队延迟上升，负数=排空，LE）
      - `14..16` `decode_ms_avg` u16（近窗平均解码耗时 ms）
      - `16..18` `buffer_frames` u16（当前 jitter 缓冲帧数）
    - `frameId` 字段填 TV 当前 `highestFrameId`（或最近完整组帧的 frameId，诊断用）；`reason` 填 0。
    - `feedbackSeq` 严格递增（会话内单调递增，回绕 u32）。PC `FeedbackReceiver` 对 `feedbackSeq` 的幂等判定由“仅等于 lastSeq”保持（现在就是这样，OK），但需把 `StatsFast` 的 payload 完整传给信号 `statsFastReceived(quint32 sessionTag, const QByteArray& payload)`。
      - **接口变更**：把 `FeedbackReceiver::statsFastReceived(quint32 sessionTag, quint32 frameId)` 改为 `statsFastReceived(quint32 sessionTag, quint32 frameId, const QByteArray& payload)`（保留 frameId 参数兼容现有任何 connect 或测试）。在 `SessionOrchestrator` 中连接该信号，解析 18B payload 驱动快 ABR。
- **PC 反馈包版本**：`FeedbackReceiver` 解析时接受 `version ∈ {1,2}`，编码/回复时按会话版本（反馈包 PC 基本只收不发；测试里 parse 要接受 1 和 2）。
- **HMAC 范围**：`HMAC(ctrlKeyC2S, header||bitmap)` 不变（header 含 version=2、bitmapLen=18）。
- NACK（type=1）** bitmapLen 必须 >0**；KeyframeReq（type=2）**bitmapLen 必须为 0**（shared-protocol `decodeFeedbackPacket` 之前强制非 NACK 必须空 bitmap，V2 必须放宽 type=3 允许 18B 或 0B）。

---

## 4. 媒体头 V2（24B 定长不变）与 GCM AAD 掩码（协议 V2 会话、协商版本==2 时）

24B 头字段偏移与 V1 完全一致：
`0:magic u16(0x5653) | 2:version u8 | 3:flags u8 | 4:sessionTag u32 | 8:packetSeq u32 | 12:frameId u32 | 16:fragIndex u16 | 18:fragCount u16 | 20:sendTsUs u32(LE)`。

- **version 字节**：= 会话协商版本（1 或 2）。
- **flags 字节**：
  - bit0 KEYFRAME (0x01)，bit1 CONFIG (0x02)，bit2 MARKER (0x04)，bit3 RETRANSMIT (0x08)，bit4 ENCRYPTED (0x10) 不变。
  - bits5-6 `payloadType`（H264=1, H265=2, Opus=3）。
  - **bit7 `0x80` = `kFlagFec`**（新常量名：`MFLAG_FEC` / `kFlagFec` / `kMediaFec`）：`1` 表示这是一个 **FEC parity 包**（载荷不是媒体分片，见 §5）。parity 包的 `payloadType` 与所属视频相同（H264 或 H265），`fragIndex`/`fragCount` 在 parity 包中有特殊含义（见 §5）。
  - PC `MediaHeader::parse` 当前 `flags = flagsByte & 0x1F` 会把 bit7 抹掉——**必须改为 `flagsByte & 0x9F`**（保留低 5 位与 bit7 FEC 位），`encode` 写 `flags | (payloadType << 5)`（确保 flags 与 payloadType 不冲突）。
- **GCM nonce**：不变，`nonce = salt4 || u64(packetSeq) LE`。
- **GCM AAD（RETRANSMIT 掩码）**：
  - 会话为 V2 且 `encrypted == true` 时：计算 AAD 使用 **24B 头的副本，其中 flags 字节（index 3）清除 bit3 RETRANSMIT（即 `aad[3] &= ~0x08`）**。线头（发往网络上的 datagram 头）保留真实的 RETRANSMIT 位不变。
  - 接收端解密时：同样把收到的 24B 头复制一份并 `aad[3] &= ~0x08` 作为 AAD 做 GCM open。
  - 会话为 V1（或未启用 V2 特性）时：AAD = 原 24B 头（与 V1 逐字节一致，保证旧端互通）。
  - CONFIG 包重复发送：已有逻辑用相同 packetSeq 重发同一 CONFIG——V2 下因为掩掉 RETRANSMIT，重发包与原包密文+tag 完全相同，GCM nonce 复用安全。`StreamSender` 重传时直接用缓存的已密封 datagram 把 RETRANSMIT 位置 1 即可（**优化：V2 下缓存原始密封后的 datagram，重传无需重新 GCM seal，只改头 bit3**；但要注意明文媒体不加密也直接复用缓存改 bit3）。为简单与兼容，允许重传时重封（因 AAD 已掩码，密文 tag 一致），只需保证发送的线上头带 RETRANSMIT 且 AAD 掩码一致。
- **重放窗口与 RETRANSMIT**：保持现有语义（重传复用相同 packetSeq，接收端窗口允许 RETRANSMIT/CONFIG 在组帧仍缺且 frameId 窗口内时补入）。
- **sendTsUs 32 位回绕安全**：
  - `sendTsUs` 仍是 u32（微秒低 32 位）。接收端比较两个 sendTs 或算差值时必须使用回绕安全差值：把 `u32` 转 `long` 后做 `(a - b).toInt()`（有符号 32 位差）或 `Int` 减法，单位 us；例如 `(tsNow.toInt() - tsPrev.toInt())` 在 71.6 分钟回绕点依然正确（只要真实间隔 < 2^31 us ≈ 35.8 分钟）。
  - TV `JitterBuffer` 排序不得用 `<=` 对跨回绕时间戳判大小：改用回绕安全差值 `((frame.sendTsUs.toInt()) - (other.sendTsUs.toInt()))`（注意负值转换：`sendTsUs` 传 Long 时先 `and 0xFFFFFFFFL` 再 `.toInt()`）。对负差值做最小插入排序，或按单调到达+回绕修正映射成 64 位扩展时间戳再排序。**推荐在 `StreamReceiver` 内把 32 位 `sendTsUs` 扩展为会话内单调 64 位微秒时间戳**（记录 `lastSendTs32` 与 `epochHighBits`，回绕时高位 +1<<32），回调 `onVideoFrame` 时把扩展后的 64 位微秒时间戳传给 `JitterBuffer`（JitterBuffer 内部继续按 Long 比较，回绕免疫）。同理音频若需要时间戳也用同一扩展逻辑。

---

## 5. RS(255, k) FEC 设计（GF(2^8)，Cauchy/Vandermonde 矩阵，跨平台纯软件实现）

### 5.1 线格式：parity 如何放进现有 24B 头且不新增头长

为了不改 24B 媒体头长度（保持 `kMediaHeaderSize = 24`），FEC parity 包复用现有头字段如下：

- 一个**编码组（FEC group）** = 同一视频帧（同一 `frameId`）内连续的一段分片：
  - `k` 个数据分片（`dataShards`），对应分片序号区间 `[baseFrag, baseFrag + k - 1]`（`baseFrag` = 组内第一个分片的 `fragIndex`）。
  - `m` 个 parity 分片（`parityShards`），序号 `p = 0 .. m-1`。
- **parity 包的 24B 头字段填法**（flags 置 `kFlagFec` = `0x80`，其余 flag 如 ENCRYPTED 照常）：
  - `packetSeq`：**独立递增的序号，不与数据分片的 packetSeq 冲突！**
    - 做法：数据分片与 parity 分片共享 `packetSeq` 计数器（继续 `++m_packetSeq` 单调递增分配），**但接收端不能靠 packetSeq 空洞 NACK 把 parity 包当成丢失的数据分片**——parity 包只用来补洞，本身丢失不触发 NACK（或只忽略）。
    - 更简单、零歧义的方案（**采用此方案**）：parity 包的 `packetSeq` **固定复用本组第 0 个数据分片的 `packetSeq`** 不变？不行，重放窗口和幂等会丢弃。
    - **最终采用方案（干净、无碰撞）**：`packetSeq` 照常全局单调递增（每个发出的 UDP 包包括 parity 都有唯一 `packetSeq`，避免 GCM nonce 复用与重放窗口冲突）；接收端在 `GapNackTracker` 之前先判断 `flags & kFlagFec`：**若是 FEC 包，直接送入 FEC 恢复器，不送入 `GapNackTracker.onPacket`，也不计入 expectedPackets/uniqueReceived（或单独计入 fecReceived 计数）**。这样数据 `packetSeq` 因 parity 插入造成的空洞**怎么办**？
      - 注意：数据分片的 `packetSeq` 只在数据包之间递增，parity 分片如果也递增 `m_packetSeq`，就会在数据序号里**插入空洞**，导致 TV 的 `GapNackTracker` 把 parity 占掉的 seq 误判为丢失的数据分片！
      - **因此契约强制规定**：**`packetSeq` 只对数据分片（含 CONFIG）递增；parity 包使用单独的 `packetSeq` 派生空间或干脆不占数据 seq**：
        - 最简单且无歧义：**parity 包的 `packetSeq` 字段填它所属组首个数据分片的 `packetSeq`（`groupFirstSeq`）**！因为 parity 包带 `kFlagFec` 位，接收端对 `kFlagFec` 包**跳过 replayWindow 去重与 seq 连续性检查**（FEC 包不推进 `highestSeq`、不进 `videoReplay.accept`，只做 HMAC/GCM 校验或直接进 FEC 恢复器，用 `(frameId, groupIndex, parityIndex)` 去重）。同组多个 parity 包用 `fragIndex` 区分 parity 序号（见下），不会互相去重（因为根本不走 replayWindow）。
        - 这样**数据分片的 `packetSeq` 严格连续无空洞**（与 V1 完全一致！GapNackTracker 的 `seq - fragIndex` 反推逻辑完全不受影响！）。同时 GCM nonce 若用 `packetSeq` 会与该组数据分片相同——**所以 V2 FEC 包即使加密，nonce 也必须与数据分片不同**：
          - **规定：V2 的 parity 包不单独 GCM 加密**（`ENCRYPTED` 标志对 parity 包**强制不置位**，payload 为明文 parity 字节 + 尾部 8B `HMAC-SHA256(videoKey, parityHeader || parityPayload)[:8]`？或者干脆明文不加密——高码率本来就明文，低码率 LAN parity 只是冗余 XOR/矩阵线性组合，不泄露额外明文结构，且防止 nonce 冲突最干净）。
          - **最终决定（写死，勿偏离）**：parity 包 **`ENCRYPTED` 不置位（恒明文）**，`packetSeq` 填组首数据分片的 `packetSeq`，接收端见 `kFlagFec` 直接走 FEC 分支（不查 replayWindow、不进 GapNackTracker、不计入视频丢包统计），并校验 `sessionTag`、`version`、`fragCount` 字段语义。这样 GCM nonce 绝不与任何数据分片冲突，seq 连续性零污染。
  - `frameId` = 所属帧的 `frameId`。
  - `fragIndex`（u16）= **该 parity 包在本 FEC 组内的 parity 序号 `p`（0..m-1）加上一个偏移标识**？不需要偏移（已用 `kFlagFec` 区分）。直接填 `p`（0-based parity index）。
  - `fragCount`（u16）= **组编码信息打包**，因为接收端恢复必须知道组边界与 k/m。为避免额外 TLV/扩展头，把 `fragCount`（16 位）按如下**固定位域**编码？16 位不够用（k 最大 100，m 最大 50，需要 log2(101)+log2(51) ≈ 13 位，加 baseFrag 放不下）。
  - **因此给 FEC parity 包加一个紧凑的 8B 私有前缀（放在 payload 的最前面）**，数据分片载荷格式**完全不变**！
    - parity 包 payload（加密=不加密，纯 bytes）共 `8 + parityLen` 字节：
      - `[0]` `u8 version` = `1`（FEC 子格式版本）
      - `[1]` `u8 k`（data shards 数，`1..200`）
      - `[2]` `u8 m`（parity shards 数，`1..100`，且 `m < 256`）
      - `[3]` `u8 flags`（保留 0）
      - `[4..6]` `u16 baseFrag`（LE，本组第一个数据分片的 `fragIndex`）
      - `[6..8]` `u16 totalFragCount`（LE，本帧总数据分片数 `fragCount`，等于数据包头的 `fragCount`）
      - 尾部：`parityLen` 字节 parity 数据（= 组内最大数据分片长度 `shardLen`，**每个数据分片在参与 RS 编码前用 0 右补齐到 `shardLen`**；`shardLen` 由数据包长度可知：接收端恢复后每片取 `min(shardLen, 原长)`——**但补齐后的短分片长度怎么办？** 用 `[4..6]`？不够。把 `shardLen` 也放进头里！）
    - **扩展为 10B FEC 前缀**（简单直白，无位运算歧义）：
      - `[0]` `u8 fecVersion` = `1`
      - `[1]` `u8 k`（1..200）
      - `[2]` `u8 m`（1..100）
      - `[3]` `u8 groupIndex`（同一帧内第几个 FEC 组，从 0 开始；用于一帧超过 k 个分片时分多组）
      - `[4..6]` `u16 baseFrag`（LE）
      - `[6..8]` `u16 shardLen`（LE，补齐后的分片长度，≤1160；非 1160 的短数据分片在 FEC 恢复后右端补零到 `shardLen`，所以 **发送端分片时前 `fragCount-1` 片长度都是 `kMediaPayloadMax` (1160)，只有最后一片可能是短的**！恢复后**最后一片（fragIndex == totalFragCount-1）的长度如何知道**？Annex-B 帧在解码器端可容忍尾部 0 填充？**不可靠**！所以用 2 字节记录**最后一个分片的有效长度 `lastShardLen`**）
      - `[8..10]` `u16 lastShardLen`（LE，本组最后一个数据分片的有效长度；对于不满组的尾组就是它自己最后一片的实际长度）
      - `[10..10+shardLen]` parity 字节。
    - 于是本组数据分片区间：`[baseFrag, baseFrag + k - 1]`，每片长度均为 `shardLen`，除了分片序号为 `baseFrag + k - 1` 的那片长度是 `lastShardLen`（注意：**发送端构造 RS 输入时**，对 `i` in `0..k-1`，第 `i` 个分片的真实数据长 `realLen = (i == k-1) ? lastShardLen : shardLen`，取 `realBytes` 并在右侧补 0 到 `shardLen` 作为 RS 输入；恢复出第 `k-1` 个分片时截取前 `lastShardLen` 字节，其它分片截取前 `shardLen` 字节——非组尾分片本来就 `== shardLen`）。
    - `fragCount`（u16 头字段）对 parity 包填 `totalFragCount`（本帧数据总分片数，便于诊断；但真实组边界以 10B FEC 前缀的 `baseFrag`/`k`/`totalFragCount` 由第 3 字节未列——**把 `totalFragCount` 也放进去**，前缀改成 12B，一眼看全）：
      - `[0]` `u8 fecVersion = 1`
      - `[1]` `u8 k`（1..200）
      - `[2]` `u8 m`（1..100）
      - `[3]` `u8 reserved = 0`
      - `[4..6]` `u16 baseFrag`（LE）
      - `[6..8]` `u16 totalFragCount`（LE，本帧数据总分片）
      - `[8..10]` `u16 shardLen`（LE）
      - `[10..12]` `u16 lastShardLen`（LE）
      - `[12..12+shardLen]` parity bytes
      - 常量 `kFecParityPrefixSize = 12`（Kotlin `FEC_PARITY_PREFIX_SIZE = 12`）。
    - parity 包头的 `fragIndex` = `p`（0..m-1），`fragCount` = `totalFragCount`（u16 同数据包）。
    - 单包长度上限：`24 + 12 + 1160 = 1196` ≤ 1200（若加密也无 tag 因为不加密），满足 MTU 约束。

### 5.2 GF(256) 参数与生成矩阵（必须与向量逐字节一致！）

- 本原多项式：`0x11D`（`x^8 + x^4 + x^3 + x^2 + 1`），生成元 `α = 2`（标准 RS(255,k) GF(256)）。
- **生成矩阵行定义（系统码 systematic code）**：
  - `k` 个数据分片对应 `k` 个输入字节列向量；生成矩阵 `G` 是 `(k+m) × k` 矩阵：
    - 前 `k` 行 = 单位矩阵 `I_k`（数据分片原样通过，`shard_j = input_j`）。
    - 第 `k + p` 行（第 `p` 个 parity，`p = 0..m-1`）= **Vandermonde 行**：`coeff[j] = gfPow(j + 1, p + 1)`？Vandermonde 在扩展 `I_k` 拼接时不保证所有 `m` 行子矩阵可逆（当删掉某些数据列后剩下的 `k` 行未必可逆——经典 Vandermonde 只有纯 Vandermonde 保证任意 k 行可逆，拼接 I_k 后经典结论不成立！）。
    - **必须使用 Cauchy 矩阵（保证任意 k 行子矩阵可逆）**：构造 `k+m` 行：
      - 前 `k` 行单位阵 `I_k`。
      - 第 `k + p` 行（parity `p`）对第 `j` 列（`j = 0..k-1`）的系数：`coeff(p, j) = gfInv(gfXor(byte(p), byte(j)))`，其中 `byte(p) = p`（`0..m-1`），`byte(j) = 128 + j`（`0x80 .. 0x80+k-1`，因为 `k ≤ 128`？若 k 可达 200 则 `0x80+j` 超过 255！**限制 `k ≤ 127`**，则 `128 + j ∈ [128, 254]`，与 `p ∈ [0, 100]` 不重叠，XOR 永不为 0，满足 Cauchy 定义域两两不交条件！）。
      - **冻结参数**：`k ∈ [1, 127]`（实现允许最大 127），`m ∈ [0, 100]`（`m=0` 表示不生成 parity；`m` 允许 `0`，但仅当 `m >= 1` 时发包）。
      - Cauchy 系数：`c(p, j) = gfDiv(1, (p) ^ (128 + j))`（GF(256) 乘法逆元，`p ∈ [0..m-1]`，`j ∈ [0..k-1]`，两者 XOR 范围非零）。
      - 第 `p` 个 parity 字节 `P_p[t] = ⊕_{j=0}^{k-1} gfMul(c(p, j), D_j[t])`。
- **接收端恢复算法（标准高斯消元求逆矩阵子块）**：
  - 给定本组 `k+m` 个分片中的任意子集，设收到其中 `k` 个不同的分片（不足 k 个则不能恢复），且每个分片有行号 `rowIndex`（数据分片 `fragIndex ∈ [baseFrag, baseFrag+k)` 对应 `row = fragIndex - baseFrag`；parity 包 `p ∈ [0,m)` 对应 `row = k + p`）。
  - 构造 `k × k` 矩阵 `M`：第 `r` 行（对应收到的第 `r` 个分片）取 `G` 的第 `rowIndex[r]` 行。
  - 求 `M` 在 GF(256) 上的逆矩阵 `M^{-1}`（标准 Gauss-Jordan 消元，主元非零因 `gfInv` 存在；若某列全 0 主元不可交换则消元失败，但 Cauchy 性质保证任意 k 行必可逆）。
  - 用收到的 `k` 个分片（每个长 `shardLen`）左乘 `M^{-1}` 得到原始 `k` 个数据分片：`D_j = ⊕_r gfMul(Minv[j][r], R_r)`。截取长度的规则见上（第 `k-1` 片用 `lastShardLen`，其余 `shardLen`）。
- **带宽开销上限**：发送端生成 parity 字节数计入 pacing（parity 包也走同一个令牌桶/队列发送；为避免 parity 挤死实时 P 帧，parity 包放在**本组数据包之后立即发送**，与普通 `m_pending` 同优先级或紧跟组尾，**不进 `m_urgent`**——`m_urgent` 留给重传与 IDR）。
- **自适应 parity 比例（默认策略，V2 启用时）**：
  - 默认基线 `fecPercent = 10`（即每 100 字节数据约 10 字节 parity，`m = ceil(k * percent / 100)`，且当 `m > 0` 且 `percent > 0` 时保证 `m >= 1` 若 `k >= 4`）。
  - 按最近 STATS（lossPermille 或 STATS_FAST 的 lossPermille）动态调整：`percent` 夹在 `[0, 30]`：loss ≤ 10‰ → 5%（P 帧）/ IDR 固定 15%；loss 30–80‰ → 15%；loss > 80‰ → 25%；loss == 0 且连续稳定可降低到 5%。**纯函数策略放 `QosMath.h` 或单独头/kt 便于单测**（`int fecPercentForLoss(quint32 lossPermille)`，IDR 时 `max(percent, 15)`）。
  - 分组规则：一帧按 `kMax = 64` 个数据分片一组切分（最后一组取剩余分片数 `k`，`k ∈ [1, 64]`）。**只对视频（H264/H265）启用 FEC，音频不启用**；明文/加密视频流都可以加 parity（parity 本身恒不加密，见上）。
  - 开关：PC 侧 `StreamSender::Config` 增加 `bool fecEnabled = false;`（会话协商 V2 + caps bit17 时置 true）；V1 会话强制 false。
- **接收端恢复集成（TV `StreamReceiver` 内）**：
  - 新建纯 Kotlin 类 `FecDecoder`（文件 `android-tv-client/app/src/main/java/com/lanscreen/tv/media/FecDecoder.kt`）与共享纯逻辑 `Gf256`（或放同一个文件 / `shared-protocol` 同步一份）。
  - 维护按 `(frameId, baseFrag)` 索引的组状态：`k, m, shardLen, lastShardLen, totalFragCount`，已收分片 `map[rowIndex -> ByteArray]`（数据分片长度不足 `shardLen` 时右侧补零，若是组尾分片且已收到 `lastShardLen` 字节则右侧补零到 `shardLen`）。
  - **每当数据分片到达（正常重组路径仍然走 `videoAssembler.offer`！FEC 只是补充，不改变正常收包路径）**，同时把 `{rowIndex, paddedData}` 存进 `FecDecoder`；**当 parity 包到达**也存进 `FecDecoder`。
  - 触发恢复条件：某组**缺失的数据分片数 `missing <= 已收到的分片总数 - k`** 且 `已收到的分片总数 >= k`（即可用任意 k 个不同分片解出全部缺失数据分片）→ 立即恢复出缺失的数据分片字节，**直接调用 `videoAssembler.offerIfMissing(frameId, fragIndex, fragCount, recoveredBytes, keyframe, false, marker, sendTsUs)`（或 `offer`）喂入组帧器**，并计入 `recoveredCount`！
  - 组状态过期清理：`highestFrameId - frameId > 64` 或组创建超过 500ms 时删除；组状态表上限 64 个防 OOM。
  - **恢复出的分片也喂给 `GapNackTracker` 消洞**：恢复成功后从 `GapNackTracker` 删除对应 `seq` 的空洞（可给 `GapNackTracker` 加一个 `fun cancelHole(seq: Int)` 方法）。

---

## 6. ABR / QoS 增强（Windows 端为主，纯逻辑入 `QosMath.h` 便于单测）

### 6.1 `QosMath.h` 新增纯函数（Windows 与 selftest 共用；TV 不需要这些，TV 只需要 trendline 计算）

在 `windows-client/src/core/QosMath.h` 新增（`namespace lsc`，`inline` 纯函数）：

1. `inline quint32 qosLocalDropPermille(quint64 droppedFrames, quint64 totalFrames)`：本地发送队列丢弃分片/帧的比例（‰）。调用方传入本窗口的 `droppedFrames`（`droppedQueued` 增量或 `droppedFrames` 增量——统一用 `droppedQueued` 的区间增量 + `enqueue` 丢帧折算？**统一约定**：`StreamSender::Stats` 新增 `quint64 droppedEnqueuedFrames` 或在 `dropQueuedDatagram` 只计分片；为简单与真实，传入 `droppedQueued` 分片增量与窗口总发送分片数，计算 `dropped * 1000 / (sentPackets + dropped)`）。
2. `inline int trendlineOveruseMs(qint64 accumulatedDelayMs, qint64 thresholdMs)`：趋势值超阈值时返回建议降档幅度（返回 0 表示无 overuse，>0 表示拥塞指数）。更简单实用：
   `inline bool qosIsDelayOveruse(int trendDelayMs, int thresholdMs = 25)` → 返回 `trendDelayMs >= thresholdMs`。
3. `inline int fecPercentForLoss(quint32 lossPermille, bool isKeyframe)`：
   - 基础：`loss <= 10` → 5；`loss <= 30` → 10；`loss <= 80` → 15；`loss <= 150` → 20；`loss > 150` → 25。
   - 若 `isKeyframe`：`std::max(v, 15)`。
   - 上限 30。

### 6.2 `StreamSender`（Windows `src/net/StreamSender.{h,cpp}`）改动

1. `Config` 新增：`quint8 protoVersion = 1;`（构造时从 `SessionOrchestrator` 会话传入 `session->protoVersion()`）与 `bool fecEnabled = false;`。
   - `protoVersion == 1` 时行为必须与现状完全兼容（帧头 version=1、AAD 不掩 RETRANSMIT、不发 FEC）。
2. `Stats` 已有 `droppedQueued`、`droppedFrames`、`retransmits`、`bytes`、`packets`、`currentKbps`、`queueMs`。再补充 `quint64 fecPackets = 0;`（累计发出的 parity 包数）与 `quint64 encodedKbpsMeasured = 0;` 不必放 sender（编码器产出速率在 `SessionOrchestrator` 的 `encoded` 回调统计更准）。
3. **RETRANSMIT AAD 掩码**：`buildDatagram(inHeader, payload, retransmit, ok)` 在加密分支中：
   - `header.flags |= kFlagRetransmit`（若 retransmit）；
   - 若 `m_config.protoVersion >= 2`：AAD 用 `header` 的 24B 编码拷贝并将 index 3 的字节 `&= ~0x08`，GCM seal 用此 AAD；发出的 datagram 头仍是原始 `header.encode()`（带 bit3）。
4. **媒体头 version**：`MediaHeader::encode()` 默认写 `kProtocolVersion`（改为支持会话版本——**方案**：`MediaHeader` 新增字段 `quint8 version = kProtocolVersion;`，默认 `1` 保持 V1 测试/向量不变，`encode()` 写 `version`；`StreamSender` 设 `header.version = m_config.protoVersion`）。
   - `parse` 接受 `ver == 1 || ver == 2`（不再写死 `!= kProtocolVersion`），把 `out->version = ver`。
   - `ControlFrame` 同理：`encodeHeader` 当前写 `kProtocolVersion`——`ControlFrame` 也加 `quint8 version = kProtocolVersion;`（默认 1），`parseHeader` 接受 `ver == 1 || ver == 2` 并填 `out->version = ver`。`buildControlFrame` 保持原签名（写 `kProtocolVersion`=1 或重载带 version），`ControlSession` 发送加密控制帧走 `sealControl`（检查它内部怎么 encode——在 `ControlServer.cpp` 里 seal 时用的哪个函数需核实并改成带 session version 的 encode）。**验收硬指标：selftest 现有 V1 向量测试（帧头 version=1）必须全过，同时新加 V2 会话控制/媒体帧测试验证 version=2 与跨会话互通。**
   - 反馈包：`FeedbackPacket` 加 `quint8 version = 1;` 或 `buildFeedbackPacket` 用 `kProtocolVersion`（若 `kProtocolVersion` 改成 2 会让 V1 向量失败——**严禁把 `kProtocolVersion` 改成 2！**）。**关键冻结决定**：`kProtocolVersion`（C++ `Protocol.h` 和 `shared-protocol`）**保留 = 1**（作为默认/基础版本常量，所有现有 V1 向量默认构造出来的字节仍含 `version=1`），新增常量 **`kProtocolVersionV2 = 2`（Kotlin `PROTO_V2 = 2`）** 与 **`kProtocolVersionMin = 1` / `kProtocolVersionMax = 2`（Kotlin `PROTO_MIN = 1`, `PROTO_MAX = 2`）**。所有 `encode` 默认用 `version` 成员（默认 `kProtocolVersion`=1）；`parse` 接受 `{1, 2}`；`shared-protocol` 的 `MediaHeader` 已有 `version` 字段，`ControlHeader` 已有 `version` 字段，`FeedbackPacket` 加 `version` 字段（默认 `kProtocolVersion`=1），decode 接受 `version == 1 || version == 2`。**这一条保护所有 V1 向量不炸。**
5. **FEC 发送集成（`StreamSender`）**：
   - 在 `fragmentAndSeal` 完成一帧的数据分片入队后（若 `m_config.fecEnabled` 为 true 且非 `configPacket`——CONFIG 包本身已连发 3 次，无需 FEC；IDR 和 P 帧都加 FEC），对数据分片分组（每组 ≤ 64 片）：
     - 计算 `k` = 组内分片数，`percent = fecPercentForLoss(currentLossPermilleEstimate, isIdr)`（`StreamSender` 记录 `m_lastKnownLossPermille`，通过新方法 `void updateNetworkQuality(quint32 lossPermille, int trendDelayMs)` 由 `SessionOrchestrator` 在每次 STATS/STATS_FAST 时同步更新；默认 0‰）。
     - `m = min(100, (k * percent + 99) / 100)`（向上取整；`percent > 0 && k >= 2 && m == 0` 时 `m = 1`）。若 `m == 0` 跳过。
     - 按 §5 的 Cauchy 矩阵计算 `m` 个 parity（每个 `shardLen` 字节），构造 12B 前缀 + parity bytes 作为 payload，创建 `MediaHeader`（`flags = kFlagFec | (m_config.payloadType == H265 ? 0 : 0)`，payloadType 用 `m_config.payloadType`，`version = m_config.protoVersion`，`sessionTag` 同，`packetSeq = 组首数据分片的 packetSeq`（组内第一个分片的 seq，即 `firstSeqOfGroup`），`frameId = frameId`，`fragIndex = p`，`fragCount = totalFragCount`）。**注意：上面 parity 包里 `packetSeq` 若用 `firstSeqOfGroup`，同组多个 parity（p=0,1）的 `packetSeq` 相同但 `fragIndex` 不同，因为不走 replayWindow 且 GCM 不加密，无冲突**；不过为了日志清晰，`packetSeq` 填 `firstSeqOfGroup` 即可，FEC 内部靠 `(frameId, baseFrag, fragIndex=p)` 识别。
     - 将 parity datagram 放入 `QueuedDatagram`（`idr=false, config=false`，但加一个 `bool fec = true;` 字段让丢弃裁剪时**优先丢 parity 而不是丢数据帧**！裁剪循环先丢 `fec` 的 datagram，再按整帧丢 `m_pending`）。parity 包**不进 `m_cache`**（重传 parity 无意义，NACK 来了重传数据分片即可；注意 `m_cache` 现在按 `frameId` 遍历重传，parity 若进 cache 且 `fragIndex` 是 `p` 会跟数据分片混淆——**所以 parity 绝不进 `m_cache`！**）。
     - 发出去的 parity 字节数计入 `m_stats.bytes`/`m_stats.packets`？**不计入 `m_stats.packets`**（避免污染 currentKbps 或发送速率统计？其实 `currentKbps` 是真实带宽，包含 parity 才真实；`packets` 仅用于日志，包含也无妨；`fecPackets` 单独计数）。
6. **重传死线对齐（P0-3）**：
   - `StreamSender` 新增成员 `qint64 m_peerRttMs = 10;`（由 `updateNetworkQuality` 或新参数更新），`processNacks()` 遍历 `m_cache` 找 `frameId` 的缺失分片时，检查该缓存分片的年龄 `nowMs - c.timestampMs`：
     - 若 `nowMs - c.timestampMs > max(80, peerRttMs * 3 + 30)` 且该帧号 `< m_highestSentFrameId - 12`（超过约 12 帧仍缺、参考链多半已重建）→ 跳过重传，计入 `m_stats.nackExpiredSkipped`（新计数器）。对关键帧（IDR）适度放宽（IDR 缓存超龄仍重传一次价值高——若 `c.header.flags & kFlagKeyframe` 则放宽到 600ms）。缓存里 `CachedPacket` 加 `bool keyframe = false;`。

### 6.3 `FeedbackReceiver`（Windows `src/net/FeedbackReceiver.{h,cpp}`）

- `parseFeedbackPacket` 支持 `version == 1 || version == 2`。
- `FeedbackPacket` 结构加 `quint8 version = 1;`（可选）。
- `StatsFast` 信号改为 `statsFastReceived(quint32 sessionTag, quint32 frameId, const QByteArray& payload)`，`handleDatagram` 中 `case StatsFast: emit statsFastReceived(pkt.sessionTag, pkt.frameId, pkt.bitmap); break;`。保留 `pkt.bitmap.size() <= 480` 校验（18B payload 自然通过）。

### 6.4 `SessionOrchestrator`（Windows `src/core/SessionOrchestrator.{h,cpp}`）

1. **编码器实际产出速率统计（P0-1 核心）**：
   - 在 `group->encoder` 的 `encoded` 信号槽（`SessionOrchestrator.cpp:1873` 附近）里，按 1 秒滑动桶累计**非 CONFIG 编码包的字节数**（`packet.data.size()`），算出 `measuredEncodeKbps = bytes * 8 / 1000`（每秒更新一次），存到 `Group`（如 `std::atomic<quint32> measuredEncodeKbps{0};` 和 `std::atomic<qint64> lastEncodeSampleMs{0};`）。
   - 注意：桌面静止帧率低时编码器本身输出很少（不是“没执行码率”），因此“码率不生效”判据必须是：**最近 1 秒 `measuredEncodeKbps` 明显高于 `currentKbps × 1.35` 且同时伴随本地发送队列丢弃（`droppedQueued` 增量 > 0 或 enqueue 丢帧 > 0）或网络丢包率 ≥ 80‰**。连续满足 **3 个周期（~3s）** 才触发一次“编码器码率不生效恢复动作”。
   - **恢复动作分级（避免一重建就闪黑）**：
     - 第 1 次：先 `encoder->setBitrate(max(floorKbps, current/2))` 并打日志；
     - 若再过 3s 仍不生效 → **重建编码器实例**（复用 `createGroup` 中创建 `EncoderWorker` 的相同配置但用降下来的 `currentKbps` 和降档后的 fps/分辨率；需抽出一个私有辅助方法如 `bool restartGroupEncoder(Group* g, const StreamConfig& newCfg, bool forceFallbackBackend)`，关闭旧 `EncoderWorker`、以 `newCfg` 新建 `EncoderWorker`、保持 `group->senders` 不变但请求 IDR，并 `broadcastStreamConfigToGroup(g, newCfg, qosAction)` 通知组内所有会话新参数）。**抽方法时务必小心线程与 `group->mutex` 死锁（不要在持锁状态做 `stopWorker` 阻塞 join 2s，参考现有 `destroyGroup`/重建编码器的安全做法）**。
     - 若重建后连续 2 次仍不生效且当前 backend 是硬编 → 重建时 `forceFallbackBackend` 切到软编（`EncoderBackend` 枚举查一下 Ffmpeg 的枚举值，或把 `group->config.codec` 从 HEVC 切到 H264——**优先切 codec HEVC→H264 + 重建**，因为问题本身就出在 HEVC MFT 忽略码率；切 H264 需 TV 支持 H264，caps bit0 检查，TV 都支持 H264）。
   - **降级阶梯（fps → 分辨率）**：
     - 当码率已到 `floorKbps` 且丢包/本地丢帧仍持续超阈值（连续 3 个窗口），触发降级：
       - 第一档：`fps` 从当前降到 `max(24, fps/2*?)` → 具体：`60 → 30`，`30 → 24`（最小 24，受协议 `fps ∈ [24,60]` 约束）。
       - 第二档（已 fps≤24 或 fps 降档无效）：分辨率降一档（保持 16:9 或原宽高比缩放到偶数并对齐 16：`3840x2160 → 2560x1440 → 1920x1080 → 1280x720`），`fps` 维持当前降级后的值。
       - 每次降级：重建编码器（用 `restartGroupEncoder`）+ `g->config` 更新 + 向组内所有成员会话发送下行 `STREAM_CONFIG_ACK`（`sendControl(MsgType::StreamConfigAck, proto::encodeStreamConfigAck(newCfg, 0, QString()))`，带 `Tag::QosAction`）与 `enterStreaming` 风格的 `STREAM_START`（**TV 契约已保证收到新 width/height/fps 或 qos_action 时重建解码器**），随后请求 IDR。
     - **自动恢复（hysteresis）**：当链路连续干净（`loss <= 10‰` 且无本地丢帧）持续 ≥ 15s 且发生过 `degrade` 时，逐级回升（一次只回一档：先回分辨率，再回 fps），每次回升间隔 ≥ 15s。不回升用户手动选择的初始 `cfg` 上限以上（用 `Group` 新增 `StreamConfig userBaseConfig;` 记录用户协商的原始配置）。
   - **ABR 多输入改造**：
     - 输入信号：`lossPermille`（网络丢包，现有 2s 窗保留作兜底）、**本地丢弃率 `localDropPermille`**（`droppedQueued` 增量）、**`stats.trendDelayMs`**（来自 STATS_FAST 或 STATS_REPORT）、**`stats.decodeMs`**（TV 上报的 `decode_ms_avg`——若 `decodeMs` 持续 > 帧间隔预算的 1.2 倍，例如 60fps 时 > 20ms，则优先降 fps/分辨率而非继续砍码率）。
     - 窗口：`STATS_FAST`（100–200ms 一次）驱动的快速降档（**只允许降档，不允许升档**，最小间隔 500ms，避免 100ms 抖动来回切）：收到 STATS_FAST 时若 `loss_permille >= 150` 或 `trend_delay_ms >= 40` 且距上次降档 ≥ 500ms → 立即 `current = max(floorKbps, current * 0.75)` 并下发 `encoder->setBitrate` + sender `updateBitrate`（不重建编码器，只改码率；更新 `g->currentKbps`）。
     - 原有的 2s `STATS_REPORT` 慢速窗：降档规则并入 `localDropPermille`（`max(lossPermille, localDropPermille)` 参与阈值判断），回升规则保持保守迟滞（干净窗 + 距上次降档时间，可适度加快：2 个干净窗且 5s 无降档 → `current + max(512, current/2)` 保持现状即可，另加“曾降级过分辨率/fps 的恢复阶梯”）。
     - 多会话共享 Group（P1-6）：`applyQos` 中落地到 `g->encoder->setBitrate` 和 `for (StreamSender* s : g->senders) s->updateBitrate(...)` 时，改为取**该 Group 所有活跃成员会话当前目标码率的最小值**（遍历 `m_sessionBitrate` 对 `g->members` 中的 session 取 min），避免两条不同质量的会话互相覆盖。
   - **RESUME / detach 清 ABR 状态**：在 `detachSession`（`SessionOrchestrator.cpp:1281` 附近清 `m_lastStatsCounters` 的地方）同时清理 `m_qosWindows.remove(sid)`、`m_lastSenderDroppedQueued.remove(sid)` 及新增的 per-session 快速 ABR 时间戳。
   - `STATS_REPORT` 周期协商：PC 在发送 `STREAM_CONFIG`/`STREAM_START` 前设置 `cfg.statsIntervalMs = (session->protoVersion() >= 2) ? 200 : 500`（范围 [50,2000]），编码进 `0x0076`；这样 V2 TV 收到后每 200ms 上报 STATS_REPORT，V1 TV 忽略该 tag 保持 500ms（向后兼容！）。

### 6.5 `QosMath.h` 之外的 decode 媒体参数（PC `Types.h` / `Protocol`）

- `core/Types.h` `struct StreamConfig` 新增：`quint16 statsIntervalMs = 500;`。
- `core/Types.h` `struct SessionStats` 新增：`qint32 trendDelayMs = 0;`（由 STATS_FAST 快通道写入或由 SessionOrchestrator 内部维护，不必塞进 STATS_REPORT TLV；若加 TLV 则不用，保持 STATS_REPORT TLV 完全兼容 tags 0x0060-0x0069）。
- `StreamConfig` 的 `encodeStreamConfig`/`decodeStreamConfig` 加入可选 `Tag::StatsIntervalMs`（`0x0076`）：编码时总是写或 `!=500` 时写（写也总是合法的，因为 TLV 未知 tag 跳过、V1 测试只测原有向量里的 `STREAM_CONFIG`——**注意！`control_frames.json` 里的 `stream_config` 帧是固定 hex！如果 `encodeStreamConfig` 无条件多写一个 tag，V1 `control_frames.json` 里 `re-encode == hex` 的检查就会失败！** 所以**编码规则必须是：仅当 `statsIntervalMs != 500` 时才写 `0x0076`**！这样默认 `StreamConfig` 编码与 V1 向量逐字节一致！同理 `QosAction` 仅当 `qosAction != 0` 时写！）。这是硬性要求：**所有新增 TLV tag 默认不写入，只在非默认值时写入**，保证 V1 `control_frames.json` 重编码逐字节通过。
- `StreamConfig` 新增 `quint8 qosAction = 0;` 对应 tag `0x0079`（非 0 才写，合法值 0..3，越界钳制或拒收按默认忽略）。PC `SessionOrchestrator` 在 `enterStreaming` 之前给 `m_config` 设 `statsIntervalMs`（通过 `applyStreamConfig` 或 `enterStreaming` 里写，注意 `enterStreaming` 编码 `STREAM_START` 时把 `cfg.statsIntervalMs` 设为 `session->protoVersion() >= 2 ? 200 : 500`，同时 `StreamConfig` 原 `m_sessionConfig[sid]` 记录此值）。

---

## 7. Android TV 侧改动契约（`android-tv-client`）

### 7.1 `proto/Protocol.kt`、`proto/MediaCodec.kt`、`proto/ControlCodec.kt`、`proto/Handshake.kt`、`control/ControlCrypto.kt`、`control/ControlCodec.kt`、`control/ControlClient.kt`

1. 版本常量：`PROTO_MIN = 1`，`PROTO_MAX = 2`，新增 `PROTO_V1 = 1`、`PROTO_V2 = 2`。**`TRANSCRIPT_PREFIX` 仍为 `"LanScreen/1"`**。
2. 新 TLV tag 常量：`TAG_STATS_INTERVAL_MS = 0x0076`、`TAG_ENCODER_OUT_KBPS = 0x0077`、`TAG_QOS_ACTION = 0x0079`。
3. 新能力位：`CAP_V2_FEATURES = 1L shl 17`（17 位）；TV HELLO 的 `caps` 加上 `CAP_V2_FEATURES`（同时检查 TV 自己的 caps 过滤逻辑 `CapsHardwareFilterTest` / `ControlClient` 构造 caps 处，确保加上 bit17 不会被滤掉；`HELLO` 的 `caps` 在 PAIR_CONFIRM 也会带——确认两处一致）。
   - PC 侧 `capsGranted`：PC `ControlServer` 在 `AUTH_OK` 里下发的 `caps_granted`（以及 PAIR_RESULT 的 `caps`）需要带上 bit17（在 PC 支持时 `| (1ULL << 17)`，保留原有位；查 `ControlServer.cpp` 中 `CapsGranted` 的写入处，**对所有客户端都授予 bit17 无副作用，因为 TV 还会检查 `protoNegotiated == 2`**，但更严谨的做法是只有 `m_protoVersion >= 2` 时授予 bit17）。
4. `ControlFrame` 与 `ControlCrypto` / `ControlCodec`：
   - TV `ControlCodec.kt`（在 `proto/ControlCodec.kt`，不在 control 包）第 47/61 行 `version != Protocol.PROTO_MAX` 改为接受 `version in Protocol.PROTO_MIN..Protocol.PROTO_MAX`（即 1 或 2），返回的 `ControlFrame` 带 `version`（若 `ControlFrame` data class 已有 `version` 字段就填，没有则加默认参数 `version: Int = Protocol.PROTO_V1`）。
   - 发送控制帧时，加密帧与认证后的帧 `version` 字节 = `hs.protoVersion`（新增属性 `var protoVersion: Int = Protocol.PROTO_V1` 于 `Handshake` 或 `ControlClient`，在 `onHelloAck` 设为 `protoNegotiated`，RESUME 时保留原 `protoVersion`）。**HELLO 帧头 version 仍写 1**；`ControlCrypto.kt:139` 的 `b.put(Protocol.PROTO_MAX.toByte())` 改成按传入的会话版本写（默认参数 `version: Int = sessionProtoVersion`，HELLO/HELLO_ACK 阶段传 1）。
   - PC 收到 `HELLO` 帧头 version=1 时正常处理；`ControlFrame::parseHeader`（C++）接受 `ver == 1 || ver == 2` 并填 `out->version = ver`；`sealControl`（PC）用 `m_protoVersion` 写头版本并作为 AAD。
5. 会话密钥 HKDF（`Handshake.kt` `deriveSessionKeys`）：
   - `protoVersion >= 2` 时：`info = "LanScreen-Session-v2"`，长度 **208**；`SessionKeys` data class 新增字段带默认值 `val fecKey: ByteArray = ByteArray(0), val fecSalt: ByteArray = ByteArray(0)`（从 `[144,176)`、`[176,180)` 取）。
   - `protoVersion < 2` 时：保持 `INFO_SESSION` (`"LanScreen-Session-v1"`) 和 144B，逐字节与 V1 一致。
   - PC 对应：`SessionKeyMaterial`（`Crypto.h`）新增 `QByteArray fecKey; QByteArray fecSalt;`，`derive` 增加可选参数 `quint16 protoVersion = 1`（默认 1 保证现有调用与 selftest 向量不变）；`protoVersion >= 2` 时 `hkdfSha256(psk, salt, "LanScreen-Session-v2", 208)`。`ControlServer.cpp:686` 和 `:785` 调用处传入 `m_protoVersion`。
6. `MediaCodec.kt`：
   - `MediaPacket` 已暴露 `flags`（`payloadType` 用 `(flags shr 5) and 0x07`）——新增常量 `MFLAG_FEC = 0x80` 与 `val isFec: Boolean get() = (flags and MFLAG_FEC) != 0`（属性名用 `fec` 与现有 `keyframe`/`retransmit` 风格一致：`val fec: Boolean get() = (flags and Protocol.MFLAG_FEC) != 0`）。
   - `MediaCodec.parse`：第 41 行 `version != 1` 改为 `version != Protocol.PROTO_V1 && version != Protocol.PROTO_V2`（接受 1 或 2）；解析 flags 时**保留 bit7**（TV 侧目前 flags 直接 `b.get().toInt() and 0xFF` 全保留，无需改；`payloadType` `(flags shr 5) and 0x07` 不受 bit7 影响，正确！）。
   - `MediaCodec.decryptPayload` / `encrypt`（查函数名）：解密时增加会话版本判断——`decryptPayload(pkt, key, salt, protoVersion: Int = 1)`，当 `protoVersion >= 2` 且 `pkt.encrypted` 时，构造 AAD 用 `pkt` 前 24B 头拷贝并把 index 3 的字节 `and 0xF7`（清 bit3 RETRANSMIT）；`protoVersion < 2` 时 AAD 用原 24B 头。加密同理（默认 `protoVersion = 1` 不影响现有测试）。
   - `encodeFeedback`：header version 字节用 `Protocol.PROTO_V1` 或参数 `version: Int = 1`（`Feedback` data class 加 `val version: Int = 1` 默认 1，当 TV 会话为 V2 时 `FeedbackSender` 传 `version = sessionProtoVersion`）；`encodeFeedback` 允许 `type == FEEDBACK_TYPE_STATS_FAST` 时 `bitmap` 非空（≤480B，实际 18B）。
7. `ControlClient` 处理下行 `STREAM_CONFIG_ACK` 与 `STREAM_START`：
   - 解析 `0x0076 stats_interval_ms`（若有则发事件或回调更新 stats 上报周期），解析 `0x0079 qos_action`。
   - `STREAM_START` 已解析 body（`parsePlain(plainOf(frame))`），从中也读 `TAG_CODEC/TAG_WIDTH/TAG_HEIGHT/TAG_FPS/TAG_BITRATE_KBPS/TAG_QOS_ACTION/TAG_STATS_INTERVAL_MS`。
   - 发新事件 `ControlEvent.StreamParamsUpdate(sessionTag, width, height, fps, bitrateKbps, codec, audio, qosAction, statsIntervalMs)`（**新 data class，不修改现有 `StreamConfigAck` 构造签名**，在 `when` 中对 `StreamStart` 和 `StreamConfigAck` 若解析出 width>0 则 emit `StreamParamsUpdate` 以及原有事件，保持现有事件消费者兼容）。
   - `SessionController` 收集 `StreamParamsUpdate`：更新 `_stateText` 与 `negotiatedCodec`，更新内部 `currentStreamWidth/Height/Fps/Bitrate`（若此前未保存则新增字段），并在 width/height/codec 变化时通过回调/StateFlow 通知 `PlaybackActivity` 重建解码器（`PlaybackActivity` 在 config 变化时已有 `recreateDecoder` 或类似逻辑——查现有代码 `onVideoConfig`/`rebuildDecoder` 复用，不强求新建方法名）。
   - `SessionController` 的 STATS_REPORT 定时器周期：支持读取最新的 `statsIntervalMs`（默认 500，收到 0x0076 后更新 `Handler`/`ScheduledExecutor`/`delay()` 周期——看现有定时器实现改成可变周期）。

### 7.2 `media/StreamReceiver.kt`、`GapNackTracker.kt`、`FrameAssembler.kt`、`JitterBuffer.kt`

1. **接收缓冲与组帧**：
   - `handleVideo` 接受 `pkt.version == 1 || pkt.version == 2`（`MediaCodec.parse` 已校验版本），按当前会话 `sessionProtoVersion`（`applySession` 新增可选参数 `protoVersion: Int = 1`）判断解密 AAD 是否掩 RETRANSMIT。`applySession(tag, keys, protoVersion = 1)` 默认参数 1 兼容现有测试调用。
   - **`pkt.fec`（`flags & MFLAG_FEC != 0`）分支**：在 `sessionTag` 匹配与 `payloadType` 检查之后立即处理，**直接进 `fecDecoder.offerParity(pkt, payload)` 并 `return`**（不解密因为不加密、不进 replayWindow、不进 `gapNack`、不计入 `expectedPackets/uniqueReceived/lostCount/jitter`）。
   - 正常数据分片路径：除了现有 `videoAssembler.offer(...)`，若 `fecEnabled`（V2 会话即开启接收 FEC，`sessionProtoVersion >= 2`）则同时把分片喂给 `fecDecoder.offerData(...)`；`FecDecoder` 回调恢复出的分片调用 `videoAssembler.offerIfMissing(...)`（并 `recoveredCount.incrementAndGet()`，调 `gapNack.cancelHole(seq)`——恢复的 seq 可由 `baseSeqOfFrame` 推得或简单清掉对应 hole，传 `seq` 给 `cancelHole`）。
   - **注意：`offerIfMissing` 现在签名是 `(frameId, fragIndex, fragCount, payload, keyframe, config, marker, sendTsUs)`，确认它是否会检查重放去重或直接进组帧**——读一下源码直接用，别改坏现有重传语义。
2. `GapNackTracker.kt`（P0-3 NACK 死线对齐）：
   - 新增 `fun cancelHole(seq: Int)`（`holes.remove(seq)`）与 `fun updateNetworkTiming(rttMs: Long, frameIntervalMs: Long)`（默认 rttMs=15，frameIntervalMs=17）。
   - 过期判定 TTL 动态化：`effectiveTtlMs = (rttMs * 2 + frameIntervalMs * 3).coerceIn(30L, 120L)`（替代固定 400ms！这保证不会为 300ms 前的死帧重传）。`scheduleHoles` 中 `expireMs = nowMs + effectiveTtlMs`，`BACKOFF_MS` 改为 `[15, 30, 60, 100]`，超过 `expireMs` 的 hole 直接移除（`poll` 已有此逻辑）。
   - `onPacket` 若 `gap > maxWindow` 逻辑保持。
3. `FrameAssembler.kt`：保留现有自适应超时（40–100ms），不改接口（确保 `FrameAssemblerResetTest` 全绿）。
4. `JitterBuffer.kt`：因 `StreamReceiver` 已把 `sendTsUs` 扩展成 64 位单调时间戳再回调，`JitterBuffer` 内部按 Long 比较天然免疫 32 位回绕——在 `JitterBuffer` 注释说明并加一个回绕安全测试（若直接测 `StreamReceiver` 扩展函数，把扩展逻辑抽成 `internal class TimestampUnwrapper` 纯 Kotlin 类便于单测：输入连续 32 位无符号时间戳，输出单调递增 64 位微秒时间戳，71.6 分钟回绕点输出连续）。
5. **到达延迟趋势 `trend_delay_ms` 计算（P0-2②）**：
   - 在 `StreamReceiver` 内维护轻量 trendline（纯逻辑可抽到 `ArrivalTrendEstimator.kt` 便于 JVM 单测）：
     - 每收到一个视频数据包（非 FEC）记录到达时刻 `arrivalUs = System.nanoTime() / 1000` 与 `sendTsUnwrapped`（扩展后的微秒）。
     - `deltaSend = (sendUs - prevSendUs)`，`deltaArrival = (arrivalUs - prevArrivalUs)`，若 `deltaSend` 在 `[1ms, 200ms]` 区间（过滤桌面静止跳变）：瞬时排队增量 `d = (deltaArrival - deltaSend)`（us，正数表示这帧比预期晚到，AP 缓冲在积累），用 EMA 平滑：`trendUs = trendUs * 0.85 + d * 0.15`，并且只在 `deltaArrival > deltaSend` 时累积正偏置、到达间隔恢复时以较慢速度衰减（或标准 `accumulatedDelay += deltaArrival - deltaSend` 加下限保护，再对 `accumulatedDelay` 做 1s 线性回归斜率/均值）。**简化且可单测的做法**：维护最近 20 个样本（约 0.3–1s）的 `(deltaArrivalUs - deltaSendUs)` 滑动平均作为 `trendDelayMs = (avgUs / 1000).toInt()`（正数=到达间隔被拉长/拥塞排队，负数=追赶排空）。测试用合成样本验证“注入排队延迟时 trendDelayMs 变正、排空后回落”。

### 7.3 `FeedbackSender.kt` + `media/FeedbackPayload.kt`（新增纯逻辑）

1. 新建纯 Kotlin 编码函数（放 `proto/MediaCodec.kt` 或新文件 `media/FastFeedbackCodec.kt`）：
   - `fun encodeStatsFastPayload(lossPermille: Int, lost: Int, recv: Int, jitterUsScaled: Int, trendDelayMs: Int, decodeMsAvg: Int, bufferFrames: Int): ByteArray` → 返回 **18 字节**（LE，字段顺序与 §3 完全一致：`loss_permille u16, interval_lost u32, interval_recv u32, arrival_jitter u16(单位0.1ms), trend_delay_ms i16, decode_ms_avg u16, buffer_frames u16`）。
   - `fun decodeStatsFastPayload(bytes: ByteArray): ...?`（TV 侧可不用，给测试用；18B 长度校验）。
2. `FeedbackSender` 增加：
   - `var protoVersion: Int = 1`（`setSession(tag, key, protoVersion = 1)` 加默认参数保持兼容）。
   - `fun sendStatsFast(lossPermille: Int, lost: Int, recv: Int, trendDelayMs: Int, decodeMsAvg: Int, bufferFrames: Int, highestFrameId: Int, jitterMs: Int)`：构造 18B payload，封装 `Feedback(type = FEEDBACK_TYPE_STATS_FAST, sessionTag, feedbackSeq = ++feedbackSeq, frameId = highestFrameId, reason = 0, bitmap = payload, version = protoVersion)`，**立即单发一次**（不进 10ms 聚合队列！不等重发）。
   - `NACK` 发送时 `version` 也用 `protoVersion`。
   - 由 `SessionController` 或 `PlaybackActivity` 起一个 150ms 周期任务（会话 STREAMING 且 `sessionProtoVersion >= 2` 时）：计算上一间隔的增量 lost/recv（从 `receiver.currentStats()` 的 `recvPackets/lostPackets` 做差，`lostDelta` 负值按 0 处理防乱序回退；`lossPermille = lostDelta * 1000 / max(1, lostDelta + recvDelta)` 若本间隔 total 为 0 则用最近非零值或 0），调 `sendStatsFast(...)`。TV 只有 V2 会话发 STATS_FAST，V1 会话绝不发（保持 V1 线上行为不变）。

---

## 8. `shared-protocol`（C++ 与 Kotlin 纯库）契约

归属模块 M1（deepseek 开发）负责：

1. `shared-protocol/spec/protocol.md`（升级为 V2 说明，保留 V1 兼容章节）、`shared-protocol/spec/tags.md`（加入 `0x0076`–`0x0079`，注明只在非默认值编码）、`shared-protocol/README.md`（简述 V2）。
2. `shared-protocol/cpp`（`lsc_protocol`）：
   - `types.h`：`kProtocolVersion` **保持 `1`**；新增 `kProtocolVersionV2 = 2`、`kProtocolVersionMin = 1`、`kProtocolVersionMax = 2`。`ControlHeader` 的 `version` 默认 `kProtocolVersion`（=1）；`decode` 接受 `version == 1 || version == 2`。新增 tag 枚举（查 `types.h` 里 Tag 枚举名）`StatsIntervalMs = 0x0076`、`EncoderOutKbps = 0x0077`、`QosAction = 0x0079`（按现有枚举风格）。`StreamConfig`（或对应结构）加 `statsIntervalMs`（默认 500）与 `qosAction`（默认 0），encode 仅当非默认时写 tag，decode 解析（越界如不在 [50,2000] 忽略取默认或钳制，按现有风格）。
   - `media.h` / `media.cpp`：
     - `MediaFlag` 增加 `kMediaFec = 0x80`；`kFecParityPrefixSize = 12`；`MediaHeader::decode` 接受 `version == 1 || version == 2`；`encode` 写 `header.version`（已是 `version` 字段，确认 `media.cpp:18` 写的是成员 `version`——确认是！）。
     - `sealMediaPacket` / `openMediaPacket`：新增可选参数 `std::uint8_t protoVersion = kProtocolVersion`（默认 1 保持 V1 向量不变）或在 `open` 时从 `header.version` 判断——**统一规定：当 `header.version >= 2`（或 `header.version() >= 2`）时，AAD 掩掉 bit3 RETRANSMIT（`aad[3] &= ~0x08`）；`header.version == 1` 时 AAD 用原 24B 头**。这样接口不需要改签名（`openMediaPacket` 从线头读 version，`sealMediaPacket` 从 `header.version` 读），最优雅！TV/PC 各自实现也采用同一规则：`pkt.version >= 2`（即 `header.version >= 2`）时掩 AAD。**注意**：若 `StreamSender` 设了 `header.version = 2` 走 V2 AAD，PC 自测和 shared-protocol 走 `header.version` 判断完全一致！PC 自己的 `buildDatagram` 也改为按 `header.version >= 2` 判断掩 AAD（与 `m_config.protoVersion` 一致）。统一用 **`header.version >= 2` 作为 GCM AAD 掩码的唯一判据**（简单、无歧义、自描述）。
     - `fragmentFrame` / `makeConfigPacket` 保持默认 `version = kProtocolVersion`（=1），新增可选参数 `std::uint8_t version = kProtocolVersion` 放参数末尾（默认参数不破坏现有调用与向量）。
     - **新增 FEC API（`shared-protocol/cpp/include/lsc/protocol/fec.h` + `src/fec.cpp`，并在 `shared-protocol/cpp/CMakeLists.txt` 把 `src/fec.cpp` 加入库源文件列表——CMakeLists.txt 的 `lsc_protocol` SOURCES 允许 M1 修改以加入 `src/fec.cpp`，但不得改其它配置）**：
       ```cpp
       namespace lsc::protocol {
       inline constexpr std::size_t kFecParityPrefixSize = 12;
       inline constexpr std::uint8_t kFecFormatVersion = 1;
       inline constexpr int kFecMaxK = 127;
       inline constexpr int kFecMaxM = 100;
       inline constexpr int kFecGroupMaxData = 64;
       struct FecGroupParams {
           std::uint8_t k = 0;
           std::uint8_t m = 0;
           std::uint16_t baseFrag = 0;
           std::uint16_t totalFragCount = 0;
           std::uint16_t shardLen = 0;
           std::uint16_t lastShardLen = 0;
       };
       // GF(256) 基础运算（本原多项式 0x11D）
       std::uint8_t gfMul(std::uint8_t a, std::uint8_t b);
       std::uint8_t gfInv(std::uint8_t a);  // a==0 时返回 0
       std::uint8_t gfPow(std::uint8_t a, int e);
       // Cauchy parity 行系数：c(p, j) = gfInv(p ^ (128 + j))，j 范围 [0, k)
       std::uint8_t fecCauchyCoeff(int p, int j);
       // 编码：inputs 必须恰好 k 个 ByteView（长度 ≤ shardLen，内部补零到 shardLen），
       // 返回 m 个长度为 shardLen 的 parity 分片；参数非法返回 Status::OutOfRange
       Result<std::vector<Bytes>> fecEncode(const std::vector<ByteView> &dataShards,
                                            std::uint16_t shardLen, int m);
       // 构造 12B 前缀（参数越界返回 false）
       bool encodeFecPrefix(const FecGroupParams &p, Bytes &out);  // 或返回 Result<Bytes>
       Result<FecGroupParams> decodeFecPrefix(ByteView data);      // 需 data.size() >= 12 + p.shardLen 由调用方校验或此处校验
       // 恢复：shards 为收到的若干分片，rows 为对应行号（数据行 = 分片索引 0..k-1；parity 行 = k + p）。
       // 若 shards.size() < k 返回失败；取前 k 个不同行号分片重建出全部 k 个数据分片（每片长 shardLen，未截断）。
       Result<std::vector<Bytes>> fecRecover(const std::vector<int> &rowIndices,
                                             const std::vector<ByteView> &shards,
                                             int k, std::uint16_t shardLen);
       int fecParityPercentForLoss(std::uint32_t lossPermille, bool isKeyframe);
       }
       ```
   - `feedback.h` / `feedback.cpp`：`FeedbackPacket` 加 `std::uint8_t version = kProtocolVersion;`；`encodeFeedbackPacket` 写 `packet.version`；`decodeFeedbackPacket` 接受 `version == 1 || version == 2`；非 NACK 的 bitmap 规则：type=2 (KeyframeRequest) 必须空；type=3 (StatsFast) 允许空或 18B（其它长度返回 BadLength）。`FeedbackType` 不变。
   - `handshake.h` / `handshake.cpp`：`deriveSessionKeys(psk, nonceC, nonceS, std::uint16_t protoVersion = 1)`（默认参数 1）；`SessionKeys` 加 `Bytes fecKey; Bytes fecSalt;`；`protoVersion >= 2` 时用 `"LanScreen-Session-v2"` 派生 208B（切出前 180B，fecKey=[144,176)，fecSalt=[176,180)），`protoVersion == 1` 时用 `"LanScreen-Session-v1"` 144B。`transcript` 的 `proto` 字段由调用方 `TranscriptInput.proto` 传入（确认 handshake.h 中字段名）。
   - `discovery.h/.cpp`：发现协议头 `version` 保持 `1`（发现协议不升版本，继续 V1 发现互通，ANNOUNCE TLV 里 `proto_max` 可通告 2——但 discovery 向量锁定 proto=1，**因此 `Discovery` 编解码与向量保持不变！** PC `DiscoveryResponder.cpp` 里 `m.protoMax = 2` 会改 ANNOUNCE 字节但不影响 discovery.json 向量（向量是独立构造的 DiscoveryMessage{protoMin=1, protoMax=1}），所以可以让 PC `DiscoveryResponder` 通告 `protoMax = 2`，TV 的 SubnetScanner/mDNS 若按 proto 过滤需确认不拦 protoMax=2！为最小风险：**PC 发现 ANNOUNCE 继续通告 `proto_max = 1`（或 2，两者 TV 都应能连，因 TV 只检查交集非空）——决定：保持不变（发现 ANNOUNCE protoMin=1, protoMax=2 对 TV 无影响，查 TV 是否检查发现 protoMax==1）**。M3 检查 TV 发现过滤，若有 `protoMax != 1` 丢弃的地方改为交集检查。
   - `shared-protocol/cpp/tests/`：新增 `test_fec.cpp`、`test_v2.cpp`（加入 `tests/CMakeLists.txt` 的源文件列表与 foreach 组列表 `... vectors fec v2`），测试 V2 向量 `vectors/v2/*.json` + RS FEC 任意丢任意 m 片恢复性质测试（穷举小 k 丢片组合验证 Cauchy 可逆）+ V1 回归测试。**不修改 `test_vectors.cpp` 中已有的 V1 断言，只追加或在新文件测 V2。**
3. `shared-protocol/kotlin`（纯 JVM 库，不在 app 构建路径里，但同步维护）：
   - `Types.kt`：`Protocol.VERSION` 保持 `1`，加 `PROTO_V1 = 1, PROTO_V2 = 2, PROTO_MIN = 1, PROTO_MAX = 2`；`ControlHeader.decode` 接受 1 或 2；`Media`/`Feedback` 同理；`Feedback` 支持 StatsFast 18B；加 `Fec.kt`（同 GF(256) Cauchy 算法与 12B 前缀）或 `Media.kt` 加 FEC 工具；`Codec.kt`/`Types.kt` 加新 tag 与非默认编码规则；`Handshake.kt` `deriveSessionKeys` 加默认参数 `protoVersion: Int = 1` 支持 V2 208B。
   - 更新 `shared-protocol/kotlin/src/test` 增加 V2 测试（注意该 Gradle 工程本地 offline 缺 kotlin-gradle-plugin 2.0.21，CI 也不构建它，但代码必须保持语法正确，可参考写法；门禁不强跑它的 gradle，主验收用 JDK javac/kotlinc 或代码审阅——若有 kotlinc 就跑一下编译，没有则用 JUnit 以外的简单 main 验证算法）。

---

## 9. 目录与文件归属（严格隔离，越界即返工）

| 模块 | 执行模型（Agent 名称） | 允许修改的目录/文件 | 严禁触碰 |
|---|---|---|---|
| **M1 shared-protocol + 规范** | deepseek（Agent `协议库开发`） | `shared-protocol/cpp/**`（含其 CMakeLists.txt、src、include、tests）、`shared-protocol/kotlin/**`、`shared-protocol/spec/protocol.md`、`shared-protocol/spec/tags.md`、`shared-protocol/README.md` | `shared-protocol/vectors/**`（**一个 JSON 都不许改！**）、`windows-client/**`、`android-tv-client/**`、`.github/**`、`docs/**` |
| **M2 Windows 客户端** | glm（Agent `Windows端开发`） | `windows-client/src/protocol/**`、`windows-client/src/security/Crypto.*`、`windows-client/src/net/{StreamSender,FeedbackReceiver,ControlServer,AudioStreamSender,DiscoveryResponder}.*`、`windows-client/src/core/{SessionOrchestrator,QosMath.h,Types.h}*`、`windows-client/src/encode/{MfEncoder,EncoderWorker,EncoderManager}.*`、`windows-client/tests/selftest_main.cpp` | `shared-protocol/**`、`android-tv-client/**`、版本号文件（`CMakeLists.txt`、`lanscreen.nsi`、`.github`、`README.md`、`UpdateChecker.cpp`/`MainWindow.cpp` 的版本号留给主模型发版时统一 bump——不要改它们！）、`docs/**` |
| **M3 Android TV 客户端** | deepseek（Agent `TV端开发`） | `android-tv-client/app/src/main/java/com/lanscreen/tv/{proto,media,control,session,input}/*.kt`、`android-tv-client/app/src/main/java/com/lanscreen/tv/ui/PlaybackActivity.kt`、`android-tv-client/app/src/test/**` | `shared-protocol/**`、`windows-client/**`、`android-tv-client/*.kts`、`android-tv-client/gradle*`、版本号 `build.gradle.kts`（主模型统一 bump）、`PlaybackActivity` 之外的 `ui/**`、`diagnostics/**`、`update/**` |

三个模块接口跨边界对接约定（谁也不要猜对方没定义的私有函数，按下表对接）：

- PC `ControlSession` 对 `SessionOrchestrator` 暴露版本：`ControlSession` 新增 public getter `quint16 protoVersion() const { return m_protoVersion; }`（M2 自己改 `ControlServer.h` 与 `ControlServer.cpp`——**把 `ControlServer.h` 也加入 M2 允许范围**）。
- `ControlServer::host()` 给 `SessionOrchestrator` 的能力位：PC `AUTH_OK` 里 `caps_granted` 在 `m_protoVersion >= 2` 时包含 bit17；`SessionOrchestrator` 判断 V2 完整特性开启的条件为：`session->protoVersion() >= 2`（`StreamSender` 的 `fecEnabled` 与 `protoVersion=2` 都依此设定；TV 侧只要收到 `sessionProtoVersion >= 2` 即开启 V2 AAD 掩码/FEC 接收/STATS_FAST 发送——因为 PC 在 `protoVersion>=2` 时必定发 FEC/STATS_FAST 兼容）。
  - **简化对接（冻结）**：凡 `protoVersion == 2`（`header.version == 2`）即启用：① AAD 掩 RETRANSMIT；② TV 发 STATS_FAST；③ PC 收 STATS_FAST；④ 开启 FEC（PC 发 parity，TV 收 parity 恢复）。不再额外要求 caps bit17 双端交集（减少条件分支漏判；caps bit17 仍写入 HELLO caps 与 AUTH_OK caps_granted 作为能力声明供未来使用）。
- TV 侧 `StreamReceiver` 把 `sessionProtoVersion` 透传给 `MediaCodec.decryptPayload`（或直接用 `pkt.version` 判 AAD——**统一：`pkt.version >= 2` 时 AAD 掩 RETRANSMIT，因为发送端构造头时 `version` 就是会话协商版本！接收端无需额外状态，最不易错**）。`MediaCodec.decryptPayload` 默认按 `pkt.version` 判断即可（内部检查 `pkt.version >= 2`），不用改调用签名！同理 PC `openMediaPacket` 也按线头 `header.version >= 2` 判断。

---

## 10. V2 参考向量（`shared-protocol/vectors/v2/`，由主模型用 `GenVectorsV2.java` 预先生成，子代理只读）

1. `handshake_v2.json`：与 V1 `handshake.json` 同一套固定 EC 密钥/ID/nonce（方便交叉对比），但 `proto = 2`、`transcript` 中 `u16 proto = 2`、`sessionMaterial = HKDF(combined, nonceC||nonceS, "LanScreen-Session-v2", 208)`，包含全部 V1 字段名 + 新增 `session_fec_key`（`[144,176)`）与 `session_fec_salt`（`[176,180)`）。同时 `session_v1_for_compare` 可选（不必）。
2. `control_frames_v2.json`：所有加密控制帧 `version = 2`（HELLO/HELLO_ACK 明文帧保留 version=1 各一例 + 一条 `hello` V2 body 带 `proto_min=1, proto_max=2` 但帧头 version=1），字段格式与 V1 `control_frames.json` 相同（`key`, `salt`, `frames[]` 含 `name/type/encrypted/seq/hex/plaintext_hex`），另加 `"version": 2` 顶层说明。包含带 `stats_interval_ms=200`（`0x0076`）与 `qos_action=2`（`0x0079`）的 `stream_config_v2` 帧。
3. `media_packets_v2.json`：
   - `fragment_cases`：带 `"version": 2` 的分片（前 2 片 + 最后片）；
   - `sealed_cases`：V2 加密媒体包，包含 **普通 P 帧包（无 RETRANSMIT）** 和 **重传包（flags 带 RETRANSMIT bit3，但 AAD 掩掉 bit3，因此与原包密文+tag 完全一致，只有线上头 byte3 多 `0x08`）**——用一对 `original_datagram_hex` 与 `retransmitted_datagram_hex` 证明重传密文相同！字段：`key, salt, session_tag, packet_seq, frame_id, flags, frag_index, frag_count, send_ts_us, plaintext_hex, datagram_hex`（`datagram_hex` 为未置 RETRANSMIT 的原包，另加 `retransmit_datagram_hex` 为重传线包，两者密文部分 `hex.substring(48)` 相同）。
4. `feedback_packets_v2.json`：V2 的 `nack`（version=2）、`keyframe_req`（version=2）、`stats_fast`（version=2，18B payload 示例，给 `payload_fields` 字段说明各值），以及 V1 的 `stats_fast_empty`（version=1，0B payload）用于验证向后兼容。
5. `fec_cases.json`：
   - `gf_cases`：`[{a, b, mul, inv_a}]` 若干 GF(256) 乘法/逆元固定值；
   - `cauchy_coeffs`：k=4, m=2 时的 2×4 系数矩阵（hex 或数组）；
   - `encode_cases`：固定输入数据分片（如 k=4，shardLen=32 字节，内容为固定可算字节，其中最后一片真实长度 `lastShardLen` < `shardLen` 测试补零逻辑），给出 `k, m, baseFrag, totalFragCount, shardLen, lastShardLen`，期望的 `parity_hex`（m 个 hex 字符串）与每个 parity 完整 UDP 载荷（12B 前缀 + parity）的 `parity_packet_payload_hex`；
   - `recover_cases`：从同一 k=4, m=3 编码组中，给出若干 `received` 组合（例如丢第 0、2 数据片，收到 parity p=0 等场景），每个场景给 `row_indices`（数据片行号 0..k-1，parity 行号 k+p）、`shard_hex_list`（对应每个输入行的完整 shardLen 字节），期望恢复出的 `expected_data_hex`（截断到真实长度后的 k 个 hex 字符串：前 k-1 个长 shardLen，最后一个长 lastShardLen）。
6. `timestamp_wrap.json`：32 位 `sendTsUs` 回绕序列输入数组 `seq_u32` 与期望的扩展 64 位单调时间戳数组 `expected_u64`（单位 us，首次以第一个原始值作为基准单调展开，例如第一个值 0xFFFFFFF0 保持为 4294967280，下一个 10 展开为 4294967306——定义：第 0 个原样作为 Long，后续若 `cur32 < prev32` 且 `prev32 - cur32 > 0x80000000`（无符号比较）则 epochHigh += 0x100000000L，输出 `epochHigh + (cur32 & 0xFFFFFFFFL)`）。

各端一致性门禁要求：
- M1（C++ shared-protocol）：在 `tests/` 新增测试读取 `vectors/v2/` 上述 6 个 JSON，逐字节断言 C++ `lsc_protocol` 的输出与向量完全一致（同时 V1 向量原测试继续过）。`test_main.cpp` 支持 `--vectors=<dir>`，注意找 `vectors` 目录下的 `v2` 子目录（若 `--vectors` 指向 `.../vectors`，V2 路径就是 `<vectorsDir>/v2/<name>.json`；先检查 `v2` 子目录是否存在，不存在时检查 `<dir>/v2`）。
- M2（Windows）：在 `selftest_main.cpp` 新增 V2 测试段（`testProtocolV2` 之类），读取 `shared-protocol/vectors/v2/*.json`（路径 = `vectorsDir + "/v2"`）验证 PC 的 `Protocol`（`src/protocol/Protocol.cpp`）、`Crypto`（`src/security/Crypto.cpp`）的输出与向量逐字节一致；并单测 `QosMath` 新纯函数、`StreamSender` 重传 AAD 掩码/FEC 开关（V1 行为不变）、ABR 新输入。
- M3（Android TV）：在 `app/src/test/.../proto/VectorsV2Test.kt`（新建文件，不改现有 `VectorsTest.kt`）读取 `../../shared-protocol/vectors/v2/*.json` 验证 TV 的 `Crypto`（HKDF）、`MediaCodec`（解密/AAD 掩码/parse version=2）、`ControlCodec`/`ControlCrypto`（控制帧解析 version 1/2 与 V2 加密帧解密）与向量一致；另写 `FecDecoderTest.kt`（用 `fec_cases.json` 或自构造数据验证任意丢 ≤m 片恢复正确）、`GapNackTrackerTest` 新增用例（不要破坏原有用例文件 `GapNackTrackerTest.kt` 原断言——原断言若断言 400ms TTL 需要更新为新的动态 TTL，**允许为适配新契约修改对应断言，但不允许整段删测试**）、`TimestampUnwrapper` 测试（对照 `timestamp_wrap.json`）、`FastFeedbackCodec` 测试（18B payload 与 `feedback_packets_v2.json` 的 `stats_fast` 对应字节一致）、trendline 测试。

---

## 附录 A：补充冻结细节（优先级高于正文的模糊表述）

1. **GCM AAD 掩码唯一判据（各端一致）**：当且仅当媒体包头 `version >= 2` 时，计算/校验 GCM 时 AAD 的第 3 字节（flags）清除 bit3（`aad[3] &= 0xF7`）；`version == 1` 时 AAD 为原始 24B 头。
   - PC `StreamSender::buildDatagram` 构造 `header` 时设 `header.version = m_config.protoVersion`，加密时若 `header.version >= 2` 则掩 AAD 副本；重传时 `retransmit=true` 把线头 `header.flags |= kFlagRetransmit`，但 AAD 掩掉 bit3（重传与原包密文+tag 相同）。
   - TV `MediaPacket` data class 在参数列表**末尾**新增 `val version: Int = 1`（不插在中间，现有位置参数构造不变）；`MediaCodec.parse` 在构造 `MediaPacket(...)` 时把读到的 `version` 作为最后一个参数传入。`MediaCodec.decryptPayload(pkt, key, salt)` 内部直接按 `pkt.version >= 2` 判断 AAD 是否掩 bit3（**不强制改签名，但允许加带默认值的参数；现有调用 `MediaCodec.decryptPayload(pkt, videoKey, videoSalt)` 必须仍能编译并通过原测试**）。
   - shared-protocol `sealMediaPacket` / `openMediaPacket`：判据统一用 `header.version >= 2`（`openMediaPacket` 先读线头的 version 字节，校验 ∈ {1,2} 后据此构造 AAD）。
2. **控制帧 AAD**：GCM AAD 就是 16B 控制头本身，不做掩码。控制帧 `version` 字节必须与该帧加密所用会话版本一致：PC `ControlSession` 中 `sealControl`、`sendPlainControl` 构造 `proto::ControlFrame` 时设 `f.version = m_protoVersion`（但 `Hello`/`HelloAck` 强制 `version = 1`！）；`sealControl` 中 AAD 用的是 `f.encodeHeader()`（含 `version` 字节），所以解密方用收到的 16B 头作 AAD 即可（`ControlServer.cpp` 第 168/175 行已经是用 `frame.encodeHeader()` 作 AAD，天然兼容）。TV `ControlCodec`/`ControlCrypto` 同理：AAD 用 16B 原始头，不需要掩码，只需确保封包头的 `version` 与协商版本一致且解密 `parseHeader` 接受 1 或 2。
3. **新 tag 枚举与编解码（PC `Protocol.h/.cpp`）**：
   - `Tag` 枚举新增：`StatsIntervalMs = 0x0076`、`EncoderOutKbps = 0x0077`、`QosAction = 0x0079`（不要改已有枚举值）。
   - `StreamConfig`（在 `core/Types.h`）新增：`quint16 statsIntervalMs = 500;`、`quint8 qosAction = 0;`。
   - `encodeStreamConfig`：**仅当 `statsIntervalMs != 500` 时** `addU16(Tag::StatsIntervalMs, ...)`；**仅当 `qosAction != 0` 时** `addU8(Tag::QosAction, ...)`。其它字段编码顺序与现状完全一致（保证 V1 `control_frames.json` 重编码逐字节相等）。
   - `decodeStreamConfig`：读 `tlvU16(f, Tag::StatsIntervalMs, 500)`（若在 [50,2000] 外则取 500）与 `tlvU8(f, Tag::QosAction, 0)`（>3 归 0）。`encodeStreamConfigAck` 同理走 `encodeStreamConfig` 或同样规则追加这两个 tag。
4. **媒体头 flags 与 `kFlagFec`**：
   - PC `Protocol.h` 新增 `inline constexpr quint8 kFlagFec = 0x80;`；`MediaHeader` 新增 `quint8 version = kProtocolVersion;`（默认 1）。
   - PC `MediaHeader::encode`：`w.u8(version); w.u8(quint8((flags & 0x1F) | (quint8(payloadType) << 5)));`（**注意**：flags 位 bit7 是 FEC，不在 `payloadType` 位域里；`(flags & 0x1F)` 会抹掉 bit7！正确写法是 `((flags & 0x9F) | (quint8(payloadType) << 5))`，既保留 bit0-4 和 bit7，又确保 bits5-6 来自 `payloadType`）。`parse`：`out->version = ver; out->flags = quint8(flagsByte & 0x9F); out->payloadType = PayloadType((flagsByte >> 5) & 0x07);`（**校验 `ver == 1 || ver == 2`**）。
   - TV `MediaCodec`：`Protocol.kt` 增加 `const val MFLAG_FEC = 0x80` 与 `const val PROTO_V1 = 1; const val PROTO_V2 = 2`；`MediaPacket` 增加 `val fec: Boolean get() = (flags and Protocol.MFLAG_FEC) != 0`。parity 包的 `payloadType` 编码为 H264(1) 或 H265(2)（沿用 `flags` 中的 bits5-6）。
5. **Parity 行号（`FecDecoder` 与 `fecRecover` 一致）**：
   - 数据分片行号 `row = fragIndex - baseFrag`，取值 `0 .. k-1`（要求 `fragIndex` 满足 `baseFrag <= fragIndex < baseFrag + k`）。
   - parity 包行号 `row = k + p`，其中 `p = header.fragIndex`（要求 `0 <= p < m`）。注意：**parity 包头的 `fragIndex` 字段填的是 `p`（0..m-1），不是 `k+p`；`k+p` 只用于恢复矩阵计算时的行索引**！
   - `encode_cases` 的 `packet_payload_hex`（12B 前缀 + parity）与媒体头组合时，头的 `fragIndex = p`、`fragCount = totalFragCount`、`packetSeq = 组首数据分片的 packetSeq`、`flags = 0x80 | payloadTypeBits`（`version = 2`）、不置 `ENCRYPTED`。
6. **允许修改的补充文件**：
   - M2 额外允许：`windows-client/src/net/ControlServer.h`、`windows-client/src/core/Types.cpp`（如需要）、`windows-client/src/encode/EncoderWorker.h/.cpp`、`windows-client/src/encode/IEncoder.h`（只在必要时加查询方法，不破坏现有实现）。**不要改 `windows-client/CMakeLists.txt`**（新增文件都放进现有 `.h/.cpp` 里，避免改 CMake；如必须新建 `.cpp`，向主模型说明而不是自己改 CMake——建议 M2 不新建 `.cpp`，新逻辑放入 `QosMath.h` 或现有 `.cpp`）。
   - M3 额外允许：`android-tv-client/app/src/main/java/com/lanscreen/tv/media/` 下新建 `.kt` 文件（`FecDecoder.kt`、`Gf256.kt`（或放 FecDecoder.kt 内）、`ArrivalTrendEstimator.kt`、`FastFeedbackCodec.kt`）。TV `app/build.gradle.kts` 不得修改。
7. **版本号统一由主模型在验收通过后 bump**：所有子代理**都不要改**版本号（CMake `project VERSION`、`lanscreen.nsi`、`windows-ci.yml` `APP_VERSION`、`MainWindow.cpp`/`UpdateChecker.cpp` 的 `"1.7.1"` 字符串、`build.gradle.kts` `versionCode/versionName`、README 版本表），避免合并冲突。子代理代码里需要显示/上报 `app_version` 时用现有 BuildConfig/`LSC_APP_VERSION` 机制即可。

---

## 附录 B：shared-protocol 精确 API 签名（M1 按此实现，测试直接调用）

`TlvWriter` 方法名是 `putU8/putU16/putU32/putU64`（不是 `addU*`）；`TlvWriter::beginField` 中 `maxValueLen(tag)` 对未知 tag 返回 0 表示不限制——M1 请在 `shared-protocol/cpp/src/tlv.cpp` 的 `maxValueLen` switch 里为新 tag 补上精确长度上限：`case Tag::StatsIntervalMs: return 2;`、`case Tag::EncoderOutKbps: return 4;`、`case Tag::QosAction: return 1;`。M3 同步在 TV `Tlv.kt` 的 `TAG_MAX` 加 `0x0076 to 2, 0x0077 to 4, 0x0079 to 1`。

`StreamConfig` 位于 `shared-protocol/cpp/include/lsc/protocol/types.h`（约 344 行）：加 `std::uint16_t statsIntervalMs = 500;` 和 `std::uint8_t qosAction = 0;`；在 `shared-protocol/cpp/src/codec.cpp` 的 `writeStreamConfig` / `readStreamConfig` 中实现“非默认才写、解码校验范围”逻辑（`isValidStreamConfig` 若校验字段范围，把 `statsIntervalMs` 的非默认合法区间 [50,2000] 纳入校验但 500 默认恒合法，`qosAction` ∈ {0,1,2,3}）。

M1 FEC 公开头文件 `shared-protocol/cpp/include/lsc/protocol/fec.h` 必须包含以下可直接被测试链接的精确签名（放在 `namespace lsc::protocol` 下）：

```cpp
inline constexpr std::size_t kFecParityPrefixSize = 12;
inline constexpr std::uint8_t kFecFormatVersion = 1;
inline constexpr int kFecMaxK = 127;
inline constexpr int kFecMaxM = 100;

std::uint8_t gfMul(std::uint8_t a, std::uint8_t b);
std::uint8_t gfInv(std::uint8_t a);
std::uint8_t gfPow(std::uint8_t a, unsigned e);
std::uint8_t fecCauchyCoeff(int p, int j);  // gfInv(p ^ (128 + j))

struct FecGroupParams {
    std::uint8_t k = 0;
    std::uint8_t m = 0;
    std::uint16_t baseFrag = 0;
    std::uint16_t totalFragCount = 0;
    std::uint16_t shardLen = 0;
    std::uint16_t lastShardLen = 0;
};

// 编码：dataShards.size() == shardCount，每个分片真实长度 len_i（仅最后一个可小于 shardLen，
// 内部按「除最后一个外长度等于 shardLen、最后一个取实际长度」右补零到 shardLen）。
// 若某非末分片长度 != shardLen，仍按其 min(size, shardLen) 读取并右侧补零处理。
Result<std::vector<Bytes>> fecEncode(const std::vector<ByteView> &dataShards, std::uint16_t shardLen, int m);

Bytes encodeFecPrefix(const FecGroupParams &params);                 // 12B；k/m 越界或 shardLen 越界返回空 Bytes
Result<FecGroupParams> decodeFecPrefix(ByteView prefix12);          // 至少 12B；校验 fecVersion==1、1<=k<=127、0<=m<=100、shardLen>0

// 恢复：rowIndices[r] 为第 r 个已收分片的行号（数据片 0..k-1；parity 片 k+p，p∈[0,m)）。
// 至少需要 k 个互不相同的合法行号，否则返回失败（Status::OutOfRange）。
// 返回恰好 k 个 Bytes，每个长度 shardLen（调用方按组尾分片用 lastShardLen 截断，或非末片即 shardLen）。
Result<std::vector<Bytes>> fecRecover(const std::vector<int> &rowIndices,
                                      const std::vector<ByteView> &shards,
                                      int k, std::uint16_t shardLen);
```

`deriveSessionKeys` 签名：`Result<SessionKeys> deriveSessionKeys(ByteView psk, ByteView nonceC, ByteView nonceS, std::uint16_t protoVersion = 1);`（放 `handshake.h`，定义在 `handshake.cpp`）。`SessionKeys` 结构新增 `Bytes fecKey; Bytes fecSalt;`（V1 时为空 Bytes）。

M1 在 `test_main.cpp` 的 `--filter` 分组注册处确保新测试文件名前缀分别为 `fec_` 与 `v2_`，并在 `tests/CMakeLists.txt` 的源文件列表与 `foreach(_group bytes tlv codec crypto handshake media feedback discovery vectors fec v2)` 中加入 `fec v2`（这样 CI 的 `ctest` 也会自动跑这两个组！）。
