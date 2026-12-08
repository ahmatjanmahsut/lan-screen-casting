# LanScreen v0.9.3-preview — 首帧打通

**投屏闭环首次真机打通**：Windows 桌面成功显示在 TCL 75QI0G 电视上。

## 真机证据（全部取自设备日志）

```
# Windows 服务端
lsc.tx: 时间驱动 IDR（距上次 1147ms）
lsc.tx: frames=514 pkts=15079 bytes=17806996 kbps=341 keyframe=349

# Android 电视端
PlaybackActivity: lsc.rx: 配置帧 payloadType=1 → 解码 codec=H264
VideoDecoder:     lsc.rx: 解码器就绪 codec=OMX.MS.AVC.Decoder mime=video/avc 1920x1080 csd0=43B fps=60
StreamReceiver:   lsc.rx: 首帧组装完成 frameId=2212 bytes=177370 keyframe=true
VideoDecoder:     lsc.rx: 首帧解码输出 size=3110400 flags=0x0 codec=video/avc
```

截图亮度采样：**445025 / 656370（68%）**，肉眼确认为 Windows 桌面（任务栏、窗口内容可见）。

## 本版修复

### 1. 配置帧 `payloadType` 驱动解码器选择（首帧黑屏的最后一环）

**根因**：客户端按本地偏好（H.265）配置解码器，而服务端实际协商为 H.264。
`STREAM_CONFIG_ACK` 晚于配置帧到达，用 ACK 兜底仍存在竞态。
**修法**：配置包自身携带 `payloadType`，用它直接选择解码 mime，无时序依赖。

### 2. 每个 IDR 前补发参数集（VPS/SPS/PPS）

首个配置包在接收端 UDP 就绪前发出会丢失，导致解码器永远拿不到 csd。
现在每个关键帧前重发一次（约 50–100B，代价可忽略）。

### 3. 时间驱动 IDR

GOP 原按帧数计（`fps × gopMs`），静止桌面 fps 掉到 2 时 GOP 变成 30 秒。
改为墙钟驱动：距上次 IDR 超过 `keyframeIntervalMs`（默认 1000ms）即强制 IDR。

### 4. 服务端响应 KEYFRAME_REQ

此前 TV 的 `FeedbackSender` 有完整请求逻辑（100ms×3 + TCP 回退），但服务端
`FeedbackReceiver` 无处理代码。现在解析并触发编码器 `requestKeyframe()`。

### 5. 首帧三连 IDR

会话开始连续 3 个 IDR（间隔 100ms），抵消接收端就绪竞态。

### 6. 已信任设备重连不再卡配对页

服务端对已配对设备跳过 `PAIR_RESULT`，直接 `AUTH_OK/STREAM_START`。
`PairingActivity` 增加这两个事件的收尾处理。

## 验证状态

| 项 | 状态 |
| --- | --- |
| Windows 自测 | ✅ 168 通过 / 0 失败 / 0 跳过（有活跃桌面时） |
| Android 单测 | ✅ 74 项全通过 |
| 真机首帧 | ✅ **通过**（TCL 75QI0G，1920×1080 H.264） |
| 配对握手 | ✅ 通过（TOFU 已信任设备自动认证） |
| 动态帧率 | ⚠️ 静止桌面 1fps、有交互时上升（时间驱动 IDR 会按 1s 插入关键帧） |

## 已知问题（下一版）

1. **服务端旧会话未回收**：日志可见多路 `lsc.tx` 并行增长，电视端持续丢弃
   `sessionTag 不匹配` 的包 —— 需在新会话建立时关闭同设备旧会话。
2. **配对页按钮在 1080p 下不可见**：内容超出屏幕，手动确认路径不可用
   （自动确认已可绕过）。
3. 音频未实现、4K 未开放、ABR 未实现、多屏未验证。

## 安装

- **Windows**：`LanScreen-Setup-1.1.0.exe`（18.1 MB）
- **Android**：`LanScreen-TV-1.0.5-debug.apk`（13.8 MB，versionCode 6）
  - TCL 电视必须走当贝市场（见 `docs/tv-install-guide.md`）
  - 升级前建议卸载旧版但保留数据：`adb shell pm uninstall -k com.lanscreen.tv`

## 复测重点

1. 静止桌面与动态内容下的帧率/延迟
2. 锁屏 → 解锁后画面是否自动恢复
3. 长时间运行是否有旧会话堆积
