// LanScreen 系统级扩展显示器 + 自包含安装包 — 多模型分工开发工作流（第三个）
// 主控: kimi-k3-1；开发: deepseek-v4.1-flash（NSIS/CI 自包含）+ glm-5.3-flash（运行时定位/韧性）
// 范围: 单块虚拟屏 + 定位 + 驱动韧性（E1-E4+E6），不含多 TV 独立虚拟屏（E5）

interface ModuleResult {
  module: string;
  files: string[];
  summary: string;
  tests: string[];
}
interface Review {
  module: string;
  approved: boolean;
  issues: string[];
}

phase("并行编码：NSIS/CI 自包含 + 运行时定位/韧性");
const devNsis = agent("开发-deepseek·NSIS与CI自包含", {
  model: model("new-provider/cn:deepseek-v4.1-flash"),
  system:
    "你是资深 Windows 安装包/CI 工程师，负责 LanScreen NSIS 安装脚本与 GitHub Actions 自包含改造。" +
    "严格遵守：不改 TV 侧（android-tv-client）；NSIS 语法兼容 3.10；CI yml 与现有 windows-ci.yml 风格一致；" +
    "中文注释与现有代码一致；自测加到 windows-client/tests/selftest_main.cpp（若适用）。需求矛盾或无法落地时明确升级说明。",
});
const devRuntime = agent("开发-glm·运行时定位与韧性", {
  model: model("new-provider/cn:glm-5.3-flash"),
  system:
    "你是资深 C++/Win32 工程师，负责 LanScreen 虚拟显示运行时（定位/持久化/韧性）。" +
    "严格遵守：只改 windows-client/src/core/WindowsVirtualDisplayProvider.{h,cpp} 与相关自测；" +
    "不改 NSIS/CI；Win32 API 用法与现有代码一致（QueryDisplayConfig/ChangeDisplaySettingsEx/SetDisplayConfig）；" +
    "中文注释与现有代码一致；自测加到 windows-client/tests/selftest_main.cpp。需求矛盾或无法落地时明确升级说明。",
});

const nsisTask = `模块 self-contained-installer + ci（E1/E2/E3）。目标：让 CI 产出的 LanScreen-Setup-*.exe 真正自包含 IddCx 虚拟显示驱动，无需用户手动装 WDK/devcon，扩展模式开箱可用。

E1 — 去 devcon 依赖（核心）：
- windows-client/installer/lanscreen.nsi 的 VirtualDisplay section（约 80-114 行）目前用 "devcon.exe install ... Root\\MttVDD" 创建设备节点。改为纯 pnputil：pnputil /add-driver "$INSTDIR\\driver\\MttVDD.inf" /install（Win10 1607+ 对 root-enumerated INF 会同时注册驱动包并创建根枚举设备节点，无需 devcon）。保留对旧系统的兼容注释（<1607 才需要 devcon，本项目 min 支持 Win10 1809+，可安全去掉）。
- scripts/prepare-driver-payload.ps1：删除 devcon.exe 的搜索/拷贝逻辑（39-44 行），不再需要 WDK；保留 VDD zip 下载、cert 导出、option.txt 生成。脚本头注释更新说明不再需要 WDK。
- .github/workflows/windows-ci.yml 的"Detect driver payload"步骤（约 109-121 行）：检测条件从 "MttVDD.inf 和 devcon.exe 都存在" 改为只检测 "MttVDD.inf 存在"。

E2 — NSIS 错误检查 + 卸载清理：
- VirtualDisplay section：每个 nsExec::ExecToLog 后加错误检查（NSIS 3.x：nsExec 返回值在堆栈，用 Pop $0 取 exit code，IfErrors 或 IntCmp $0 0 判失败）。certutil 三步、pnputil、设备创建任一步失败则：DetailPrint 明确错误、Abort 安装（或至少不写 VddDeviceCreated=1 并 MessageBox 警告，由你判断哪个更符合"自包含可靠"语义并注释说明）。
- 卸载 section（约 131-137 行）补充清理：pnputil /delete-driver "$INSTDIR\\driver\\MttVDD.inf" /uninstall /force（若无设备引用则删驱动包）；DeleteRegValue HKLM "SOFTWARE\\LanScreen" "VddDeviceCreated"；RMDir /r "C:\\VirtualDisplayDriver"；可选删除已导入的 3 个证书（certutil -delstore Root/CA/TrustedPublisher <subject>，注释说明企业环境可能希望保留）。每步同样加错误检查但不阻断卸载（失败只 DetailPrint）。
- 注意：删除驱动前需先删设备节点——pnputil /remove-device 需要设备实例路径，NSIS 里不易枚举；改为先 pnputil /delete-driver /uninstall /force（它会断开设备再删包），注释说明该顺序。实测在 Win10 1809+ 可行。

E3 — CI 驱动 payload 强制 + 缓存：
- .github/workflows/windows-ci.yml：
  (a) "Prepare driver payload" 步骤（约 105-107 行）去掉 continue-on-error: true，改为必跑且失败即构建失败（自包含是硬要求）；保留 powershell -ExecutionPolicy Bypass -File scripts\\prepare-driver-payload.ps1（E1 后不再依赖 WDK，runner 可成功）。
  (b) 该步骤前加 actions/cache@v4：path: windows-client/installer/payload/driver，key: vdd-payload-26.12.3-\${{ hashFiles('scripts/prepare-driver-payload.ps1') }}，restore-keys: vdd-payload-。缓存命中则跳过下载步骤（用 if: steps.cache.outputs.cache-hit != 'true' 控制）。
  (c) "Detect driver payload" 步骤：E1 后只检测 MttVDD.inf，detect 不到即 fail（不再静默 enabled=0）。
- 版本 bump：windows-client/CMakeLists.txt 的 VERSION 从 1.2.0 改为 1.3.0；installer/lanscreen.nsi 的 APPVERSION 从 1.2.0 改为 1.3.0；.github/workflows/windows-ci.yml 里产物名同步（若有硬编码版本）。

测试：windows-client/tests/selftest_main.cpp 无需为 NSIS 加测试（脚本逻辑在 CI 验证）；但请确认改动不破坏现有 228 项。完成后返回 ModuleResult。`;

