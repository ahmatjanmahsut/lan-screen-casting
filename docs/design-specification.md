# LanScreen 局域网副屏 — 完整设计方案说明书

| 项 | 值 |
|---|---|
| 文档版本 | v1.1（与 `shared-protocol/spec/protocol.md` 协议版本 1 对齐） |
| 产品版本 | Windows 客户端 / Android TV 客户端 `1.0.0` |
| 文档位置 | `lan-screen-casting/docs/design-specification.md` |
| 适用范围 | Windows 端（服务端）、Android TV 端（客户端）、共享协议库 |
| 事实依据 | 仓库内代码与规范文件（逐条标注 `path:line`）+ 前序阶段执行记录；本次仅实跑协议库 `ctest`（见 §11.5） |

**本文件的定位**：这是实现说明 + 验收口径，不是营销材料。凡未实测的指标，一律在 §11.5 标为"未验证"，不写成"已达成"。

---

## 0. 阅读指引与术语

### 0.1 事实来源优先级

发生冲突时按以下顺序裁决：

1. `shared-protocol/spec/protocol.md` —— 协议字节级唯一事实来源（该文件第 3 行明确声明）。
2. 架构设计（v1.1）中的决策与预算。
3. 本文档（实现说明与验收口径）。
4. 代码注释（可能是历史遗留）。

已发现并已在仓库内处理的表述冲突：`workflow.ts:194` 写"多附属屏幕管理（虚拟显示驱动或扩展屏注册）"，与架构 §3/§9 的"v1 为应用级 ScreenTarget，IddCx VDD 仅 Phase 2 可选"矛盾。实际实现以架构为准，见 `windows-client/README.md:22-29` 与 `windows-client/src/core/LayoutModel.h:11-13`。建议主控把该行改为"应用级 ScreenTarget（镜像/窗口/区域）；OS 级虚拟显示驱动为 Phase 2 可选，不纳入默认构建"。

### 0.2 术语

| 术语 | 含义 |
|---|---|
| ScreenTarget | 一台 TV 对应的一路"副屏"目标：源 + 布局 + 编码参数 + 授权 |
| StreamGroup | 相同源 + 相同编码参数的多个 Target 合并成的编码单元，只编码一次、分别单播 |
| PSK | Pre-Shared Key，配对后长期保存的 32B 预共享密钥，用于派生会话密钥 |
| SAS | Short Authentication String，双端比对 6 位码的配对方式（默认策略） |
| PIN | 由 PC 显示、TV 输入并本地比对的 6 位码（管理员显式开启） |
| TOFU | Trust On First Use，TV 首次连接时确认并固定 PC 指纹 |
| DEGRADED / SUSPENDED | 心跳劣化档 / 会话挂起档（见 §6） |
| VDD | Virtual Display Driver（IddCx），OS 级扩展显示器，Phase 2 可选 |

---

## 1. 系统架构及客户端与服务端组件划分

### 1.1 产品定位与 v1 边界

把局域网内任意 Android TV 变成 Windows 笔记本的无线副屏：**1 台 PC → N 台 TV**，每台 TV 可镜像指定显示器、投送单个窗口或屏幕区域，并拥有独立的编码参数与布局位置。全程 LAN 直连，无账号、无云中转、无遥测上传。

v1 明确不做（架构 §3）：

- 公网穿透、云中转、账号体系、手机/iOS 客户端；
- DRM 受保护内容与 Secure Desktop（UAC 安全桌面）采集 —— 这类场景必然黑屏，UI 必须说明而非绕过；
- OS 级扩展显示器（IddCx VDD）作为默认构建产物 —— 仅保留接口与 Phase 2 可选安装包；
- 4K60/HDR/10bit 作为必达项 —— 协议预留能力位。

### 1.2 部署拓扑

- **Windows 端是唯一会话主机**：采集、编码、布局、权限、信任库全在本机，以**托盘应用**运行（不装 Windows 服务 —— 桌面采集与确认弹窗都需要交互式会话）。
- **Android TV 端是瘦客户端**：发现、配对、接收、解码、渲染、输入回传。
- 同一 L2 局域网；控制走 TCP、媒体走 UDP、反馈走 UDP、发现走 UDP + mDNS；媒体默认 AES-256-GCM 加密。
- 一台 PC 对多台 TV：每台 TV 一个 Session + 一个 ScreenTarget；相同源与相同参数的 Target 归入一个 StreamGroup，只编码一次、分别单播。

### 1.3 组件划分总表

| 平面 | Windows（服务端） | Android TV（客户端） | 共享库 |
|---|---|---|---|
| 表现层 | 主窗口 / 托盘 / 配对确认框 / 布局工作室 / 画质面板 / 诊断面板 | Leanback 首页 / 配对页 / 播放页 / 画质页 / 设置页 / 统计浮层 | — |
| 会话编排 | `SessionOrchestrator` | `SessionController` + `ReconnectPolicy` | 状态机约束表（`spec/tags.md` 附表） |
| 采集 | `CaptureEngine` + `DxgiDisplaySource` + `FramePipeline` | — | — |
| 编码 | `EncoderManager` + `EncoderWorker` + `MfEncoder`/`FfmpegEncoder` | — | — |
| 传输 | `ControlServer` / `StreamSender` / `FeedbackReceiver` / `DiscoveryResponder` | `ControlClient` / `StreamReceiver` / `FeedbackSender` / `DiscoveryRepository` | `lsc_protocol`（C++） / `:protocol`（Kotlin） |
| 安全 | `Crypto`（CNG）+ `TrustStore`（DPAPI）+ `ConsentGate` | `KeystoreAeadStore` + `ServerPinStore` + `Crypto`/`Ecdh`/`EcKeys` | 密码学原语与密钥派生 |
| 解码/渲染 | — | `VideoDecoder` + `JitterBuffer` + `FrameAssembler` + `Renderer` | 媒体包头/分片/重放窗口 |
| 输入 | `InputGrantManager`（授权计数） | `InputDispatcher` + `KeyMap` | `INPUT_EVENT` 编解码 |
| 持久化 | `devices.json` / `layout.json` / `secrets.dat` | `files/secure/store.bin` | — |

### 1.4 架构图

```
┌──────────────────── Windows 笔记本（Qt 6.7.2 / C++20 / CMake 3.30 / vcpkg）────────────────────┐
│ 表现层  主窗口/托盘 │ 配对确认(SAS/PIN+指纹) │ 多屏布局工作室 │ 画质面板 │ 诊断/输入指示        │
│ 应用层  SessionOrchestrator │ DeviceRegistry/ConsentGate │ LayoutModel │ SourceSupervisor    │
│ 采集层  DXGI Desktop Duplication（每显示器） │ WGC 窗口采集（接口预留） │ GDI 兜底（预留）      │
│ 处理层  D3D11 VideoProcessor：BGRA→NV12/裁剪/缩放 → NV12 纹理池×3 → 静止检测 → 背压丢帧     │
│ 编码层  EncoderManager：FFmpeg(nvenc/amf/qsv) / MF 硬件 MFT / 软件兜底；容量探测 + StreamGroup│
│ 传输层  StreamSender：1400B 分片/pacing/1s·16MB 重传缓存 ──UDP 47822/47823──▶  ControlServer(TCP)│
│ 反馈层  FeedbackReceiver：UDP 47824（NACK/KEYFRAME_REQ，20B 头 + 8B HMAC）                    │
│ 安全层  长期 P-256 身份 + 每连接 ECDH；ECDSA 签名；HKDF；AES-256-GCM；DPAPI；重放窗口         │
│ 发现层  UDP 47820 Responder + mDNS `_lanscreen._tcp` + 可发现开关 + 端口占用检测              │
└──────────────┬───────────────────────────────┬───────────────────────────────┬───────────────┘
    UDP 视频/音频 47822/47823       TCP 控制 47821 + UDP 反馈 47824       UDP 发现 47820 / mDNS
               │                               │                               │
┌──────────────▼───────────────────────────────▼───────────────────────────────▼───────────────┐
│              Android TV 客户端（Kotlin / Gradle / minSdk 28 / targetSdk 35）                  │
│ 表现层  Leanback 首页/设备列表 │ 配对(SAS 比对或 PIN 输入+PC 指纹确认) │ 播放页 │ 画质 │ 统计 │
│ 会话层  SessionController（状态机/退避重连/恢复） │ ControlClient（TCP/TLV/GCM） │ ServerPinStore│
│ 接收层  UDP Receiver → sessionTag/seq 过滤 → 重放窗口 → 帧重组 → 抖动缓冲 → 解码            │
│ 解码层  VideoDecoder：MediaCodec 异步（video/hevc | video/avc），硬解优先，错误重建 ≤3 次      │
│ 渲染层  SurfaceView（固定宽高比/旋转/keep-screen-on） │ 统计浮层（fps/码率/RTT/丢包/解码耗时）│
│ 输入层  遥控器 D-pad/OK/Back/Home/Menu、鼠标模式、文本 → InputDispatcher → TCP 回传           │
│ 发现层  NsdManager + UDP 广播/组播 + /24 单播扫描 + 手动 IP；KeystoreAeadStore（无 security-crypto）│
└──────────────────────────────────────────────────────────────────────────────────────────────┘
```

### 1.5 四个平面的分工与理由

| 平面 | 传输 | 端口 | 承载 | 为什么单独 |
|---|---|---|---|---|
| 控制面 | TCP | 47821（冲突回退 47825-47830，由发现通告） | 16B 头 + TLV：握手、配置、输入、心跳、统计、布局、剪贴板、恢复 | 配对与输入不能丢、不能乱序 |
| 媒体面 | UDP | 47822 视频 / 47823 音频 | 24B 头 + 分片 + 逐包 GCM | 视频不能被 TCP 队头阻塞 |
| 反馈面 | UDP | 47824（冲突由 AUTH_OK 通告） | NACK / KEYFRAME_REQ / STATS_FAST，20B 头 + 8B HMAC | NACK 恰在网络劣化时最紧迫，不能与 PING/STATS 共用 TCP 队列 |
| 发现面 | UDP + mDNS | 47820 / 5353 | PROBE/ANNOUNCE/BYE；PTR/SRV/TXT/A | 发现要能在不知道对端地址时工作；双通道互相兜底 |

端口冲突与回退的完整规则见 `shared-protocol/spec/ports.md:5-19`（47820 不回退；控制端口最多回退 6 次；反馈端口最多 3 个）。47820-47830 未在 IANA 注册库核验，文档与文案**不得**声称专属（`spec/ports.md:23`）。

### 1.6 线程与所有权（实现约束）

Windows 端（架构 §5 + 实现）：

- UI 主线程；每个显示器一个采集线程（`DxgiDisplaySource` 内独立 QThread + 独立 D3D11 设备）；每个 StreamGroup 一个编码线程（`EncoderWorker`，队列上限 3 帧、满则丢最旧）；网络线程独占 `QTcpServer`/`QUdpSocket`/`StreamSender`/`FeedbackReceiver`。
- `DeviceRegistry` 用 `QReadWriteLock`；跨线程回调统一 `QMetaObject::invokeMethod` 投递（`SessionOrchestrator.h:96-104` 的 signals 即该边界）。

