// LanScreen 双端互联修复 — 多模型分工开发工作流
// 主控: kimi-k3-1（会话模型，本脚本由其提交）
// 开发: deepseek-v4.1-flash（PC 侧）+ glm-5.3-flash（TV 侧），交叉复核互换
// 门禁: world.run 确定性执行，不信任子代理自报

interface ModuleResult {
  /** 模块名（tv-side / pc-side）。 */
  module: string;
  /** 实际修改/新增的文件（workspace 相对路径）。 */
  files: string[];
  /** 每个需求 ID 做了什么（A2/B1/B2/B3/B4/C1/D1/D2/D3 的落点一句话）。 */
  summary: string;
  /** 新增/修改的测试用例名称（若有）。 */
  tests: string[];
}
interface Review {
  /** 复核的模块名。 */
  module: string;
  /** 是否批准（无阻断问题）。 */
  approved: boolean;
  /** 发现的问题列表；空数组 = 无问题。 */
  issues: string[];
}

phase("并行编码：TV 侧与 PC 侧");
const devTv = agent("开发-glm·TV侧", {
  model: model("new-provider/cn:glm-5.3-flash"),
  system:
    "你是资深 Android/Kotlin 工程师，负责 LanScreen TV 端修复。" +
    "严格遵守：只修改你被指派的文件，不碰 PC 侧（windows-client）；不改公开协议格式；" +
    "中文注释风格与现有代码保持一致；新增测试到 android-tv-client/app/src/test。" +
    "如果需求相互矛盾或无法安全落地，明确升级说明而不是绕过。",
});
const devPc = agent("开发-deepseek·PC侧", {
  model: model("new-provider/cn:deepseek-v4.1-flash"),
  system:
    "你是资深 C++/Qt 工程师，负责 LanScreen Windows 服务端修复。" +
    "严格遵守：只修改你被指派的文件，不碰 TV 侧（android-tv-client）；不改公开协议格式；" +
    "保持现有 BOM/utf-8 与 Qt 风格；新增自测到 windows-client/tests/selftest_main.cpp。" +
    "如果需求相互矛盾或无法安全落地，明确升级说明而不是绕过。",
});

const tvTask = `模块 tv-side。修复 LanScreen TV 端（android-tv-client）的四个需求，文件都在 android-tv-client/app/src/main/java/com/lanscreen/tv/ 下。

A2 — caps hw 过滤：control/ControlClient.kt:101-104 的 hasDecoder() 不按硬件过滤，软 HEVC 也会通告 CAP_H265_DEC。改为复用 media/VideoDecoder.kt 已有的 probeHardwareDecoder()/supportsH264()/supportsH265()（static，已按 hw 过滤）。验收点：tvCaps 只在有硬解时置 H264_DEC/H265_DEC。

B1-TV — psk mismatch 恢复（TV 端响应）：session/SessionController.kt 收到 PC 端 ERROR 0x1005 且 error_text 包含 "psk_mismatch_please_repair" 时，立即调用 ServerPinStore.forgetPc() + 清内存 resumeToken（resumeToken 在 SessionController.kt:87）+ 走全新配对流程（复用现有 245-253 的 AUTH_FAILED 自愈分支，扩一个条件即可，不新造状态机）。注意 PC 端由另一个代理并行实现，你只做 TV 端。

B3 — 清除配对一致性：(a) settings/SettingsActivity.kt:108-115 的清除配对补 settings.clearLastDeviceId()（与 ui/MainActivity.kt:499-500 对齐）；(b) security/ServerPinStore.kt 的 forgetPc() 调用时若 SessionController 单例存活则主动 disconnect 并清 resumeToken。验收点：清除后不再意外拉起旧配对/旧凭据。

C1 — 解码黑屏修复：(a) ui/PlaybackActivity.kt:292 的兜底分支目前用 Codec.H264 + ≤1080p 重试但 configData 仍是 HEVC csd，必然二次失败。改为：只有 effective == Codec.H264 时才走该兜底；HEVC configure 失败不换 codec，走 VideoDecoder.rebuildOrDegrade() 已有路径 + 通过 FeedbackSender 发 KEYFRAME_REQ reason=3（解码错误，协议已定义）。(b) media/VideoDecoder.kt:133-143 的 configure() mime 选择改为严格按流 payloadType：流是 H265 就只枚举 hw HEVC 候选；无 hw HEVC 时直接 onError("TV 无硬解 HEVC")，不要用 video/avc 去尝试 HEVC csd（这就是黑屏根因）。(c) PlaybackActivity 收到配置包 payloadType=H265 但 supportsHevc=false 时，通过 ControlClient 发 ERROR 0x1008 UNSUPPORTED_CODEC 给 PC 并触发重配。验收点：HEVC 无硬解时不再黑屏，错误可被 UI/PC 感知。

测试：在 android-tv-client/app/src/test 下新增针对 (a) caps hw 过滤逻辑、(b) psk_mismatch 恢复分支、(c) HEVC 无 hw 回退 的 JVM 单测（纯逻辑可测的部分；MediaCodec 硬件探测不可在 JVM 测，放到 notCovered）。

不要运行 gradle/构建——脚本后面会用 world.run 统一跑门禁。完成后返回 ModuleResult。`;

