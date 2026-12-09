# LanScreen 局域网投屏 · 交接文档

> 最后更新：2026-12-09（传输鲁棒性：gap NACK + 真实丢包统计 + 按丢包降码率）
> 目标：局域网内 Android TV / 手机 / 平板成为 Windows 笔记本的附属屏，功能对标并超越网易 UU 远程桌面。

---

## 1. 当前状态

**投屏闭环已打通**（TCL 75QI0G 真机出桌面），视频链路按 crossdesk/minirtc 思路优化完毕；
v0.9.5 起传输层补上了「包级 gap NACK + 真实丢包统计 + 按丢包降码率」，是否解决电视端 ~8fps 需真机复测。

| 能力 | 状态 | 说明 |
| --- | --- | --- |
| Windows 构建 | OK | CMake + MSVC Release，`lsc_selftest.exe` 179 项 / 0 失败（RDP 下采集用例跳过） |
| Windows 服务端 | OK | `0.0.0.0:47821` + mDNS + UDP 47820/47822/47823/47824 |
| Android APK | OK | v1.0.9 / versionCode 10（JDK 21） |
| 电视端安装 | OK | TCL 只能用当贝市场，见 `docs/tv-install-guide.md` |
| 配对握手 | OK | TOFU + SAS + ECDH(P-256) + AES-256-GCM；已信任设备自动认证 |
| 视频首帧 | OK | `配置帧 payloadType=1 -> codec=H264`；`解码器就绪 OMX.MS.AVC.Decoder`；截图亮度 68% |
| 编码性能 | OK | 1080p30：31fps / CPU 0.91 核 / 后端 MF/HW；720p30：37.5fps / 0.34 核 |
| 关键帧策略 | OK | 时间驱动 1s + 最小帧间隔 15 帧；请求驱动最小间隔 5 帧；实测占比 6.6% |
| 传输 | OK | 令牌桶步进发送 + NACK 重传缓存 + IDR 插队 + **包级 gap NACK（5ms 首轮 / 20-80ms 退避）** |
| 丢包自适应 | OK（待真机验证） | TV 按 `packetSeq` 跨度上报真实丢包（含整帧全丢）；服务端按间隔差值 AIMD 调码率（≥15%→×0.6，下限 800kbps） |
| 分片大小 | OK | 1400B 载荷 / 1440B 数据报（旧版 1160B，新旧可互通，帧内包数少 ~17%） |
| 电视端帧率 | 受限 | ~8fps（WiFi 丢包 ~50%，与编码无关）；v0.9.5 改动需复测 |
| 音频 | TODO | 无 AudioTrack，TV 设置页标 Phase 2 |
| 4K / FEC | TODO | 容量探测默认 1080p；仅 NACK + 分片优化，未实现 Reed-Solomon |
| 原生扩展桌面 | TODO | `IVirtualDisplayProvider` 默认不可用，当前镜像/裁剪 |


---

## 2. 目录结构

```
lan-screen-casting/
├─ windows-client/          # Qt 6 + C++ + CMake + vcpkg
│   ├─ src/capture/         # DXGI Desktop Duplication 采集
│   ├─ src/encode/          # MediaFoundation + FFmpeg(AMF/QSV/NVENC) 编码
│   ├─ src/net/             # ControlServer(TCP 47821) / StreamSender(UDP) / FeedbackReceiver
│   ├─ src/core/            # 会话编排、布局模型、屏幕目标管理
│   ├─ src/ui/              # MainWindow / ConsentDialog / Theme（Apple 风格）
│   ├─ src/security/        # ECDH P-256、AES-256-GCM、HKDF、TOFU 信任库
│   ├─ tests/               # lsc_selftest 自测程序
│   └─ installer/           # NSIS 打包脚本
├─ android-tv-client/       # Kotlin + Gradle Wrapper
│   └─ app/src/main/java/com/lanscreen/tv/
│       ├─ control/         # ControlClient / ControlConnection / ControlCrypto
│       ├─ discovery/       # NSD(mDNS) + 网段扫描
│       ├─ media/           # StreamReceiver / JitterBuffer / FrameAssembler / VideoDecoder(MediaCodec)
│       ├─ input/           # InputDispatcher（遥控器/手柄回传，已接线）
│       ├─ pairing/         # PairingActivity
│       ├─ security/        # KeystoreAeadStore / ServerPinStore
│       └─ ui/ settings/    # Apple 风格 UI + 设置页
├─ shared-protocol/         # 协议定义（C++ 头 + Kotlin data class）
├─ docs/
│   ├─ design-specification.md   # 完整设计方案（架构/流程/验收标准）
│   ├─ ui-design-spec.md         # Apple 风格 UI 规范（配色/组件/三形态断点）
│   └─ tv-install-guide.md       # TCL 电视安装流程（当贝通道）
├─ test-screenshots/        # 真机测试证据（含真机日志 tv 端/手机端）
├─ workflow.ts              # 主开发工作流脚本（ZCode dynamic workflow）
└─ ui-workflow.ts           # UI 改版 + 配对修复工作流脚本
```

