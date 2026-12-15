# 端口与回退清单（v1.1）

## 1. 默认端口

| 端口 | 传输 | 用途 | 绑定方 | 冲突处理 |
|---|---|---|---|---|
| 47820 | UDP | 发现（PROBE/ANNOUNCE/BYE） | Windows 端监听；TV 发送并监听应答 | **不回退**：绑定失败则 UI 报错并提示 `netstat -ano | findstr 47820`，发现功能不可用 |
| 47821 | TCP | 控制面 | Windows 端监听 | 顺序尝试 47821 → 47825…47830；实际端口必须由 ANNOUNCE / mDNS TXT 通告 |
| 47822 | UDP | 视频 | Windows 端发送；TV 在 `media_port` 通告接收端口 | TV 侧自行选择（默认 47822），冲突由 TV 选择其它端口并在 HELLO/AUTH_REQ 通告 |
| 47823 | UDP | 音频 | 同上（接收端口固定 `media_port + 1` 约定） | 同视频；该端口被占时 TV 不绑定其它端口并请求 `audio=0`（禁用音频），视频照常 |
| 47824 | UDP | 反馈（NACK/KEYFRAME_REQ/STATS_FAST） | Windows 端监听 | 冲突时由 AUTH_OK 的 `feedback_port` 通告备用端口（47824 起顺序探测，最多 3 个） |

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
