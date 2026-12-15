# LanScreen Windows 客户端（核心模块）

局域网副屏（1 PC → N 台 Android TV）的 Windows 端。本目录实现了派单中的 6 项核心模块，
并与 `workflow.ts` 的总体架构（v1.1）保持一致。

## 1. 已实现模块

| # | 模块 | 文件 | 说明 |
|---|------|------|------|
| 1 | DXGI Desktop Duplication 采集（多显示器） | `src/capture/DxgiDisplaySource.*`、`CaptureEngine.*` | 每显示器独立线程 + 独立 D3D11 设备；`DuplicateOutput`；脏矩形/`AccumulatedFrames` 静止检测；`ACCESS_LOST`/`DEVICE_REMOVED` 自动重建；`GetFramePointerShape` 光标合成；`WM_DISPLAYCHANGE` 拓扑刷新 |
| 1b | 帧处理 | `src/capture/FramePipeline.*` | `ID3D11VideoProcessor` 完成 BGRA→NV12、区域裁剪、缩放；光标用 shader 叠加到中间纹理；NV12 纹理池 ×3 |
| 2 | H.264/H.265 硬件编码 | `src/encode/MfEncoder.*`、`EncoderManager.*`、`EncoderWorker.*`、`FfmpegEncoder.*` | 双后端：FFmpeg（`h264_nvenc/amf/qsv`，架构首选）+ Media Foundation 硬件 MFT（NVENC/AMF/QSV 驱动注册的 MFT，零第三方依赖兜底）；按 DXGI VendorId 过滤厂商；逐个候选激活/配置失败自动回退；容量探测（顺序开小会话，缓存）；码率/GOP/IDR 重配；D3D11 零拷贝，非 D3D-aware MFT 自动 CPU NV12 上传 |
| 3 | 网络串流服务器 | `src/net/ControlServer.*`、`StreamSender.*`、`FeedbackReceiver.*`、`src/protocol/Protocol.*` | TCP 47821（冲突回退 47825-47830）+ 16B 头 + TLV；HELLO/ECDH/签名/SAS 码/PAIR/AUTH/AES-256-GCM；心跳/限流/封禁；UDP 47822 分片（1160B）+ 逐包 GCM + token bucket + 1s/16MB 重传缓存 + NACK；UDP 47824 反馈（20B 头 + 8B HMAC） |
| 4 | mDNS 服务广播 | `src/net/DiscoveryResponder.*` | UDP 47820 PROBE/ANNOUNCE/BYE（只含 server_id/alias/端口/指纹/consent）+ 自实现 mDNS `_lanscreen._tcp`（PTR/SRV/TXT/A，TTL 120s，announce/goodbye，多网卡 join）；“允许被发现”开关 |
| 5 | 设备管理与配对确认 UI | `src/core/DeviceRegistry.*`、`src/ui/ConsentDialog.*`、`ConsentUiGate.*`、`MainWindow.*`、`src/app/TrayController.*` | devices.json（UNKNOWN/TRUSTED/BLOCKED/autoAllow，身份公钥变化强制重配）；置顶确认框（TV 名称/IP/型号、PC 指纹、6 位码、60s 倒计时、允许一次/始终允许/拒绝、键鼠/剪贴板授权）；托盘“允许被发现”“正在接受输入”/一键暂停 |
| 6 | 多附属屏幕管理 | `src/core/LayoutModel.*`、`ScreenTargetManager.*`、`SourceSupervisor.*` | 应用级 ScreenTarget（镜像/区域；窗口与虚拟屏为接口预留）；自动布局（右侧 32 DIP、7680 换行）；每屏独立画质与 InputGrant；`layout.json` 持久化；旋转 0/90/180/270 鼠标逆变换；源失效 SUSPENDED/FALLBACK/LOST 与 LAYOUT_UPDATE |

配套：`src/app/AppShell.*`（单实例、日志轮转、minidump、托盘、显示拓扑事件）、
`src/security/Crypto.*`（CNG：AES-GCM/HKDF/HMAC/SHA-256/ECDH-P256/ECDSA-P256/DPAPI）、
`TrustStore`（DPAPI 加密 secrets.dat）。

## 2. 与架构的两处边界（以架构为准）

1. **多附属屏幕 ≠ OS 级扩展显示器**：`workflow.ts:194` 写“虚拟显示驱动或扩展屏注册”，
   但架构 §3/§9 明确 v1 是应用级 ScreenTarget，IddCx VDD 是 Phase 2 可选且不纳入默认构建。
   本实现遵循架构：`ScreenTargetManager` 提供 `IVirtualDisplayProvider` 扩展点，
   未注入时明确报告“未安装虚拟显示驱动”，不伪造系统扩展屏。
2. **输入注入不在本次 6 项范围内**：`IControlHost::onInputEvent` 只做授权/暂停计数，
   不做 `SendInput`（W16 完整实现），因此“允许键鼠控制”目前只影响授权状态与审计。

## 3. 构建

已验证的环境（本会话实测）：

- CMake 3.30（`D:\本机项目\dev-tools\cmake`）
- VS Build Tools 2022 / MSVC 14.44
- Qt 6.7.2 `msvc2019_64`（`CMAKE_PREFIX_PATH`）
- FFmpeg 开发包（可选，`LSC_FFMPEG_ROOT` 指向 include/ 与 lib/）