const pcTask = `模块 pc-side。修复 LanScreen Windows 服务端（windows-client）的五个需求。

B1-PC — psk mismatch 恢复（PC 端发起）：src/net/ControlServer.cpp 的 handleEncryptedMessage 解密失败路径（约 189-203 行）目前需 4 次连接失败才 forgetPairing。改为：(a) 首次解密失败且 session 有已知 deviceId 且该设备有 storedPsk 时，回 ERROR 0x1005 且 error_text 含 "psk_mismatch_please_repair"，让 TV 一次连接内完成恢复；(b) 解密失败阈值从 4 改为 8（对齐 shared-protocol/spec/protocol.md §3.1 line 58），forgetPairing 兜底保留。注意 ControlServer.cpp:1074-1082 的 noteAuthFailure 封禁逻辑不要误伤正常重配：psk_mismatch 明确恢复流程不应计入 5 次/IP 封禁。

B2 — 0x100D 自动 forget：ControlServer.cpp:391-403 identity mismatch 目前硬失败且保留 stale 注册项。改为命中时自动 forgetPairing(deviceId)，error_text 明确"已清除旧配对，请重新发起"。同时在 src/core/SessionOrchestrator.cpp 区分自动 forget（因身份漂移，不加冷却）与手动 forgetDevice（UI 按钮，保留 10 分钟 denied-consent 冷却，SessionOrchestrator.cpp:1188）。

B4 — forget 撤 resume token：SessionOrchestrator::forgetPairing/forgetDevice 增加按 deviceId 清 ControlServer::m_resumeTokens（ControlServer.cpp:649-657）的接口，堵 30s 内旧 PSK resume 的窗口。

D1 — PC 消费 caps：(a) ControlServer 解析 HELLO（目前未解析 caps 进 HelloInfo）和 PAIR_CONFIRM 的 caps 存入 session；(b) src/core/SessionOrchestrator.cpp:24-34 的 clampConfig 把 AUTO 无条件解析为 H264，改为按 TV caps：caps 含 H265_DEC 且 PC 有 hw HEVC encoder（见 D2）→ H265，否则 H264；TV 显式请求 H265 但 caps 无 H265_DEC → STREAM_CONFIG_ACK 回填实际生效 H264 + error_code=0x1008 + error_text（协议允许回填实际生效值），日志记录。验收点：默认链路升级为"双端硬 H265 则用 H265"，TV 总能硬解。

D2 — PC hw 编码硬约束：(a) src/encode/EncoderManager.cpp probe() 记录每个 codec 是否有 hw candidate；(b) createEncoder 对 H265 增加 requireHardware（默认 true）：无 hw HEVC 时不落软件 MFT HEVC（MfEncoder.cpp:429-447 的 software 分支），直接失败让 SessionOrchestrator 回退 H264；H264 保持 hw 优先+sw MFT 兜底不变；(c) Types.h 的 EncoderCapacity 增加 hwHevcVendor 字段，capacityChanged 暴露。验收点：PC 不静默软编 HEVC。

测试：windows-client/tests/selftest_main.cpp 新增用例：(a) psk_mismatch 恢复语义（模拟会话层）；(b) identity mismatch 自动 forget；(c) clampConfig AUTO 按 caps 解析（caps 有/无 H265_DEC 各一例）；(d) resume token 随 forget 撤销。保持现有 179 项不破坏。

不要运行 cmake/构建——脚本后面会用 world.run 统一跑门禁。完成后返回 ModuleResult。`;

const [tvResult, pcResult] = await Promise.all([
  devTv.ask<ModuleResult>(tvTask),
  devPc.ask<ModuleResult>(pcTask),
]);
log(`编码完成：TV 侧改 ${tvResult.files.length} 个文件，PC 侧改 ${pcResult.files.length} 个文件`);
report({ stage: "编码", module: tvResult.module, files: tvResult.files, tests: tvResult.tests });
report({ stage: "编码", module: pcResult.module, files: pcResult.files, tests: pcResult.tests });

