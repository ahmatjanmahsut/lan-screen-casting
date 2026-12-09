# LanScreen v0.9.5-preview — 传输鲁棒性（gap NACK + 真实丢包统计 + 按丢包降码率）

上一版（v0.9.4）把服务端编码拉到了 1080p30 / 31fps，但电视端仍只有 ~8fps。
这一版查的是**接收侧与自适应为什么没起作用**，改的是三处代码级缺陷。

> ⚠️ 本版改动以单元测试 / 自测 + 模拟器启动验证为主，**电视真机未在线**，
> 8fps 是否改善需要拿 TCL 复测（复测方法见文末）。

## 查到的三个真问题

### 1. NACK 发得太晚：帧已经过期了才请求重传

`FrameAssembler` 只在**帧超时**（40–100ms）后回调缺片列表，`FeedbackSender` 才发 NACK。
1080p30 的帧间隔只有 33ms —— 等重传回来，这一帧早就被丢弃了。

**改法**：新增 `GapNackTracker`（`android .../media/GapNackTracker.kt`）。
收到包就检查 `packetSeq` 空洞，等 5ms（容忍乱序）仍缺就立即按
`(frameId, fragIndex)` 发 NACK，之后 20/40/80ms 退避、最多 4 次，重传到达即消洞。
局域网 RTT 5–20ms，重传通常能赶在帧超时之前到位。

缺失包的 `frameId/fragIndex` 是**算出来的**：发送端按分片顺序单调分配 seq，
一帧的分片在序号上连续，所以用相邻两个已收包即可反推
（`base = seq - fragIndex`；跨帧空洞按两帧的 `fragCount` 分别归位）。

### 2. 码率自适应是死代码：丢包率从来没被传输

`applyQos`（`SessionOrchestrator.cpp`）按 `stats.lossPermille` 降码率，但：

- `encodeStatsReport` / `decodeStatsReport` 两个方向都**没有** `recv/lost/interval` 字段，
  服务端读到的 `lossPermille` 恒为 0 → 降码率分支从未执行；
- TV 侧的 `lostPackets` 只统计「帧超时缺片」，**整帧全丢**（一个分片都没到，
  组帧器根本看不到这一帧）完全不计入。

**改法**：

- `STATS_REPORT` 补传 `recv/lost/recovered/interval`，服务端用**累计值差值**算本间隔实时丢包率；
- TV 侧丢包率改由 `packetSeq` 跨度推算：`应到 = 最大序号 - 起始序号`，
  `丢失 = 应到 - 唯一收包数`，整帧全丢也能统计到；
- AIMD 策略改为「降快升慢」：≥150‰ → ×0.6，≥80‰ → ×0.8，≥30‰ → ×0.9，
  ≤10‰ → +5%（上限仍是协商配置），下限 800kbps；降码率响应 1s 内生效，升码率至少间隔 3s。

日志新增一行：`lsc.abr: 丢包 N‰ → 码率 A → B kbps（配置上限 C）`。

### 3. 分片比 MTU 允许的小 240B

`kMediaPayloadMax` 是 1160B，而 1500 MTU 下 24B 头 + 16B GCM 之后还能放到 1432B。
同码率下多出约 20% 的包，随机丢包环境里每帧缺片的概率也随之升高。

**改法**：1400B 载荷 / 1440B 数据报（不触发 IP 分片，1492 的 PPPoE 链路也安全）。
接收端按包内 `fragCount` 与包实际长度组帧，**新旧版本可互通**。

### 附带的体验修复

- 连续 3 帧组不全 → 主动请求一次 IDR（每秒最多一次）：参考链断了就别等下一个 GOP；
- 严重丢包（8%–15%）时补一个 IDR；超过 15% 不发（关键帧是大突发，只会加剧拥塞）。

## 验证

| 项目 | 结果 |
| --- | --- |
| Android 单元测试 | **84 项 / 0 失败**（新增 `GapNackTrackerTest` 10 项：单洞、跨帧洞、重传消洞、退避上限、大跳变 resync、旧包乱序、reset） |
| Windows 自测 | **179 通过 / 0 失败**（RDP 会话下采集用例跳过）；新增 `STATS_REPORT 收/丢包计数往返一致`、分片边界按常量推导、1440B 数据报 ≤1500 MTU 断言 |
| Android 构建 | `assembleDebug` 成功，APK `1.0.9 / versionCode 10` |
| 模拟器 | Android TV x86_64 安装启动正常，主界面/扫描页渲染正常（未做真机联网投屏） |

## 安装

- **Windows**：`LanScreen-Setup-1.1.0.exe`（18.2 MB）
- **Android**：`LanScreen-TV-1.0.9-debug.apk`（versionCode 10）
  - TCL 电视必须走当贝市场（见 `docs/tv-install-guide.md`）

## 复测建议（电视端）

1. 电视端日志：`adb logcat -s StreamReceiver`，看
   `lsc.rx: pkts/bytes/frames` 的 2s 统计，与 v0.9.4 对比 `frames` 增速；
2. 出现 `lsc.rx: 连续 N 帧组不全，请求 IDR` 说明参考链确实断过（改前是静默花屏）；
3. PC 端 `%APPDATA%\LanScreen\logs\lanscreen.log` 里 grep `lsc.abr:` —— 应能看到丢包率与
   码率下调；若始终不出现，说明 TV 没在上报丢包，把 `lsc.rx:` 统计行发回来；
4. 若丢包仍 >30% 且码率已降到 800kbps：属于 WiFi 链路问题（2.4G 干扰 / 电视节能），
   下一步需要 Reed-Solomon FEC 或改用有线/5G 频段。
