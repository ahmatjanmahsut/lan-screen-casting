# 真机实测报告（2026-12-27 · Windows → TCL 75QI0G）

> 对应复核清单里的「真机复测（帧率 / 重连 / 模式抖动）」与 README「已知问题 / 待验证」。
> 本次为**在线取数 + 主动重连/重配对验证**，未改代码。
> 2026-12-27 16:50 用户切回**非 RDP 的本地控制台会话**后已按同口径复测，见 §9（控制台的 1080p60/16000 kbps 结果）。

## 1. 结论摘要

| 项 | 结果 |
|---|---|
| 正常链路（RDP 720p30） | ✅ 可用。H.265 / 1280×720@30 / 配置上限 8000 kbps，真实视频码率 ~1.9 Mbps，TV 解码与组帧 15–16 fps（与 PC 侧实际出帧一致），0 丢包、0 重传、0 解密失败、音频正常 |
| **非 RDP 控制台复测（1080p60）** | ✅ 链路正常：H.265 / 1920×1080@60 / 配置上限 16000 kbps，实际 **6.73 Mbps**，TV 解码组帧 **29.5 fps**（与 PC 发送 29.3 fps 一致），0 解密失败、0 音频失败，ABR 16M↔14.4M/12.8M 回调后恢复；⚠️ DXGI 采集 59–75 fps 但编码输出仅 ~29–33 fps，未达到 60 fps（见 §9） |
| 桌面活跃期帧率 | ✅ 明显好于历史 ~8fps：PC 有画面变化时 TV 侧 30–38 fps（此时 PC 发送 28–46 fps、2.4–5.8 Mbps） |
| **ABR 降档后死循环（新发现，高优先级）** | ❌ 一次突发丢包（50‰→429‰）把 ABR 从 8000 压到 1200 kbps 地板后**不恢复**：微软 HEVC MFT 仍按 ~2 Mbps 出帧，发送端按 1.2 Mbps 限速 → `dropQ` ~259 个/秒、`queueMs` 峰值 1316 ms；TV 组帧跌到 **0.3–1.1 fps**（解码 DQ 2.7 fps），持续 10+ 分钟，直到重连才恢复 |
| 断网自动重连（P-6） | ✅ 条件通过：Wi‑Fi 断 6 s 后恢复，TV 自动重连，TCP accept → 开始串流 0.83 s，`已配对: true`，无弹窗（前提：上次确认选「始终允许」）。选「仅本次」则每次重连仍弹确认框（设计语义） |
| 冷重启后重连 | 按设计需重新配对：TV `resetPairingOnLaunch()` 每次启动清 PC 配对；PC 重启也会清客户端配对记录。配对流程（扫描 → 6 位码 SAS → PC 确认）实测可用；`psk_mismatch` 双端自愈可用 |
| 模式抖动 | 本轮未触发（虚拟屏幕默认关闭；当前为 RDP 会话，VDD 不参与桌面拓扑） |
| 额外发现 | ① 确认弹窗超时（60 s）后 10 分钟拒绝冷却会静默拒绝 TV 重试，期间无弹窗，需重启 PC 端才能恢复；② 一次重连切换会话时 TV 音频 `IllegalStateException` 连续 4 次后停音（视频不受影响），下一会话音频恢复；③ 重连瞬间 TV 建了多条 TCP 连接（session 5/6/7 与 8/9），旧会话约 10 s 后才清理 |

> ⚠️ 被测安装包：**Windows 1.5.5**（PC 端更新提示「当前 1.5.5」）+ **TV 1.2.3 (versionCode 27)**。
> 测试时仓库 HEAD 已到 TV 1.3.0(28)（界面重写），本轮结论不对 1.3.0 界面/改动做背书。

## 2. 环境