---

## 3. 环境重建（另一台电脑）

### 3.1 工具链（本机装在 `D:\本机项目\dev-tools`，**不在仓库里**）

> **2026-12-08 换机重建记录（当前机器）**：工具链统一装在 **`D:\toolchain`**（纯 ASCII 路径，避免中文路径踩 AGP/CMake 的编码坑）：
> `D:\toolchain\jdk21`（Temurin 21.0.13.1）、`D:\toolchain\android-sdk`（cmdline-tools 12.0 + platform-tools 37.0.3 +
> build-tools 34.0.0/35.0.0 + platforms android-34/35）、`D:\toolchain\qt\6.7.2\msvc2019_64`（aqtinstall 装的 6.7.2 +
> qtmultimedia/qtwebsockets/qtimageformats/qt5compat）、`D:\toolchain\vcpkg`（vcpkg.exe 2026-11-30）、
> `D:\toolchain\nsis`（NSIS 3.10）。CMake 3.31.10 / Ninja 1.13.2 走 pip 的 wheel 安装（PATH: WorkBuddy Python 的 Scripts 目录）。
> `JAVA_HOME`、`ANDROID_HOME` 已写入用户环境变量。
> **VS Build Tools 尚未安装**（安装需要管理员提权，非提权会话会被安全策略拦掉，exit 1602）：
> ```powershell
> D:\买提\_toolchain\vs_BuildTools.exe --quiet --wait --norestart --nocache `
>   --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended
> ```
> 网络前提：本机直连 github.com 被 DNS 污染 + SNI 阻断，需经 SOCKS5 代理（`socks5h://`）；
> `services.gradle.org` / `dl.google.com` / `plugins.gradle.org` 可直连，Gradle 发行包需先经代理下载再放进
> `~/.gradle/wrapper/dists/gradle-8.10.2-bin/<hash>/`。

| 工具 | 版本 | 来源 |
| --- | --- | --- |
| Android SDK | cmdline-tools 12.0 + platform-tools 37.0.3 + build-tools 35.0.0 + platforms;android-35 | Google commandlinetools zip |
| Android TV 镜像 | `system-images;android-34;android-tv;x86`、`android-36;android-tv;x86_64`（**没有 API 35 TV 镜像**） | sdkmanager |
| JDK | 21.0.13（Temurin）| 必需，Gradle 8.10.2 不支持 JDK 25 |
| VS Build Tools | MSVC 14.44.35207 + Win11 SDK | vs_BuildTools.exe 静默安装 |
| CMake | 3.30 | 便携 zip |
| NSIS | 3.10 | 静默安装 |
| vcpkg | 最新 | git clone + bootstrap |
| Qt | 6.7.2 **msvc2019_64**（6.7.2 无 msvc2022_64） | aqtinstall |

重建命令要点（PowerShell）：
```powershell
# Android SDK
curl -o cmdline-tools.zip https://dl.google.com/android/repository/commandlinetools-win-11076708_latest.zip
# VS Build Tools（静默）
vs_BuildTools.exe --quiet --wait --norestart --add Microsoft.VisualStudio.Component.VC.Tools.x86.x64 --add Microsoft.VisualStudio.Component.Windows11SDK.22621
# Qt
pip install aqtinstall; aqt install-qt windows desktop 6.7.2 win64_msvc2019_64 -O D:\dev-tools\Qt
```