```bat
:: 在已加载 vcvars64 的终端中
cmake -S windows-client -B build -G Ninja -DCMAKE_BUILD_TYPE=Release ^
      -DCMAKE_CXX_COMPILER=cl -DCMAKE_C_COMPILER=cl ^
      -DCMAKE_PREFIX_PATH="<Qt>/6.7.2/msvc2019_64" ^
      -DLSC_FFMPEG_ROOT="<ffmpeg-sdk>"
cmake --build build --config Release
```

vcpkg manifest（`vcpkg.json`）只声明分发版允许的 FFmpeg 特性
（avcodec/swscale/avformat/nvcodec/amf/qsv/openh264，无 GPL）；内部 GPL 构建用
`vcpkg-gpl.json`（x264/x265，仅内部，不随包分发）。Qt 由官方安装包提供，
不通过 vcpkg 重编（与架构“CMAKE_PREFIX_PATH 指向 Qt”一致）。

运行：`windeployqt lanscreen.exe` 后双击，或 `lanscreen.exe --tray` 最小化到托盘。

## 4. 端口

| 端口 | 协议 | 说明 |
|------|------|------|
| 47820 | UDP | 发现（PROBE/ANNOUNCE/BYE），被占则启动报错 |
| 47821 | TCP | 控制，冲突回退 47825-47830 并在发现通告 |
| 47822 | UDP | 视频 |
| 47823 | UDP | 音频（Opus；WASAPI 环回→FFmpeg 原生 opus→AES-GCM，固定 `media_port+1`） |
| 47824 | UDP | 反馈（NACK/KEYFRAME_REQ），冲突在 AUTH_OK 通告备用端口 |
| 5353 | UDP | mDNS（`_lanscreen._tcp.local`） |

## 5. 自测

`lsc_selftest.exe`（控制台）：

```bat
lsc_selftest.exe                 :: 全部（当前会话无桌面时会跳过采集）
lsc_selftest.exe --skip-capture  :: 无头环境
lsc_selftest.exe --probe-mf      :: 枚举并输出各编码 MFT 的激活/媒体类型协商结果
```

覆盖：TLV/帧头/发现/反馈编解码与边界、HKDF RFC 5869 向量、AES-GCM 篡改、
ECDH 对称性、ECDSA 验签、会话/配对密钥布局、transcript 与 6 位码、布局自动排列与旋转映射、
BGRA→NV12 缩放与 Y 值验证、MF 编码器枚举/容量探测/45 帧编码 + SPS/PPS、
EncoderManager 自动选择、UDP 分片/逐包解密/重组、控制服务器完整握手
（HELLO→签名验证→PAIR→AUTH→加密 STREAM_CONFIG/ACK/START→PING/PONG）。

本机实测结果（2026-12-15，`--skip-capture`，含音频链路）：**290 通过，0 失败，0 环境跳过**。
采集用例因无桌面环境跳过（未能在真实桌面验证 `DuplicateOutput` 与光标合成）。
mDNS 用例改用空闲端口 53530 验证（本机 5353 已被系统进程占用，Windows 下共享端口的
单播报文只投递给其中一个 socket）。

## 6. 已知问题 / 待后续

- **媒体重传的 GCM nonce 复用**：协议 §9 要求重发保持同一 `packetSeq` 并置 `RETRANSMIT`，
  而 AAD 是 24B 头；置位会改变 AAD，只能同 nonce 重新加密。规范本身在这一点上存在张力，
  本实现按规范执行，建议后续把 `RETRANSMIT` 从 AAD 移出（或重传使用独立 seq）后再审计。
- **采集未实测**：Session 0 无显示器输出；需在交互桌面运行（`lsc_selftest.exe` 不带跳过参数）。
- **容量探测**会真实打开多个小会话（最多 8 个、200ms 预算）；在 NVENC 会话数受限的机器上
  首次串流可能有短暂竞争。
- mDNS 响应未做名称唯一性冲突探测（RFC 6762 probing），LAN 内出现同名实例时依赖 id 后缀区分；
  Windows 上 5353 常被系统/其它 mDNS 进程共享，单播（legacy）响应的投递取决于 socket 归属，
  组播公告不受影响。
- `RESUME_REQ/RESUME_OK`（30s 会话保持 + 5s 幂等缓存）已实现，但自测只覆盖完整握手，
  恢复流程未做端到端用例。
- 输入注入、剪贴板、OS 级 VDD 未实现（分别属于 W16/W17/Phase 2）。

## 7. 目录

```
windows-client/
├─ CMakeLists.txt / vcpkg.json / vcpkg-gpl.json / README.md
├─ src/app       AppShell、TrayController、main.cpp
├─ src/ui        ConsentDialog、ConsentUiGate、MainWindow
├─ src/core      DeviceRegistry、LayoutModel、SourceSupervisor、ScreenTargetManager、SessionOrchestrator
├─ src/capture   CaptureEngine、DxgiDisplaySource、FramePipeline
├─ src/encode    IEncoder、MfEncoder、FfmpegEncoder、EncoderManager、EncoderWorker、AnnexB
├─ src/net       ControlServer、StreamSender、FeedbackReceiver、DiscoveryResponder、ControlHost
├─ src/protocol  Protocol.h/.cpp（与 shared-protocol/spec 对齐的编解码原语）
├─ src/security  Crypto（CNG 封装）、TrustStore、ConsentGate
└─ tests         selftest_main.cpp
```
