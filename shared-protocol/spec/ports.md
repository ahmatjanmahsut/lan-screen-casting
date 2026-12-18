# 端口与回退清单（v1.1）

## 1. 默认端口

| 端口 | 传输 | 用途 | 绑定方 | 冲突处理 |
|---|---|---|---|---|
| 47820 | UDP | 发现（PROBE/ANNOUNCE/BYE） | Windows 端监听；TV 发送并监听应答 | **不回退**：绑定失败则 UI 报错并提示 `netstat -ano | findstr 47820`，发现功能不可用 |
| 47821 | TCP | 控制面 | Windows 端监听 | 顺序尝试 47821 → 47825…47830；实际端口必须由 ANNOUNCE / mDNS TXT 通告 |
| 47822 | UDP | 视频 | Windows 端发送；TV 在 `media_port` 通告接收端口 | TV 侧自行选择（默认 47822），冲突由 TV 选择其它端口并在 HELLO/AUTH_REQ 通告 |
| 47823 | UDP | 音频 | 同上（接收端口固定 `media_port + 1` 约定） | 同视频；该端口被占时 TV 不绑定其它端口并请求 `audio=0`（禁用音频），视频照常 |
| 47824 | UDP | 反馈（NACK/KEYFRAME_REQ/STATS_FAST） | Windows 端监听 | 冲突时由 AUTH_OK 的 `feedback_port` 通告备用端口（47824 起顺序探测，最多 3 个） |
| 47825 | UDP | 副屏接收服务发现/触发（LanScreen TV App：`tv-probe` / `tv-info` / `tv-cast` / `tv-cast-ack`） | TV App 监听 47825；Windows 端仅用临时源端口广播探测并接收单播回复（**PC 不监听**） | **不回退**：固定 47825；TV 不可达时只是不出现在发现列表，不影响既有 TCP 控制回退（47825 TCP 属不同协议，不冲突） |
| 47828–47830 | TCP | DLNA 实时流 HTTP（`GET/HEAD /live.ts`，`video/mp2t` MPEG-TS） | Windows 端监听 `AnyIPv4` | 默认 47828，冲突依次回退 47829、47830；三者均被占用（含控制面回退占用）时 DLNA 投送启动失败并报错 |

## 2. 启动检测顺序

1. 绑定 UDP 47820（`SO_EXCLUSIVEADDRUSE`）。失败 → 记录错误、UI 提示、发现不可用（不影响手动 IP 连接）。
2. 绑定 TCP 47821；失败则依次 47825、47826、…、47830（最多 6 次）；全失败 → `0x2008`，UI 报错。
3. 绑定 UDP 47824；失败则尝试 47824+1、+2（`feedback_port` 通告）。
4. 实际控制端口写入 ANNOUNCE 的 `tcp_port` 与 mDNS TXT 的 `port`；反馈端口写入 AUTH_OK 的 `feedback_port`。
5. 安装包防火墙规则必须允许"实际使用的端口集合"，因此安装时按上述顺序检测并写入规则（或直接放行 TCP 47821-47830、UDP 47820-47827）。

## 3. IANA 声明

47820-47830 未在 IANA 服务名注册库中核验，**不声称专属**。产品文案与文档不得写"注册端口"。与既有服务冲突时按 §2 回退，并提示用户。

## 4. 防火墙 / 网络前提

- Windows Defender 防火墙入站规则：`TCP 47821-47830`、`UDP 47820-47827`（按检测结果收紧）。
- 必须允许 mDNS（UDP 5353）入站/出站才能使用 NsdManager 发现。
- Android TV：需要 `MulticastLock` 才能稳定接收组播；部分消费级 AP 默认关闭组播 → 广播与 `/24` 单播扫描兜底。

## 5. 客户端侧端口使用

| 场景 | 客户端行为 |
|---|---|
| 接收视频 | 绑定 `media_port`（默认 47822），`SO_RCVBUF` ≥ 4 MiB |
| 接收音频 | `media_port + 1`（默认 47823） |
| 发送反馈 | 目标 = AUTH_OK 的 `feedback_port`（默认 47824）；无 AUTH_OK 时用 47824 |
| 发现 | 源端口临时（不绑定 47820）；目标 47820 |
| 控制 | 连接 ANNOUNCE/TXT 通告的 `tcp_port` |
| 副屏 TV 接收服务发现 | PC 源端口临时；向各 IPv4 网卡广播地址与 255.255.255.255 的 UDP 47825 发 2 次 `tv-probe`（间隔 ~800ms），单播收 `tv-info`；触发投送向接收端 47825 发 `tv-cast` 并短超时等 `tv-cast-ack` |
| DLNA 实时流 | PC 监听 TCP 47828–47830 之一（`/live.ts`）；DLNA 设备通过 `SetAVTransportURI` 中的 `http://<PC IPv4>:<实际端口>/live.ts` 主动拉流 |

## 6. 副屏 / DLNA 端口与防火墙

- `UDP 47825`（TV 接收服务发现/触发）与 `TCP 47828-47830`（DLNA 实时流 HTTP）都落在 §4 的既有
  Windows Defender 防火墙入站规则范围内（`TCP 47821-47830`、`UDP 47820-47827`），无需新增规则。
- 控制面回退（TCP 47825–47830）与 DLNA HTTP（TCP 47828–47830）共用端口段：若控制面已占用
  47828/47829/47830，DLNA 服务会按顺序跳过已占用端口；全部被占用时 DLNA 投送启动失败并返回可读错误。
- 副屏发现还会访问 `UDP 5353`（mDNS 查询 `_airplay._tcp.local`、`_raop._tcp.local`、
  `_leboremote._tcp.local`）与 `UDP 1900`（SSDP M-SEARCH 239.255.255.250），仅发现展示；
  5353 被系统 mDNS 占用时退回临时端口单播查询，失败只记录日志不崩溃。
