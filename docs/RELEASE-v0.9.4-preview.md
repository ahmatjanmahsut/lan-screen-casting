# LanScreen v0.9.4-preview — 视频链路优化（参考 crossdesk / minirtc）

本版把服务端编码从"名为硬编、实为软编"修成真正的硬件编码，并大幅提升帧率、降低 CPU。

## 关键结果（真机实测 · TCL 75QI0G · 本地控制台会话）

| 指标 | 上一版 | 本版 |
| --- | --- | --- |
| 1080p30 服务端编码帧率 | 4–11 fps | **31 fps** |
| 720p30 服务端编码帧率 | 8.8 fps | **37.5 fps** |
| CPU 占用（1080p30） | 3.8 核 | **0.91 核** |
| 编码后端 | `FFmpeg/h264_amf`（实际软编） | **`MF/HW`（硬件 MFT）** |
| 关键帧占比 | 32–46% | **6.6%** |
| Windows 自测 | 168 项 | **187 项 / 0 失败** |

> GPU 的 `VideoEncode` 计数器在 AMD 驱动上读数为 0（不暴露），硬件生效的证据是：
> CPU 从 3.8 核降到 0.91 核，且后端从 FFmpeg 软编切到 `MF/HW`。

## 本版改动

### 1. 采集直出 CPU NV12（对应 crossdesk 的 `CapturedNv12Frame`）

GDI 采集 BitBlt 后在采集线程内直接做 BGRA→NV12，**去掉 GPU(WARP) 着色器转换与纹理往返**。
`CapturedFrame` 新增 `nv12` / `cpuNv12` 字段，DXGI 路径仍保留 GPU 纹理。

### 2. 编码器内存输入 + 硬件 MFT 优先

- `MfEncoder` 支持 `MFCreateMemoryBuffer` 的 CPU NV12 输入；
- AMD 厂商 MFT 在 `SET_D3D_MANAGER` 抛访问冲突时**不再拉黑整个厂商**，
  改为同候选走 `cpuFallback` 重试（微软 "H264 Encoder MFT" 本身也硬件加速）；
- 选择顺序：硬件 MF → 软件 MF → FFmpeg 硬编 → openh264；日志打印**最终生效**后端；
- `FfmpegEncoder` 拿到 CPU NV12 时直接构造 `AVFrame`，不经 `sws_scale`。

### 3. 打断"低帧率 → 全 IDR"恶性循环

时间驱动 IDR 增加"距上次 IDR 至少 15 帧"约束；请求驱动 IDR 至少间隔 5 帧。
实测关键帧占比从 32–46% 降到 6.6%，编码耗时随之下降。

### 4. 发送侧对齐 minirtc

- **NACK 重传缓存**（约 1 秒，环形上限 4MB/会话），重发分片置 RETRANSMIT；
- **步进发送**：令牌桶速率 = 码率 ×1.05，桶容量 20ms，避免突发打爆 WiFi 缓冲；
- **IDR 分片插队**，关键帧可临时 2 倍速率；
- 统计新增 `retrans / nackReq / dropOld / queueMs`。

### 5. 连接自愈（上一版 cf97b82 起）

- DXGI 创建成功但 3 秒内帧数 < 10 → 判定空转，自动回退 GDI；
- 服务端解密连续失败 2 次 → 自动清除该设备配对，下次退回人工确认；
- 电视端认证/配对失败 → 清本地 PSK 重新配对；
- 新会话认证后关闭同设备旧会话；
- 握手超时 10s → 60s（首次配对需两端人工确认）；
- 电视端手动 IP：文本输入 + 12 位数字自动插点。

## ⚠️ 已知限制

1. **电视端仍约 8fps**：服务端发 2.2–2.9 Mbps，电视实收 1.3–2.2 Mbps，
   约一半 UDP 包在 WiFi 上丢失。**与编码无关**，下一步需 FEC + 码率自适应；
2. FEC 未实现，目前只有 NACK 重传；
3. 音频未实现；4K 未开放；ABR 未实现；多屏未验证；
4. GPU `VideoEncode` 占用无法在本机读数（驱动限制）。

## 安装

- **Windows**：`LanScreen-Setup-1.1.0.exe`（18.2 MB）
- **Android**：`LanScreen-TV-1.0.8-debug.apk`（14.5 MB，versionCode 9）
  - TCL 电视必须走当贝市场（见 `docs/tv-install-guide.md`）

## 复测建议

1. 观察 `%APPDATA%\LanScreen\logs\lanscreen.log` 中 `编码器就绪 "MF/HW"` 是否出现；
2. `lsc.tx` 行的 `fps / retrans / queueMs` 三项是否正常；
3. 电视端 `lsc.rx: frames` 增长速度（当前约 8fps，受 WiFi 丢包限制）。
