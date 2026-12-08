# TCL 电视（75QI0G / tcl_mt5879_cn / Android 11）安装指南

## 背景：为什么 adb install 装不上

TCL 在该机型内置了 OEM 安装校验层（`OverseasAppConfig`，位于 `system_server`），
`adb install` 会返回 `INSTALL_FAILED_VERIFICATION_FAILURE`，且：

- Google 层是放行的：日志中 `PackageManager: Integrity check passed`
- 关 `verifier_verify_adb_installs=0` / `package_verifier_enable=0` **无效**
- 停 `com.tcl.guard` **无效**
- 改 `unknown_sources_default_reversed=0` **无效**
- debug / release 签名都被拒

结论：TCL 的校验不认 adb 通道，但**认当贝市场的安装器**。

## 可用流程（已验证）

```bat
:: 1. 把 APK 推到电视
adb -s 192.168.100.178:5555 push app-debug.apk /sdcard/Download/LanScreen.apk

:: 2. 重启当贝并进入"安装包管理"（强制重启才会重新扫描）
adb -s 192.168.100.178:5555 shell am force-stop com.dangbeimarket
adb -s 192.168.100.178:5555 shell am start -n com.dangbeimarket/.ui.apkmanager.ApkManagerActivity

:: 3. 电视端操作（或 ADB 注入坐标）
::    等待扫描完成（约 5-10 秒）→ 点击 "LanScreen 副屏" 卡片（坐标 630,750）
::    → 弹窗选 "安装应用"（960,478）
::    → 系统"打开方式"选 "仅此一次"（1137,672）
::    → 当贝提示"应用安装已完成" → 点 "立即体验"（1017,640）
```

ADB 注入坐标（无需遥控器）：

```bat
adb -s 192.168.100.178:5555 shell input tap 630 750    :: 选中 APK
adb -s 192.168.100.178:5555 shell input tap 960 478    :: 安装应用
adb -s 192.168.100.178:5555 shell input tap 1137 672   :: 仅此一次
adb -s 192.168.100.178:5555 shell input tap 1017 640   :: 立即体验
```

## 启动应用（绕过桌面）

```bat
adb -s 192.168.100.178:5555 shell am start -n com.lanscreen.tv/.ui.MainActivity
```

> 注意：TCL 上 `LEANBACK_LAUNCHER` 可被解析为 `com.lanscreen.tv/.ui.MainActivity`，
> 但直接用 `am start` 时某些 Activity 别名可能不生效，优先用带 `.ui.` 的全名。

## 设备信息（留档）

| 项 | 值 |
| --- | --- |
| 型号 | tcl_mt5879_cn（TCL 75QI0G） |
| Android | 11（RQ3A.210705.001） |
| IP | 192.168.100.178:5555 |
| 当贝市场 | com.dangbeimarket |
| 已停用 | com.tcl.guard（disable-user，若需恢复：`pm enable com.tcl.guard`） |

## 已知坑

1. `dir` 在构建过程中查 APK 会"找不到路径"——构建器正在写目录，等几秒重查。
2. 当贝"安装包管理"有列表缓存，**必须 force-stop 后重进**才会看到新推的 APK。
3. 该 TV 是 Android 11，`targetSdk 35` 的 APK 可安装，但 TCL 校验与 targetSdk 无关。
4. 应用崩溃后不会弹 ANR 对话框，直接回桌面；用 `logcat -d | findstr AndroidRuntime` 查堆栈。