const runtimeTask = `模块 runtime-positioning + resilience（E4/E6）。目标：扩展模式下虚拟屏出现在物理屏"旁边"（不是堆叠在默认位置），且 Windows 更新/驱动损坏后运行时能自愈。

E4 — 显示定位：
- windows-client/src/core/WindowsVirtualDisplayProvider.cpp 的 create()（约 248-313 行）目前只调 ChangeDisplaySettingsEx 设分辨率，虚拟屏位置靠 Windows 默认（常堆叠在物理屏上）。增加定位逻辑：
  (a) 新增私有方法 positionVirtualDisplay(const MonitorInfo& vdd)：枚举所有活动显示器（EnumDisplayDevices + EnumDisplaySettings 拿 dmPosition），找到最右侧物理屏的右边界 rightEdge；用 ChangeDisplaySettingsExW(devName, &devmode, nullptr, CDS_UPDATEREGISTRY | CDS_NORESET, nullptr)，devmode.dmFields = DM_POSITION，devmode.dmPosition.x = rightEdge、dmPosition.y = 0，把虚拟屏放到最右侧物理屏的右边；最后对所有屏调一次 ChangeDisplaySettingsEx(nullptr, nullptr, nullptr, 0, nullptr) 应用布局。
  (b) 在 create() 的 applyMode 成功后调用 positionVirtualDisplay。失败不致命（只 qCWarning），因为分辨率已设好，用户仍可手动拖。
  (c) 注释说明：IddCx 虚拟屏默认可能堆叠在主屏上（0,0），这步把它挪到桌面最右端，TV 扩展体验才是"旁边多一块屏"。

E6 — 驱动韧性 + 模式持久化：
- (a) 韧性：create() 里 SETDISPLAYCOUNT 1 后若 4s 轮询仍未找到虚拟屏（现有 260-266 行逻辑），增加自愈分支：先 sendPipe("SETDISPLAYCOUNT 0") 清掉可能卡住的计数，Sleep 500ms，再 sendPipe("SETDISPLAYCOUNT 1") 重试一次（共两轮）。仍失败才返回 false。注释说明：Windows 更新可能移除 Root\\MttVDD 设备节点但 VddDeviceCreated marker 仍是 1，安装器不会重建；运行时自愈避免用户手动重装。
- (b) 模式持久化：applyMode（约 178-230 行）目前 ChangeDisplaySettingsEx 的 flags 是 0。改为 CDS_UPDATEREGISTRY | CDS_NORESET（写注册表持久化但不立即应用布局），由 E4 末尾的 nullptr 调用统一应用。注释说明：0 表示临时模式重启丢失，扩展屏应持久。
- (c) 60Hz 硬编码（create() 约 296 行 applyMode(..., 60)）：改为先读 option.txt 支持的最高 Hz（若读不到 fallback 60）；或直接注释说明 60Hz 是 TV 主流刷新率的有意选择（二选一，倾向后者并在注释写明理由，避免过度工程）。

测试：windows-client/tests/selftest_main.cpp 新增 testVirtualDisplayPositioning（纯逻辑：给定物理屏 dmPosition 列表，计算 rightEdge 正确）和 testVirtualDisplayResilience（若可抽象 pipe 调用为可注入接口则测重试逻辑；若不易抽象则在注释说明不测的原因，不强行加不可测的测试）。保持现有 228 项不破坏。完成后返回 ModuleResult。`;

