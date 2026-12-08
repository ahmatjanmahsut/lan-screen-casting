/**
 * 黑屏根治：服务端关键帧请求响应 + 时间驱动 IDR + Android 缺片请求
 * 现场证据（本机真机复现，TCL 192.168.100.178）：
 *   首包到达 frag=47/198（前 47 片丢失）
 *   帧缺片超时 frameId=0 missing=164/108/124
 *   lsc.tx: frames=47 keyframe=1（20 秒仅 1 个 IDR）
 * TV 端 FeedbackSender 有 KEYFRAME_REQ（100ms×3 + TCP 回退），服务端无处理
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
  unitTestTail: string;
  artifacts: string[];
}

interface FinalReport {
  conclusion: string;
  verified: string[];
  notCovered: string[];
}

const WIN_BUILD = "D:\\build-staging\\win-build";
const WINDOWS = "lan-screen-casting/windows-client";
const ANDROID = "lan-screen-casting/android-tv-client";
const JAVAHOME = "C:\\Program Files\\Eclipse Adoptium\\jdk-21.0.13.9-hotspot";
const VCVARS = "D:\\本机项目\\dev-tools\\vs-build-tools\\VC\\Auxiliary\\Build\\vcvars64.bat";
const CMAKE = "D:\\本机项目\\dev-tools\\cmake\\bin\\cmake.exe";

// ============ 阶段 1：服务端关键帧响应 ============

phase("服务端：响应 KEYFRAME_REQ + 时间驱动 IDR + 首帧重发");

const serverFix = agent("关键帧服务端工程师", {
  model: "new-provider/cn:deepseek-v4.1-flash",
  system: `你是资深流媒体服务端工程师。修复"电视黑屏"的服务端根因。

**现场证据（已复现，不要质疑）**
1. 电视首包到达时 \`frag=47/198\` —— 前 47 个分片在接收端就绪前已发出。
2. \`帧缺片超时 frameId=0 missing=164/108/124\` —— 首个 IDR 从未组装成功。
3. \`lsc.tx: frames=47 pkts=1807 keyframe=1\` —— 20 秒仅 1 个关键帧。
4. Android 端 \`FeedbackSender\` 已有 KEYFRAME_REQ（UDP 47824，100ms 重发 3 次 + TCP 回退）。
5. **服务端 \`FeedbackReceiver\` 完全没有 KEYFRAME_REQ 处理**（grep 无命中）。
6. 编码器 GOP 按帧数配置（\`gopFrames()=fps*gopMs/1000\`），但桌面静止时 fps 降到 2，
   60 帧 GOP = 30 秒 —— 丢一次 IDR 就要黑屏半分钟。

**修复要求**

A. **响应 KEYFRAME_REQ**（net/FeedbackReceiver.cpp/.h）
- 解析 FEEDBACK_TYPE_KEYFRAME（协议定义见 shared-protocol / Protocol.h），
  通过回调通知 SessionOrchestrator/EncoderWorker
- EncoderWorker 增加 \`requestKeyframe()\`：设置"下一帧强制 IDR"标志，编码时传给 \`IEncoder::submitFrame(..., forceKeyframe=true)\`
- 日志：\`lsc.tx: 收到 KEYFRAME_REQ reason=<n> → 强制 IDR\`，同一秒内合并重复请求
- 若当前会话没有编码器（未开始串流），忽略但记一行

B. **时间驱动 IDR**（encode/EncoderWorker.cpp）
- 编码循环里检查墙钟：距上次 IDR 超过 \`keyframeIntervalMs\`（默认 1000ms，可配）→ 强制 IDR
- 这样与 fps 无关，静止画面也能每秒恢复一次
- 日志只在真的插入时打：\`lsc.tx: 时间驱动 IDR（距上次 <ms>ms）\`，每秒最多一行

C. **首帧冗余**（net/StreamSender.cpp 或 EncoderWorker）
- 会话开始后的前 3 个关键帧，每个重复发送 2 次（同一 frameId 或递增均可，
  但接收端靠 RETRANSMIT 语义会去重；优先用"连续 3 个 IDR 帧"而不是重复同一帧）
- 目的：即使前 1-2 个 IDR 在接收端就绪前丢失，第 3 个仍能解码
- 实现方式建议：STREAM_START 后强制连续 3 帧 IDR（间隔 100ms）

D. **不要改协议线上格式**，不要动加密与头结构。

**构建与验证**
- taskkill /IM lanscreen.exe /F（忽略失败）
- call "${VCVARS}"
- "${CMAKE}" --build ${WIN_BUILD} --config Release 必须成功
- 跑 ${WIN_BUILD}\\lsc_selftest.exe：0 失败

返回 StageOutcome。`,
});

const server = await serverFix.ask<StageOutcome>(
  `请实现服务端 KEYFRAME_REQ 响应、时间驱动 IDR、首帧三连 IDR，并编译 + 自测通过。项目：${WINDOWS}。`,
);

log(`服务端修复：buildOk=${server.buildOk}`);

// ============ 阶段 2：Android 缺片请求 ============

phase("Android：关键帧缺片时立即请求重发");

const androidFix = agent("关键帧客户端工程师", {
  model: "new-provider/cn:glm-5.3-flash",
  system: `你是资深 Android 流媒体工程师。让电视端在"关键帧缺片"时更积极地请求 IDR。

**现场证据**
- \`lsc.rx: 帧缺片超时 #1 frameId=0 fragCount=198 missing=164\` 后，没有观察到有效的恢复动作
- \`VideoDecoder\` 只在解码异常时每 1s 请求一次；\`StreamReceiver\` 的缺片超时路径没有请求

**要求**
1. \`StreamReceiver\`（media/StreamReceiver.kt）：
   - 当超时的帧 \`keyframe=true\` 时，立即通过回调请求关键帧（reason 用约定值，如 3=首帧缺片）
   - 同一帧最多请求 2 次，间隔 100ms；避免风暴
   - 日志：\`lsc.rx: 关键帧缺片请求 IDR frameId=<n> missing=<n>\`
2. \`PlaybackActivity\`/初始化：进入播放页、注入会话后**先主动请求一次 IDR**，
   不等解码器报错（覆盖"首帧在 socket 就绪前发出"的竞态）
   - 日志：\`lsc.rx: 播放开始，主动请求 IDR\`
3. 不改变协议格式与现有 FeedbackSender 的 3 次重发策略

**编译 + 单测**
set "JAVA_HOME=${JAVAHOME}" && cd ${ANDROID}
- gradlew.bat -Plsc.buildDir=D:\\lsc-build-android :app:testDebugUnitTest :app:assembleDebug
（注意：本机路径含中文，必须带 -Plsc.buildDir，否则测试全 ClassNotFoundException）

返回 StageOutcome。`,
});

const android = await androidFix.ask<StageOutcome>(
  `请让 Android 在关键帧缺片时立即请求 IDR，并在播放开始时主动请求一次；编译 + 单测通过。`,
);

log(`Android 修复：buildOk=${android.buildOk}`);

// ============ 阶段 3：重建 ============

phase("重建两端：Windows 与 APK");

const builder = agent("构建工程师", {
  model: "new-provider/cn:glm-5.3-flash",
  system: `你是构建工程师。重编两端并取证。

**Windows**
1. taskkill /IM lanscreen.exe /F（忽略失败）
2. call "${VCVARS}"
3. "${CMAKE}" --build ${WIN_BUILD} --config Release
4. 跑 ${WIN_BUILD}\\lsc_selftest.exe 并记录"结果：N 通过 / M 失败 / K 环境跳过"
5. 复制 ${WIN_BUILD}\\lanscreen.exe 到 ${WINDOWS}\\installer\\payload\\lanscreen.exe，
   在 installer 目录执行 "${"D:\\本机项目\\dev-tools\\nsis\\makensis.exe"}" lanscreen.nsi

**Android**
set "JAVA_HOME=${JAVAHOME}" && cd ${ANDROID}
- gradlew.bat -Plsc.buildDir=D:\\lsc-build-android :app:testDebugUnitTest :app:assembleDebug
- APK 输出：D:\\lsc-build-android\\outputs\\apk\\debug\\app-debug.apk

记录产物字节数与时间戳。返回 BuildOutcome。`,
});

const build = await builder.ask<BuildOutcome>(
  `请重建两端、跑自测与单测、重打 NSIS 安装包。`,
);

log(`构建：windows=${build.windowsOk} android=${build.androidOk} ${build.selftestTail}`);

const verified: string[] = [];
if (server.buildOk) verified.push("服务端已响应 KEYFRAME_REQ 并加入时间驱动 IDR 与首帧三连 IDR");
if (android.buildOk) verified.push("Android 关键帧缺片请求与播放开始主动请求已加入");
if (build.windowsOk) verified.push(`Windows 构建成功（${build.selftestTail}）`);
if (build.androidOk) verified.push(`Android 构建成功（${build.unitTestTail}）`);

const notCovered: string[] = [
  "真机首帧验证需在修复后重新走一遍（电视 + 服务端）",
  "时间驱动 IDR 的码率开销未量化（静止画面每秒一个 IDR 会增加约 5-10% 码率）",
  "音频、4K、ABR 仍未覆盖",
];

return {
  conclusion: build.windowsOk && build.androidOk
    ? "黑屏根因（关键帧丢失 + 服务端不响应请求 + GOP 按帧计）已修复并构建成功，待真机复验首帧。"
    : "部分构建失败，需检查日志。",
  verified,
  notCovered,
};
