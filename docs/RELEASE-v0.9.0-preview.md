# LanScreen v0.9.0-preview

局域网多屏投屏：Windows 服务端 + Android TV / 手机 / 平板客户端。
本版本为**预览版**，配对链路已打通，画面采集仍在修复中。

## 本版已打通

- Windows 端构建、自测 **128 项通过 / 0 失败 / 3 环境跳过**
- Android 端编译通过，Apple 风格 UI（深浅双色 + 手机/平板/TV 三形态自适应）
- 局域网发现（mDNS `_lanscreen._tcp`）正常
- **配对握手打通**：`HELLO 接受 → 会话认证成功 → 流配置 1920x1080@60 16Mbps H.264 → 开始串流`
- 电视端可完成：扫描 → 发现 PC → 进入配对页（显示真实 6 位配对码）→ 认证

## 已知限制（重要）

1. **画面暂不出图**：Windows 服务端在当前 RDP 远程会话下，DXGI Desktop Duplication 返回
   `E_ACCESSDENIED (80070005)`，采集不到桌面帧。物理机本地会话下不受影响。
   修复方向：DXGI → Windows Graphics Capture → GDI BitBlt 回退链（GDI 已实测在 RDP 下可采集真实画面）。
2. **音频未实现**：只收包不解码（无 AudioTrack），TV 设置页标记 Phase 2。
3. **4K 未开放**：编码容量探测上限为 1920×1080@60。
4. **ABR 自适应码率未实现**：目前为固定码率。
5. TCL 电视（75QI0G）**不能用 adb install**，必须走当贝市场，步骤见 `docs/tv-install-guide.md`。

## 安装方法

### Windows

运行 `LanScreen-Setup-1.1.0.exe`，按向导安装。安装后从托盘启动。
- 系统要求：Windows 10/11 x64，支持 DXGI 的显卡（NVIDIA/AMD/Intel 硬件编码优先，可回退软件编码）

### Android TV / 手机

APK：`LanScreen-TV-1.0.0-debug.apk`
- 手机/平板：直接 `adb install` 或点击安装
- **TCL 电视**：推到 `/sdcard/Download` 后用当贝市场「安装包管理」安装（详见仓库 `docs/tv-install-guide.md`）
- 系统要求：Android 9+（minSdk 28），推荐支持 H.264/H.265 硬件解码

## 使用流程

1. Windows 端启动 LanScreen，托盘图标出现
2. Android 端打开应用，点击「扫描设备」
3. 列表出现 `PC-xxxxxx`，点击进入配对
4. 两端比对 6 位配对码，Windows 端弹窗点「允许」
5. 首次配对后写入信任，后续自动认证

## 验收状态

| 项 | 状态 |
| --- | --- |
| Windows 自测 | ✅ 128 通过 / 0 失败 |
| 端到端配对 | ✅ 通过（真机 TCL 75QI0G） |
| 首帧上屏 | ❌ 受阻于 RDP 采集限制 |
| UI 三形态适配 | ✅ 30 张截图验证（见仓库 test-screenshots/ui/） |
| 多屏并发 | ⏳ 未验证 |
| 音频 | ⏳ 未实现 |

## 源码与文档

- 源码：本仓库 `main` 分支
- 交接文档：`HANDOFF.md`
- 设计方案：`docs/design-specification.md`
- UI 规范：`docs/ui-design-spec.md`
- TCL 安装指南：`docs/tv-install-guide.md`

> 构建说明：Windows 端需 Qt 6.7.2 (msvc2019_64) + vcpkg + MSVC 2022 Build Tools；
> Android 端需 JDK 21（JDK 25 与 Gradle 8.10.2 不兼容）。