Android 端：

- main 只做 UI；`MediaCodec` 使用 `HandlerThread` 异步回调（`VideoDecoder.kt:88-89`）；socket 收包在 `Dispatchers.IO`（`DiscoveryRepository.kt:53`）；UI 状态用 `StateFlow`（`DiscoveryRepository.kt:55-61`）。任何网络/解码不得阻塞 main。

### 1.7 代码落盘对照

```
lan-screen-casting/
├─ shared-protocol/     spec/（4 份规范）+ vectors/（7 份向量）+ cpp/（lsc_protocol）+ kotlin/（:protocol）+ tools/
├─ windows-client/      src/{app,ui,core,capture,encode,net,protocol,security} + tests/selftest_main.cpp
├─ android-tv-client/   app/src/main/java/com/lanscreen/tv/{proto,security,discovery,control,session,media,input,settings,ui,pairing}
└─ docs/                本文件
```

实测目录结构与派单声明一致：`windows-client/src` 下 8 个子目录（app/capture/core/encode/net/protocol/security/ui）+ `main.cpp`；`android-tv-client` 下 11 个包（`dir /b ...\com\lanscreen\tv` 输出：control、diagnostics、discovery、input、media、pairing、proto、security、session、settings、ui —— 即派单的 10 个业务包 + 额外拆出的 `proto` 协议层）。

---

## 2. 各客户端功能模块清单

状态列含义：**已实现**（有代码且被构建包含）；**接口预留**（有类型/接口但无完整实现）；**未实现**（仅设计）。

### 2.1 Windows 端（W01–W19）

| 编号 | 模块 | 关键文件 | 状态 | 说明 |
|---|---|---|---|---|
| W01 | 应用外壳与托盘 | `src/app/AppShell.*`、`TrayController.*`、`main.cpp` | 已实现 | 单实例、日志轮转、托盘菜单、"允许被发现"、"正在接受输入/暂停"、开机自启 |
| W02 | 设备注册表 | `src/core/DeviceRegistry.*` | 已实现 | `devices.json`；UNKNOWN/PENDING/TRUSTED/BLOCKED/autoAllow；TV 身份公钥变化强制重配 |
| W03 | 权限确认 | `src/ui/ConsentDialog.*`、`ConsentUiGate.*`、`src/security/ConsentGate.h` | 已实现 | 置顶、60s 倒计时、允许一次/始终允许/拒绝、键鼠与剪贴板开关（见 §4） |
| W04 | 多屏布局工作室 | `src/core/LayoutModel.*`、`src/ui/MainWindow.*` | 部分实现 | 布局模型 + 自动排布 + `layout.json` 完整；QGraphics 拖拽画布未做（无独立 LayoutStudio 文件，`dir /b src/ui` 仅有 ConsentDialog/ConsentUiGate/MainWindow） |
| W05 | 画质面板 | `src/ui/MainWindow.*` + `SessionOrchestrator::applyStreamConfig` | 部分实现 | 配置下发与钳制链路完整；独立 QualityPanel 未做 |
| W06 | 诊断面板 | `SessionOrchestrator::diagnosticSummary/activeSessionSummary`、`MainWindow` | 部分实现 | 文本诊断摘要 + 统计信号；曲线图未做 |
| W07 | 发现服务 | `src/net/DiscoveryResponder.*` | 已实现 | UDP PROBE/ANNOUNCE/BYE + 自实现 mDNS（PTR/SRV/TXT/A，TTL 120s，多网卡 join）+ 可发现开关 |
| W08 | 控制服务器 | `src/net/ControlServer.*`、`ControlHost.h` | 已实现 | 16B 头 + TLV、GCM、限流、10s 握手超时、30s 心跳超时、端口回退 |
| W09 | 安全与信任 | `src/security/Crypto.*`、`TrustStore.*` | 已实现 | CNG：AES-GCM/HKDF/HMAC/SHA-256/ECDH-P256/ECDSA-P256/DPAPI；重放滑窗 64 |
| W10 | 桌面采集 | `src/capture/CaptureEngine.*`、`DxgiDisplaySource.*` | 已实现（未在交互桌面验证） | 多显示器 DuplicateOutput、脏矩形、ACCESS_LOST 重建、光标合成；Session 0 下无输出（见 §11.5） |
| W11 | 帧处理 | `src/capture/FramePipeline.*` | 已实现 | `ID3D11VideoProcessor` BGRA→NV12、裁剪、缩放、纹理池×3、静止检测 |
| W12 | 编码器管理 | `src/encode/EncoderManager.*`、`EncoderWorker.*`、`MfEncoder.*`、`FfmpegEncoder.*` | 已实现 | 厂商过滤、容量探测（实测 8 路）、每 StreamGroup 一线程、码率重配/IDR |
| W13 | 媒体发送 | `src/net/StreamSender.*` | 已实现 | 1400B 分片、token bucket、1s/16MB 重传缓存、NACK 重发、fan-out |
| W14 | 会话编排 | `src/core/SessionOrchestrator.*` | 已实现 | 准入、容量预算、心跳/挂起/恢复、QoS、Target 生命周期、错误码映射 |
| W15 | 显示源与虚拟屏 | `src/core/SourceSupervisor.*`、`ScreenTargetManager.*` | 部分实现 | Mirror/Region 可用；Window/Virtual 为接口扩展点；`IVirtualDisplayProvider` 未注入时明确报告"未安装" |
| W16 | 输入注入 | `src/input/InputInjector.*` | **未实现** | `onInputEvent` 只做授权与暂停计数，不发 `SendInput`（`SessionOrchestrator.h:5-6`），故"允许键鼠控制"目前只影响授权状态与审计 |
| W17 | 输入/剪贴板授权 | `InputGrant` 枚举 + `ConsentDecision` | 部分实现 | 授权记录与暂停已实现；剪贴板 MIME 白名单/256KiB 未实现 |
| W18 | 音频/电源 | — | 未实现 | UDP 47823 端口在协议中预留；无 Opus 编码 |
| W19 | 打包与许可 | `CMakeLists.txt`、`vcpkg.json`、`vcpkg-gpl.json`、`README.md` | 部分实现 | 构建与 manifest 就绪；NSIS 安装包、LICENSES/、防火墙规则脚本未产出 |

### 2.2 Android TV 端（A01–A18）

| 编号 | 模块 | 关键文件 | 状态 | 说明 |
|---|---|---|---|---|
| A01 | 应用外壳与导航 | `ui/MainActivity.kt` | 已实现 | Leanback 风格设备列表、D-pad 焦点、keep-screen-on、空态/错误态 |
| A02 | 发现仓库 | `discovery/DiscoveryRepository.kt` | 已实现 | NsdManager + UDP 广播/组播 + /24 兜底扫描 + 手动 IP；去重 + 15s TTL；consent=1 只显示徽标 |
| A03 | 设备列表 | `ui/MainActivity.kt`、`res/layout/item_device.xml` | 已实现 | 在线/已配对/"需电脑确认"徽标、指纹短码、扫描/停止 |
| A04 | 配对界面 | `pairing/PairingActivity.kt` | 已实现（真机走不通，见 §3.7） | PC 指纹确认 → SAS 6 位码比对 / PIN 输入 → 等待 PC；倒计时与失败文案 |
| A05 | 安全存储 | `security/KeystoreAeadStore.kt`、`ServerPinStore.kt` | 已实现 | AndroidKeyStore 主密钥 `lanscreen-master` + 自实现 AES-256-GCM 文件（AAD 绑定版本），未使用已弃用的 security-crypto |
| A06 | 控制通道 | `control/ControlClient.kt`、`ControlConnection.kt`、`ControlCrypto.kt` | 已实现 | TCP_NODELAY、16B 头 + TLV、双向 GCM、请求响应与事件流、心跳 |
| A07 | 会话控制 | `session/SessionController.kt`、`ReconnectPolicy.kt`、`SessionState.kt` | 已实现 | 状态机、退避 0.5/1/2/4/8/10s ±20%、resume、0x100B 回退完整认证 |
| A08 | 媒体接收 | `media/StreamReceiver.kt`、`FrameAssembler.kt` | 已实现 | 视频/音频独立 socket + 独立密钥 + 独立重放窗（8192/2048，`StreamReceiver.kt:57-59`）、去重、NACK 回调 |
| A09 | 抖动缓冲与帧组装 | `media/JitterBuffer.kt`、`FrameAssembler.kt` | 已实现 | 初始 1 帧、解码 >12ms 或首帧迟到升 2 帧、DEGRADED 3 帧（`JitterBuffer.kt:16-39`） |
| A10 | 视频解码 | `media/VideoDecoder.kt` | 已实现 | 异步 MediaCodec、硬解优先、API 28 名称启发式、AVCC csd、错误重建 ≤3（见 §8） |
| A11 | 渲染 | `ui/PlaybackActivity.kt` + SurfaceView | 部分实现 | SurfaceView 全屏、旋转、统计浮层、状态覆盖层；Fit/Fill/Stretch 枚举在协议层，View 侧仅固定宽高比 |
| A12 | 输入回传 | `input/InputDispatcher.kt`、`KeyMap.kt` | 已实现（PC 端不注入） | 遥控器键、鼠标模式、限流 500 ev/s、一键释放；PC 端 W16 未实现，故端到端无实际键鼠效果 |
| A13 | 画质设置 | `settings/QualityActivity.kt`、`QualityPresets.kt` | 已实现 | 四档预设 + 自定义钳制 + 能力校验（见 §7） |
| A14 | 状态监控与重连 | `ui/PlaybackActivity.kt`、`session/ReconnectPolicy.kt` | 已实现 | fps/码率/RTT/丢包/解码耗时/jitter；倒计时与立即重试 |
| A15 | 设置与诊断 | `settings/SettingsActivity.kt`、`SettingsStore.kt` | 已实现 | 解码优先级、音频开关、自动连接、统计开关、清除配对、关于 |
| A16 | 音频播放 | — | 未实现 | Phase 2；协议 `payloadType=3 (Opus)` 已预留 |
| A17 | UDP 反馈通道 | `media/FeedbackSender.kt` | 已实现 | 20B 头 + 8B HMAC、10ms 聚合、3 次重发、100/200ms 无 IDR 回退 TCP（`FeedbackSender.kt:113-121`） |
| A18 | 服务器指纹信任 | `security/ServerPinStore.kt` | 已实现 | 首次 TOFU 确认、持久化 server_id + 指纹、每次 HELLO_ACK 复验、不匹配硬阻断 + "忘记此电脑" |

### 2.3 共享协议库（S01–S05）

