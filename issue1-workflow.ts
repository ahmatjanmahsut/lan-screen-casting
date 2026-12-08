/**
 * Issue #1 修复：自测 SEH 护栏 → 发现层加固 → 黑屏全链路埋点 → 两端重建
 * 目标设备（反馈方）：小米 MiTV-MFTP0 / Android 9 / Vega 8 / console 会话
 * 约束：不改变协议线上格式；只做健壮性、诊断与体验修复
 */

interface StageOutcome {
  files: string[];
  summary: string;
  buildOk: boolean;
  evidence: string;
}

interface BuildOutcome {
  windowsOk: boolean;
  androidOk: boolean;
  selftestTail: string;
  artifacts: string[];
}

interface FinalReport {
  conclusion: string;
  verified: string[];
  notCovered: string[];
}

const ADB = "C:\\Users\\ahmatjan\\android-platform-tools\\adb.exe";
const WIN_BUILD = "D:\\build-staging\\win-build";
const WINDOWS = "lan-screen-casting/windows-client";
const ANDROID = "lan-screen-casting/android-tv-client";
const JAVAHOME = "C:\\Program Files\\Eclipse Adoptium\\jdk-21.0.13.9-hotspot";
const VCVARS = "D:\\本机项目\\dev-tools\\vs-build-tools\\VC\\Auxiliary\\Build\\vcvars64.bat";
const CMAKE = "D:\\本机项目\\dev-tools\\cmake\\bin\\cmake.exe";

// ============ 阶段 1：自测崩溃 ============

phase("修自测崩溃：为每个编码器候选加 SEH 护栏");

const sehFix = agent("编码器护栏工程师", {
  model: "new-provider/cn:deepseek-v4.1-flash",
  system: `你是资深 Windows C++ 工程师。修复 lsc_selftest 在 AMD Vega 8 上的访问冲突崩溃。

**现场（对方机器实测）**
- 62 PASS / 0 FAIL 后进程退出 0xC0000005
- 崩溃点：\`lsc.encode.mf: 编码器候选 6 个: "AMDh264Encoder×4, H264 Encoder MFT×2"\` 之后的 MF 编码会话建立
- 现有护栏只覆盖 \`MFT_MESSAGE_SET_D3D_MANAGER\`（\`safeProcessMessage\`，见 MfEncoder.cpp:399-407）；
  崩溃发生在**其它步骤**（\`ActivateObject\`、\`QueryInterface\`、\`configureTransform\`、\`applyCodecApi\` 之一）

**要求**
1. 在 MfEncoder.cpp 中新增一个 SEH 包装器（\`__try/__except\`），把"单个候选的完整初始化"包起来：
   - 从 \`ActivateObject\` 开始，到 \`configureTransform() && applyCodecApi()\` 结束
   - MSVC 不允许在含 C++ 对象析构的函数里直接用 __try，请把这段抽成独立函数
     \`HRESULT tryInitCandidate(...)\`（\`__declspec(noinline)\`），返回值/输出参数带回句柄与错误
2. \`__except(EXCEPTION_EXECUTE_HANDLER)\` 里：记录 \`qCWarning\` 含"候选初始化访问冲突 vendor=<name> code=<exceptionCode>"，
   返回失败，外层标记 \`vendorCrashed\` 与 \`crashedVendorKey\`，跳过同一厂商后续候选（复用现有逻辑）
3. 自测路径（tests/selftest_main.cpp 里 MF 编码相关用例）不得因该崩溃中断整个进程：
   崩溃后应记录一条 FAIL/SKIP 并继续跑后续用例
4. 不允许改变编码器的正常成功路径与参数（AMF preset 修复保留）

**构建与验证**
- 先 \`taskkill /IM lanscreen.exe /F\`（忽略失败），\`call "${VCVARS}"\`
- \`"${CMAKE}" --build ${WIN_BUILD} --config Release\` 必须成功
- 跑 \`${WIN_BUILD}\\lsc_selftest.exe\`，记录"结果：N 通过 / M 失败 / K 环境跳过"
  （本机是 RX 580，不会复现 Vega 8 的崩溃；只要不回归、结果行存在即可）

返回 StageOutcome。`,
});