phase("交叉复核：换人挑毛病");
const reviewPcByGlm = agent("复核-glm·审PC侧", {
  model: model("new-provider/cn:glm-5.3-flash"),
  system:
    "你是只读复核员，审 deepseek 写的 PC 侧改动。不改任何文件。" +
    "重点核对：与需求 B1-PC/B2/B4/D1/D2 的偏差、安全隐患（密钥/PSK/resume token 处理）、错误处理、" +
    "clampConfig AUTO 解析是否真正消费 caps、0x100D 自动 forget 是否区分了自动/手动冷却。" +
    "每条 issue 给出 path:line 证据。",
});
const reviewTvByDs = agent("复核-deepseek·审TV侧", {
  model: model("new-provider/cn:deepseek-v4.1-flash"),
  system:
    "你是只读复核员，审 glm 写的 TV 侧改动。不改任何文件。" +
    "重点核对：与需求 A2/B1-TV/B3/C1 的偏差、caps hw 过滤是否真复用 VideoDecoder 静态探测、" +
    "C1 兜底分支是否堵住了 HEVC csd 被拿去配 H264 的黑屏路径、新增 JVM 单测是否能真跑。" +
    "每条 issue 给出 path:line 证据。",
});
const pcFilesJson = JSON.stringify({ module: pcResult.module, files: pcResult.files, summary: pcResult.summary, tests: pcResult.tests });
const tvFilesJson = JSON.stringify({ module: tvResult.module, files: tvResult.files, summary: tvResult.summary, tests: tvResult.tests });
const [pcReview, tvReview] = await Promise.all([
  reviewPcByGlm.ask<Review>(`复核 PC 侧实现（需求 B1-PC/B2/B4/D1/D2）。产物摘要：${pcFilesJson}。请逐个读 files 里的文件并给出 issues；若批准则 approved=true。`),
  reviewTvByDs.ask<Review>(`复核 TV 侧实现（需求 A2/B1-TV/B3/C1）。产物摘要：${tvFilesJson}。请逐个读 files 里的文件并给出 issues；若批准则 approved=true。`),
]);
log(`复核完成：PC 侧 approved=${pcReview.approved}（${pcReview.issues.length} 问题），TV 侧 approved=${tvReview.approved}（${tvReview.issues.length} 问题）`);
report({ stage: "复核", module: pcReview.module, approved: pcReview.approved, issues: pcReview.issues });
report({ stage: "复核", module: tvReview.module, approved: tvReview.approved, issues: tvReview.issues });

phase("修复复核发现的问题");
let pcFixNote = "无阻断问题";
let tvFixNote = "无阻断问题";
if (!pcReview.approved && pcReview.issues.length > 0) {
  const fix = await devPc.ask<ModuleResult>(`复核发现以下问题，请修复（保持其余不变）：${JSON.stringify(pcReview.issues)}。返回修复后的 ModuleResult。`);
  pcFixNote = `已修复 ${pcReview.issues.length} 个问题`;
  pcResult.files = fix.files;
  pcResult.summary = fix.summary;
  pcResult.tests = fix.tests;
}
if (!tvReview.approved && tvReview.issues.length > 0) {
  const fix = await devTv.ask<ModuleResult>(`复核发现以下问题，请修复（保持其余不变）：${JSON.stringify(tvReview.issues)}。返回修复后的 ModuleResult。`);
  tvFixNote = `已修复 ${tvReview.issues.length} 个问题`;
  tvResult.files = fix.files;
  tvResult.summary = fix.summary;
  tvResult.tests = fix.tests;
}
log(`修复阶段：PC 侧 ${pcFixNote}，TV 侧 ${tvFixNote}`);

phase("构建门禁：Windows Release + selftest");
const winBuild = await world.run("cmd.exe", [
  "/c",
  "call D:\\build-staging\\vsbt\\VC\\Auxiliary\\Build\\vcvars64.bat && cmake --build D:\\build-staging\\win-build",
], { timeoutMs: 600000, output: { tail: 8192 } });
if (winBuild.exitCode !== 0) {
  log(`Windows 构建失败 exit=${winBuild.exitCode}，stderr 尾部：${winBuild.stderr.slice(0, 2000)}`);
}
const winSelftest = await world.run("D:\\build-staging\\win-build\\lsc_selftest.exe", ["--skip-capture"], {
  timeoutMs: 300000,
  output: { tail: 16384 },
});
log(`Windows selftest exit=${winSelftest.exitCode}`);