| 编号 | 内容 | 状态 |
|---|---|---|
| S01 | 协议规范与双端编解码（26 种控制消息、媒体头/分片/组装、发现与 DNS 记录） | 已实现，双端测试通过 |
| S02 | 密码学套件（P-256 ECDSA/ECDH、HKDF、HMAC、AES-GCM、常量时间比较） | 已实现，向量锁定 |
| S03 | 发现协议（UDP 报文、mDNS 记录、扫描策略、consent 语义） | 已实现 |
| S04 | 一致性与版本（7 份向量、双端 conformance、未知 TLV 跳过） | 已实现 |
| S05 | 许可与端口清单（`licensing.md`、`ports.md`） | 已实现（文档） |

### 2.4 实现状态汇总

- **端到端可演示的闭环缺口**：W16 输入注入、A16 音频、W17 剪贴板、A11 的 Fit/Fill/Stretch 完整渲染、W04/W05 的独立面板。
- **阻断发布的缺陷**：Android 端配对在发出 HELLO 前失败（§3.7），导致 §11 的功能验收项 F-3 起全部无法执行。
- 协议库是当前唯一"双端一致且被实测锁定"的部分（§11.5 的 C 类检查）。

---

## 3. Android TV 主动扫描与配对握手流程

设计原则：**TV 主动发现、PC 被动应答；双端双向确认；任何一方未确认都不建立 PSK。**

### 3.1 发现：三通道并行 + 兜底

| 通道 | 实现位置 | 触发 | 时延口径（设计预算） |
|---|---|---|---|
| mDNS（`_lanscreen._tcp`） | `DiscoveryRepository.kt:151-203`（NsdManager） | 进入列表页即启动 | p50 ≤2s / p95 ≤3s |
| UDP 47820 广播/组播 | `DiscoveryRepository.kt:207-256` | 同上 | p50 ≤2s / p95 ≤3s |
| /24 单播兜底扫描 | `DiscoveryRepository.kt:316-348` | 广播 4 轮（0/200/500/1000ms）无应答后一次 | p95 ≤5s |
| 手动 IP | `DiscoveryRepository.kt:375-418` | 用户输入 | 先 UDP PROBE（2s），再 TCP 探测（3s） |

关键实现细节（可复核）：

- PROBE 目标 = 受限广播 `255.255.255.255` + 各网卡 `/24` 定向广播 + 组播 `224.0.0.167`（`DiscoveryRepository.kt:258-285`）。
- 应答**单播回到 PROBE 的源端口**，因此同一个 socket 既发又收（`DiscoveryRepository.kt:100-105` 注释 + `:227`）。
- Android 必须持有 `MulticastLock` 才能稳定收组播（`DiscoveryRepository.kt:107-111`）；部分消费级 AP 默认过滤组播 → 广播与 /24 扫描兜底（`spec/ports.md:29`）。
- `consent=1` 只显示"需电脑确认"徽标，**绝不自动连接**（`DiscoveryRepository.kt:37`、`spec/protocol.md:286`）。
- 列表按 `server_id` 去重、15s TTL 淘汰、`trusted` 由本地固定的 `server_id` + 指纹比对得出（`DiscoveryRepository.kt:71-86`）。

### 3.2 握手与配对时序（含时序图）

```mermaid
sequenceDiagram
    autonumber
    participant TV as Android TV
    participant PC as Windows (LanScreen)

    Note over TV: 用户在列表页点"扫描"
    TV->>PC: PROBE (UDP 47820, requestId)
    PC-->>TV: ANNOUNCE (server_id, alias, tcp_port, fp, consent) 单播回源端口
    Note over TV: consent=1 → 列表显示"需电脑确认"徽标（不自动连接）
    TV->>PC: TCP connect(通告端口)
    TV->>PC: HELLO (proto, device_id, eph_pubC, identity_pubC, nonceC, media_port)
    PC-->>TV: HELLO_ACK (proto, server_id, eph_pubS, identity_pubS, nonceS, policy, sig, fp)
    Note over TV: ① 用 identity_pubS 验证 ECDSA 签名<br/>② 本地计算指纹并与 fp 比对<br/>③ 首次 → 弹"信任此电脑"；不匹配 → 0x100D 硬阻断
    Note over TV,PC: 双方由 transcript 派生 6 位码与 PSK
    PC->>PC: 弹 ConsentDialog（60s）：显示 TV 名称/IP/型号、PC 指纹、6 位码
    Note over TV: 显示同一个 6 位码（SAS）
    TV->>PC: PAIR_CONFIRM（pairKeyC2S 加密, seq=1, proofC）
    PC-->>TV: PAIR_RESULT（pairKeyS2C 加密, seq=1, proofS, trusted=1）
    Note over PC: 用户已点"允许"→ 写 devices.json + secrets.dat
    TV->>PC: AUTH_REQ（pairKeyC2S 加密, seq=2, nonceC2, proofAuth）
    PC-->>TV: AUTH_OK（会话密钥加密：sessionId, session_tag, caps, resume_token, feedback_port）
    TV->>PC: STREAM_CONFIG（画质参数）
    PC-->>TV: STREAM_CONFIG_ACK（回填实际生效值）
    PC-->>TV: STREAM_START + CONFIG(VPS/SPS/PPS) + IDR
    PC-->>TV: 视频包（UDP 47822, 每包 GCM）
    TV->>PC: NACK / KEYFRAME_REQ（UDP 47824, 20B 头 + 8B HMAC）
```

便携版（纯 ASCII，便于无 mermaid 渲染器阅读）：

```
TV                                         Windows
 |-- PROBE (UDP 47820) -------------------->|
 |<- ANNOUNCE (server_id/alias/port/fp/consent) --|
 |-- TCP connect(通告端口) --------------->|
 |-- HELLO(proto,device_id,ephPubC,idPubC,nonceC,mediaPort) -->|
 |<- HELLO_ACK(proto,server_id,ephPubS,idPubS,nonceS,policy,sig,fp,fbPort?) --|
 |   TV: 验签 identity_sig + 比对指纹（首次人工确认）
 |   双方派生 6 位码 / PSK / 配对密钥；Windows 弹窗
 |-- PAIR_CONFIRM（配对密钥加密，seq=1，含 proofC）-->|
 |<- PAIR_RESULT（配对密钥加密，seq=1，含 proofS）----|
 |-- AUTH_REQ（配对密钥加密，seq=2，含 proofAuth）--->|
 |<- AUTH_OK（会话密钥加密）----------------------|
 |-- STREAM_CONFIG … STREAM_START / CONFIG / IDR … ------>|
```

代码锚点：`android-tv-client/app/src/main/java/com/lanscreen/tv/control/ControlClient.kt:112-141`（HELLO 构造与发送，含 `media_port` 通告）、`:271-331`（HELLO_ACK 验签与指纹复算）、`windows-client/src/net/ControlServer.cpp:429-465`（HELLO_ACK 明文发送与人工确认分支，`:457` 为"HELLO 接受，等待人工确认"日志）。

### 3.3 transcript 与密钥派生（字节级）

```
transcript = SHA-256(
    "LanScreen/1"(11B ASCII) || u16(proto) LE || server_id[16] || device_id[16]
 || identity_pubS[65] || identity_pubC[65] || eph_pubS[65] || eph_pubC[65]
 || nonceS[16] || nonceC[16] || u8(pairing_policy) )        # 输入 338 B
code           = decimal(be32(transcript[0..4]) % 1000000)  # 6 位补零，永不上网
pairing_secret = HKDF-SHA256(ikm=shared, salt=transcript, info="LanScreen-PSK-v1", L=32)
psk            = 首次 pairing_secret
               = HKDF(ikm=stored_psk||pairing_secret, salt=transcript, info="LanScreen-PSK-Combine-v1", L=32)  # 已配对
pair(72B)      = HKDF(ikm=psk, salt=transcript, info="LanScreen-Pair-v1", L=72)
session(144B)  = HKDF(ikm=psk, salt=nonceC||nonceS, info="LanScreen-Session-v1", L=144)
                 [0,32) ctrlKeyC2S | [32,64) ctrlKeyS2C | [64,96) videoKey | [96,128) audioKey
                 [128,132) ctrlSaltC2S | [132,136) ctrlSaltS2C | [136,140) videoSalt | [140,144) audioSalt
```

出处：`spec/protocol.md:144-182`（§6.2–§6.5）。两点易错细节：

1. **ECDH 字节序**：Windows CNG 的 `BCRYPT_KDF_RAW_SECRET` 返回**小端**，与 JCA 的 32B 大端逐字节相反，C++ 侧必须先反转（`spec/protocol.md:32-34`，实测约束）。
2. **proofAuth 必须使用 AUTH_REQ 的 `nonceC2`**，不是 HELLO 的 `device_nonce`（`spec/protocol.md:382`，早期实现踩过）。

### 3.4 时间预算（设计口径）

| 阶段 | 预算 | 说明 |
|---|---|---|
| 发现（mDNS/广播） | p50 ≤2s、p95 ≤3s | 与 §11.2 一致 |
| /24 兜底扫描 | p95 ≤5s | 仅广播全无应答时启动 |
| TCP + HELLO/HELLO_ACK | 0.1–0.3s | 含签名验证 |
| 人工确认 | 用户决定 | 60s 超时拒绝；首次配对总目标 ≤15s |
| 已配对重连（30s 保持期内） | ≤1s | 走 RESUME |

### 3.5 失败路径与对端表现

| 场景 | 服务端动作 | TV 表现 | 错误码 |
|---|---|---|---|
| 用户点"拒绝" | 不发 PAIR_RESULT，关连接 | 显示"电脑拒绝"+重试/回列表 | 0x1003 |
| 60s 超时（含锁屏/UAC 不可达） | 按拒绝处理 | "电脑未解锁或未响应" | 0x1003 |
| 6 位码不一致（PIN 模式） | 不发 PAIR_RESULT | 本地拒绝，3 次后断开 | 0x1004 |
| TV 指纹不匹配 | — | **本地硬阻断**，不继续 | 0x100D |
| 证书/签名验证失败 | — | 拒绝 | 0x1005 |
| 无共同协议版本 | — | 提示升级 | 0x1001 |
| TV 身份公钥变化 | 要求重新配对 | 引导重新配对 | 0x1005 / 0x100D |

### 3.6 实测：配对流程在当前版本走不通（如实记录）

真机端到端测试（`test-screenshots/test-report.md`，2026-12-08）结论为 **FAILED**，证据链：

1. 服务端反复记录 `接受控制连接 192.168.100.242 sessionId=5..12`，但**从未**出现 `HELLO 接受，等待人工确认`（对应 `ControlServer.cpp:457`）→ 服务端从未收到合法 HELLO。
2. 服务端 10s 握手超时（`ControlServer.h:41 handshakeTimeoutMs = 10000`）后发 76B 明文错误帧 + FIN；手机侧 `ss` 显示 `CLOSE-WAIT recv-q 77`，字节数吻合。
3. 手机 `logcat` 中 `ControlClient` 的 `HELLO 已发送`（`ControlClient.kt:138`）完全缺失 → 异常发生在发 HELLO 之前。
4. `ControlClient.kt:121` 的 `pinStore.identityKeyPair()` 是 HELLO 之前第一个可能抛异常的调用；`files/secure/store.bin` 在多次尝试后仍不存在（`run-as ... ls files/secure/` 为空）；logcat 有 `AndroidKeyStoreProvider: not found: lanscreen-master`。
5. `PairingActivity.kt:81-89` 的 `catch (e: Exception)` 只改文案、不打日志，把异常吞掉（报告缺陷 #2）。

