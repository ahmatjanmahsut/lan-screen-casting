# LanScreen v0.9.1-preview

在 v0.9.0 基础上补齐**画面采集回退链**，用于另一台设备的真机验证。

## 本版新增

### 1. 采集回退链（核心）

之前只有 DXGI 一条采集路径，在远程桌面（RDP）会话下必然失败（`DuplicateOutput 失败 80070005`）。本版新增：

```
DXGI Desktop Duplication（首选，性能最好）
   ↓ E_ACCESSDENIED / 连续 3 帧超时
GDI BitBlt（兜底，RDP 下可用，CPU 占用略高）
   ↓ 每 10 秒探测一次
自动切回 DXGI（当会话恢复为本地控制台/RDP 重连）
```

- 新增 `GdiDisplaySource`，输出 BGRA 帧交给现有 `FramePipeline` 转 NV12，不重复实现转换
- 采集后端状态可观测：状态栏/托盘显示 `采集：DXGI` 或 `采集：GDI（RDP 会话）`
- 日志在切换时打印原因码，恢复探测每 10 秒最多一行

### 2. AMF 编码器参数修复

`FfmpegEncoder` 之前把 NVENC 的 `preset=p1` 传给 AMF 编码器，导致：
```
[h264_amf] Unable to parse "preset" option value "p1"
[AVHWFramesContext] Could not create the texture (80070005/80070057)
```
本版按编码器分支设置：AMF 用 `speed/balanced/quality`，QSV 用 `veryfast`，NVENC 用 `p1~p7`。

### 3. 自测扩充

`lsc_selftest.exe`：**140 通过 / 0 失败 / 3 环境跳过**（v0.9.0 为 128 通过）。
新增检查：采集后端枚举、GDI 非全黑采样（16×9 网格求 Y 和）。

## ⚠️ 本版的验证边界（请务必知悉）

| 项 | 状态 |
| --- | --- |
| Windows 构建 + 自测 | ✅ 140 通过 / 0 失败 |
| Android 构建 | ✅ BUILD SUCCESSFUL |
| **采集回退链真机验证** | ❌ **未验证** —— 构建机的 RDP 会话在测试时断开，无桌面表面，GDI/DXGI 均无法取帧（自测中这 3 项标记为"环境跳过"） |
| 首帧出画 | ❌ 未验证（同上） |
| Android stats 主线程修复 | ❌ **未包含在本版**（工作流在中途停止，该改动未落盘） |
| 音频 | ❌ 未实现（Phase 2） |
| 4K | ❌ 未开放（上限 1920×1080@60） |
| ABR 自适应码率 | ❌ 未实现 |
| 多屏并发 | ❌ 未验证 |

> 换句话说：本版把"RDP 下采不到画面"这条死路打开了，但**开门的人没能亲眼看到门后的东西**（会话断开）。
> 请测试者重点验证第 1 项：RDP 下是否出现 `采集：GDI` 且电视出画。

## 真机测试指引

详见仓库 `docs/TESTING-GUIDE.md`，包含：
- Windows / TV / 手机安装步骤（TCL 需走当贝）
- 6 项重点验证清单
- 日志采集命令与关键行含义
- 提 Issue 需附的证据（模板：`.github/ISSUE_TEMPLATE/device-test-report.md`）

## 安装

- **Windows**：`LanScreen-Setup-1.1.0.exe`（18.1 MB，含 Qt/FFmpeg 运行库）
- **Android**：`LanScreen-TV-1.0.0-debug.apk`（15.0 MB，debug 签名，仅用于测试）

## 已知限制

1. TCL 电视不能用 `adb install`（OEM 校验），必须走当贝市场
2. 会话断开/锁屏/无头时，任何采集方案都拿不到画面
3. GDI 兜底为 CPU 拷贝，1080p60 下帧率可能低于 DXGI
4. 音频、4K、ABR、多屏并发均未完成/未验证

## 变更记录

| 提交 | 内容 |
| --- | --- |
| `b67022b` | 采集回退链 + AMF 修复（自测 140/0/3） |
| `279f9f4` | v0.9.0 发布说明 |
| `a1281a9` | UI 多分辨率与深浅色证据（30 张截图） |
| `c4054c0` | 配对打通（AndroidKeyStore IV 修复） |
