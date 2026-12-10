# LanScreen · 局域网投屏

把 Android TV / 手机 / 平板变成 Windows 电脑的**附属屏**。同一局域网内免配置发现、扫码级配对，
视频走 UDP 直连，不经过任何中转服务器。

> 定位：局域网内的一台 PC → N 台 Android TV 的投屏系统，功能对标 UU 远程桌面一类的局域网副屏工具。

| 端 | 版本 | 产物 |
|---|---|---|
| Windows 服务端 | `1.2.0` | [`LanScreen-Setup-1.2.0.exe`](https://github.com/ahmatjanmahsut/lan-screen-casting/releases/latest) |
| Android TV 客户端 | `1.1.0`（versionCode 17） | [`app-release.apk`](https://github.com/ahmatjanmahsut/lan-screen-casting/releases/latest) |

两端都内置「检查更新」，直接读本仓库的 GitHub Release，更新包可覆盖安装。

---

## 功能

**采集与编码**

- DXGI Desktop Duplication 多显示器采集，每显示器独立线程 + 独立 D3D11 设备
- `ID3D11VideoProcessor` 完成 BGRA→NV12、区域裁剪、缩放，光标用 shader 叠加
- H.264 / H.265 双后端：FFmpeg（`h264_nvenc` / `amf` / `qsv`）优先，Media Foundation 硬件 MFT 兜底，零第三方依赖也能跑
- 静止检测（脏矩形 + `AccumulatedFrames`）、`ACCESS_LOST` / `DEVICE_REMOVED` 自动重建

**多屏**

- 一台 PC 同时驱动多台 TV，每台一个 `ScreenTarget`，独立画质、独立布局位置、独立旋转、独立输入授权
- 同源同参的屏自动合并成一个 `StreamGroup`：4 台 TV 看同一块屏，GPU 只开 1 路编码
- 自动布局（右侧间隔 32 DIP，超 7680 换行），`layout.json` 持久化
- 旋转 0/90/180/270 的鼠标坐标逆变换，投屏后键鼠定位不会偏

**连接与安全**

- 局域网自动发现（mDNS `_lanscreen._tcp` + 自定义 UDP 广播），无需手动填 IP
- 首次配对：ECDH P-256 + 6 位 SAS 码双向核对，确认后长期信任；设备身份公钥变化强制重新配对
- 全链路 AES-256-GCM 加密，控制面与视频面分别封装
- 配对确认框置顶显示 TV 名称 / IP / 型号 / PC 指纹 / 6 位码 / 60 秒倒计时，可单次允许或始终允许

**传输**

- TCP 控制 + UDP 视频 + UDP 反馈三通道
- 分片发送 + 逐包 GCM + NACK 重传缓存，丢包自动降码率（AIMD）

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

### 3. 连接

1. TV 端打开 LanScreen，点「扫描设备」
2. 选中电脑，两端显示同一个 6 位配对码 → 确认
3. Windows 端弹出确认框，点「始终允许」后 TV 开始出画面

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
│      └── 虚拟显示驱动扩展点    └── 每屏独立配置       ▼                │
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

关键设计决策见 [`docs/design-specification.md`](docs/design-specification.md)。

### 关于「扩展屏」

v1 的「多屏」是**应用级** `ScreenTarget`（镜像某块显示器 / 投送屏幕区域），不改变 Windows 桌面几何
——窗口无法被拖到 TV 那块"屏"上。

要做到真正的系统级扩展显示器，需要 IddCx 间接显示驱动并签名。代码里保留了 `IVirtualDisplayProvider`
扩展点（`windows-client/src/core/WindowsVirtualDisplayProvider.*`），可对接
[Virtual-Display-Driver](https://github.com/itsmikethetech/Virtual-Display-Driver)。

---

## 仓库结构

```
lan-screen-casting/
├─ windows-client/          Windows 服务端（Qt 6 + C++ + CMake + vcpkg）
│   ├─ src/capture/         DXGI 采集、帧处理
│   ├─ src/encode/          MediaFoundation / FFmpeg 编码器
│   ├─ src/net/             控制服务器、视频发送、反馈接收、设备发现
│   ├─ src/core/            会话编排、布局模型、屏幕目标管理、设备注册
│   ├─ src/ui/              主窗口、配对确认框
│   ├─ src/security/        ECDH / AES-GCM / HKDF / DPAPI
│   ├─ src/update/          在线更新检查
│   ├─ tests/               lsc_selftest 自测程序
│   └─ installer/           NSIS 安装包脚本
├─ android-tv-client/       Android TV 客户端（Kotlin + Gradle）
│   └─ app/src/main/java/com/lanscreen/tv/
│       ├─ control/         控制连接、配对握手、加密
│       ├─ discovery/       mDNS + 网段扫描
│       ├─ media/           解码、渲染、分片重组、NACK
│       └─ ui/              设备页、画面页、设置页
├─ shared-protocol/         双端共用的协议实现与测试向量
│   ├─ spec/                协议规范（唯一事实来源）
│   ├─ vectors/             十六进制字节锁定的跨端一致性向量
│   ├─ cpp/                 C++ 实现（CNG）
│   └─ kotlin/              Kotlin 实现（JCA）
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

:: 自测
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
| 47823 | UDP | 音频（预留） |
| 47824 | UDP | 反馈通道（NACK / 关键帧请求） |
| 5353 | UDP | mDNS |

---

## 现状与已知限制

**可用**：投屏闭环、配对握手、多屏布局、丢包自适应、在线更新、双端 CI。

**未实现 / 受限**：

| 项 | 状态 |
|---|---|
| 音频传输 | 未实现，TV 设置页标 Phase 2 |
| 4K 投屏 | 编码默认 1080p，分辨率上限 2560×1440 |
| 前向纠错（FEC） | 仅有 NACK + 分片优化，未实现 Reed-Solomon |
| 系统级扩展桌面 | 需装 IddCx 虚拟显示驱动，仅保留接口 |
| 输入注入（键鼠控制） | 授权链路已通，`SendInput` 未实现 |
| 剪贴板同步 | 未实现 |

**已知问题**：

- **电视端帧率受限**：WiFi 丢包严重时帧率掉到 ~8fps，与编码无关，属网络层
- **多块独立虚拟屏**：虚拟显示驱动当前只能提供 1 块屏，多台 TV 切「扩展」会拿到同一块
- **媒体重传的 GCM nonce 复用**：协议规范要求重传保持同一 `packetSeq` 并置 `RETRANSMIT`，
  而 AAD 包含该字段，只能同 nonce 重新加密。建议后续把 `RETRANSMIT` 移出 AAD
- **mDNS 名称冲突探测**：未实现 RFC 6762 probing，同名实例靠 id 后缀区分

---

## 发布

推送 tag 触发 CI 构建并挂到 GitHub Release：

```bash
git tag windows-v1.3.0 && git push origin windows-v1.3.0   # Windows 安装包
git tag android-v1.2.0 && git push origin android-v1.2.0   # TV APK
```

更新版本号的位置：`windows-client/CMakeLists.txt` 的 `project(... VERSION)`、
`android-tv-client/app/build.gradle.kts` 的 `versionCode` / `versionName`、
`.github/workflows/windows-ci.yml` 的 `APP_VERSION`。

---

## 文档

| 文档 | 内容 |
|---|---|
| [docs/design-specification.md](docs/design-specification.md) | 架构与设计规范 |
| [docs/TESTING-GUIDE.md](docs/TESTING-GUIDE.md) | 测试指南 |
| [docs/tv-install-guide.md](docs/tv-install-guide.md) | Android TV 安装指南 |
| [shared-protocol/spec/protocol.md](shared-protocol/spec/protocol.md) | 协议规范 |
| [windows-client/README.md](windows-client/README.md) | Windows 端模块细节 |
| [shared-protocol/README.md](shared-protocol/README.md) | 协议库构建与测试 |

---

## 许可

本项目暂未附带开源许可证文件，默认保留所有权利。如需在其它项目中使用，请先联系作者。