**边界声明**：上述"根因"是测试报告的推断（`test-report.md:35` 原话为"异常点高概率在主密钥生成或安全存储写入"），本次**未复现、未定位到具体异常行**。修复第一步应是在 `PairingActivity.kt:84` 增加 `Log.e(TAG, "start failed", e)`，再复测取证。相关代码路径：`ServerPinStore.kt:33-49`（生成身份密钥后 `putString`）→ `KeystoreAeadStore.kt:129-133,155-159`（持久化）→ `:38-54`（`masterKey()` 取/建 AndroidKeyStore 主密钥）。

---

## 4. Windows 权限确认机制

### 4.1 双信任锚（这是整个安全模型的地基）

| 锚点 | 位置 | 作用 |
|---|---|---|
| Windows 人工确认 | `ConsentDialog` + `ConsentGate` | 新设备第一次连接必须由人点"允许"；这是**不可被 TV 伪造**的信任来源 |
| TV 端 PC 指纹固定 | `ServerPinStore`（TOFU） | 首次确认 `SHA-256(identity_pubS)`，此后每次 `HELLO_ACK` 验签并比对；不匹配硬阻断 |

两者缺一不可：PC 端防止未授权 TV 接入，TV 端防止中间人冒充 PC。"始终允许"（autoAllow）只在 **`device_id` + TV 身份公钥 + 已存 PSK 三者同时一致**时生效（`spec/protocol.md:30`）。

### 4.2 确认框规格（实现现状）

对照 `windows-client/src/ui/ConsentDialog.cpp`：

| 要求 | 实现 | 行号 |
|---|---|---|
| 置顶 + 模态 | `setWindowFlag(Qt::WindowStaysOnTopHint)` + `setModal(true)` | `:21-22` |
| 显示 TV 名称 / IP / 型号 | 三行明细，名称为空时显示"(未命名)" | `:47-49` |
| 显示 PC 指纹 | 等宽字体（Consolas 10pt），可鼠标选中复制 | `:50` |
| 显示 6 位码 | 30pt 加粗、字距 8、绿色 | `:52-61` |
| 码的用途说明 | "请与电视上显示的 6 位码核对；不一致说明存在中间人攻击，请点'拒绝'" | `:62-64` |
| "允许键鼠控制"默认勾选 | `m_inputCheck->setChecked(true)` | `:68-69` |
| "允许剪贴板同步"默认不勾选 | `m_clipboardCheck->setChecked(false)` | `:70-71` |
| 三按钮（允许本次 / 始终允许 / 拒绝） | 默认按钮为"允许本次" | `:76-79` |
| 60s 倒计时 | QTimer 1s 步进，到 0 置 `allow=false` 并 reject | `:108-125` |
| 超时即拒绝 | `updateCountdown()` 到 0 → `m_decision = ConsentDecision{}` | `:115-123` |

默认超时 60000ms 定义在 `ConsentDialog.h:44`。

### 4.3 决策语义

```cpp
struct ConsentDecision {          // windows-client/src/core/Types.h
    bool allow = false;           // 是否允许本次接入
    bool always = false;          // 是否写入 autoAllow
    bool allowInput = true;       // 键鼠/遥控器授权（默认允许）
    bool clipboard = false;       // 剪贴板授权（默认关闭）
    QString sixDigitCode;         // 仅供审计，不参与密钥派生
};
```

- `allow=true` 是**唯一**允许继续 PAIRING 的条件；拒绝或超时都返回 `0x1003`。
- `always=true` 才写 `devices.json` 的 `autoAllow`；否则本次会话结束即失效。
- `sixDigitCode` 只做审计记录，**不参与**密钥派生（真正参与的是由 transcript 派生的 code，`spec/protocol.md:166`）。

### 4.4 状态机与超时的联动

服务端状态机（`spec/protocol.md:354-357` 与 `windows-client/src/core/Types.h` 的 `SessionState`）：

```
LISTEN --HELLO--> HANDSHAKING
HANDSHAKING --未知设备--> CONSENT_PENDING（弹窗；10s 握手超时 + 弹窗内 60s 倒计时）
CONSENT_PENDING --允许--> PAIRING --PAIR_CONFIRM(proof OK)--> AUTH_PENDING --AUTH_REQ--> AUTHENTICATED
CONSENT_PENDING --拒绝/超时--> CLOSING（0x1003）
```

注意两个超时的分工：**10s 是 TCP 握手总超时**（`ControlServer.h:41`），**60s 是用户决策窗口**。已配对设备走 AUTH 分支不弹窗，因此 10s 对其足够；新设备处于 `ConsentPending` 相位时，心跳巡检会先跳过该会话、不套用 10s 握手计时（`ControlServer.cpp:1016-1017`），以免用户在弹窗前的思考时间被误判为超时。

### 4.5 锁屏 / UAC / 无交互桌面

- 弹窗不可达（锁屏、UAC 安全桌面、RDP 断开）时，**不得**有任何"自动允许"降级；60s 后按拒绝处理，TV 显示"电脑未解锁或未响应"。
- Secure Desktop（UAC）下采集同样不可用：`SessionOrchestrator` 不注入输入、不采集，UI 必须说明（`spec/protocol.md:392`）。
- 桌面被 DRM 保护（Netflix 等）时画面黑屏属预期，不做绕过。

### 4.6 输入与剪贴板的独立授权

| 项 | 默认 | 可调 | 落地位置 |
|---|---|---|---|
| 键鼠/遥控器控制 | 允许 | 每次确认框勾选；后续可按 Target 设 `InputGrant`（NONE/REMOTE/FULL） | `ConsentDialog.cpp:68-69`、`Types.h` 的 `InputGrant` |
| 剪贴板同步 | 关闭 | 需在确认框勾选；TV→PC 需再单独开启（`clipboard_mode=2`） | `ConsentDialog.cpp:70-71`、`spec/protocol.md:318` |
| 一键暂停 | — | 托盘"正在接受输入"→ 暂停 | `SessionOrchestrator::setInputPaused`（`SessionOrchestrator.h:58-59`） |

**当前实现边界（必须说明）**：`InputGrant` 只影响授权判定与计数，`SendInput` 注入属 W16 未实现（`SessionOrchestrator.h:5-6`、`windows-client/README.md:28-29`）。因此"允许键鼠控制"目前**不会真的把遥控器按键变成 PC 上的鼠标点击**。

### 4.7 审计与脱敏

- 审计记录：`device_id`、别名、IP、指纹短码、允许/拒绝、是否 always、时间、授权项。不记录 PSK/proof/token/剪贴板正文。
- 日志默认脱敏（`spec/licensing.md:51` 的发布检查第 6 项要求"运行日志中无 key/PSK/proof/token/剪贴板正文"）。
- `secrets.dat` 用 DPAPI CurrentUser 加密；**威胁边界**：只防其他用户/离线读取，不防同一用户下的恶意软件（`spec/protocol.md:391`）。

---

## 5. 多台附属屏幕显示与布局管理

### 5.1 "附属屏幕"的语义（v1 关键决策）

v1 的"多屏"是**应用级 ScreenTarget**，不是系统"显示设置"里新增的一块屏：

- 可以：镜像某显示器、投送屏幕区域、独立画质、独立布局位置、独立输入授权、独立旋转；TV 上看到的是真实桌面内容。
- 不可以：改变 Windows 桌面几何（窗口无法被拖到 TV 那块"屏"上）；要做到那点必须装 IddCx 虚拟显示驱动并签名。
- 因此 `ScreenTargetManager` 只保留 `IVirtualDisplayProvider` 扩展点，未注入时明确报告"未安装虚拟显示驱动"，**不伪造**系统扩展屏（`windows-client/README.md:22-29`）。

### 5.2 ScreenTarget 数据结构

定义在 `windows-client/src/core/Types.h`：

```cpp
struct ScreenTarget {
    QString id;                 // 稳定 uuid
    QString deviceId;           // 归属 TV
    QString alias;
    SourceKind sourceKind;      // Mirror=0 / Window=1 / Region=2 / Virtual=3
    quint32 displayId;          // DXGI output 序号（运行时可能变化）
    QString monitorPath;        // 设备名，拓扑变化时用于重绑
    QRect sourceRect;           // Region 源的有效区域（桌面坐标）
    LayoutRect layout;          // x/y/w/h + scale(Fit/Fill/Stretch) + rotation
    StreamConfig config;        // 该屏独立画质
    SourceState sourceState;    // STARTING/ACTIVE/SUSPENDED/FALLBACK/LOST
    InputGrant inputGrant;      // NONE/REMOTE/FULL
    bool active, mirrorPrimary, fallbackToPrimary;
};
```

### 5.3 默认布局算法

- 新 TV 放在**现有包围盒右侧，间隔 32 DIP**；
- 包围盒宽度超过 **7680** 时换行（下一行）；
- 支持并排、堆叠、全镜像、自定义模板（模板枚举属 UI 层，模型层只提供 `setRect`）。

出处：`windows-client/src/core/LayoutModel.h:37-40`（`addTarget` 注释"自动放在现有包围盒右侧（间隔 32 DIP），超 7680 宽换行"）、`LayoutModel.h:53`（`boundingBox()`）、`LayoutModel.cpp:172`（`t.layout.rotation = monitor.rotation`，镜像源继承显示器旋转）。

布局持久化：`layout.json`，字段与上述结构一一对应（`LayoutModel.cpp:29,40` 可见 `rotation` 的读写）。

### 5.4 StreamGroup：同源同参共享编码

- 合并键 = 源 + 编码参数（`LayoutModel::groupKey(const ScreenTarget&)`，`LayoutModel.h:63`）。
- 一个 StreamGroup 只创建一个编码实例、一个编码线程（`EncoderWorker`），编码结果 fan-out 给组内所有 Session。
- 收益：4 台 TV 看同一块屏且参数相同时，GPU 只占 1 个编码会话，而不是 4 个。
- 约束：**参数不同就必须分开编码**（例如一台 1080p60、一台 720p30），因此"每屏独立画质"与"共享编码"是互斥的，产品上要让用户看到"编码会话占用"（`SessionOrchestrator::activeCapacity`、`diagnosticSummary`）。

### 5.5 源生命周期（SourceSupervisor）

状态：`STARTING → ACTIVE → {SUSPENDED, FALLBACK, LOST}`，变化通过 `LAYOUT_UPDATE` 的 `source_state`（TLV 0x0058）与 `source_reason`（0x0059）通知 TV（`windows-client/src/core/SourceSupervisor.h:3-9`）。