| 项 | 值 |
|---|---|
| PC | Windows 11 10.0.26200 x64，RDP 会话（`rdp-tcp#0`，session 1），AMD GPU |
| PC 地址 / 别名 | `192.168.100.104` / `PC-333061` |
| TV | TCL 75QI0G（`tcl_mt5879_cn`），Android 11，LanScreen TV **1.2.3 (27)** |
| TV 地址 | `192.168.100.178`（ADB 5555 可用；`adb install` 仍受 OEM 限制） |
| TV Wi‑Fi | SSID `MT-5G`（5 GHz / 5240 MHz），Wi‑Fi standard 6，RSSI −58 ~ −60 dBm，Link speed 432 Mbps（偶见 288 Mbps） |
| 采集/编码 | 采集 `DXGI`（RDP 会话触发「CPU 采集后端」钳制：1280×720@30 / 8000 kbps）；编码 `MF/HW` `HEVCVideoExtensionEncoder`（AMD 候选 `AMDh265Encoder` 均因 `SET_D3D_MANAGER` 访问冲突被跳过）；Opus 128 kbps / 20 ms |

## 3. 正常链路属性（干净会话实测）

数据来源：`realdevice-fresh-1618.json`（16:18–16:19，74 s）与 `realdevice-final-1626.json`（16:26–16:27，42 s），两轮一致。

| 指标 | 实测值（fresh / final） | 说明 |
|---|---|---|
| 协商配置 | H.265，1280×720@30，8000 kbps 上限 | 当前 RDP 会话钳制，非 1080p |
| 视频实际码率（PC 发送 / TV 接收） | 1.92 / 1.92 Mbps（fresh）；1.89 / 1.89 Mbps（final） | 桌面几乎静止（以 1 s GOP 关键帧为主），发送=接收 |
| 帧率（PC 发送 / TV 组帧 / TV 解码 DQ / TV OSD） | 16.0 / 16.0 / 16.59 均值（15–18）/ 15.4 均值（15–17） | 与桌面更新率一致；PC 活跃时实测 TV 30–38 fps |
| 关键帧 | 0.98–1.00 帧/秒 | 时间驱动 IDR 1000 ms |
| 重传 / NACK / 本地队列丢弃 | 0 / 0 / 0（final 12 / 6 / 0） | fresh 完全为 0 |
| 队列积压 `queueMs` | 最高 0–73 ms | 正常 |
| TV 解密失败 / 音频失败 | 0 / 0 | `decryptFail=0 audioFail=0` |
| TV 序号缺口 `lastSeq - pkts` | 0（final −12 为统计近似） | 无网络丢包 |
| 缺片请求 IDR / CONFIG 重发 | 0 / 0 | 正常 |
| 音频 | 50 pkt/s（20 ms Opus，名义 128 kbps），0 失败 | `audioPkts/audioFrames` 同步增长 |
| TV UDP 协议栈 | `InErrors/RcvbufErrors` 无增量 | 非 socket 缓冲溢出 |
| 首帧 | TCP accept → 会话开始串流约 0.4–0.8 s；编码器就绪 ~0.6 s | 满足 P-3 ≤5 s |

### 桌面活跃期（正常阶段，15:56:19–15:56:59）

- PC `lsc.tx`：frames 4245→5462（**30.3 fps**），bytes 50.48 MB→66.31 MB（**3.15 Mbps**），kbps 区间 2337–5760，关键帧 63 个/40 s（1.57/s，含额外 KEYFRAME_REQ），`dropQ` 保持 243 不再增长。
- TV `AppLog`：`pps=291 fps=35`、`pps=243 fps=38`、`pps=225 fps=31`；`decryptFail=0`、`audioFail=0`。
- 结论：健康时 **TV 帧率可达 30–38 fps**，历史 ~8fps 的问题在本轮健康链路未复现。

## 4. ABR 降档死循环（15:57:11 起，持续到重连）

### 时间线（PC 日志）

| 时间 | 事件 |
|---|---|
| 15:57:11.016 | `lsc.abr: 丢包 50‰ → 码率 8000 → 7200 kbps` |
| 15:57:15.024 | 82‰ → 5760 kbps，同时 `KEYFRAME_REQ via=abr` |
| 15:57:17.025 | 130‰ → 4608 kbps |
| 15:57:19.039 | 408‰ → 2764 kbps；时间驱动 IDR 1000→2000 ms |
| 15:57:21.537 | 246‰ → 1658 kbps；IDR 2000→3000 ms |
| 15:57:23.541 | 143‰ → 1326 kbps |
| 15:57:25.543 | 429‰ → **1200 kbps（720p 地板）** |
| 15:57:25 → 16:08:16 | **再无任何 `lsc.abr` 日志**（窗口始终判为 >10‰，码率卡死在地板）；期间 `KEYFRAME_REQ reason=2` 每 ~3 s 一次、`强制关键帧` 跟随，队列持续丢帧 |
| 16:08:16 | TV 端重启/重连，旧 StreamGroup 销毁，症状中断 |

