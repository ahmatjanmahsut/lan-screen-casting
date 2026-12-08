# LanScreen v0.9.2-preview

针对 [issue #1](https://github.com/ahmatjanmahsut/lan-screen-casting/issues/1) 的修复版本。

## 对应 issue 的修复

### 问题 1（高）官方 TV APK 在小米 Android 9 上配对失败 → 已包含修复

根因是 Android 的 `KeyFactory("EC")` 默认命中 AndroidKeyStore，后者拒绝一切 KeySpec。
`proto/Jce.kt`（软件 Provider 解析层）已在 main，**本版 APK 首次把它打进官方包**。

同时包含：
- `fb8b297`：STATS_REPORT / STREAM_CONFIG / 关键帧请求移出主线程（问题 4）
- 配对失败时异常不再被静默吞掉（`Log.e` 打完整堆栈）

### 问题 3（中）`lsc_selftest.exe` 在 AMD Vega 8 上 0xC0000005 → 已在代码层兜住

原有护栏只包了 `MFT_MESSAGE_SET_D3D_MANAGER` 一处。本版把**单个候选的整段初始化**
（`ActivateObject` → `QueryInterface` → `GetAttributes` → `SET_D3D_MANAGER` → `configureTransform` → `applyCodecApi`）
抽成 `__declspec(noinline)` 函数并用 SEH `__try/__except` 包住；拆除阶段另有 `releaseMftSafely` 兜底。

崩溃后行为：
```
候选初始化访问冲突 vendor=AMD code=0xC0000005 候选=AMDh264Encoder 阶段=ActivateObject
```
→ 跳过同厂商后续候选 → 继续用下一个编码器 → 进程不再终止。

### 问题 2（中）Wi-Fi 下扫描不到 PC → 双通道兜底

- **手动 IP**：设备页新增「手动添加」，输入 `192.168.1.193` 即可直连（`probeManualIp` 已接线）
- **网段扫描**：`SubnetScanner` 从当前 IP/掩码推导 /24，并发 TCP 探测 47821（超时 300ms、并发 32、上限 8 秒）
- 扫描结果显示在设备列表，标记来源（mDNS / 广播 / 手动 / 网段）

### T1 黑屏 → 本版补齐全链路诊断

Windows 端每 2 秒：
```
lsc.tx: frames=<n> pkts=<n> bytes=<n> fps=<n> kbps=<n> keyframe=<n>
```

Android 端每 2 秒：
```
lsc.rx: pkts=<n> bytes=<n> decryptFail=<n> frames=<n> lastSeq=<n> sessionTag=<hex>
```

关键节点各一条：首个 UDP 包到达（来源/长度/payloadType/是否关键帧）、首帧组帧完成、
解码器 configure（codec 名/宽高/csd 长度）、首个解码输出、`CodecException`（含 errorCode/recoverable）。

**黑屏定位判据**（复测时按这个表看）：

| 现象 | 结论 |
| --- | --- |
| `lsc.tx` 有数据、`lsc.rx` 无数据 | 网络/UDP 端口问题（防火墙、端口通告、AP 隔离） |
| `lsc.rx` 有包但 `decryptFail` 增长 | 密钥或 sessionTag 不匹配 |
| `lsc.rx` 组帧正常但无"首帧解码输出" | MediaCodec 配置或 H.264 SPS/PPS 格式问题（Android 9 较挑） |
| 有解码输出但屏幕黑 | 渲染层（Surface/TextureView） |

## 构建与验证

| 项 | 结果 |
| --- | --- |
| Windows 构建 | ✅ Release 成功 |
| Windows 自测 | ✅ **133 通过 / 0 失败 / 3 环境跳过**（3 项为采集类，构建机无活跃桌面） |
| Android 单测 | ✅ **63 项全通过**（SubnetMath 19 / Crypto 7 / Jce 7 / JceSourceGuard 2 / Protocol 24 / Vectors 4） |
| Android 构建 | ✅ BUILD SUCCESSFUL |
| SEH 护栏在 Vega 8 的实际效果 | ❌ **未验证**（本机是 RX 580，无法复现） |
| 黑屏根因 | ❌ **未确定**（本版只补诊断） |

## ⚠️ 本版仍未覆盖

- 黑屏根因未定位，需测试者复现并回传 `lsc.rx` / `lsc.tx` 日志
- SEH 护栏需在 Vega 8 机器上跑一次 `lsc_selftest.exe` 确认不再退出
- 网段扫描在真实 AP 隔离环境下的命中率未实测
- 音频、4K、ABR、8 小时拷机均未覆盖

## 安装

- **Windows**：`LanScreen-Setup-1.1.0.exe`（18.1 MB）
- **Android**：`LanScreen-TV-1.0.0-debug.apk`（14.5 MB）
  - 建议先卸载旧版再装，避免新旧签名/数据混淆

## 复测请附

1. `%APPDATA%\LanScreen\logs\lanscreen.log` 中所有 `lsc.tx` 行 + 前后 20 行
2. `adb logcat` 中所有 `lsc.rx` 行 + `ControlClient` / `SessionController` / `MediaCodec` 相关
3. 电视截图（播放页）
4. 若跑了自测：`lsc_selftest.exe` 的完整输出
