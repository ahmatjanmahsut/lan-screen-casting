# 真机测试指南（给另一台设备的测试者）

目标：验证 Windows → 电视/手机 的投屏链路，并在出问题时提供足够定位的证据。

---

## 1. 安装

### Windows

1. 运行 `LanScreen-Setup-1.1.0.exe`
2. 安装完成后从开始菜单/托盘启动
3. **确认托盘图标出现**（窗口可关闭，程序留在托盘）

> 若窗口一闪而过或托盘无图标，先看 `%APPDATA%\LanScreen\logs\lanscreen.log` 是否有启动记录。

### Android TV（TCL 等国产电视）

`adb install` 会被 OEM 校验拒绝（`INSTALL_FAILED_VERIFICATION_FAILURE`），必须走当贝：

```bat
adb push LanScreen-TV-1.0.0-debug.apk /sdcard/Download/LanScreen.apk
adb shell am force-stop com.dangbeimarket
adb shell am start -n com.dangbeimarket/.ui.apkmanager.ApkManagerActivity
```

然后在电视上：安装包管理 → 选中 `LanScreen 副屏` → 安装应用 → 仅此一次 → 立即体验。

### 手机 / 平板

直接 `adb install -r LanScreen-TV-1.0.0-debug.apk`，或点击 APK 安装。

---

## 2. 连接流程

1. Windows 端确认已启动（托盘有图标）
2. Android 端打开应用 → 点「扫描设备」
3. 列表出现 `PC-xxxxxx`（副标题显示 IP）→ 点击
4. **两端比对 6 位配对码** → Windows 弹窗点「允许」
5. 首次配对后会写入信任，之后自动认证

---

## 3. 本版重点验证项

| # | 验证点 | 通过标准 |
|---|---|---|
| 1 | **首帧出画** | 电视显示 Windows 桌面，不是黑屏/纯色/应用界面 |
| 2 | 采集后端回退 | 若在 RDP 下运行，服务端状态栏/日志应显示 `GDI`；本地会话显示 `DXGI` |
| 3 | 解锁自愈 | 锁屏再解锁后，画面能自动恢复（不需要重启服务端） |
| 4 | 配对页取消 | 配对页点「取消」能退出且不崩溃，可再次进入 |
| 5 | 多屏并发 | 两台设备（如电视 + 手机）同时投屏，互不干扰 |
| 6 | 音频 | 若本版含音频（见 Release Notes），电视应有声音 |

---

## 4. 采集证据（提 issue 必带）

### Windows 日志

```
%APPDATA%\LanScreen\logs\lanscreen.log
```

关键行示例（正常）：
```
接受控制连接 "192.168.1.x" sessionId= 1
HELLO 接受，设备 "xxx" 已配对: true 指纹: "..."
会话认证成功 sessionId= 1 tag= 1
流配置: session 1 1920 x 1080 @ 60 16000 kbps "H.264"
会话开始串流 session 1 target "..." group "..."
```

失败时的关键行：
```
DuplicateOutput 失败 80070005          ← DXGI 不可用（预期会回退到 GDI）
采集后端: GDI（RDP 会话）               ← 回退成功
无可用桌面表面                          ← 会话断开/无头，任何采集都失败
```

### 电视端日志

```bash
adb -s <TV_IP>:5555 logcat -d > tv.log
```

关注标签：`ControlClient`、`SessionController`、`MediaCodec`、`StreamReceiver`、`AndroidRuntime`。

### 桌面端采集诊断（可选）

在 Windows 上跑一次，确认桌面本身可采集：

```powershell
Add-Type -AssemblyName System.Windows.Forms,System.Drawing
$r=[Windows.Forms.Screen]::PrimaryScreen.Bounds
$b=New-Object Drawing.Bitmap $r.Width,$r.Height
$g=[Drawing.Graphics]::FromImage($b); $g.CopyFromScreen(0,0,0,0,$b.Size)
$b.Save("$env:TEMP\desktop-test.png"); "saved $($r.Width)x$($r.Height)"
```

若这一步就抛"句柄无效"，说明当前会话没有可采集桌面（RDP 断开/锁屏/无头），与本软件无关。

---

## 5. 提 Issue

仓库：https://github.com/ahmatjanmahsut/lan-screen-casting/issues

请用「真机测试问题」模板，务必填写：
- 环境（Windows 版本 / 是否 RDP / 显卡 / TV 型号 / Android 版本）
- 问题发生在哪一步 + 是否必现
- Windows 日志最后 50 行
- TV logcat 相关片段
- 截图或录屏

---

## 6. 已知限制（不是 bug）

| 限制 | 说明 |
|---|---|
| RDP 会话下 DXGI 不可用 | 会自动回退 GDI；GDI 画质/CPU 占用略差，属预期 |
| 会话断开/锁屏 | 无桌面表面，任何方案都采不到画面 |
| TCL 电视 adb install | OEM 校验拒绝，必须走当贝 |
| 音频 | 视版本而定，见 Release Notes |
| 4K | 视版本与 GPU 能力，见 Release Notes |