### 降档后 60 s 采样（16:04:05–16:05:26，`realdevice-degraded-1604.json`）

| 指标 | 数值 |
|---|---|
| PC 输出码率 | 均值 1.998 Mbps（min 1.152 / max 2.547），区间 fps 均值 12.5（10–15），实际 13.1 fps |
| PC 发送包 | 173.3 pps；关键帧 1.01/s；重传 29.3/s；NACK 请求 1493 次/70 s（~21/s） |
| 发送端队列 | `queueMs` 峰值 **1316 ms**；`dropQ` **+18,187 / 70 s ≈ 259/s**（本地整帧/分片丢弃） |
| TV 接收 | 1.99 Mbps / 174.4 pps / **组帧 1.1 fps**；`decryptFail=0`；音频 50 pps、`audioFail=0` |
| TV 序号缺口 | `seq_gap_delta = 16,713 / 60 s ≈ 278/s`（与发送端 `dropQ` 同量级） |
| TV 解码器 | MediaCodec `DQ video Rate` 均值 **2.67 fps**（1–11）；`rendered_drop=0` |
| TV AppLog 快照 | fps 均值 **0.31**（0–4） |
| TV 事件 | 关键帧缺片请求 16 次、缺失分片合计 1112（单次最多 191）；连续 3 帧组不全 38 次；CONFIG 帧日志 20 次 |
| TV 网络栈 | UDP `InErrors/RcvbufErrors` 无增量；Wi‑Fi 432→288 Mbps，RSSI −58 dBm |

### 原因分析（证据支持的部分）

1. **编码器忽略 ABR 目标码率**（README 已记录的限制）：`MfEncoder::setBitrate` 对 `CODECAPI_AVEncCommonMeanBitRate/MaxBitRate` 的 `SetValue` 返回成功（日志无“动态码率设置未生效”告警），但输出仍约 2 Mbps（≥1200 kbps 目标的 1.6 倍）。
2. **发送端按 ABR 目标限速**：`StreamSender` 令牌桶用 `m_bitrateKbps × 1.05`，编码器持续超额 → 队列累积（`queueMs` 峰值 1.3 s）→ 触发 `dropQueuedDatagram` 整帧丢弃 → `dropQ` ~259/s。
3. **ABR 无法回升**：第一次降档由 TV 上报丢包触发（真实丢包或突发丢包后），之后 TV 看到的序号缺口主要由发送端主动丢弃造成；`applyQos` 虽减去 `droppedQueued` 增量，但两者按不同采样边界统计，窗口内仍残留 >10‰ 的“丢包” → 每个 2 s 窗口都走不到 `cleanWindows>=2` 的升档分支，码率永久卡在 1200 kbps。
4. 结果：TV 每 3 s 请求一次 IDR + PC 重发 CONFIG，关键帧本身又进一步挤占队列，形成自锁，直到重新建立会话（码率重置回 8000）才恢复。

### 影响

- 只要一次突发导致 ABR 掉到地板，当前会话就会**永久低帧率/大量缺帧**（OSD 可见 `rx=182 fps=11`，实测 0–4 fps；见 `tv-degraded-osd-1558.png`），用户侧表现为画面卡顿、长时间不刷新，需重连才能恢复。
- 该问题不是 Wi‑Fi 带宽不足：同窗口 Wi‑Fi 链路 288–432 Mbps、UDP 协议栈无错误、`decryptFail=0`。

## 5. 重连 / 配对实测