### 3.2 构建命令

```bat
:: Windows（Release）——必须先在 VS 环境中，否则找不到 d3d11.h
call D:\本机项目\dev-tools\vs-build-tools\VC\Auxiliary\Build\vcvars64.bat
taskkill /IM lanscreen.exe /F
set PATH=D:\build-staging;D:\本机项目\dev-tools\cmake\bin;%PATH%
cmake --build D:\build-staging\win-build --config Release
D:\build-staging\win-build\lsc_selftest.exe        :: 必须 0 失败

:: Android（必须 JDK 21）
set "JAVA_HOME=C:\Program Files\Eclipse Adoptium\jdk-21.0.13.9-hotspot"
cd lan-screen-casting\android-tv-client
gradlew.bat assembleDebug

:: 跑单元测试：项目路径含非 ASCII（D:\本机项目）时必须指定 ASCII 构建目录，
:: 否则 test worker 的 argfile 被系统代码页破坏，全部测试报 ClassNotFoundException
gradlew.bat -Plsc.buildDir=D:\lsc-build-android :app:testDebugUnitTest :app:assembleDebug
:: APK 输出到 D:\lsc-build-android\outputs\apk\debug\app-debug.apk
```

首次配置 CMake 需要指定 Qt 与 vcpkg 路径（见 `windows-client/CMakeLists.txt` 的 `CMAKE_PREFIX_PATH` / `CMAKE_TOOLCHAIN_FILE`）。

### 3.3 测试设备

| 设备 | 标识 | 备注 |
| --- | --- | --- |
| TCL 75QI0G 电视 | `192.168.100.178:5555` | Android 11（tcl_mt5879_cn），`adb install` 被 OEM 拒，必须走当贝 |
| OPPO 手机 | USB `KJCA5H456LN7F6NR` 或 `192.168.100.242:5556` | Android 15/16，ColorOS |
| 本机 | `192.168.100.104` | Windows 11 25H2 |

ADB 路径：`C:\Users\ahmatjan\android-platform-tools\adb.exe`（工作区内的 adb 被策略阻止）

---

## 4. 协议与端口速查

| 用途 | 传输 | 端口 |
| --- | --- | --- |
| 控制通道 | TCP | 47821（**必须绑 0.0.0.0**） |
| 发现 | UDP + mDNS | 47820 / `_lanscreen._tcp` |
| 视频 | UDP | 47822（TV 在 HELLO 中通告实际端口） |
| 音频 | UDP | 47823 |
| 反馈（NACK/关键帧请求） | UDP | 47824 |

- 加密：ECDH **P-256**（文档写 X25519，以实现为准）、AES-256-GCM、HKDF-SHA256
- 媒体头：24B（sessionTag/frameId/payloadType/flags，flags 含 KEYFRAME/CONFIG/MARKER/RETRANSMIT/ENCRYPTED）
- 配对策略：SAS（6 位码人工比对）为主，TOFU 固定 PC 指纹

---

## 5. 已修复的关键问题（避免重复踩坑）

| 问题 | 根因 | 修复 |
| --- | --- | --- |
| Activity 启动崩溃 | `FormResolver` 在 `MainActivity` 构造期调 `getResources()`，Context 为 null | 依赖 Context 的字段初始化移到 `onCreate` 之后 |
| TV 装不上 APK | TCL `OverseasAppConfig` 在 system_server 校验，拒绝所有 adb 安装 | 走当贝市场（`docs/tv-install-guide.md`） |
| Gradle 构建报 `25.0.5` | JDK 25 与 Gradle 8.10.2 不兼容 | 固定 `JAVA_HOME` 为 JDK 21 |
| Windows 只监听 127.0.0.1 | 残留实例/绑定地址错误 | 启动前 `taskkill /IM lanscreen.exe /F`，确认 `0.0.0.0:47821` |
| AMF 编码器初始化失败 | `FfmpegEncoder.cpp:172` 把 NVENC 的 `preset=p1` 用在 AMF | 已修：按后端分别取值（QSV `veryfast` / NVENC `p1` / AMF `speed`），并对 `av_opt_set` 失败打日志 |
| **Android 端 HELLO 发不出去（配对卡点根因）** | Android 上 `KeyFactory.getInstance("EC")` 命中 **AndroidKeyStore** 的 SPI（它在很多机型上排在 Provider 列表第一位），而该 SPI 对任何 KeySpec 都抛 `InvalidKeySpecException`；`Crypto.generateIdentityKeyPair()` 的三级回退（默认 KPG / 其它 Provider / 纯标量）全部撞同一堵墙 | 已修：新增 `proto/Jce.kt` 解析层（显式排除 AndroidKeyStore + 真实往返探测 + 缓存），`Crypto`/`EcKeys`/`Ecdh` 全部改走 `Jce`；新增 `JceTest` + `JceSourceGuardTest` 门禁 |

