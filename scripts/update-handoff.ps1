$p = 'D:\本机项目\lan-screen-casting\HANDOFF.md'
$l = Get-Content $p -Encoding UTF8
$new = @(
'> 最后更新：2026-12-09（投屏闭环打通 + 视频链路优化后）',
'> 目标：局域网内 Android TV / 手机 / 平板成为 Windows 笔记本的附属屏，功能对标并超越网易 UU 远程桌面。',
'',
'---',
'',
'## 1. 当前状态',
'',
'**投屏闭环已打通**（TCL 75QI0G 真机出桌面），视频链路按 crossdesk/minirtc 思路优化完毕；',
'当前唯一瓶颈是电视端 WiFi 丢包（约 50% UDP 包），导致电视解码只有 ~8fps。',
'',
'| 能力 | 状态 | 说明 |',
'| --- | --- | --- |',
'| Windows 构建 | OK | CMake + MSVC Release，`lsc_selftest.exe` 187 项 / 0 失败 |',
'| Windows 服务端 | OK | `0.0.0.0:47821` + mDNS + UDP 47820/47822/47823/47824 |',
'| Android APK | OK | v1.0.8 / versionCode 9（JDK 21） |',
'| 电视端安装 | OK | TCL 只能用当贝市场，见 `docs/tv-install-guide.md` |',
'| 配对握手 | OK | TOFU + SAS + ECDH(P-256) + AES-256-GCM；已信任设备自动认证 |',
'| 视频首帧 | OK | `配置帧 payloadType=1 -> codec=H264`；`解码器就绪 OMX.MS.AVC.Decoder`；截图亮度 68% |',
'| 编码性能 | OK | 1080p30：31fps / CPU 0.91 核 / 后端 MF/HW；720p30：37.5fps / 0.34 核 |',
'| 关键帧策略 | OK | 时间驱动 1s + 最小帧间隔 15 帧；请求驱动最小间隔 5 帧；实测占比 6.6% |',
'| 传输 | OK | 令牌桶步进发送 + NACK 重传缓存 + IDR 插队 |',
'| 电视端帧率 | 受限 | ~8fps（WiFi 丢包 ~50%，与编码无关） |',
'| 音频 | TODO | 无 AudioTrack，TV 设置页标 Phase 2 |',
'| 4K / ABR | TODO | 容量探测默认 1080p；无自适应码率 |',
'| 原生扩展桌面 | TODO | `IVirtualDisplayProvider` 默认不可用，当前镜像/裁剪 |',
''
)
$out = $l[0..1] + $new + $l[28..($l.Count - 1)]
Set-Content $p -Value $out -Encoding UTF8
'DONE'