| 场景 | 操作 | 结果 |
|---|---|---|
| Wi‑Fi 断 6 s 自动重连 | `svc wifi disable`，后台 `sleep 7; svc wifi enable` | 16:25:09.829 TCP accept → 16:25:09.899 三次连接（session 5/6/7）→ 16:25:10.410 `HELLO 接受，已配对: true` → 16:25:10.625 认证成功 → 16:25:10.660 开始串流（**accept→串流 0.83 s**，无确认弹窗）。约 10 s 后旧会话清理（16:25:20.444 销毁 StreamGroup）并新建 session 8/9，随后稳定（final 采样 16 fps / 1.89 Mbps / 0 丢包）。满足 P-6（30 s 保持期内 ≤1 s） |
| 确认选「仅本次」 | 配对确认弹窗点「仅本次」后重连 | 重连时 PC 再次弹「有新的电视请求连接这台电脑」确认框（`已配对: true` 但 `autoAllow=false`）；这是授权语义，非故障 |
| 确认弹窗超时 | 弹窗 60 s 未操作 | 16:21:16 `allow=false` 超时关闭；随后 16:21:24、16:21:33 的 TV 重试均**同一毫秒被静默拒绝**（10 分钟拒绝冷却，无弹窗）。重启 PC 端后才恢复弹窗 → 易导致用户长时间连不上且无提示 |
| TV App 冷重启 | `am force-stop` + 重新打开 | 按设计每次启动清除 PC 配对（`LanApp.resetPairingOnLaunch` / AppLog「启动清理：已清除 PC 配对信息」）；扫描→选中 PC→配对页（显示 PC 指纹 + 6 位 SAS 码 535 964）→ PC 弹窗确认→配对成功并串流。未配对前不会自动重连 |
| PC 端重启 | 结束 `lanscreen.exe` 后重启 | PC 端同样执行「启动清理：已清除 1 个客户端配对记录（配对不跨重启）」；TV 重连触发 PC 确认弹窗，TV 侧 Playback 覆盖层显示「信任此电脑」，双方确认后重新配对成功 |
| `psk_mismatch` 自愈 | TV 重启清配对后旧 PSK 不一致 | PC 日志：`控制帧解密/校验失败 type=3` → `PSK 不一致（首次解密失败），清除旧配对并通知 TV 修复 device=af594d76`；TV 收到 `0x1005 psk_mismatch_please_repair`，清除旧凭据后下一轮进入正常配对 → 修复成功 |
| 会话切换音频 | 16:24:36–37 新会话建立/重连期间 | TV `AppLog`：`音频播放异常（第 1..4 次）: IllegalStateException` → `音频播放连续异常 4 次，停止音频（视频不受影响）`；下一会话（16:25:21 起）音频恢复，`audioFail=0` |

## 6. 对照项目验收项

| 项 | 判据 | 本轮结果 |
|---|---|---|
| P-3 首帧 | ≤5 s | ✅ ~0.5–1 s（TCP accept → 串流/编码器就绪） |
| P-6 重连 | ≤1 s（30 s 保持期内） | ✅ 0.83 s（Wi‑Fi 恢复后；需 autoAllow=true） |
| 电视端帧率（README 待验证） | 改善历史 ~8 fps | ⚠️ 部分：健康期 30–38 fps（活跃）/ 15–16 fps（静止）正常；**ABR 地板死循环时 0–4 fps，不自动恢复** |
| 重连后组帧窗口（README 待验证） | 不出现「已连接永久无画面」 | ✅ 未复现永久无画面；重连后 0.3–1 s 内出帧；但重连瞬间出现重复 TCP 连接与 ~10 s 旧会话清理 |
| 虚拟显示模式抖动 | 复查复制↔扩展抖动 | ⏸ 未覆盖：虚拟屏幕关闭，且当前为 RDP 会话（VDD 不显示），需本地控制台 + 打开虚拟屏再测 |
| P-1 延迟 | p50 ≤80 ms / p95 ≤120 ms | ⏸ 未测：没有玻璃到玻璃测量手段，需外部相机/时钟同步采样 |
| P-2 解码帧率 | ≥58 fps @1080p60 | ⏸ 不适用本轮：RDP 钳制 720p30；配置上限 30 fps，实测 30–38 fps 为活跃期 |
| P-7 抗丢包 | 3% 注入 30 s 不黑、恢复 ≤300 ms | ⏳ 未注入 netem；本轮 6 s 断网重连已测 |

## 7. 问题与建议（按优先级）

