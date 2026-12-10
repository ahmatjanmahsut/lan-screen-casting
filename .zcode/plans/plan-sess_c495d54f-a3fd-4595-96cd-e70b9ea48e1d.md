# LanScreen 双端互联修复 — 多模型分工开发计划（最小集）

## Context

用户要求多模型分工：主模型 kimi-k3-1 主控+验收，deepseek-v4.1-flash 与 glm-5.3-flash 开发+交叉复核。范围为最小集：修复上一轮方案中验收 1/2/3 所必需的内容，不含 B5 epoch 和协议文档同步。

已完成的 5 轮探索给出精确的文件/行号定位，工作流将直接把这些作为开发输入，避免子代理重复摸索。

## 需求边界（最小集）

| ID | 内容 | 验收点 |
|---|---|---|
| A2 | TV caps hw 过滤：`ControlClient.kt:101-104` `hasDecoder` 改为复用 `VideoDecoder.probeHardwareDecoder` | TV 不再为软 HEVC 虚假通告 H265_DEC |
| B1 | psk mismatch 一次恢复：PC 解密失败回 `ERROR 0x1005 + error_text="psk_mismatch_please_repair"`，TV 收到即 `forgetPc()`+清 resumeToken+全新配对；PC 解密阈值 4→8 对齐协议 | 任一端清配对后，一次连接内完成重配，无 4 次失败/30s 封禁 |
| B2 | 0x100D 自动 forget：PC `ControlServer.cpp:391-403` 命中 identity mismatch 时自动 `forgetPairing(deviceId)`；自动 forget 不加 10 分钟冷却（区分手动 `forgetDevice`） | TV 身份密钥变化后重配一次成功 |
| B3 | TV 清除配对一致性：`SettingsActivity.kt:108-115` 补 `clearLastDeviceId()`；`ServerPinStore.forgetPc()` 时断开存活 `SessionController` 并清内存 resumeToken | 不再意外拉起旧配对/旧凭据 |
| B4 | forget 撤 resume token：`SessionOrchestrator::forgetPairing/forgetDevice` 增加按 deviceId 清 `ControlServer::m_resumeTokens` | 30s 窗口内旧 PSK 不可 resume |
| C1 | TV 解码黑屏修复：`PlaybackActivity.kt:292` 兜底仅在 effective==H264 时走；HEVC configure 失败不换 codec、走 rebuildOrDegrade + KEYFRAME_REQ reason=3；`VideoDecoder.configure` 严格按流 payloadType 选 mime，无 hw HEVC → onError + 0x1008 | 不再黑屏，错误可被 UI/PC 感知 |
| D1 | PC 消费 caps：解析 HELLO+PAIR_CONFIRM caps；`clampConfig` AUTO 按 caps 解析（H265_DEC+PC hw HEVC → H265，否则 H264）；TV 显式 H265 但无 H265_DEC → ACK 带回填 H264 + error 0x1008 | 默认链路升级为"双端硬 H265 则用 H265"，且 TV 总能硬解 |
| D2 | PC hw 编码硬约束：`EncoderManager` probe 记录每 codec hw candidate；H265 无 hw 时不落软件 MFT HEVC，直接失败回退 H264（H264 保持 hw 优先+sw 兜底）；`EncoderCapacity` 暴露 hwHevcVendor | PC 不静默软编 HEVC |
| D3 | 双端校验：TV 收到 ACK codec=H265 但 supportsHevc=false → ERROR 0x1008 + 断开重配；`QualityPresets.kt` UHD `Codec.AUTO→H265` | 协商结果闭环 |

明确排除：B5 epoch、协议文档同步/vectors 重生、音频/4K/FEC/扩展桌面新功能、任何架构级重构。

## 工作流编排（CreateWorkflow 动态工作流）

- **架构阶段**：主模型已在探索中完成模块定位，工作流内不再设架构子代理；把需求边界表+文件/行号清单作为输入直接注入开发代理。
- **并行编码**：
  - `开发-glm`（glm-5.3-flash）：模块 TV-side = A2 + B3 + C1 + B1 的 TV 端响应部分（SessionController/ControlClient/PlaybackActivity/VideoDecoder/ServerPinStore/SettingsActivity）
  - `开发-deepseek`（deepseek-v4.1-flash）：模块 PC-side = B1 的 PC 端（ControlServer）+ B2 + B4 + D1 + D2（SessionOrchestrator/ControlServer/EncoderManager/DeviceRegistry）
- **交叉复核**：glm 的产物交 deepseek 复核、deepseek 的产物交 glm 复核；复核只读不改，输出 issues 列表 + approved。
- **构建与测试门禁**（确定性 world.run，不信子代理自报）：
  - Windows：`cmake --build <build_dir> --config Release` → `lsc_selftest.exe`（179 项应 0 失败；新增用例由开发补）
  - Android：`gradlew.bat testDebugUnitTest`（84 项应 0 失败；新增用例由开发补）→ `gradlew.bat assembleDebug`
  - 门禁命令在脚本里用编译期字面量；构建目录/JAVA_HOME 沿用 HANDOFF.md §3.2（JDK21、`-Plsc.buildDir=D:\lsc-build-android` 避免非 ASCII 路径坑）。
- **最终报告**：conclusion / findings(verified/unconfirmed) / modules / reviews / checks / notCovered。

## 主模型验收（工作流完成后我独立执行）

1. 读工作流 return 报告核对 verified/unconfirmed。
2. **我自己用 Bash 独立重跑**：`lsc_selftest.exe` 和 `gradlew testDebugUnitTest`，不看子代理转述。
3. 读 `git diff`，重点核对：B1/B2 的恢复语义是否与方案一致、D1 的 AUTO 解析是否真正消费 caps、C1 是否堵住了黑屏兜底分支、有无新增依赖/安全隐患。
4. 真机相关的部分（配对端到端、解码日志）作为 notCovered 明确告知用户需真机复测，不在本会话内假装验证过。

## 关键文件清单

- PC：`windows-client/src/net/ControlServer.cpp`、`src/core/SessionOrchestrator.{cpp,h}`、`src/core/DeviceRegistry.cpp`、`src/encode/EncoderManager.{cpp,h}`、`src/encode/MfEncoder.cpp`
- TV：`android-tv-client/app/src/main/java/com/lanscreen/tv/control/ControlClient.kt`、`session/SessionController.kt`、`security/ServerPinStore.kt`、`settings/SettingsActivity.kt`、`ui/PlaybackActivity.kt`、`media/VideoDecoder.kt`、`settings/QualityPresets.kt`
- 测试：`windows-client/tests/selftest_main.cpp`（新增 B1/B2/C1/D1 用例）、`android-tv-client/app/src/test/`（新增协商解析用例）

## 验证方式

- 门禁：windows 179 项 selftest 0 失败、android 84 项单测 0 失败、assembleDebug 成功
- 主模型独立复跑上述命令核对退出码
- 新增用例覆盖：psk_mismatch 恢复、0x100D 自动 forget、caps hw 过滤、AUTO 按 caps 解析、HEVC 无 hw 解码回退
- notCovered（如实汇报）：真机配对/解码/硬编硬解日志验证需 TCL 复测，不在本会话执行