| 触发 | 状态 | TV 表现 |
|---|---|---|
| 窗口最小化 | SUSPENDED | "窗口已最小化" |
| 窗口关闭 | FALLBACK（默认回退主屏镜像）或 LOST（按 Target 策略） | "源已关闭，已回退主屏" / "源已失效" |
| `WM_DISPLAYCHANGE` / 显示器拔插 | 按 `monitorPath` 重绑；`displayId` 变化以 path 为准 | 短暂黑屏后恢复 |
| DXGI `ACCESS_LOST` | 自动重建；重建失败 → FALLBACK | 覆盖层提示 |
| Region 越界 | 钳制到新桌面；无法钳制 → FALLBACK | 提示"区域已调整" |
| 仍有回退源 | `SessionState=SourceDegraded`，视频继续 | 覆盖层说明 |
| 无可用源 | `0x2005` SOURCE_LOST | 暂停 + 重试按钮 |

代码锚点：`SourceSupervisor.h:29-38`（拓扑变化、采集上报、窗口事件、回退策略）、`SessionOrchestrator.h:100`（`sourceStateChanged` 信号）。

### 5.6 旋转与鼠标坐标逆变换

`rotation` 为**顺时针** 0/90/180/270。TV 归一化坐标 `(u,v)` 的映射（`LayoutModel.cpp:329-332`）：

| rotation | 映射 |
|---|---|
| 0 | `(u, v)` |
| 90 | `(v, 1-u)` |
| 180 | `(1-u, 1-v)` |
| 270 | `(1-v, u)` |

完整链路：TV 上报归一化坐标 → 先按 `ScaleMode`（Fit/Fill/Stretch）反算到显示区域 → 按上表旋转 → 乘以 `sourceRect` → 加桌面偏移 → DPI 换算 → 得到源画面像素坐标（`LayoutModel.h:56-60` 的 `mapNormalized` / `mapToSourcePoint`）。**漏掉旋转这一步是副屏项目最常见的"鼠标点不准"根因**。

### 5.7 每屏独立画质

`StreamConfig` 是 ScreenTarget 的字段（`Types.h`），因此码率/分辨率/帧率/编码器/缩放模式/旋转都按屏设置。下发路径见 §7.3。

### 5.8 并发上限与容量预算

- 容量探测：按 DXGI `VendorId` 只探对应后端，顺序开小会话直到失败，每次 200ms 预算，结果按 adapter + 驱动版本缓存（`EncoderManager.h:4-8,42-44`）。
- 每 StreamGroup 预留 1 个会话；不足时**拒绝新 Target（0x2007）**并在 UI 显示"编码会话 x/y"，而不是崩溃或静默降质。
- 本机实测容量探测结果 = 8 路（`windows-client/README.md:79`，selftest 项）。

---

## 6. 连接状态监控与异常处理策略

### 6.1 心跳与 RTT

- `PING` 每 2s（带 `t0_us`）；`PONG` 回 `t0/t1/t2`；`RTT = (now - t0) - (t2 - t1)`（`spec/protocol.md:307`）。
- 统计上报：TV 每 500ms 发 `STATS_REPORT`（收包/丢包/恢复/解码耗时/渲染 fps/jitter/buffer），PC 回 `STATS_SNAPSHOT`（发送码率/编码耗时/队列耗时）。

### 6.2 三档劣化

| 档位 | 判定 | 动作 | UI |
|---|---|---|---|
| 正常 | 心跳正常、丢包 <3% | 正常编码 | 绿灯 |
| DEGRADED | 6s 无 PONG，或 loss >3% / 延迟趋势 >30ms | 降码率至 0.85×、必要时降帧；抖动缓冲最多 3 帧 | 黄灯 + 提示 |
| SUSPENDED | 10s 无包 | 停止编码，**保留会话 30s** | "连接中断，正在重连…" |
| CLOSED | 30s 超时 / 显式断开 | 释放 Target（保留布局配置） | 回列表 |

QoS 规则（`spec/protocol.md` §15 / `SessionOrchestrator::applyQos`）：loss >3% 或延迟趋势 >30ms → `target = max(minRate, target×0.85)`；loss >8% 立即请求 IDR；loss <0.5% 且距上次提升 >3s → `target×1.05`；在 minRate 持续 5s 且 loss >5% → 分辨率降一档（1080p→900p→720p）并重置码率。变更最小间隔 2s，变化 >20% 触发编码器重配并立即 IDR。

### 6.3 断线恢复（resume）

```
TV: RESUME_REQ(token, nonceC3)  →  PC 校验 token 一次性、绑定 deviceId、≤30s
PC: RESUME_OK(sessionId, 新 session_tag, nonceS2, config, idr_pending=1, feedback_port)
    双方按 psk + nonceC3||nonceS2 重新派生 144B 会话密钥
```

三个必须遵守的一致性规则（`spec/protocol.md:309-312`）：

1. **幂等**：服务端缓存 `(token, nonceC3) → RESUME_OK` 5s；同 nonce 重试返回同一结果；同 token 不同 nonce 视为二次消费 → `0x100B`。
2. **旧状态立即作废**：`RESUME_OK` 发出即废旧 `sessionTag`/旧密钥、关闭旧 TCP、停旧 UDP 接收；旧 tag 的迟到包在接收端直接丢弃。
3. **`sessionTag` 单调递增**，`packetSeq` 在 tag 生命周期内绝不复位（避免 GCM nonce 重用）。

`RESUME_REQ/RESUME_OK` 在**新密钥建立前是明文**的，这是有意为之：客户端此时还不知道 `nonceS2`，无法解密（`spec/protocol.md:67`）。

### 6.4 客户端重连退避

`android-tv-client/.../session/ReconnectPolicy.kt:11-21`：0.5/1/2/4/8/10s，±20% 抖动，下限 100ms。`ConnectivityManager` 网络恢复回调可**跳过当前退避立即重试**；`0x100B` 时清 token 回退完整握手（A07）。

### 6.5 媒质层异常

| 现象 | 处理 |
|---|---|
| 分片丢失 | 帧超时（60ms，40/100ms 自适应）→ 丢该帧 + 发 NACK（10ms 聚合，3 次重发） |
| 关键帧缺片 | 立即 `KEYFRAME_REQ`，100/200ms 无 IDR → 回退 TCP `0x14` |
| 连续 3 个 P 帧丢弃 | 请求 IDR |
| GCM 校验失败 | 丢弃并计数，不推进重放窗口 |
| 重放/重复包 | 按 §7.1 规则表丢弃或去重 |
| 大 IDR（fragCount >3872） | 不发逐片 NACK（512B 包放不下 bitmap），直接 `KEYFRAME_REQ`（`FeedbackSender.kt:26-27,84-87`） |
| 解码错误 | 重建解码器 ≤3 次；仍失败 → 降级 H.264 / 降分辨率（`VideoDecoder.kt:288-301`） |

### 6.6 错误码到 UX 的映射

| 码 | 含义 | TV 文案建议 |
|---|---|---|
| 0x1001 | 无共同协议版本 | "请升级电视端/电脑端" |
| 0x1003 | 用户拒绝或超时 | "电脑未允许（或未解锁）" |
| 0x1004 | 配对超时 / PIN 错误 | "配对码不正确" |
| 0x1005 | 认证/签名失败 | "安全校验失败，请重新配对" |
| 0x1006 | 设备被拉黑 | "此电脑已拒绝该设备" |
| 0x1007 | 服务端忙 | "电脑正在被其他设备使用" |
| 0x100B | resume 过期 | 静默回退完整握手（仅在失败时提示） |
| 0x100D | PC 指纹不匹配 | "该电脑身份已变化，可能是冒充" + 忘记此电脑 |
| 0x2005 | 源失效 | "电脑上的画面源已关闭" |
| 0x2006 | 输入未授权 | "电脑未授予键鼠控制" |
| 0x2007 | 编码容量不足 | "电脑显卡编码会话已满" |
| 0x2008 | 端口占用 | "电脑端端口被占用，发现不可用" |

完整 20 个错误码见 `spec/protocol.md:330-352`。

### 6.7 监控项与可观测性

- 每会话：fps、码率、RTT、丢包率、jitter、解码耗时（avg/max）、缓冲深度、编码耗时、队列耗时、已恢复包数。
- 落盘：日志轮转（`AppShell`），诊断包导出（计划）。
- 统计浮层开关在 TV 设置页（A15），默认关闭以免遮挡画面。

---

## 7. 画质、码率、分辨率可调选项设置方式

### 7.1 四档预设 + 自定义

实现在 `android-tv-client/app/src/main/java/com/lanscreen/tv/settings/QualityPresets.kt:20-32`：

| 档位 | 分辨率 | fps | 码率 | 编码 | 适用 |
|---|---|---|---|---|---|
| 流畅 | 1280×720 | 30 | 4000 kbps | H.264 | 老 TV / 弱 Wi-Fi |
| 均衡 | 1920×1080 | 30 | 8000 kbps | AUTO（服务端择优） | 默认兜底 |
| 高清 | 1920×1080 | 60 | 16000 kbps | AUTO | **主推**，硬解 TV |
| 超清 | 2560×1440 | 60 | 25000 kbps | AUTO，`requiresH265=true` | 高性能 TV / 有线 |
| 自定义 | 640×360–2560×1440 | 24–60 | 1000–50000 kbps | auto/H.264/H.265 | 高级用户 |

`gopMs` 统一 2000（2s 一个 GOP），兼顾首帧速度与带宽。

### 7.2 自定义的钳制规则

`QualityPresets.clampCustom()`（`:35-44`）按协议 §5.1 的合法域钳制，**永不把非法值发上网**：

```
width ∈ [640,2560]  height ∈ [360,1440]  fps ∈ [24,60]  bitrate ∈ [1000,50000]
```

服务端还有第二道钳制（`SessionOrchestrator::applyStreamConfig` 返回实际生效值），两道都过才算通过。

### 7.3 生效链路（谁改、谁确认）

```mermaid
sequenceDiagram
    participant U as 用户在 TV 上选档
    participant TV as SessionController
    participant PC as SessionOrchestrator
    participant ENC as EncoderWorker
    U->>TV: 选中"高清" / 自定义并确认
    TV->>PC: STREAM_CONFIG(codec,width,height,fps,bitrate,gop,rc,quality,audio)
    PC->>PC: 校验 + 钳制 + 与当前 StreamGroup 参数比对
    alt 需要重配
        PC->>ENC: setBitrate / 重建实例（间隔 ≥3s，否则排队）
        ENC-->>PC: 就绪 + 强制 IDR
    end
    PC-->>TV: STREAM_CONFIG_ACK(实际生效值)
    TV->>TV: UI 显示"实际：1080p60 / 16Mbps / h265"
```

关键点：

1. **以 ACK 为准**，不是以用户选择为准。UI 必须显示 `STREAM_CONFIG_ACK` 回填的实际值（含被钳制/降级后的值）。
2. 码率变化 >20% 才重配编码器；小幅调整走 `setBitrate` 避免重建抖动。
3. 重配后**必须立即 IDR**，否则 TV 会等 2s 的 GOP。
4. 同一 StreamGroup 内任一 Target 改参数 → 该 Target 必须**拆出**新组（因为合并键变了），UI 应提示"编码会话 +1"。