1. **修复 ABR 地板死循环 / 编码器码率失配（P0）**
   - `MfEncoder::setBitrate` 后回读实际码率或检测 `HEVCVideoExtensionEncoder` 忽略设置；若忽略，按简化方案重建编码器（保持会话）或不让发送端令牌桶低于编码器实际输出（避免自造丢弃）。
   - 在 `applyQos` 中把 TV 统计的丢包与发送端 `droppedQueued` 按**同一序号区间/同一采样窗**对齐（或让 TV 按接收到的 `packetSeq` 统计并排除发送端主动丢包），避免残留 >10‰ 导致永不升档；可加“地板停留 N 秒强制升档探测”兜底。
2. **确认超时的 10 分钟拒绝冷却（P1）**：对超时（非用户主动点击拒绝）不要直接套用 10 分钟冷却，或给 TV 返回明确错误/原因，避免用户侧无弹窗、无解释地连不上。
3. **重连抖动（P2）**：重连瞬间并发 3 条 TCP 连接、旧会话 10 s 后才清理；建议 SessionController 对同时重连去重，PC 收到新 HELLO 后立即关闭同设备旧会话。
4. **会话切换音频异常（P2）**：TV `AudioTrack` 在快速重建时会 `IllegalStateException` 并停音，建议 AudioTrack 状态机在 release/recreate 时重试而非 4 次后永久停音。
5. **与仓库 HEAD 对齐后复测（P2）**：本轮被测 TV 为 1.2.3(27)，仓库已到 1.3.0(28)（界面重写）；修复后需在 TV 1.3.0 + Windows 1.5.6 上复跑本报告采样。

## 8. 证据文件

同目录 `docs/evidence/realdevice-2026-12-27/`：

| 文件 | 内容 |
|---|---|
| `realdevice-degraded-1604.json` | 16:04–16:05 故障态 60 s 双端采样（ABR=1200 地板、dropQ 259/s、TV 0.3–1.1 fps） |
| `realdevice-fresh-1618.json` | 16:18–16:19 重配对后干净会话 60 s 采样（1.92 Mbps / 16 fps / 0 丢包） |
| `realdevice-final-1626.json` | 16:26–16:27 断网重连后干净会话 30 s 采样（1.89 Mbps / 16 fps） |
| `realdevice-console-1652.json` | 16:51–16:52 非 RDP 控制台 1080p60 采样（6.73 Mbps / 29.5 fps，ABR 回调恢复） |
| `tv-degraded-osd-1558.png` | 故障期 TV 实拍（桌面 + 左上角 `rx=182 fps=11`） |
| `pc-consent-dialog-1617.png` | PC 端配对确认弹窗（指纹 + 6 位码 535 964 + 仅本次/始终允许） |
| `tv-final-1628.png` | 恢复后 TV 画面 |
| `tv-console-1655.png` | 非 RDP 控制台复测后 TV 画面 |

采集脚本（未入库，留档于 `D:/lan/tv-logs/realdevice-sample3.ps1`）：双端同步采样 Windows `lanscreen.log` 的 `lsc.tx` 行、TV `logcat` 的 `lsc.rx` / `AppLog` / `MediaCodec` 行、UDP `/proc/net/snmp` 与 `dumpsys wifi` 链路属性。

重建步骤：TV 端 `adb -s 192.168.100.178:5555 logcat -d -v threadtime`；PC 端 `%APPDATA%\LanScreen\logs\lanscreen.log`；采样命令 `powershell -ExecutionPolicy Bypass -File D:/lan/tv-logs/realdevice-sample3.ps1 -Seconds 60 -Out <json>`。

---

## 9. 非 RDP（本地控制台）复测（16:50–16:54）

用户退出 RDP 后在本地控制台会话（session 1，`console`）重测。PC 端于 16:50:14 重启并重新配对，TV 端 session tag 2。

### 会话属性（PC 日志 16:50:34）

- 采集：`运行在 \\.\DISPLAY22 | 1920x1080@60`，`采集：DXGI`（不再触发 `CPU 采集后端` 钳制）
- 协商：`流配置 session 4 1920 x 1080 @ 60 16000 kbps "H.265"`
- 编码器：`MF/HW` `HEVCVideoExtensionEncoder`（AMD 候选仍因 `SET_D3D_MANAGER` 访问冲突被跳过）
- 音频：Opus 128 kbps / 20 ms（`audio_pps` 48.8）
- 物理屏幕：`1920x1080`

