# LanScreen 真机端到端测试报告

- **日期**: 2026-12-08 03:56 – 04:12
- **测试人**: 真机测试工程师 (glm)
- **结果**: ❌ **FAILED**（配对握手在发出 HELLO 之前失败，未到达人工确认环节）

## 环境

| 项 | 值 |
|---|---|
| 手机 | OPPO PHP110 (KJCA5H456LN7F6NR)，Android 15/16 ColorOS，WiFi 192.168.100.242 |
| PC 服务端 | D:\build-staging\win-build\lanscreen.exe，PID 31064，别名 PC-333061，192.168.100.104 |
| APK | lan-screen-casting/android-tv-client/app/build/outputs/apk/debug/app-debug.apk（11,058,509 B，2026-12-08 03:26 构建），versionName 1.0.0，lastUpdateTime 03:56:04 |
| ADB | C:\Users\ahmatjan\android-platform-tools\adb.exe（USB 通道不稳定，改用无线 adb 192.168.100.242:5556 完成安装） |

## 执行步骤与结果

| # | 步骤 | 结果 | 证据 |
|---|---|---|---|
| 1 | 确认 Windows 服务端已启动 | ✅ | `tasklist /FI "IMAGENAME eq lanscreen.exe"` → PID 31064；netstat 显示 0.0.0.0:47821 LISTENING (31064) |
| 2 | ADB 安装 APK | ✅（改无线 adb） | USB install 挂起/失败（空错误文本）；`adb tcpip 5556` + `adb connect` 后 `install -r` → `Success` |
| 3 | 启动应用 | ✅ | `am start -W` → LaunchState COLD, TotalTime 408ms |
| 4 | 点击"扫描设备" | ✅ | uiautomator dump：设备 PC-333061，badge"需电脑确认"，`192.168.100.104:47821 指纹 90-13-76-2B-70-B6-D1-A2` |
| 5 | 点击 PC 设备进入配对 | ⚠️ | PairingActivity 打开（横屏），但指纹显示占位符 `XX-XX-XX-XX`、配对码 `000000`，状态先"等待电脑确认…"后被覆盖为"电脑未解锁或未响应" |
| 6 | 验证 Windows 端配对对话框 | ❌ | EnumWindows(PID 31064) 仅 1 个可见窗口（主窗口），无 ConsentDialog；桌面截图确认设备表为空、无弹窗 |
| 7 | Windows 端点击"允许" | ❌ 未执行 | 对话框从未出现 |
| 8 | 验证配对成功与视频流 | ❌ 未执行 | — |
| 9 | 截图 | ✅ | 见 test-screenshots/01–06 |

## 根因分析（证据链）

1. **服务端接受了 TCP 连接但从未记录 HELLO 成功**：`%APPDATA%\LanScreen\logs\lanscreen.log` 反复出现 `接受控制连接 "192.168.100.242" sessionId= N`（N=5..12，03:57–04:09 共 8 次），但从未出现 `HELLO 接受，等待人工确认`（ControlServer.cpp:457 的 INFO 日志）。
2. **服务端 10 秒握手超时后关闭**：ControlServer.h:41 `handshakeTimeoutMs = 10000`；onHeartbeatTick（ControlServer.cpp:1017）对 Handshaking 相位超时 closeSession(ErrPairingTimeout,"握手超时") → sendError + Disconnect 两帧明文（≈76B）+ FIN。手机端 `ss` 显示 socket `CLOSE-WAIT recv-q 77`（192.168.100.242:44188 → 192.168.100.104:47821）——**77 字节未读的错误帧**与之吻合。
3. **手机端从未发出 HELLO**：服务端若收到 HELLO 且解析失败会立即 sendError（帧长不同）并记录/弹窗；实测 10s 静默超时 → HELLO 未到达。logcat 中 `ControlClient` tag 的 `HELLO 已发送`（ControlClient.kt:138）等日志完全缺失（logcat -c 清空后重试仍无）。
4. **手机端 start() 在密钥初始化阶段抛异常被吞**：`PairingActivity.kt:81-89` catch(Exception) 只设置 `pairing_pc_unreachable`（"电脑未解锁或未响应"）文本，不打印堆栈。执行顺序 ControlClient.start()：connect ✅（服务端已接受）→ initHello→identityKeyPair()（首次访问 AndroidKeyStore，03:57:35.785 logcat 有 `AndroidKeyStoreProvider: not found: lanscreen-master / Legacy database is empty`）→ **异常点高概率在主密钥生成或安全存储写入**：`files/secure/store.bin` 在多次尝试后仍不存在（`run-as com.lanscreen.tv ls files/secure/` 只有目录本身），KeystoreAeadStore.putString→encryptToFile 未成功落盘。
5. **UI 观察一致**：pairing_status 初始值"等待电脑确认…"（layout），随后被 catch 分支覆盖为"电脑未解锁或未响应"；指纹/配对码保持 XML 占位符（TrustPrompt/PairingCode 事件从未到达）。

## 缺陷清单

1. **[阻断] Android 端身份密钥初始化失败**（高概率 AndroidKeyStore 主密钥 `lanscreen-master` 生成或 KeystoreAeadStore 写入失败），导致 HELLO 无法发送、配对永远无法开始。建议在 ControlClient.start() 捕获处记录异常（见缺陷 2）后复测定位精确异常。
2. **[调试性] PairingActivity 吞异常无日志**（PairingActivity.kt:85-88）——建议 `Log.e(TAG, "start failed", e)`。
3. **[次要] USB 安装在息屏/ColorOS 下挂起且报错为空**；无线 adb 可用。
4. **[次要] 设备列表随广播周期刷新出现空窗**（截图 03 与 dump 交替出现/为空）。
5. **[次要] pairing_status 在部分状态下不可见**（uiautomator dump 记录 visible:false，占位文案展示不稳定）。

## 截图

- 01-app-launched.png 主界面（竖屏）
- 02-scan-result.png 扫描后（拍到列表刷新空窗）
- 03-pairing-screen.png 首次配对页（占位符）
- 04-pairing-screen.png 配对页横屏大图（XX-XX-XX-XX / 空码）
- 05-windows-desktop.png Windows 端无弹窗、设备表空
- 06-pairing-retry.png 复测配对页

## 复测建议

修复密钥初始化后：adb logcat -c → 重走扫描+配对 → 观察 `HELLO 已发送` 与 Windows 端 ConsentDialog → 两端确认 → 验证视频流。