---

## 6. 当前卡点（下一步就从这里开始）

**现象**：电视进入配对页后 Windows 无确认弹窗，配对码为占位符。

### 6.1 根因（2026-12-08 已定位并修代码，待真机复测）

**Android 端 `KeyFactory.getInstance("EC")` 命中了 AndroidKeyStore 的 SPI。**

- AOSP 的 `AndroidKeyStoreKeyFactorySpi` 对**任何** KeySpec 都直接抛
  `InvalidKeySpecException("To generate a key pair in Android Keystore, use KeyPairGenerator initialized with ...")`；
- 而 AndroidKeyStore 在很多机型（尤其部分国产 ROM，如本项目的 TCL 电视）的 Provider 列表里排在**第一位**，
  所以不带 provider 的 `KeyFactory.getInstance("EC")` 拿到的是它；
- 后果：`Crypto.generateIdentityKeyPair()` 的三级回退**全部失败**
  1. 默认 `KeyPairGenerator("EC")` → AndroidKeyStore 生成**不可导出**的 keystore 密钥 → 公钥推导失败；
  2. 其它 Provider 生成软件密钥 → `EcKeys.publicFromPrivate()` 里的 `KeyFactory("EC")` 仍然失败；
  3. 纯标量兜底 → `KeyFactory("EC").generatePrivate()` 同样失败；
- 于是 `ServerPinStore.identityKeyPair()` 抛异常 → **HELLO 永远发不出去**，
  且异常发生在任何写盘之前 → `files/secure/` 下**既没有 `store.bin` 也没有 `software.key`**，
  与真机观测完全吻合。

**修复**（已提交于工作区）：
- 新增 `android-tv-client/app/src/main/java/com/lanscreen/tv/proto/Jce.kt`：
  显式排除 AndroidKeyStore → 用真实往返（`generatePublic` / ECDH）**探测**候选 Provider → 缓存结果；
- `Crypto.generateIdentityKeyPair()` / `decodePublicKey` / `decodePrivateKeyPkcs8` /
  `decodePrivateKeyScalar` / `decodePublicKeyX509` / `EcKeys.publicFromPrivate` / `Ecdh.sharedSecret`
  全部改走 `Jce`；
- `ServerPinStore` 日志新增 `jce=<解析结果>`，真机 logcat 可直接看到选中的 Provider；
- 单测：`JceTest`（7 项）+ `JceSourceGuardTest`（2 项，源码级门禁：禁止再写回不带 provider 的 JCE 查找）。

### 6.2 原证据链的时效性修正

原证据「电视 logcat 中没有任何 `ControlClient` 标签的日志」**不能证明 `start()` 未执行**：
电视上通过当贝市场安装的 APK 早于埋点提交 `b755c48`（"配对诊断埋点：分段日志 + 异常堆栈打印"），
旧包本来就没有这些日志。**必须用新包复测**才能拿到真实堆栈。

### 6.3 下一步

1. 用本次构建产物（`app-debug.apk`）在电视上复测：`adb install` 仍被 OEM 拒，需走当贝市场，
   安装后抓 `logcat -s ServerPinStore ControlClient PairingActivity Jce`；