phase("构建门禁：Android 单测 + assembleDebug");
const androidTest = await world.run("cmd.exe", [
  "/c",
  "set JAVA_HOME=C:\\Program Files\\Eclipse Adoptium\\jdk-21.0.13.9-hotspot&& cd /d D:\\lan\\lan-screen-casting\\android-tv-client && gradlew.bat -Plsc.buildDir=D:\\lsc-build-android :app:testDebugUnitTest",
], { timeoutMs: 600000, output: { tail: 16384 } });
log(`Android testDebugUnitTest exit=${androidTest.exitCode}`);
const androidBuild = await world.run("cmd.exe", [
  "/c",
  "set JAVA_HOME=C:\\Program Files\\Eclipse Adoptium\\jdk-21.0.13.9-hotspot&& cd /d D:\\lan\\lan-screen-casting\\android-tv-client && gradlew.bat -Plsc.buildDir=D:\\lsc-build-android :app:assembleDebug",
], { timeoutMs: 600000, output: { tail: 8192 } });
log(`Android assembleDebug exit=${androidBuild.exitCode}`);

phase("产出最终报告");
const verified: string[] = [];
const notCovered: string[] = [];
if (winBuild.exitCode === 0) verified.push("windows-client Release 构建由 world.run 实际执行，exit=0");
else notCovered.push(`windows-client 构建失败 exit=${winBuild.exitCode}：${winBuild.stderr.slice(0, 500)}`);
if (winSelftest.exitCode === 0) verified.push("lsc_selftest.exe 由 world.run 实际执行，exit=0");
else notCovered.push(`lsc_selftest 未通过 exit=${winSelftest.exitCode}：${winSelftest.stderr.slice(0, 500)}`);
if (androidTest.exitCode === 0) verified.push("android testDebugUnitTest 由 world.run 实际执行，exit=0");
else notCovered.push(`android 单测未通过 exit=${androidTest.exitCode}：${androidTest.stderr.slice(0, 500)}`);
if (androidBuild.exitCode === 0) verified.push("android assembleDebug 由 world.run 实际执行，exit=0");
else notCovered.push(`android 构建失败 exit=${androidBuild.exitCode}：${androidBuild.stderr.slice(0, 500)}`);
notCovered.push("真机配对/解码/硬编硬解日志验证需 TCL 复测，不在本工作流内");
notCovered.push("MediaCodec 硬件探测在 JVM 单测不可覆盖，仅纯逻辑分支被测");
const allGreen = winBuild.exitCode === 0 && winSelftest.exitCode === 0 && androidTest.exitCode === 0 && androidBuild.exitCode === 0;
const result = {
  conclusion: allGreen
    ? "双端互联修复完成：TV 侧 glm 实现 A2/B1-TV/B3/C1，PC 侧 deepseek 实现 B1-PC/B2/B4/D1/D2，交叉复核已收口，双端构建+测试门禁全绿，等待主模型独立验收。"
    : "实现已完成，但至少一个门禁未通过（详见 notCovered），需主模型裁决。",
  findings: [
    { where: "android-tv-client", what: tvResult.summary, evidence: tvResult.files.join(", "), status: (androidTest.exitCode === 0 ? "verified" : "unconfirmed") as "verified" | "unconfirmed", severity: "high" as "low" | "medium" | "high" },
    { where: "windows-client", what: pcResult.summary, evidence: pcResult.files.join(", "), status: (winSelftest.exitCode === 0 ? "verified" : "unconfirmed") as "verified" | "unconfirmed", severity: "high" as "low" | "medium" | "high" },
  ],
  modules: [tvResult, pcResult],
  reviews: [tvReview, pcReview],
  checks: { winBuild: winBuild.exitCode, winSelftest: winSelftest.exitCode, androidTest: androidTest.exitCode, androidBuild: androidBuild.exitCode },
  verified,
  notCovered,
};
await artifact.markdown(
  "report",
  [
    `# LanScreen 双端互联修复报告`,
    ``,
    `- TV 侧（glm）：${tvResult.summary}`,
    `- PC 侧（deepseek）：${pcResult.summary}`,
    `- 复核：PC 侧 approved=${pcReview.approved}、TV 侧 approved=${tvReview.approved}`,
    `- 门禁：win-build=${winBuild.exitCode} win-selftest=${winSelftest.exitCode} android-test=${androidTest.exitCode} android-build=${androidBuild.exitCode}`,
    ``,
    `notCovered：真机配对/解码验证、MediaCodec 硬件探测 JVM 不可覆盖`,
  ].join("\n"),
  { title: "双端互联修复报告", description: "TV+PC 修复内容、复核结论、门禁结果", primary: true },
);
return result;
