# LanScreen · 局域网投屏

把 Android TV / 手机 / 平板变成 Windows 电脑的**附属屏**。同一局域网内免配置发现、扫码级配对，
视频走 UDP 直连，不经过任何中转服务器。

> 定位：局域网内的一台 PC → N 台 Android TV 的投屏系统，功能对标 UU 远程桌面一类的局域网副屏工具。

| 端 | 已发布版本 | 产物 |
|---|---|---|
| Windows 服务端 | `1.8.0` | [`LanScreen-Setup-1.8.0.exe`](https://github.com/ahmatjanmahsut/lan-screen-casting/releases/tag/windows-v1.8.0) |
| Android TV 客户端 | `1.5.0`（versionCode 32） | [`app-release.apk`](https://github.com/ahmatjanmahsut/lan-screen-casting/releases/tag/android-v1.5.0) |

> 1.8.0 / 1.5.0：**传输协议 V2**——双端升级后会话自动协商到协议版本 2（旧端仍可互通，自动回落 V1）：
> 新增 Reed-Solomon 前向纠错（FEC parity 随视频流发送，丢包无需等重传即可恢复，IDR 额外保护）、
> STATS_FAST 快反馈（TV 每 150ms 上报丢包/延迟趋势/解码耗时，PC 亚秒级降码率）、
> 到达延迟趋势（WiFi 拥塞先于丢包感知）、NACK 重传死线对齐参考链（不再为过期帧浪费重传预算）、
> 重传包 GCM AAD 掩码（消除 nonce/AAD 分叉）、编码器码率不生效自愈（实测输出校验 → 重建/切 H264 → fps/分辨率降级阶梯，修复 HEVC MFT 忽略码率死循环）、
> 多会话共享编码器取最小码率、媒体发送 socket 绑定同网卡、sendTsUs 回绕安全。
> 需双端同时升级获得完整 V2 能力（新 PC + 旧 TV 自动走 V1，向后兼容）。
>
> 1.7.1（仅 Windows）：**界面视觉与层级刷新**——品牌蓝对齐 Android Daylight v3（浅色 `#2563EB` / 深色 `#5B8DEF`），
> 侧栏/标题栏/工具栏与内容区分层、卡片带投影与描边、分段控件选中改主色实心、侧栏选中改内缩胶囊+左高亮条、
> 副屏页精简文案（说明收进「?」提示）并在副屏未开启时置灰输出档位/旋转。协议未变，TV 端无需升级。
>
> 1.7.0 / 1.4.0：**4K60 投屏**——TV 上报屏幕最高显示模式与硬解 4K 能力，副屏按 TV 最高分辨率自动设置（上限 3840×2160@60），
> 新增「原画 4K60 / 4K30」画质档，高码率会话媒体明文传输（控制通道仍加密认证）。需双端同时升级。

两端都内置「检查更新」：各自从本仓库的 GitHub Release 列表筛选 `windows-v*` / `android-v*` tag
（不用跨平台共享的 `releases/latest`），更新包可覆盖安装，下载强制 SHA-256 + 签名校验（见下文「在线更新与信任闭环」）。
**国内网络无法直连 GitHub 时**，检查更新与下载都会自动回退 ghproxy 风格镜像。
两端独立发布，但涉及跨端协议/解码修复时需配对升级，
例如黑屏修复链 TV ≥ 1.1.4 + PC ≥ 1.3.6、重连与 ABR 修复链 TV ≥ 1.1.5 + PC ≥ 1.3.7/1.3.9。

---

## 功能

**采集与编码**

- DXGI Desktop Duplication 多显示器采集，每显示器独立线程 + 独立 D3D11 设备
- `ID3D11VideoProcessor` 完成 BGRA→NV12、区域裁剪、缩放，光标用 shader 叠加
- H.264 / H.265 双后端：FFmpeg（`h264_nvenc` / `amf` / `qsv`）优先，Media Foundation 硬件 MFT 兜底，零第三方依赖也能跑；H.265 默认走硬件
- 静止检测（脏矩形 + `AccumulatedFrames`）、`ACCESS_LOST` / `DEVICE_REMOVED` 自动重建
- H.265 参数集从编码器输出类型的 `MF_MT_MPEG_SEQUENCE_HEADER` 提取，解决微软 HEVC MFT「出帧不带 VPS/SPS/PPS」导致的黑屏；CONFIG 去重并随 IDR 按需重发

**音频**

- 系统默认输出设备 WASAPI 环回采集 → 48 kHz 立体声 → FFmpeg 原生 Opus（20 ms/包，约 128 kbps）
- 与视频同格式媒体包走 UDP 47823（`payloadType=3`、独立 `audioKey/audioSalt`、AES-256-GCM、无重传），每 20 ms 一包，静音时补静音保持时间线连续
- TV 端 MediaCodec `audio/opus` 解码 + AudioTrack 流式播放；能力位 `CAP_AUDIO_OPUS` + `STREAM_CONFIG.audio` 协商，副屏模式强制请求音频（TV 设置页音频开关锁定开启）
- 解码器按「厂商/硬件优先、AOSP 软件兜底」排序：TCL 等机型的 `OMX.google.opus.decoder` 对静音期
  3 字节 Opus 包（DTX）会抛 `IllegalStateException` 导致全程无声，优先选 `OMX.MS.OPUS.Decoder`
  等厂商解码器后真机恢复出声（TV 1.3.2 修复）

**多屏**

- 一台 PC 同时驱动多台 TV，每台一个 `ScreenTarget`，独立画质、独立布局位置、独立旋转、独立输入授权
- 同源同参的屏自动合并成一个 `StreamGroup`：4 台 TV 看同一块屏，GPU 只开 1 路编码
- 「复制 / 扩展」双显示模式：复制镜像主屏；扩展通过安装包内置的 IddCx 虚拟显示驱动（VDD）+ nefcon 创建真正的第二显示器，窗口可拖到 TV
- 自动布局（右侧间隔 32 DIP，超 7680 换行），`layout.json` 持久化
- 旋转 0/90/180/270 的鼠标坐标逆变换，投屏后键鼠定位不会偏
- **首页「局域网设备」卡片**（Win 1.6.0 起）：直接列出扫描到的 **Android（LanScreen TV App）与 DLNA 客户端**，
  卡片里带 **副屏开关**（默认关闭，只有你主动打开才启用虚拟显示器；投送/扩展模式都不会替你开屏）；
  **点击设备**弹出投送参数对话框——投送源（主屏 / 副屏）、分辨率（1080p/720p/1440p/**4K**）、码率（4/8/12/20/**30/50** Mbps）、
  帧率（30/60）、是否推送系统音频：
  - LanScreen TV App：PC 经 UDP 47825 发现并触发电视端前台接收服务，电视回连既有控制协议；对话框选的分辨率/码率/音频作为 PC 侧偏好钳制（副屏模式关闭遥控器/鼠标/剪贴板输入回传，保留 NACK/关键帧/码率统计）
  - DLNA MediaRenderer：SSDP 发现 + AVTransport 控制 + 本机 HTTP（TCP 47828–47830）MPEG-TS 实时流（H.264 + AAC），投送主屏不需要开启副屏
  - AirPlay / 多屏互动设备：仍可发现，但不进首页列表（本期仅发现，暂不支持投送）
- **「副屏」页**：虚拟副屏的输出档位（**自动（跟随电视）**/720p/1080p/1440p/**4K**）与旋转（0/90/180/270）、打开系统显示设置调位置（开关在首页）
- **4K60 投屏**（Win 1.7.0 / TV 1.4.0 起）：TV 在 HELLO 上报最高可投屏输出模式（`display_mode` TLV，硬解 4K 能力优先——
  Android TV 的 UI 帧缓冲常固定 1080p，视频 overlay 平面可独立输出 4K）与硬解能力位
  （`RES_2160P`/`UHD_60`，按 `MediaCodecInfo.VideoCapabilities.areSizeAndRateSupported` 精确探测）；
  打开副屏开关时虚拟显示器自动按 TV 支持的最高分辨率设置（上限 3840×2160@60，VDD 模式表已含该档位）；
  TV 新增「原画 4K60」（50 Mbps）/「原画 4K30」（30 Mbps）画质档，4K 屏 + 硬解达标时默认选中；
  PC 协商闸门：TV 未声明 4K 能力仍钳回 1440p，未声明 `UHD_60` 时 4K 限 30fps；
  4K/≥30Mbps 会话关闭媒体加密（性能优先，控制通道仍加密+认证），IDR 突发限速与重传缓存随码率放大，ABR 4K 地板 8 Mbps
- **设备二级菜单**（Win 1.6.1 起）：首页**单击已配对/已连接设备**即弹出——投屏开关（关 = 停止投屏并拒绝该设备再次起播）、
  显示模式（复制 / 扩展）、音频开关（在线会话即时生效）、画质（分辨率 / 码率上限 / 帧率，下次起播生效）、
  设备管理（信任 / 阻止 / 始终允许 / 断开连接 / 移除并忘记）；列表状态胶囊细化为
  `投屏中` / `已连接` / `投屏已暂停` / `已配对` / `待确认` / `离线` / `已阻止`。
  投屏与音频开关状态只在本进程内有效（重启软件回到默认「开」）。

**连接与安全**

- 局域网自动发现（mDNS `_lanscreen._tcp` + 自定义 UDP 广播），无需手动填 IP
- 首次配对：ECDH P-256 + 6 位 SAS 码双向核对，确认后长期信任；设备身份公钥变化强制重新配对
- 全链路 AES-256-GCM 加密，控制面与视频面分别封装
- 配对确认框置顶显示 TV 名称 / IP / 型号 / PC 指纹 / 6 位码 / 60 秒倒计时，可单次允许或始终允许

**传输**

- TCP 控制 + UDP 视频 + UDP 反馈三通道，会话重连支持 `RESUME_REQ/OK` 快速恢复
- 分片发送 + 逐包 GCM + NACK 重传缓存：包级 gap NACK（5 ms 首轮 / 20–80 ms 退避），发送端整帧丢弃 + IDR 合并 + 重传预算
- 丢包自适应（ABR）：TV 按 `packetSeq` 跨度统计真实丢包（扣除发送端本地丢弃），PC 用 2 s 评估窗 + 升档迟滞调码率；假丢包修复防止乱序回退被当成计数器重置
- TV 端诊断日志落盘 + logcat 采集，可定时上传到 PC 侧的日志接收脚本（开发/排障工具，见 `scripts/log-receiver.js`）

**在线更新与信任闭环**

- CI 发布 Release 时随安装包/APK 一起上传 `SHA256SUMS.txt`；两端更新器下载落盘后强制 SHA-256 比对：
  哈希不符 / sums 缺本产物条目 / sums 获取失败（非 404）即拒装删包；旧 release 无 sums 时降级为大小校验并告警
- Windows 端 Authenticode 验签三态：有效放行 / 无效拒装 / **未签名暂放行**（正式签名证书尚未配置，
  配置后 CI 自动签名，见 [docs/code-signing.md](docs/code-signing.md)）
- TV 端安装前校验 APK 签名证书与已装版本一致（`GET_SIGNING_CERTIFICATES`），镜像即使替换 APK 也过不了这一关
- Windows 端可用环境变量 `LSC_GH_PROXY` 前置自定义镜像前缀（逗号/分号分隔）

**TV 端界面（Daylight v3，TV 1.3.0 起）**

- 强制浅色主题 + 焦点高亮（`TvFocus`：背景 selector + 1.06 缩放），遥控器方向键全程可操作
- 底部标签栏 / 侧边栏导航、统一动效（`Motion.kt`）、退出与危险操作二次确认

**托盘**

- 允许/禁止被发现、一键暂停输入、设备管理、诊断日志

---

## 快速开始

### 1. 装 Windows 服务端

下载 `LanScreen-Setup-x.y.z.exe` 安装运行。首次启动若 Windows 弹出防火墙提示，请允许
LanScreen 通过专用网络——否则电视端扫描不到电脑。

### 2. 装 Android TV 客户端

下载 `app-release.apk`，用 U 盘或电视上的应用市场（如当贝市场）安装。
TCL 等品牌电视的安装限制处理见 [`docs/tv-install-guide.md`](docs/tv-install-guide.md)。
APK 未强制 leanback，手机/平板同样可安装（竖屏可用）。

### 3. 连接

1. TV 端打开 LanScreen，点「扫描设备」
2. 选中电脑，两端显示同一个 6 位配对码 → 确认
3. Windows 端弹出确认框，点「始终允许」后 TV 开始出画面

> 电视装不了 App？只要它支持 DLNA，Windows 首页「局域网设备」卡片扫到后可直接投送，无需配对。

---

## 架构

```
┌──────────────────── Windows 服务端 (Qt 6 + C++) ────────────────────┐
│                                                                      │
│  DXGI 采集 ──► VideoProcessor (BGRA→NV12) ──► 编码器 (NVENC/AMF/QSV) │
│      │                                              │                │
│      │                                     StreamGroup 扇出         │
│      │                                              ▼                │
│  ScreenTargetManager ◄── LayoutModel          StreamSender (UDP)     │
│      │                        │                     │                │
│      └── IddCx 虚拟显示驱动  └── 每屏独立配置       ▼                │
│                                             ControlServer (TCP)     │
│  发现广播 / mDNS  ◄──── DiscoveryResponder   FeedbackReceiver (UDP)   │
└──────────────────────────────────────────────────────────────────────┘
                                  │ 局域网
┌──────────────────────── Android TV 客户端 (Kotlin) ─────────────────┐
│  设备发现 ──► 配对握手 ──► MediaCodec 解码 ──► SurfaceView 渲染       │
│                    │              ▲                                  │
│                    └── 反馈通道 ───┘  NACK / 关键帧请求 / 丢包统计     │
└──────────────────────────────────────────────────────────────────────┘
```

Windows 端实际有**两条投送协议栈**：

- **LanScreen 私有协议**（上图）：面向装了 LanScreen TV App 的设备，UDP 发现触发电视端前台接收服务
  （`CastReceiverService`）回连，配对 + 全链路加密 + NACK/ABR 反馈闭环。
- **DLNA / UPnP**（`src/dlna`）：面向不支持安装 App 的电视/盒子。SSDP 发现 MediaRenderer →
  AVTransport `SetAVTransportURI / Play` 控制 → 本机 HTTP 直播服务（`HttpLiveServer`，TCP 47828–47830）
  输出 MPEG-TS 实时流（`MpegTsMuxer`：H.264 + AAC）。走明文 HTTP，无配对/加密/重传反馈，
  画质与延迟受渲染器自身缓冲策略影响。

关键设计决策见 [`docs/design-specification.md`](docs/design-specification.md)。

### 关于「扩展屏」

「多屏」有两层含义：

- **复制（应用级）**：`ScreenTarget` 镜像某块显示器 / 投送屏幕区域，不改变 Windows 桌面几何。
- **扩展（系统级）**：安装包携带已签名的 IddCx 虚拟显示驱动（VDD）与 nefcon，切换到「扩展」时由
  `WindowsVirtualDisplayProvider` 创建一块真正的第二显示器，窗口可拖到 TV 上；驱动丢失会自愈重建。
  当前 VDD 只提供 **1 块**虚拟屏——多台 TV 同时选「扩展」会共享这块屏。
- **虚拟屏幕开关**：VDD 26.12.3 不支持 0 块屏（`<count>0</count>` 会被改回 1），因此关闭虚拟屏幕 =
  禁用 `Root\MttVDD` PnP 设备节点，由安装包注册的 LocalSystem 辅助服务 `lsc_vdd_helper.exe`
  通过命名管道按需启用/停用。安装完成后默认关闭；**开关在首页「局域网设备」卡片里**，
  只有用户主动打开才启用（投送副屏、选择「扩展」都要求先打开开关，不会替你开屏），
  用户打开的副屏不会被自动回收；退出软件时同步关闭。
  远程桌面（RDP）会话中不可用：虚拟屏幕只在本机控制台会话生效，RDP 桌面不包含本机/虚拟显示器；
  在 RDP 会话中开关会禁用并提示原因。
- **挂到桌面（Win 1.6.0 修复）**：设备启用后驱动会创建显示器，但 Windows 不一定把它并入桌面拓扑
  （拓扑库里该输出被记为“未连接/已关闭”时不会自动扩展），表现为「副屏打开失败：虚拟屏未出现」。
  现在启用后若枚举不到虚拟屏，会显式套用一次扩展拓扑（CCD `SetDisplayConfig(SDC_TOPOLOGY_EXTEND)`，
  失败回退系统自带 `DisplaySwitch.exe /extend`），再判定成功。

虚拟显示驱动技术与 [Virtual-Display-Driver](https://github.com/itsmikethetech/Virtual-Display-Driver)
同源，`scripts/prepare-driver-payload.ps1` 负责在 CI 里准备驱动载荷。

---

## 仓库结构

```
lan-screen-casting/
├─ windows-client/          Windows 服务端（Qt 6 + C++ + CMake + vcpkg）
│   ├─ src/capture/         DXGI 采集、帧处理
│   ├─ src/encode/          MediaFoundation / FFmpeg 编码器
│   ├─ src/audio/           WASAPI 环回采集、Opus / AAC 编码、DLNA 音频流
│   ├─ src/net/             控制服务器、视频/音频发送、反馈接收、设备发现
│   ├─ src/dlna/            DLNA 投送：AVTransport 控制、HTTP 直播、MPEG-TS 复用
│   ├─ src/core/            会话编排、布局模型、屏幕目标管理、设备注册
│   ├─ src/ui/              主窗口、配对确认框、投送参数对话框、设备二级菜单
│   ├─ src/security/        ECDH / AES-GCM / HKDF / DPAPI
│   ├─ src/update/          在线更新检查、下载与 SHA-256 / Authenticode 校验
│   ├─ src/vdd_helper/      虚拟显示开关辅助服务（LocalSystem + 命名管道）
│   ├─ tests/               lsc_selftest 自测程序（含 --ui-smoke UI 冒烟）
│   └─ installer/           NSIS 安装包脚本
├─ android-tv-client/       Android TV 客户端（Kotlin + Gradle）
│   └─ app/src/main/java/com/lanscreen/tv/
│       ├─ control/         控制连接、配对握手、加密
│       ├─ discovery/       mDNS + 网段扫描
│       ├─ media/           视频/音频解码、渲染、分片重组、gap NACK
│       ├─ input/           遥控器/手柄事件映射与回传
│       ├─ receiver/        前台接收服务（PC 发现触发回连）
│       ├─ diagnostics/     TV 端日志落盘 / logcat 采集 / 上传
│       ├─ update/          在线更新检查、SHA-256 / APK 签名校验
│       └─ ui/              Daylight 浅色主题：设备页、画面页、设置页
├─ shared-protocol/         双端共用的协议实现与测试向量
│   ├─ spec/                协议规范（唯一事实来源）
│   ├─ vectors/             十六进制字节锁定的跨端一致性向量
│   ├─ cpp/                 C++ 实现（CNG）
│   └─ kotlin/              Kotlin 实现（JCA）
├─ scripts/                 驱动载荷准备、日志接收、指标测试等辅助脚本
├─ docs/                    设计规范、测试指南、TV 安装指南、发布说明
└─ .github/workflows/       双端 CI
```

---

## 从源码构建

### Windows 服务端

依赖：CMake ≥ 3.21、MSVC v143、Qt 6.7.2 `msvc2019_64`、Windows SDK。
FFmpeg 可选（`LSC_FFMPEG_ROOT` 指向 SDK），不装则走 Media Foundation。

```bat
:: 在已加载 vcvars64 的终端中
cmake -S windows-client -B build -G Ninja -DCMAKE_BUILD_TYPE=Release ^
      -DCMAKE_PREFIX_PATH="<Qt>/6.7.2/msvc2019_64" ^
      -DLSC_FFMPEG_ROOT="<ffmpeg-sdk>"
cmake --build build --config Release

:: 自测（CI 中还会加 --skip-encode）
build\lsc_selftest.exe --skip-capture
```

### Android TV 客户端

依赖：JDK 17、Android SDK 35。

```bash
cd android-tv-client
./gradlew :app:testDebugUnitTest
./gradlew :app:assembleRelease
```

> 仓库路径含中文时，Gradle 8 的 test worker 类路径可能被系统代码页破坏。用
> `-Plsc.buildDir=D:/lsc-build` 把构建输出指到 ASCII 路径即可。

### 协议库

```bash
# C++
cmake -S shared-protocol/cpp -B build -G "NMake Makefiles"
cmake --build build && ctest --test-dir build --output-on-failure

# Kotlin
gradle -p shared-protocol/kotlin test
```

---

## 网络端口

| 端口 | 协议 | 用途 |
|---|---|---|
| 47820 | UDP | 设备发现（PROBE / ANNOUNCE / BYE） |
| 47821 | TCP | 控制通道，被占时回退 47825–47830 |
| 47822 | UDP | 视频数据 |
| 47823 | UDP | 音频数据（Opus，`media_port + 1`） |
| 47824 | UDP | 反馈通道（NACK / 关键帧请求 / 统计） |
| 5353 | UDP | mDNS |

控制端口 47821 被占时顺序回退 47825–47830；视频/反馈端口也可协商备用。端口清单与防火墙规则见
[`shared-protocol/spec/ports.md`](shared-protocol/spec/ports.md)。

另有开发排障用的 TV 日志上传端口 **47890/TCP**（`scripts/log-receiver.js`，15 s 增量 POST
`http://<PC>:47890/upload`）：它不属于投屏协议，也不在 Windows 安装包监听，需手动启动接收脚本。

---

## 现状与已知限制

**可用**：投屏闭环、配对握手、多屏布局（含系统级扩展）、系统音频同步推送（WASAPI→Opus→TV 播放）、
gap NACK + ABR 丢包自适应、DLNA 投送（免装 App 的电视/盒子）、首页设备卡片 + 投送参数对话框 + 设备二级菜单、
在线更新（SHA-256 + 签名信任闭环）、双端 CI 与协议一致性门禁。

**未实现 / 受限**：

| 项 | 状态 |
|---|---|
| 4K 投屏 | 编码上限 2560×1440 / 60 fps；虚拟桌面可选 3840×2160，但串流配置仍受上限约束 |
| 前向纠错（FEC） | 仅有 gap NACK + 分片优化，未实现 Reed-Solomon |
| 多块独立系统级扩展屏 | IddCx VDD 已随安装包提供，但当前只创建 1 块虚拟显示器；多台 TV 选「扩展」共享该屏 |
| 输入注入（键鼠控制） | TV 端遥控器/手柄事件已接线并通过授权链路，Windows 端当前丢弃事件（`SendInput` 未实现） |
| 剪贴板同步 | 未实现（消息/权限管线存在，处理端默认关闭） |
| 动态码率下调（MF/H.265） | 部分硬件 MFT（如微软 HEVCVideoExtensionEncoder）在 `BeginStreaming` 后拒绝/忽略新的 MeanBitRate，ABR 目标已降但实际出码率可能不变（日志会告警）；未实现重建编码器适配。**2026-12-27 真机实测复现**：ABR 降到 1200 kbps 地板后编码器仍出 ~2 Mbps，发送端 `dropQ` ~259/s、TV 掉到 0–4 fps 且不自动恢复（需重连），见 [docs/real-device-test-2026-12-27.md](docs/real-device-test-2026-12-27.md) |
| Windows 代码签名 | 正式 Authenticode 证书尚未购买/配置，安装包未签名（SmartScreen 可能提示）；更新器对「未签名」暂放行，配置后 CI 自动签名，见 [docs/code-signing.md](docs/code-signing.md) |
| 设备开关持久化 | 二级菜单的投屏/音频开关仅本进程内有效，重启软件回到默认「开」；布局已持久化（`layout.json`）但开关未纳入 |

**已知问题 / 待验证**：

- **电视端帧率**：历史上 WiFi 丢包严重时可掉到 ~8fps。后续已加入 gap NACK、真实丢包统计（不再把发送端本地丢弃当网络丢包）与 ABR 假丢包/锯齿修复（Win 1.3.7/1.3.9 + TV 1.1.5）。**2026-12-27 真机复测**（Win 1.5.5 + TV 1.2.3，TCL 75QI0G）：RDP 720p30 下健康链路 TV 30–38 fps（桌面活跃）/ 15–16 fps（静止），0 丢包、0 重传、0 解密失败，但 ABR 地板上仍会跌到 0–4 fps 不恢复；非 RDP 控制台 1080p60/16 Mbps 下实际 6.73 Mbps、TV 29.5 fps（与 PC 发送一致）、0 解密失败、ABR 16M↔12.8M 回调后恢复。详见 [docs/real-device-test-2026-12-27.md](docs/real-device-test-2026-12-27.md)。
- **1080p60 实际输出帧率**：非 RDP 控制台 1920×1080@60 配置下 DXGI 采集 59–75 fps，但编码发送平均仅 ~29–33 fps（TV 解码 26–43 fps），未达 P-2 ≥58 fps；`EncoderWorker` 帧队列深度 3 且丢帧无日志，疑似 `HEVCVideoExtensionEncoder` 1080p60 吞吐不足导致采集帧在编码前被丢弃（2026-12-27 实测，待加计数确认）。
- **重连/编码组变更后的组帧窗口**：TV 1.1.5 修复了 `FrameAssembler` 不复位导致的「已连接但永久无画面」，PC 1.3.8/1.3.9 配套修复了 CONFIG 与 IDR 合并。2026-12-27 实测 Wi‑Fi 断 6 s 恢复后 0.83 s 自动重连并出帧（需确认时选「始终允许」），未复现永久无画面；但重连瞬间会并发多条 TCP 连接、旧会话约 10 s 后才清理。仍需真机长时间切屏/重连验证。
- **确认弹窗超时**：60 s 未确认后 10 分钟拒绝冷却会静默拒绝同一设备重连（无弹窗），需重启 PC 端或等冷却结束（2026-12-27 实测）。
- **会话切换音频**：快速重连/新会话切换时 TV 端 `AudioTrack` 可能 `IllegalStateException` 连续 4 次后停音（视频不受影响），下一会话恢复（2026-12-27 实测）。
- **媒体重传的 GCM nonce 复用**：协议规范要求重传保持同一 `packetSeq` 并置 `RETRANSMIT`，
  而 AAD 包含整个 24 B 头（含该标志），只能同 nonce 重新加密。建议后续把 `RETRANSMIT` 移出 AAD。
- **mDNS 名称冲突探测**：未实现 RFC 6762 probing，同名实例靠 id 后缀区分。
- **虚拟显示模式抖动**：有实机日志显示「复制→扩展→复制」在数秒内多次切换并重建编码组；原因待查；2026-12-27 真机测试因虚拟屏幕关闭 + RDP 会话未覆盖。

---

## 发布

推送 tag 触发 CI 构建并挂到 GitHub Release：

```bash
git tag windows-v1.8.0 && git push origin windows-v1.8.0   # Windows 安装包
git tag android-v1.5.0 && git push origin android-v1.5.0   # TV APK
```

Windows 发版必须同时改三处版本号（漏改会让 CI 因找不到对应安装包而失败）：
`windows-client/CMakeLists.txt` 的 `project(... VERSION)`、
`windows-client/installer/lanscreen.nsi` 的 `APPVERSION`、
`.github/workflows/windows-ci.yml` 的 `APP_VERSION`。
Android 改 `android-tv-client/app/build.gradle.kts` 的 `versionCode` / `versionName`。
CI 用固定 keystore 签 release APK（配置见 `android-ci.yml`，密码见 `RELEASE-KEYSTORE.txt`），
保证覆盖安装时证书一致。

**CI 门禁与信任锚**：

- 协议一致性门禁：shared-protocol C++ `ctest`（含 `protocol_vectors`）与 Android `VectorsTest`
  读**同一份** `shared-protocol/vectors/*.json`，双端逐字节对齐；Windows 另跑 `lsc_selftest`
  （CI 加 `--skip-capture --skip-encode`，另有 `--ui-smoke` UI 冒烟）。任一门禁失败即终止发布。
- 发布时 CI 自动计算并随产物上传 `SHA256SUMS.txt`，作为两端更新器的完整性信任锚（见上文「在线更新与信任闭环」）。

---

## 文档

| 文档 | 内容 |
|---|---|
| [docs/design-specification.md](docs/design-specification.md) | 架构与设计规范 |
| [docs/TESTING-GUIDE.md](docs/TESTING-GUIDE.md) | 测试指南 |
| [docs/real-device-test-2026-12-27.md](docs/real-device-test-2026-12-27.md) | 真机实测报告（帧率/码率/ABR/重连，含证据） |
| [docs/tv-install-guide.md](docs/tv-install-guide.md) | Android TV 安装指南 |
| [docs/code-signing.md](docs/code-signing.md) | 代码签名与更新包信任闭环 |
| [docs/ui-design-spec.md](docs/ui-design-spec.md) | UI 设计规范（Apple 风格） |
| [shared-protocol/spec/protocol.md](shared-protocol/spec/protocol.md) | 协议规范 |
| [shared-protocol/spec/ports.md](shared-protocol/spec/ports.md) | 端口与回退清单 |
| [windows-client/README.md](windows-client/README.md) | Windows 端模块细节 |
| [shared-protocol/README.md](shared-protocol/README.md) | 协议库构建与测试 |
| [HANDOFF.md](HANDOFF.md) | 跨端调试/修复交接记录（含历次黑屏根因） |

---

## 许可

本项目暂未附带开源许可证文件，默认保留所有权利。如需在其它项目中使用，请先联系作者。