### 7.4 自适应（QoS）与手动设置的关系

- 手动档位设定的是**上限**（`maxRate`）。
- QoS 在 `[minRate, maxRate]` 区间内动态调整，`minRate` 默认取档位码率的 40%。
- 用户手动改档位 → 重置 QoS 状态并清空降分辨率记住的档位。
- 任何自动降级都要在统计浮层可见（"已降为 720p30 / 6Mbps"），不做静默降质。

### 7.5 Windows 侧的可调项

- 每 Target 的 `StreamConfig`（分辨率/帧率/码率/编码器/质量档/GOP）。
- 编码后端选择：Auto / FFmpeg(nvenc|amf|qsv) / MF MFT / 软件（`EncoderManager::createEncoder(..., EncoderBackend preferred)`，`EncoderManager.h:48-49`）。
- 光标合成开关、静止画面降帧、音频开关（预留）。

### 7.6 能力校验

- TV 声明 `caps`（bit0 H264_DEC、bit1 H265_DEC、bit10 LOW_LATENCY_DEC、bit8 RES_1440P…）。
- 选档时本地先校验：不支持 HEVC 时"超清"置灰；不支持 1440p 时钳到 1080p（`QualityActivity` + `VideoDecoder.probeHardwareDecoder`，`VideoDecoder.kt:33-45`）。
- 服务端再校验一次，不匹配回 `0x1008 UNSUPPORTED_CODEC`。

---

## 8. 硬件解码实现思路

TV 端的性能瓶颈几乎总在解码与渲染，因此这里的实现细节最多。

### 8.1 硬解能力判定（两种 API 级别两套标准）

`VideoDecoder.kt:40-45`：

```kotlin
private fun isHardwareStatic(info: MediaCodecInfo): Boolean {
    if (Build.VERSION.SDK_INT >= 29) return info.isHardwareAccelerated
    val name = info.name
    return !(name.startsWith("OMX.google") || name.startsWith("c2.android.software") ||
             name.startsWith("c2.android.") && name.contains("sw"))
}
```

- **API 29+**：用官方 `isHardwareAccelerated`，可靠。
- **API 28**：官方无此 API，只能按组件名启发式排除软解（`OMX.google.*`、`c2.android.*`）。启发式会漏判（某些厂商软解别名不带这些前缀），所以必须配"逐个尝试 configure，失败换下一个"的兜底循环（`VideoDecoder.kt:142-178`）。

### 8.2 异步 MediaCodec 流水线

```
UDP 收包 → 重放窗口去重 → FrameAssembler(重组) → JitterBuffer(按 sendTs 排序)
   → VideoDecoder.submit()（仅入队，不阻塞网络线程）
   → onInputBufferAvailable → queueInputBuffer
   → onOutputBufferAvailable → releaseOutputBuffer(index, render=true)  → SurfaceView
```

三条硬性约束（`VideoDecoder.kt:19-26` 的类注释即此三条）：

1. **必须用异步模式**：输入 buffer 只能来自 `onInputBufferAvailable`，所以 `submit()` 只入队（`:211-219`），由回调真正 `queueInputBuffer`（`:221-244`）。
2. **`setCallback` 必须在 `configure` 之前**调用（`:157-159`，Android 文档要求；顺序错会抛异常）。
3. `onInputBufferAvailable` 与 `submit` 可能并发，用 `inputLock` 保护两个队列；待解码帧超过 16 丢最旧（`:214`）。

### 8.3 csd（SPS/PPS/VPS）的处理：Annex-B → AVCC

- 网络侧 `CONFIG` 包是 **Annex-B**（含 00 00 01 / 00 00 00 01 起始码）；`MediaFormat` 的 `csd-0` 需要 **AVCC**（每个 NAL 前置 4B 大端长度）。
- `annexBToAvcc()` 完成转换（`VideoDecoder.kt:48-76`），H.264 拆成 `csd-0`=SPS、`csd-1`=PPS（`:182-195`），HEVC 的 VPS/SPS/PPS 合并进 `csd-0`。
- 直接把 Annex-B 塞进 `csd-0` 是最常见的"能启动但花屏/绿屏"原因。

### 8.4 低延迟开关

- API 30+ 设 `KEY_LOW_LATENCY = 1`（`VideoDecoder.kt:150-151`）；
- API 28/29 退化为尝试 `"latency"=0` 厂商私有键（`:152-154`），失败静默忽略。

### 8.5 解码器选择与降级顺序

`VideoDecoder.configure()`（`:124-179`）：

```
偏好 H.265 且设备有 HEVC 硬解 → video/hevc
否则有 H.264 硬解            → video/avc
否则有 HEVC 硬解             → video/hevc
否则                          → 报错 onError（无硬解不静默转软解）
```

设计取舍：**不默认回退软解**。软解 1080p60 在多数 TV SoC 上必然掉帧，用户看到的是"卡"，而错误提示能让用户改画质档（降到 720p30 后再考虑软解）。

### 8.6 错误重建与降级

- `onError` → `rebuildOrDegrade()`（`:288-301`）：最多重建 3 次，用上次成功参数重建；成功一次即把计数清零（`:170`），避免长会话累计误判。
- 3 次仍失败 → `running=false` + `listener.onError(attempt)`，由上层决定降 H.264 或降分辨率或断开。
- 重建时 `csd` 用缓存的上一份（`lastCsd`），避免等下一个 CONFIG 包。

### 8.7 抖动缓冲与出帧策略

`JitterBuffer.kt`：

| 参数 | 值 | 依据 |
|---|---|---|
| 初始深度 | 1 帧（16.7ms @60fps） | 低延迟档首帧即出 |
| 升 2 帧 | 解码耗时 >12ms 或首帧迟到 | `:32-34` |
| DEGRADED | 最多 3 帧（50ms） | `:37-39` |
| 入队 | 按 `sendTsUs` 升序插入 | `:41-56` |
| 出帧 | 队列长度达 targetDepth 即出；队首是关键帧立即出；100ms 无新帧强行出（防卡死） | `:60-73` |

原先"初始 3 帧"会直接吃掉 50ms 预算，与 p50 ≤80ms 目标冲突，因此统一为初始 1 帧（架构 §7 与 §10 决策 10）。

### 8.8 渲染与显示延迟

- `SurfaceView`（非 TextureView）—— 走独立 surface，不参与 View 合成，延迟更低。
- `keep-screen-on` 防止 TV 息屏。
- 渲染预算含 **0–16ms 的 vsync 对齐**（架构 §7 预算表），这是最容易被漏算的一段。
- 端到端预算（架构 §7）：采集 2-4 + 转换 1-2 + 编码 5-8 + 打包 0.5-1 + 网络 1-3 + 抖动 16-33 + 解码 5-10 + 渲染 8-16(+0-16) ≈ **39-77ms**（典型），目标 p50 ≤80ms、p95 ≤120ms。

### 8.9 性能相关实测数据（来自前序阶段，本次未复跑）

| 项 | 值 | 来源 |
|---|---|---|
| Windows 编码器自动选择 | `FFmpeg/h264_amf`（本机 AMD RX 580） | `windows-client/README.md:79` + selftest 报告 |
| MF 硬件 MFT 回退 | `AMDh264Encoder` 激活返回 `0x80070057` 后回退到 `H264 Encoder` MFT，编码 45 帧并输出 SPS+PPS | 前序 selftest 记录 |
| 容量探测 | 8 路 | `windows-client/README.md:79` |
| TV 端解码实测 | **未验证**（真机 e2e 未通过配对，未出帧） | `test-screenshots/test-report.md` |

---

## 9. 与网易 UU 远程桌面的差异化对比与超越点

**前置声明（重要）**：本节的竞品列**不是实测结论**，而是产品定位对比。UU 远程桌面的功能随版本演进，本节未做任何针对其当前官方版本的实测或逆向。验收阶段如需断言，必须以其最新官方版本实测为准。

### 9.1 本质差异：方向相反

| | LanScreen | UU 远程桌面（定位） |
|---|---|---|
| 数据方向 | **PC → TV**（TV 是输出端，PC 是被观看方） | 用其他设备**远程操作** PC（PC 是被控方） |
| 会话形态 | 1 PC → N TV，原生多目标 | 典型 1:1 |
| 账号 | 零账号，纯 LAN | 账号体系 + 网络服务 |
| 断网可用 | 同一 LAN 内完全可用 | 依赖其网络服务 |

一句话：UU 解决"我在外面要用我的电脑"，LanScreen 解决"我在客厅想用笔记本当主机、电视当屏幕"。

### 9.2 功能维度的超越点

| 能力 | LanScreen | 说明 |
|---|---|---|
| 多附属屏幕 | 1 PC 同时驱动 N 台 TV，各自独立画面/画质/布局 | 远程桌面产品通常不提供"一对多分屏" |
| 源粒度 | 整屏镜像 / 指定显示器 / 屏幕区域（窗口源为扩展点） | 远程桌面通常只有整屏 |
| 布局画布 | 拖拽摆放、并排/堆叠/全镜像、位置持久化 | 远程桌面无"虚拟桌面拓扑"概念 |
| 编码复用 | 同源同参共享一个编码会话（StreamGroup） | 多会话产品通常各自编码，易撞 GPU 会话上限 |
| 遥控器即输入 | D-pad/OK/Back/Home/Menu 映射、鼠标模式、一键释放 | 远程桌面客户端面向触屏/键鼠 UI |
| 零账号 | 首次 3 步配对后免配对，1s 内重连 | 远程桌面需登录/选设备/建会话 |
| 可观测性 | 实时统计浮层（fps/码率/RTT/丢包/解码耗时）+ 一键诊断 | 远程桌面诊断通常较隐蔽 |

### 9.3 性能维度的超越点（仅 LAN 场景可比）

| 指标 | LanScreen 承诺 | 前提 |
|---|---|---|
| 1080p60 | 全硬件链路，p50 ≤80ms / p95 ≤120ms | 千兆有线或 5GHz Wi-Fi 6 + TV 硬解 |
| 编码 | H.265 优先省 40–50% 带宽；H.264 保底 | TV 声明 H265_DEC |
| 抗丢包 | UDP NACK + 关键帧请求，3% 丢包不黑屏不累积花屏 | 反馈通道 UDP 47824 |
| 自适应 | QoS 500ms 周期调码率，必要时降分辨率 | — |

**必须诚实的一点**：远程桌面产品在**公网**场景的延迟优化（中转调度、弱网算法）是它的强项，LanScreen 不做公网，两者指标不可直接横比。我们只承诺 LAN 指标。

### 9.4 安全模型的差异（设计取向，不是"更安全"的断言）