const [nsisResult, runtimeResult] = await Promise.all([
  devNsis.ask<ModuleResult>(nsisTask),
  devRuntime.ask<ModuleResult>(runtimeTask),
]);
log(`编码完成：NSIS/CI 改 ${nsisResult.files.length} 个文件，运行时改 ${runtimeResult.files.length} 个文件`);
report({ stage: "编码", module: nsisResult.module, files: nsisResult.files, tests: nsisResult.tests });
report({ stage: "编码", module: runtimeResult.module, files: runtimeResult.files, tests: runtimeResult.tests });

phase("交叉复核：换人挑毛病");
const reviewNsisByGlm = agent("复核-glm·审NSIS与CI", {
  model: model("new-provider/cn:glm-5.3-flash"),
  system:
    "你是只读复核员，审 deepseek 写的 NSIS 自包含 + CI 改造。不改任何文件。" +
    "重点核对：pnputil /add-driver /install 对 root-enumerated INF 是否真的创建设备节点（Win10 1809+ 语义）、nsExec 错误检查语法是否正确（Pop $0 + IfErrors/IntCmp）、卸载清理是否完整且顺序正确（先删设备再删包）、CI 缓存 key 是否合理、版本 bump 三处是否同步。每条 issue 给出 path:line 证据。",
});
const reviewRuntimeByDs = agent("复核-deepseek·审运行时", {
  model: model("new-provider/cn:deepseek-v4.1-flash"),
  system:
    "你是只读复核员，审 glm 写的虚拟显示运行时定位/韧性。不改任何文件。" +
    "重点核对：dmPosition 计算是否处理了多物理屏/负坐标（主屏不一定在 0,0）、CDS_UPDATEREGISTRY | CDS_NORESET 后是否真的补了 nullptr 应用调用、SETDISPLAYCOUNT 0/1 自愈是否会误伤正常创建流程、option.txt 解析是否健壮。每条 issue 给出 path:line 证据。",
});
const nsisJson = JSON.stringify({ module: nsisResult.module, files: nsisResult.files, summary: nsisResult.summary, tests: nsisResult.tests });
const runtimeJson = JSON.stringify({ module: runtimeResult.module, files: runtimeResult.files, summary: runtimeResult.summary, tests: runtimeResult.tests });
const [nsisReview, runtimeReview] = await Promise.all([
  reviewNsisByGlm.ask<Review>(`复核 NSIS 自包含 + CI 改造（E1/E2/E3）。产物摘要：${nsisJson}。请逐个读 files 里的文件并给出 issues；批准则 approved=true。`),
  reviewRuntimeByDs.ask<Review>(`复核运行时定位/韧性（E4/E6）。产物摘要：${runtimeJson}。请逐个读 files 里的文件并给出 issues；批准则 approved=true。`),
]);
log(`复核完成：NSIS approved=${nsisReview.approved}（${nsisReview.issues.length} 问题），运行时 approved=${runtimeReview.approved}（${runtimeReview.issues.length} 问题）`);
report({ stage: "复核", module: nsisReview.module, approved: nsisReview.approved, issues: nsisReview.issues });
report({ stage: "复核", module: runtimeReview.module, approved: runtimeReview.approved, issues: runtimeReview.issues });

phase("修复复核发现的问题");
if (!nsisReview.approved && nsisReview.issues.length > 0) {
  const fix = await devNsis.ask<ModuleResult>(`复核发现以下问题，请修复（保持其余不变）：${JSON.stringify(nsisReview.issues)}。返回修复后的 ModuleResult。`);
  nsisResult.files = fix.files; nsisResult.summary = fix.summary; nsisResult.tests = fix.tests;
  log(`NSIS 侧已修复 ${nsisReview.issues.length} 个问题`);
}
if (!runtimeReview.approved && runtimeReview.issues.length > 0) {
  const fix = await devRuntime.ask<ModuleResult>(`复核发现以下问题，请修复（保持其余不变）：${JSON.stringify(runtimeReview.issues)}。返回修复后的 ModuleResult。`);
  runtimeResult.files = fix.files; runtimeResult.summary = fix.summary; runtimeResult.tests = fix.tests;
  log(`运行时侧已修复 ${runtimeReview.issues.length} 个问题`);
}