2. 期望看到 `identityKeyPair: [2/3] 生成新对成功 path=software(EC) jce=KeyFactory=<软件Provider>`；
3. 若仍失败，新包的堆栈会直接给出下一步（不再是无声失败）。

**排查入口**：
- `android-tv-client/.../control/ControlClient.kt:121` `pinStore.identityKeyPair()`
- `android-tv-client/.../security/ServerPinStore.kt:33`
- `android-tv-client/.../security/KeystoreAeadStore.kt:38`（降级分支）
- `android-tv-client/.../proto/Jce.kt`（**新增：Provider 解析层**）
- `android-tv-client/.../pairing/PairingActivity.kt`（catch 处已补堆栈日志）

---

## 7. 工作流脚本说明

仓库根目录有两个 ZCode dynamic workflow 脚本（在 ZCode 客户端里可直接运行）：

| 脚本 | 作用 |
| --- | --- |
| `workflow.ts` | 主开发流水线：工具链安装 → 架构设计 → 双端并行开发 → 交叉复核 → 构建门禁 → 测试 |
| `ui-workflow.ts` | UI 改版 + 配对修复：崩溃修复 → 两端重建 → 配对诊断 → 修复复测到首帧 → UI 复核 |

模型分工：主控 kimi-k3-1；开发 deepseek-v4.1-flash / glm-5.3-flash；交叉复核互换模型。

> 注意：脚本里写死了本机的绝对路径（`D:\build-staging`、`D:\本机项目\dev-tools`、ADB 路径、设备 IP）。换机器需先改这些常量。

---

## 8. 验收标准（来自 `docs/design-specification.md`）

| 项 | 目标 |
| --- | --- |
| 端到端延迟 | 有线同网段 p50 < 30ms、P95 < 45ms |
| 帧率 | 1080p60 稳定 ≥ 58fps（4K 待解除上限） |
| 首帧上屏 | < 800ms |
| 多屏 | ≥ 4 台 TV 协同无串扰 |
| 稳定性 | 8 小时拷机无泄漏、无通道僵死 |
| 安全 | 抓包不可还原、撤销即时生效、仿冒被拒 |

---

## 9. 变更记录

| 时间 | 变更 |
| --- | --- |
| 2026-12-07 | 主开发工作流完成：双端源码 + 设计文档 + 构建产物（Windows 自测 105 项通过） |
| 2026-12-08 上午 | 真机测试失败定位到 Android KeyStore；TV 因 OEM 校验无法 adb 安装 |
| 2026-12-08 下午 | 打通当贝安装通道；UI 改版为 Apple 风格（深浅双色 + 三形态） |
| 2026-12-08 晚 | 修复 Activity 构造期 Context NPE；配对仍失败，定位到 HELLO 未发出 → 加日志诊断中 |
| 2026-12-08 17:xx | 换机重建环境（JDK21/Android SDK/Qt6.7.2/vcpkg/NSIS/CMake/Ninja 全部就绪，MSVC 待提权安装）；**定位配对卡点真根因：AndroidKeyStore 的 KeyFactory SPI 拦截普通 EC spec**，新增 `proto/Jce.kt` Provider 解析层并改造 `Crypto`/`EcKeys`/`Ecdh`，新增 9 项单测（含源码级门禁）；Windows 侧修 AMF `preset` 取值 |
| 2026-12-08 18:20 | 合并远端 c4054c0（proof 长度小端、CNG 坐标大端、ECDSA 按消息语义、LSC_TEST_AUTO_ALLOW 测试钩子、MainActivity debug_host 直达入口）；**小米电视 192.168.1.15（MiTV-MFTP0 / Android 9）真机验证通过**：debug 包经 `--es debug_host` 直达配对页 → `identityKeyPair [2/3] 生成新对成功 path=software(EC) jce=KeyFactory=AndroidOpenSSL` → `HELLO 已发送`，fake_pc_server.py 完整解析出 PROTO_MIN/MAX=1、DEVICE_ID、EPH_PUB(65B, 0x04 前缀)、NONCE(16B)、MEDIA_PORT=47822、IDENTITY_PUB(65B)、CAPS=0xD23。"HELLO 未发出"阻塞确认解除 |