- LanScreen 把信任放在**本机人工确认 + 设备白名单 + 双端指纹**，没有云侧账号可被盗。
- 代价：新设备接入必须人在 PC 前点一下；家庭/办公场景可接受，无人值守场景不适用。
- 威胁边界写清楚：DPAPI 不防同用户恶意软件；被攻陷的 TV 可伪造本地 UI 但无法伪造 PC 的人确认或 PC 身份签名（`spec/protocol.md:391`）。

### 9.5 商业化差异（产品策略，非技术承诺）

无广告、无时长限制、无分辨率付费墙 —— 这是产品策略声明，需商业侧确认，不作为技术指标。

### 9.6 我们不做什么（避免过度承诺）

- 不做公网穿透、不做云中转：与 UU 的核心场景不重叠，不宣称"替代 UU"。
- 不做手机/iOS 客户端（v1）。
- 不承诺 4K60/HDR（协议预留能力位但未实现）。
- 不承诺"免专利"：HEVC 专利需商业评估（`spec/licensing.md:36-40`）。

---

## 10. 完整开发流程

### 10.1 里程碑（与架构 §11 一致，标注实际完成度）

| 里程碑 | 内容 | 出口条件 | 实际状态 |
|---|---|---|---|
| M0 | 协议库 + 测试向量 + 许可门禁 | 双端 conformance 通过 | **已完成**（C++ 10 组 / Kotlin 7 套件，本次 ctest 复跑通过） |
| M1 | 发现 + 双端确认 + 配对 | 首次配对 ≤15s，拒绝/超时路径可测 | 代码完成；**真机 e2e 失败**（§3.7） |
| M2 | 1080p30 H.264 端到端 | 首帧 ≤5s，连续 10 分钟不掉 | **未达成**（受 M1 阻断；Windows 侧自测覆盖到编码/发送） |
| M3 | 1080p60 H.265 + UDP NACK + QoS + 重连 | p50 ≤80ms、3% 丢包不黑屏 | 代码完成，指标未测 |
| M4 | 多屏布局 + SourceSupervisor + 独立画质 | 2 路并发稳定 | 代码完成，未联调 |
| M5 | 输入授权 / 音频 / 剪贴板 / 诊断 | 输入可用且可一键暂停 | **部分未实现**（W16/W17/W18） |
| M6 | 可选 IddCx VDD | 签名驱动可选安装 | 未开始（Phase 2） |

### 10.2 环境（实测存在）

| 组件 | 版本/路径 | 验证方式 |
|---|---|---|
| CMake | 3.30.0（`D:\本机项目\dev-tools\cmake`） | `cmake --version`（前序阶段） |
| MSVC | VS Build Tools 2022 / MSVC 14.44 | 编译成功 |
| Qt | 6.7.2 `msvc2019_64` | `Qt6Core/Gui/Network/Widgets.dll` 存在；`qt_interop` 冒烟通过 |
| Android SDK | platforms/android-35、build-tools/35.0.0 | `sdkmanager --list_installed` |
| AGP / Kotlin | 8.2.0 / 1.9.21（`android-tv-client/build.gradle.kts:3-4`） | `gradlew assembleDebug` 成功 |
| JDK | 17（构建）/ 21（部分测试） | — |
| FFmpeg | 开发包经 `LSC_FFMPEG_ROOT` 注入（可选） | `FFmpeg backend enabled` |

### 10.3 构建与测试命令（可直接复制）

协议库（Windows）：

```bat
cmake -S shared-protocol/cpp -B build-cpp -G "NMake Makefiles" ^
      -DCMAKE_BUILD_TYPE=Release -DLSC_VECTORS_DIR=D:/lsc-vectors
cmake --build build-cpp
ctest --test-dir build-cpp --output-on-failure --timeout 60
```

协议库（JVM）：

```bat
gradle -p shared-protocol/kotlin test ^
       -Plsc.buildDir=D:/lsc-build/kotlin-gradle -Plsc.vectorsDir=D:/lsc-vectors
```

> 中文检出路径必须传 ASCII 的 `buildDir`/`vectorsDir`，否则 Gradle test worker 的 argfile 编码会破坏类路径，表现为 `ClassNotFoundException`（`shared-protocol/README.md:48-52`，本机实测复现过）。

Windows 客户端：

```bat
cmake -S windows-client -B build-win -G Ninja -DCMAKE_BUILD_TYPE=Release ^
      -DCMAKE_CXX_COMPILER=cl -DCMAKE_C_COMPILER=cl ^
      -DCMAKE_PREFIX_PATH="<Qt>/6.7.2/msvc2019_64" ^
      -DLSC_FFMPEG_ROOT="<ffmpeg-sdk>"
cmake --build build-win --config Release
build-win\lsc_selftest.exe            :: 全部（无桌面时自动跳过采集）
build-win\lsc_selftest.exe --probe-mf :: 枚举各编码 MFT 的协商结果
```

Android：

```bat
cd android-tv-client
gradlew.bat clean assembleDebug testDebugUnitTest
adb install -r app\build\outputs\apk\debug\app-debug.apk
adb shell am start -W com.lanscreen.tv/.ui.MainActivity
```

### 10.4 开发顺序（协议先行是本项目的关键纪律）

1. **规范 → 向量 → 双端实现 → conformance**。任何协议改动先改 `spec/protocol.md`，再重生向量（`tools/GenVectors.java`），再改双端，最后跑 conformance。
2. **不要把业务逻辑写进协议库**。协议库只做编解码/密码学/校验；状态机在 W14/A07。
3. **单端先跑通 loopback**：Windows 侧 `lsc_selftest` 覆盖 Udp 分片→解密→重组、控制服务器完整握手，不依赖 TV。
4. **再上模拟器**（仅 H.264 720p30，因为模拟器是软解），**最后上真机**跑 1080p60/HEVC/多屏/弱网。
5. 每次接口变更同步更新本文档 §1.3/§2 的模块状态列。

### 10.5 代码评审关注点（本项目专属）

- 协议字节：新增 TLV 是否只追加不改语义；未知 tag 是否跳过；`len` 越界是否报 `0x1002`。
- 密码学：常量时间比较；密钥用后清零；日志不出现 key/PSK/proof/token。
- 会话：`sessionTag` 单调；resume 后旧密钥/旧 socket 是否真的释放。
- 线程：UI 线程不做 IO；编码队列满时丢旧帧而非阻塞；MediaCodec 回调线程不直接碰 View。
- 许可：构建日志不得出现 `--enable-gpl`/`--enable-libx264`（`spec/licensing.md:32`）。

### 10.6 打包发版

- Windows：`windeployqt` → NSIS 安装包 → 写入防火墙规则（TCP 47821-47830、UDP 47820-47827，按启动检测收紧，`spec/ports.md:27`）→ 附 `LICENSES/`（FFmpeg LGPL / OpenH264 BSD-2 / Qt LGPL-3 / Kotlin Apache-2.0，`spec/licensing.md:33`）→ About 页同清单。
- Android：`assembleRelease` + 正式 keystore（v1 用调试签名，`app/build.gradle.kts` 注释已注明）。
- 发布检查 7 项见 `spec/licensing.md:44-52`。

### 10.7 已知工程坑（实测，非推测）

| 坑 | 现象 | 绕行 |
|---|---|---|
| vcpkg 装 ffmpeg 失败 | `Detecting compiler hash` 阶段失败，`vcpkg_find_acquire_program(NINJA)` 子进程找不到可执行文件；手动放 ninja 1.12.1 进 PATH 仍失败 | 用预编译 FFmpeg 开发包（`LSC_FFMPEG_ROOT`）；vcpkg manifest 仍按 LGPL 特性声明 |
| 中文路径 + Gradle | test worker `ClassNotFoundException` | `-Plsc.buildDir=<ASCII>`（或 junction） |
| 中文路径 + CMake | `file(COPY)`/ctest 参数路径损坏 | `-DLSC_VECTORS_DIR=<ASCII>` |
| 无硬件虚拟化 | `emulator -accel-check` 退出码 6，`hvhost` 拒绝访问，无管理员权限 | 只能真机；AVD 创建成功但无法启动 |
| Session 0 无桌面 | `CaptureEngine::enumerateMonitors` 返回空，DXGI 采集无法验证 | 必须在交互桌面跑 selftest |
| 5353 被占 | mDNS 单播响应投递取决于 socket 归属 | 测试用空闲端口（53530），组播公告不受影响 |

---

## 11. 验收标准

**口径声明**：本节的三类指标分别是「设计预算」「可测判据」「当前状态」。**设计预算 ≠ 已达成**。当前状态列只写本次或前序阶段真实执行过的结果。

### 11.1 功能验收（F 系列）

| # | 用例 | 判据 | 当前状态 |
|---|---|---|---|
| F-1 | TV 能发现 PC | 列表出现 PC 别名 + 指纹短码 + consent 徽标 | **通过**（真机 uiautomator dump：`PC-333061` / `需电脑确认` / `指纹 90-13-76-2B-70-B6-D1-A2`） |
| F-2 | consent=1 不自动连接 | 必须用户点选才建 TCP | 通过（代码约束 `DiscoveryRepository.kt:37`，未单独测） |
| F-3 | 首次配对（SAS） | 双端同码 → PC 点允许 → TV 收到 PAIR_RESULT | **失败**（`test-report.md`：HELLO 未发出，PC 无弹窗） |
| F-4 | 拒绝路径 | PC 点拒绝 → TV 显示"电脑拒绝" | 未执行（被 F-3 阻断） |
| F-5 | 60s 超时路径 | 超时后 TV 显示"未解锁或未响应" | 间接观察（TV 显示了该文案，但原因是异常而非超时） |
| F-6 | 已配对免确认重连 | 30s 内重连 ≤1s，不弹窗 | 未执行 |
| F-7 | 首次出帧 | 连接后 ≤5s 出首帧 | 未执行 |
| F-8 | 画质切换 | 四档可切，UI 显示实际生效值 | 未执行（端到端） |
| F-9 | 多屏并发 | 2 路 1080p60 或 4 路 1080p30 稳定 | 未执行 |
| F-10 | 源失效降级 | 关闭源窗口/拔显示器 → TV 显示覆盖层 | 未执行（`SourceSupervisor` 单测覆盖状态迁移） |
| F-11 | 断线恢复 | 拔网线 5s 内插回 → 恢复且不重配对 | 未执行（代码完成，无 e2e） |
| F-12 | 键鼠控制 | 遥控器能操作 PC | **不可用**（W16 未实现） |
| F-13 | 输入一键暂停 | 托盘暂停后输入被拒 | 部分（授权计数层可测，注入层未实现） |
| F-14 | 审计记录 | 允许/拒绝均留痕 | 未验证 |
| F-15 | 许可合规 | 安装包无 GPL 组件、LICENSES 齐全 | 未验证（安装包未产出） |

### 11.2 性能验收（P 系列，设计预算）