### 64 秒窗口采样（16:51:37–16:52:41，`realdevice-console-1652.json`）

| 指标 | PC 发送 | TV 接收 |
|---|---|---|
| 平均视频码率 | **6.73 Mbps**（2 s 采样区间 1.65–18.52 Mbps） | **6.72 Mbps** |
| 平均帧率（总量差 / OSD / 解码 DQ） | **29.3 fps**（2 s 采样 16–72） | 组帧 **29.5 fps**；OSD 平均 **28.8 fps**（12–64）；MediaCodec DQ 平均 **29.4 fps**（15–65） |
| 包速率 | 716.8 pps | 716.7 pps |
| 关键帧 / 重传 / NACK | 1.50/s / 83.2/s（68 s 内 5673 次）/ 224 次 NACK 请求 | — |
| 发送端队列 | `queueMs` 峰值 145 ms；`dropQ` 仅 +83（1.2/s） | — |
| 解密失败 / 音频失败 | — | `decryptFail=0`，`audioFail=0` |
| 关键帧缺片 / CONFIG 重发 / 连续组不全 | — | 5 次 / 5 次 / 1 次（每次缺片均恢复，无长时间停帧） |
| 解码渲染丢弃 | — | `rendered_drop_max=0` |

**ABR 行为**：窗口内出现 4 次调整，均为“降一档→干净窗口立即回升”，未进入低码率地板：
`16000→14400 (45‰) → 16000 (0‰) → 12800 (81‰) → 16000 (0‰)`。因为编码器实际输出 ~6.7 Mbps 远低于 12800 kbps 地板，发送端令牌桶不会反压队列，故 §4 的死循环在本轮未触发（该缺陷在 ABR 目标低于实际出码率时仍存在）。

### 持续画面更新压力测试（16:54:35–16:54:47，程序移动光标）

| 指标 | 值 |
|---|---|
| DXGI 采集输出 | **118–150 帧/2 s ≈ 59–75 fps**（`lsc.cap: dxgi frames=`，超时 0） |
| PC 编码发送 | frames 5824→6223（12 s ≈ **33 fps**，2 s 采样 28–44） |
| TV 解码 | MediaCodec `DQ video Rate` 26–43 fps；AppLog `fps` 30–41 |
| 码率 | 2 s 采样 4.4–12.3 Mbps（最高 12.26 Mbps） |
| 丢帧/恢复 | 期间 1 次 `KEYFRAME_REQ reason=2`；ABR 16000→14400（46‰）后回升 |

**新发现（待定位）**：1080p60 配置下 DXGI 采集已达 59–75 fps，但编码发送平均只有 ~29–33 fps（TV 解码相应只有 26–43 fps），未达到 P-2 的 ≥58 fps。`EncoderWorker::enqueue` 帧队列深度仅 3（超出即丢最旧帧），且丢帧计数没有进日志；怀疑是 `HEVCVideoExtensionEncoder` 在 1080p HEVC 下实际吞吐/队列消费不足导致约一半采集帧在进入 `StreamSender` 前被丢弃（`lsc.tx` 只统计已编码帧，因此看不到这部分丢失）。需补 `EncoderWorker::droppedFrames()` 日志/统计后确认。

### 与首次 RDP 采样对比

| 项 | RDP 会话（首次） | 本地控制台（复测） |
|---|---|---|
| 采集后端/配置 | DXGI 但被 RDP 判为 CPU 钳制：1280×720@30 / 8000 kbps | DXGI 原生：1920×1080@60 / 16000 kbps |
| 实际码率 | 1.89–1.92 Mbps | 6.72–6.73 Mbps（峰值 12.3 Mbps） |
| 实际帧率 | 15–16 fps（静止）/ 30–38 fps（活跃） | 平均 29–33 fps（含持续运动测试），峰值 64–72 |
| 传输质量 | 0 丢包/0 重传 | 偶发丢片（5 次/64 s 关键帧缺片均恢复；重传 83/s） |
| ABR | 1200 地板死循环（持续 10+ min） | 16M↔12.8M 回调后恢复 |
| 解密/音频失败 | 0 / 0 | 0 / 0 |

> 控制台证据：`docs/evidence/realdevice-2026-12-27/realdevice-console-1652.json`、`tv-console-1655.png`。