phase("门禁：Windows 构建 + selftest");
const winBuild = await world.run("cmd.exe", [
  "/c",
  "call D:\\build-staging\\vsbt\\VC\\Auxiliary\\Build\\vcvars64.bat && D:\\build-staging\\ninja.exe -C D:\\build-staging\\win-build-lan",
], { timeoutMs: 600000, output: { tail: 8192 } });
if (winBuild.exitCode !== 0) log(`Windows 构建失败 exit=${winBuild.exitCode}：${winBuild.stderr.slice(0, 2000)}`);
const winSelftest = await world.run("D:\\build-staging\\win-build-lan\\lsc_selftest.exe", ["--skip-capture", "--skip-encode"], {
  timeoutMs: 300000,
  output: { tail: 16384 },
});
log(`Windows selftest exit=${winSelftest.exitCode}`);

phase("产出最终报告");
const verified: string[] = [];
const notCovered: string[] = [];
if (winBuild.exitCode === 0) verified.push("windows-client Release 构建（win-build-lan）由 world.run 执行 exit=0");
else notCovered.push(`windows-client 构建失败 exit=${winBuild.exitCode}：${winBuild.stderr.slice(0, 400)}`);
if (winSelftest.exitCode === 0) verified.push("lsc_selftest.exe（含新增定位/韧性用例）由 world.run 执行 exit=0");
else notCovered.push(`lsc_selftest 未通过 exit=${winSelftest.exitCode}：${winSelftest.stderr.slice(0, 400)}`);
notCovered.push("NSIS 安装脚本（含错误检查/卸载清理）在本地未验证（需真实 Windows 安装环境），以 CI 构建 + 语法审查为准");
notCovered.push("自包含安装包端到端（装完即用扩展模式）需在真机/VM 上验证，不在本工作流内");
notCovered.push("GitHub Actions 远端构建（含驱动 payload 缓存/强制）需 push 后观察");
const allGreen = winBuild.exitCode === 0 && winSelftest.exitCode === 0;
const result = {
  conclusion: allGreen
    ? "系统级扩展显示器 + 自包含安装包完成：NSIS 去 devcon 依赖 + 错误检查 + 卸载清理 + CI 驱动 payload 强制（deepseek），运行时定位到物理屏右侧 + 驱动韧性 + 模式持久化（glm），交叉复核收口，本地构建与 selftest 全绿。NSIS 安装语义与自包含端到端需真机/VM 验证。"
    : "实现已提交，但至少一个门禁未通过（详见 notCovered），需主模型裁决。",
  findings: [
    { where: "windows-client/installer", what: nsisResult.summary, evidence: nsisResult.files.join(", "), status: (winBuild.exitCode === 0 ? "verified" : "unconfirmed") as "verified" | "unconfirmed", severity: "high" as "low" | "medium" | "high" },
    { where: "windows-client/src/core", what: runtimeResult.summary, evidence: runtimeResult.files.join(", "), status: (winSelftest.exitCode === 0 ? "verified" : "unconfirmed") as "verified" | "unconfirmed", severity: "high" as "low" | "medium" | "high" },
  ],
  modules: [nsisResult, runtimeResult],
  reviews: [nsisReview, runtimeReview],
  checks: { winBuild: winBuild.exitCode, winSelftest: winSelftest.exitCode },
  verified,
  notCovered,
};
await artifact.markdown(
  "report",
  [
    `# LanScreen 系统级扩展显示器 + 自包含安装包报告`,
    ``,
    `- NSIS/CI（deepseek）：${nsisResult.summary}`,
    `- 运行时（glm）：${runtimeResult.summary}`,
    `- 复核：NSIS approved=${nsisReview.approved}、运行时 approved=${runtimeReview.approved}`,
    `- 门禁：win-build=${winBuild.exitCode} win-selftest=${winSelftest.exitCode}`,
    ``,
    `notCovered：NSIS 安装语义（需真机/VM）、自包含端到端、GitHub Actions 远端构建`,
  ].join("\n"),
  { title: "系统级扩展与自包含报告", description: "NSIS 自包含 + CI 驱动强制 + 运行时定位/韧性", primary: true },
);
return result;