| # | 指标 | 判据 | 条件 |
|---|---|---|---|
| P-1 | 端到端延迟 | p50 ≤80ms、p95 ≤120ms（玻璃到玻璃） | 1080p60、千兆有线或 5GHz Wi-Fi 6、TV 硬解 |
| P-2 | 解码帧率 | ≥58fps，丢帧 <1%（连续 10 分钟） | 同上 |
| P-3 | 首帧 | ≤5s（连接建立到出画） | — |
| P-4 | 发现时延 | mDNS/广播 p50 ≤2s、p95 ≤3s；/24 扫描 p95 ≤5s | — |
| P-5 | 首次配对 | ≤15s（含人工确认） | — |
| P-6 | 重连 | ≤1s（30s 保持期内） | — |
| P-7 | 抗丢包 | 3% 丢包下 30s 不黑屏、不累积花屏；关键帧恢复 ≤300ms | 用 tc/netem 或丢包代理注入 |
| P-8 | 并发 | 至少 2 路 1080p60 或 4 路 1080p30（硬件允许时）；超限明确拒绝并提示 | 容量探测值 ≥ 所需 |
| P-9 | 资源占用 | 单路 1080p60 占 1 个 GPU 编码会话 | 同源同参应合并为 1 |
| P-10 | 带宽效率 | H.265 相对 H.264 省 40–50%（同画质） | 同一内容对比 |

### 11.3 兼容性验收（C 系列）

| # | 维度 | 判据 |
|---|---|---|
| C-1 | Windows | Windows 10 22H2 / Windows 11 23H2+，NVIDIA / AMD / Intel 三类 GPU 各一台 |
| C-2 | Android TV | Android 9（API 28）～ Android 14（API 34），含 Amlogic / MediaTek / Realtek 三类 SoC |
| C-3 | 解码 | H.264 硬解 100% 可播；H.265 硬解按 caps 判定，不支持则自动 H.264 |
| C-4 | 网络 | 千兆有线、5GHz Wi-Fi 6、2.4GHz（应可用但允许降档提示） |
| C-5 | 显示器拓扑 | 单屏/双屏/拔插/分辨率变更/DPI 150% 不崩、能重绑 |
| C-6 | 端口冲突 | 47820 被占 → 明确报错；47821 被占 → 回退并在发现通告；47824 被占 → AUTH_OK 通告 |
| C-7 | 无交互桌面 | 锁屏/远程断开/UAC 下不崩，超时拒绝并提示 |
| C-8 | 升级兼容 | 旧 TV 连新 PC（未知 TLV 跳过）不崩 |

### 11.4 安全验收（S 系列）

| # | 用例 | 判据 | 状态 |
|---|---|---|---|
| S-1 | 错误 6 位码 | PIN 模式必须配对失败，3 次断开 | 单测覆盖（向量/逻辑），e2e 未测 |
| S-2 | PC 指纹不匹配 | 必须硬阻断（0x100D），不自动重试 | 代码实现（`ControlClient.kt:326-331`），e2e 未测 |
| S-3 | 重放包 | 控制面滑窗 64 / 媒体面 8192·2048 之外的包必须丢弃 | 单测通过（C++ 88 用例含重放边界） |
| S-4 | GCM 篡改 | 篡改任一字节必须拒绝 | 单测通过（`AES-GCM 篡改` 用例） |
| S-5 | 未授权输入 | InputGrant=NONE 时必须拒并计数 | 部分（计数层），注入层未实现 |
| S-6 | 剪贴板默认关闭 | 默认不同步；TV→PC 需单独开 | 未实现（W17） |
| S-7 | 日志脱敏 | 日志无 key/PSK/proof/token/剪贴板正文 | 未抽查 |
| S-8 | 限流 | HELLO 5/min/IP、失败 5 次封 30s、输入 500/s | 代码实现，未压测 |

### 11.5 当前实测状态汇总（只列真实执行过的）

**本次（编写本文档时）实际执行**：

| 检查 | 命令 | 结果 |
|---|---|---|
| 协议库 C++ 全量测试 | `D:\本机项目\dev-tools\cmake\bin\ctest.exe --test-dir D:\lsc-build\cpp-clean --output-on-failure --timeout 60` | **10/10 通过**（`100% tests passed, 0 tests failed out of 10`，0.45s） |

**前序阶段执行、本次未复跑**（引用其报告值，非本次结论）：

| 检查 | 结果 | 来源 |
|---|---|---|
| C++ 单元用例总数 | 88 个用例（10 组）全通过，Release/Debug 均通过，`/W4` 零警告 | 实现阶段报告 |
| Kotlin `:protocol` 测试 | 74 tests / 0 failures（10 容器）；Gradle 路径另跑 BUILD SUCCESSFUL（suites=7, tests=74） | 实现阶段报告 |
| 向量独立复核 | `VerifyVectors` 全部 true（transcript/PSK/proof/ECDSA） | 实现阶段报告 |
| Android 单元测试 | 28/28 通过（CryptoTest 7 + ProtocolTest 21） | 实现阶段报告 |
| Android 构建 | `gradlew clean assembleDebug testDebugUnitTest` BUILD SUCCESSFUL，产出 10.9MB APK | 实现阶段报告 |
| Windows 自测 | `lsc_selftest.exe` → 116 通过 / 0 失败 / 1 环境跳过 | `windows-client/README.md:83` |
| Windows GUI 冒烟 | `lanscreen.exe --tray` 存活，47821/47824/47820 均绑定，mDNS=true | 实现阶段报告 |

**明确失败或无法执行**：

| 项 | 结论 | 原因 |
|---|---|---|
| 真机端到端（扫描→配对→串流） | **FAILED** | 配对在 HELLO 前失败，未到人工确认（`test-report.md`） |
| 模拟器安装/截图 | **未完成** | 宿主无硬件虚拟化且无管理员权限；AVD 创建成功但 qemu 停滞，`emulator-5554 offline` |
| DXGI 真实采集 + 光标合成 | **未验证** | Session 0 无桌面，`enumerateMonitors` 返回空，自测跳过 1 项 |
| 与真实 TV 的 1080p60/HEVC/多屏/弱网 | **未测** | 受配对阻断 |
| vcpkg manifest 安装路径 | **失败** | `Detecting compiler hash` 阶段失败；改用预编译 FFmpeg |
| Resume 端到端 | **未测** | 只有完整握手自测覆盖 |
| 输入注入/音频/剪贴板/OS 级 VDD | **未实现** | 超出当前实现范围 |

### 11.6 放行判定（Gate）

发布 v1.0 必须全部满足：

1. **G-1 阻断缺陷清零**：F-3 配对必须走通（先修 `PairingActivity` 异常吞没 + 主密钥初始化），F-7 出帧达标。
2. **G-2 性能**：P-1/P-2 在真机 + 有线 ≥3 次采样均达标；P-7 用 netem 注入 3% 丢包验证。
3. **G-3 兼容**：C-1/C-2/C-3 每类至少 1 台实机通过。
4. **G-4 安全**：S-1/S-2/S-3/S-4/S-7 全部通过，且 S-5/S-6 若未实现必须在 UI 与文档中明确标注不可用。
5. **G-5 许可**：`spec/licensing.md:44-52` 七项检查全过，构建日志无 `--enable-gpl`。
6. **G-6 文档一致**：本文档 §2 状态列与实际代码一致；`workflow.ts:194` 的表述冲突已修正。

**当前判定：不满足 G-1（配对阻断），不具备 v1.0 发布条件。**

---

## 附录 A 端口与回退（摘自 `spec/ports.md`）

| 端口 | 传输 | 用途 | 冲突处理 |
|---|---|---|---|
| 47820 | UDP | 发现 | **不回退**，绑定失败则发现不可用并提示 |
| 47821 | TCP | 控制 | 47821 → 47825…47830（最多 6 次），由 ANNOUNCE/TXT 通告 |
| 47822 | UDP | 视频 | TV 侧自选并在 HELLO 通告 `media_port` |
| 47823 | UDP | 音频 | 约定 `media_port+1` |
| 47824 | UDP | 反馈 | 由 AUTH_OK 的 `feedback_port` 通告（最多 3 个） |
| 5353 | UDP | mDNS | 需允许入站/出站 |

47820-47830 **未在 IANA 注册**，不得声称专属。

## 附录 B 关键常量速查

| 常量 | 值 | 位置 |
|---|---|---|
| 控制帧头 | 16 B（magic 0x4C53, ver 1） | `spec/protocol.md:38-47` |
| 媒体包头 | 24 B（magic 0x5653） | `spec/protocol.md:205-215` |
| 反馈包头 | 20 B + 8 B HMAC（magic 0x4C46） | `spec/protocol.md:250-261` |
| 发现包头 | 12 B（magic 0x4C534431） | `spec/protocol.md:272-280` |
| 分片大小 | 1400 B payload，总包 ≤1440 B | `spec/protocol.md:219` |
| 重放窗口 | 控制 64 / 视频 8192 / 音频 2048 | `spec/protocol.md:226` |
| 重传缓存 | 1s / 16MB，最多重发 3 次 | `spec/protocol.md:244` |
| 反馈 bitmap 上限 | 484 B → 3872 分片 | `spec/protocol.md:264` |
| 心跳 | PING 2s；6s DEGRADED；10s SUSPENDED；保持 30s | `spec/protocol.md:307-308` |
| 握手超时 | 10s | `windows-client/src/net/ControlServer.h:41` |
| 确认弹窗超时 | 60s | `windows-client/src/ui/ConsentDialog.h:44` |
| 会话密钥长度 | 144 B | `spec/protocol.md:179-181` |
| 输入限流 | 500 events/s | `spec/protocol.md:389` |

## 附录 C 错误码（完整表见 `spec/protocol.md:330-352`）

`0x1001`–`0x100D`（协议/信任类）、`0x2001`–`0x2008`（运行时类）。新增错误码必须追加、永不复用。

## 附录 D 本文档的核对清单

| 事实 | 核对方式 |
|---|---|
| 协议字段/端口/常量 | 通读 `spec/protocol.md`（400 行）、`spec/ports.md`、`spec/licensing.md` |
| 确认框行为 | 通读 `windows-client/src/ui/ConsentDialog.{h,cpp}`，逐项对行号 |
| 布局与旋转 | `LayoutModel.h` 全文 + `LayoutModel.cpp:29,40,172,219,321-332`（`findstr` 定位） |
| 抖动缓冲/解码 | `JitterBuffer.kt`、`VideoDecoder.kt` 全文 |
| 发现与扫描 | `DiscoveryRepository.kt` 全文 |
| 反馈通道 | `FeedbackSender.kt` 全文 |
| 重连 | `ReconnectPolicy.kt` 全文 |
| 画质档位 | `QualityPresets.kt` 全文 |
| 配对失败根因 | `test-screenshots/test-report.md` + `PairingActivity.kt:72-90`、`ControlClient.kt:112-141`、`ServerPinStore.kt:33-49`、`KeystoreAeadStore.kt:38-77,155-159` |
| 构建/环境/已知坑 | `windows-client/README.md`、`shared-protocol/README.md`、`android-tv-client/build.gradle.kts` |
| 协议库测试 | 本次实跑 `ctest`（见 §11.5） |