const seh = await sehFix.ask<StageOutcome>(
  `请给 MfEncoder 的每个候选初始化加 SEH 护栏，并让自测在候选崩溃后继续。构建 + 自测取证。`,
);

log(`SEH 护栏：buildOk=${seh.buildOk} ${seh.summary.slice(0, 80)}`);

// ============ 阶段 2：发现层加固 ============

phase("发现加固：手动 IP 输入与网段扫描兜底");

const discoveryFix = agent("发现层工程师", {
  model: "new-provider/cn:glm-5.3-flash",
  system: `你是资深 Android 工程师。修复 Wi-Fi 环境下扫描不到 PC 的问题（issue #1 问题 2）。

**已确认事实**
- PC 端 UDP 应答器正常：单播 PROBE 能收到 \`ANNOUNCE type=2 bodyLen=92\`
- 电视端 mDNS/UDP 广播在 Wi-Fi 上经常收不到（省电/AP 隔离）
- \`DiscoveryRepository.probeManualIp\` 已实现但**未接线**

**要求**
1. **接线手动 IP**：设备列表页增加「手动添加」入口（TV 端用遥控器可用），弹出输入框（可输 \`192.168.1.193\`，端口默认 47821），
   调用 \`probeManualIp\` 后把结果加入设备列表并标记"手动"
2. **网段扫描兜底**：新增 \`SubnetScanner\`（Kotlin）：
   - 从当前 Wi-Fi 的 IP/掩码推导 /24 网段
   - 并发 TCP connect 到 47821，超时 300ms，并发上限 32
   - 命中的地址作为候选设备展示（名称未知时显示 IP）
   - 全程在 \`Dispatchers.IO\`，不阻塞主线程，可取消
   - 扫描耗时上限 8 秒，结束后汇报"发现 N 台"
3. UI：设备列表顶部加「重新扫描（含网段）」按钮，或与现有扫描按钮合并为双通道；
   扫描中显示进度胶囊，结束后显示结果数
4. 手动添加的 IP 持久化（下次启动可一键重连），用现有 SettingsStore 或 new SharedPreferences
5. 不改变现有 mDNS 路径的行为

**编译**：set "JAVA_HOME=${JAVAHOME}" && cd ${ANDROID} && gradlew.bat assembleDebug 必须成功。
**单测**：为网段推导（CIDR→/24）写 JVM 单测并跑通 \`gradlew testDebugUnitTest\`。

返回 StageOutcome。`,
});

const discovery = await discoveryFix.ask<StageOutcome>(
  `请接线手动 IP 输入并实现 TCP 网段扫描兜底，编译 + 单测通过。项目：${ANDROID}。`,
);

log(`发现层：buildOk=${discovery.buildOk}`);

// ============ 阶段 3：黑屏全链路埋点 ============

phase("黑屏诊断：接收/解密/解码全链路埋点");

const diagFix = agent("黑屏诊断工程师", {
  model: "new-provider/cn:deepseek-v4.1-flash",
  system: `你是资深音视频工程师。为"配对成功但电视黑屏"补齐诊断证据（issue #1 问题 T1）。

**现场**：小米 Android 9，配对/SAS/会话建立/开始串流全部成功，编码器 h264_amf 就绪；
电视进播放页后黑屏，**logcat 里没有任何解码侧日志**——无法判断是"包没到"、"解密失败"还是"解码器不出帧"。

**要求（只加日志与最小健壮性，不改协议格式）**

Android 端（media/StreamReceiver.kt、media/VideoDecoder.kt、ui/PlaybackActivity.kt）：
1. UDP 视频通道：每 2 秒打印一行统计 \`lsc.rx: pkts=<n> bytes=<n> decryptFail=<n> frames=<n> lastSeq=<n> sessionTag=<hex>\`
2. 首个包到达时打印：来源地址、包长、payloadType、是否 KEYFRAME
3. 解密失败：打印前 3 次的 seq 与原因（不要每次刷屏）
4. 组帧：首帧组装完成时打印 frameId 与字节数；之后每 60 帧一行
5. 解码器：configure 成功后打印 codec name、宽高、csd 长度；首个 output buffer 打印"首帧解码输出"
6. 解码异常（MediaCodec.CodecException）：打印 errorCode 与是否 recoverable，并触发一次关键帧请求
7. 播放页顶部状态条显示实时 \`rx=<pkts/s> fps=<decoded fps>\`（无数据时显示 0）

Windows 端（net/StreamSender.cpp、encode/EncoderWorker.cpp）：
1. 每 2 秒打印 \`lsc.tx: frames=<n> pkts=<n> bytes=<n> fps=<n> kbps=<n> keyframe=<n>\`
2. STREAM_START 之后主动请求/插入一个关键帧（若现有逻辑没有）
3. 发送失败（sendto 错误）打印前 3 次错误码

**验收**：两端编译通过；Android 单测不受影响。
日志前缀统一为 \`lsc.rx\` / \`lsc.tx\`，方便测试者 grep。

返回 StageOutcome。`,
});

const diag = await diagFix.ask<StageOutcome>(
  `请补齐黑屏诊断日志（Android 接收/解密/组帧/解码，Windows 发送/编码统计），两端编译通过。`,
);

log(`黑屏诊断：buildOk=${diag.buildOk}`);

// ============ 阶段 4：两端重建 ============

phase("两端重建：Windows 与 APK");

const builder = agent("构建工程师", {
  model: "new-provider/cn:glm-5.3-flash",
  system: `你是构建工程师。重编两端并取证。

**Windows**
1. taskkill /IM lanscreen.exe /F（忽略失败）
2. call "${VCVARS}"
3. "${CMAKE}" --build ${WIN_BUILD} --config Release
4. 跑 ${WIN_BUILD}\\lsc_selftest.exe，记录"结果：N 通过 / M 失败 / K 环境跳过"
5. 复制 ${WIN_BUILD}\\lanscreen.exe 到 ${WINDOWS}\\installer\\payload\\lanscreen.exe，
   在 installer 目录执行 "D:\\本机项目\\dev-tools\\nsis\\makensis.exe" lanscreen.nsi

**Android**
set "JAVA_HOME=${JAVAHOME}" && cd ${ANDROID}
- gradlew.bat testDebugUnitTest（必须通过）
- gradlew.bat assembleDebug（必须成功）

记录产物字节数与时间戳。返回 BuildOutcome。`,
});

const build = await builder.ask<BuildOutcome>(
  `请重建两端、跑自测与单测、重打 NSIS 安装包，并记录产物。`,
);

log(`构建：windows=${build.windowsOk} android=${build.androidOk} selftest=${build.selftestTail}`);

// ============ 报告 ============

const verified: string[] = [];
if (seh.buildOk) verified.push("编码器候选 SEH 护栏已加入并编译通过");
if (discovery.buildOk) verified.push("手动 IP 输入 + 网段扫描兜底已实现并编译通过");
if (diag.buildOk) verified.push("接收/发送全链路诊断日志已加入");
if (build.windowsOk) verified.push(`Windows 构建成功（${build.selftestTail}）`);
if (build.androidOk) verified.push("Android 构建成功（含 Jce 修复 + stats 线程修复 + 本轮改动）");

const notCovered: string[] = [
  "小米电视黑屏的真实根因仍未确定——本轮只补了诊断，需测试者用新包复现并回传 lsc.rx/lsc.tx 日志",
  "SEH 护栏无法在本机复现 Vega 8 崩溃，需测试者在其机器上跑自测确认不再退出",
  "网段扫描在真实 Wi-Fi + AP 隔离环境下的命中率需实测",
  "音频、4K、ABR、8h 拷机仍未覆盖",
];

return {
  conclusion: build.windowsOk && build.androidOk
    ? "issue #1 的四项修复已落地并构建成功，诊断日志就位，等待测试者用新包复测黑屏并回传日志。"
    : "部分构建失败，需检查日志后重跑。",
  verified,
  notCovered,
};
