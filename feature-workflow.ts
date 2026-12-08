/**
 * LanScreen 剩余项推进：采集回退链 → 首帧 → 配对页/多屏 → 音频 → 性能与 4K
 * 主控：kimi-k3-1；执行：deepseek-v4.1-flash + glm-5.3-flash
 * 关键事实：RDP 会话下 DXGI DuplicateOutput 返回 80070005；GDI BitBlt 实测可采集真实画面
 */

interface BuildOutcome {
  windowsOk: boolean;
  androidOk: boolean;
  selftestTail: string;
  artifacts: string[];
  logTail: string;
}

interface CaptureFix {
  files: string[];
  backendChain: string;
  buildOk: boolean;
  selftestOk: boolean;
  evidence: string;
}

interface FrameCheck {
  installed: boolean;
  launched: boolean;
  paired: boolean;
  firstFrame: boolean;
  backend: string;
  brightness: number;
  screenshot: string;
  evidence: string;
  failure: string;
}

interface ScreenCheck {
  screens: number;
  details: string[];
  evidence: string;
  passed: boolean;
}

interface AudioOutcome {
  windowsEncode: boolean;
  androidPlayback: boolean;
  packetsObserved: boolean;
  evidence: string;
  failure: string;
}

interface PerfOutcome {
  fps: number;
  latencyMs: number;
  bitrateKbps: number;
  resolution: string;
  fourKAvailable: boolean;
  evidence: string;
}

interface FinalReport {
  conclusion: string;
  verified: string[];
  notCovered: string[];
}

const ADB = "C:\\Users\\ahmatjan\\android-platform-tools\\adb.exe";
const TV = "192.168.100.178:5555";
const PHONE_USB = "KJCA5H456LN7F6NR";
const PHONE_WIFI = "192.168.100.242:5556";
const WIN_BUILD = "D:\\build-staging\\win-build";
const WIN_EXE = `${WIN_BUILD}\\lanscreen.exe`;
const ANDROID = "lan-screen-casting/android-tv-client";
const WINDOWS = "lan-screen-casting/windows-client";
const TV_GUIDE = "lan-screen-casting/docs/tv-install-guide.md";
const JAVAHOME = "C:\\Program Files\\Eclipse Adoptium\\jdk-21.0.13.9-hotspot";
const VCVARS = "D:\\本机项目\\dev-tools\\vs-build-tools\\VC\\Auxiliary\\Build\\vcvars64.bat";
const CMAKE = "D:\\本机项目\\dev-tools\\cmake\\bin\\cmake.exe";
const NSIS = "D:\\本机项目\\dev-tools\\nsis\\makensis.exe";

// ============ 阶段 1：采集回退链 ============

phase("采集回退链：DXGI 失败时自动切 GDI 并支持自愈");

const captureDev = agent("采集回退工程师", {
  model: "new-provider/cn:deepseek-v4.1-flash",
  system: `你是资深 Windows 图形采集工程师。为 LanScreen 实现采集回退链。

**已知事实（已实测，不要质疑）**
1. 当前 Windows 会话是 RDP（\`qwinsta\` 显示 rdp-tcp#1），显示适配器含 Microsoft Remote Display Adapter。
2. DXGI \`DuplicateOutput\` 返回 80070005（E_ACCESSDENIED），日志见 %APPDATA%\\LanScreen\\logs\\lanscreen.log。
3. 用 PowerShell GDI \`CopyFromScreen\` 在同一会话能采到真实桌面（亮度总和 477120，非黑屏）。

**实现要求**
1. 新增 \`src/capture/GdiDisplaySource.{h,cpp}\`：
   - 用 GetDC(NULL) + CreateCompatibleDC/BitBlt 抓主屏 BGRA；
   - 支持指定区域（用于多显示器裁剪）与固定帧率节流；
   - 输出统一的 \`CapturedFrame\`（BGRA），交给现有 FramePipeline 转 NV12，不要自己写转换。
2. 修改 \`src/capture/CaptureEngine.cpp\`（或 DxgiDisplaySource 的上层调用点）实现回退链：
   - 首选 DXGI；
   - 当 \`DuplicateOutput\` 返回 E_ACCESSDENIED 或连续 3 帧超时 → 切换到 GDI；
   - 切换时写日志 INFO（含原因码）并保留"每 10 秒尝试恢复 DXGI"的轻量探测（失败不刷屏，最多每 10 秒一行）。
3. 采集后端状态要可观测：暴露 \`currentBackend()\` 返回 "DXGI"/"GDI"/"NONE"，
   并在 \`MainWindow\` 状态栏/托盘提示中显示（例如"采集：GDI（RDP 会话）"）。
4. 修复 \`FfmpegEncoder.cpp\` 的 AMF preset 错误：NVENC 的 \`p1\` 不能用于 h264_amf/hevc_amf，
   改为按编码器分支设置（AMF 用 \`speed\`/\`balanced\`/\`quality\`；QSV 用 \`veryfast\` 等）。
5. 不允许破坏现有自测。

**构建与验证**
- 编译：先 \`call "${VCVARS}"\`，再 \`"${CMAKE}" --build ${WIN_BUILD} --config Release\`（构建前 taskkill /IM lanscreen.exe /F）
- 自测：\`${WIN_BUILD}\\lsc_selftest.exe\` 必须 0 失败
- 单元级验证：在自测里增加"GDI 采集能返回非全黑帧"的检查（采样若干像素求和非 0）

返回 CaptureFix。`,
});

const capFix = await captureDev.ask<CaptureFix>(
  `请实现采集回退链（DXGI→GDI）+ 自愈探测 + 后端状态可观测 + AMF preset 修复，并编译与自测通过。项目：${WINDOWS}，构建目录：${WIN_BUILD}。`,
);

log(`采集回退：buildOk=${capFix.buildOk} selftestOk=${capFix.selftestOk} chain=${capFix.backendChain}`);

// ============ 阶段 2：Android 线程与状态 ============

phase("Android 修正：状态上报移出主线程并展示采集后端");

const androidFix = agent("Android 稳定性工程师", {
  model: "new-provider/cn:glm-5.3-flash",
  system: `你是资深 Android 工程师。修复 LanScreen TV 端的两个问题。

**问题 1：NetworkOnMainThreadException（已用真机日志确认）**
堆栈：
  android.os.NetworkOnMainThreadException
    at ControlClient.writeSealed(ControlClient.kt:748)
    at ControlClient.sendEncrypted(ControlClient.kt:743)
    at ControlClient.sendStatsReport(ControlClient.kt:665)
    at SessionController.reportStats(SessionController.kt:321)
    at PlaybackActivity.updateStats(PlaybackActivity.kt:476)
    at PlaybackActivity$statsHandler$1.run(PlaybackActivity.kt:108)
原因：stats 定时器跑在主线程 Handler，直接写 socket。
修复：把 STATS_REPORT 发送移到 IO 协程（lifecycleScope/Dispatchers.IO 或 SessionController 内部 scope），
主线程只做 UI 更新；发送失败只记日志，不抛到主线程。

**问题 2：UI 需要展示采集后端与流状态**
- 若 STREAM_CONFIG/STATS 协议里已有后端字段，直接展示；
- 若没有，在 PlaybackActivity 顶部状态条增加"采集：DXGI/GDI"占位（由后续协议扩展填充），
  并确保状态条可隐藏（现有逻辑保留）。

**编译**：set "JAVA_HOME=${JAVAHOME}" && cd ${ANDROID} && gradlew.bat assembleDebug 必须 BUILD SUCCESSFUL。

返回 FixResult 形状（files/rootCause/fix/buildOk/launchOk/evidence）。`,
});

const androidRes = await androidFix.ask<string>(
  `请修复 stats 主线程异常并增加采集后端状态展示，编译通过。项目：${ANDROID}。`,
);

log(`Android 修正完成：${androidRes.slice(0, 120)}`);

// ============ 阶段 3：两端重建 ============

phase("两端重建：Windows Release 与 APK");

const builder = agent("构建工程师", {
  model: "new-provider/cn:glm-5.3-flash",
  system: `你是构建工程师。重编两端并取证。

**Windows**
1. taskkill /IM lanscreen.exe /F（忽略失败）
2. call "${VCVARS}"
3. "${CMAKE}" --build ${WIN_BUILD} --config Release
4. 跑 ${WIN_BUILD}\\lsc_selftest.exe，记录"结果：N 通过，M 失败"
5. 重新打安装包：复制 ${WIN_BUILD}\\lanscreen.exe 到 ${WINDOWS}\\installer\\payload\\lanscreen.exe，
   然后 "${NSIS}" lanscreen.nsi（在 installer 目录）

**Android**
set "JAVA_HOME=${JAVAHOME}" && cd ${ANDROID} && gradlew.bat assembleDebug

两端都必须成功；记录产物字节数与时间戳。

返回 BuildOutcome。`,
});

const build = await builder.ask<BuildOutcome>(
  `请重建两端、跑自测、重打 NSIS 安装包，并记录产物。`,
);

log(`构建：windows=${build.windowsOk} android=${build.androidOk} selftest=${build.selftestTail}`);

// ============ 阶段 4：首帧验证 ============

phase("首帧验证：电视上确认画面真的出现");

const frameTest = agent("首帧验证工程师", {
  model: "new-provider/cn:deepseek-v4.1-flash",
  system: `你是端到端验证工程师。目标：在 TCL 电视上确认 Windows 桌面画面真的显示出来。

**环境**
- ADB：${ADB}；电视：${TV}（TCL，只能用当贝安装，流程见 ${TV_GUIDE}）
- Windows 服务端：${WIN_EXE}；本机 IP 192.168.100.104
- 截图目录：lan-screen-casting/test-screenshots/

**步骤**
1. 启动服务端：taskkill /IM lanscreen.exe /F，然后 start "" "${WIN_EXE}"，确认 netstat 有 0.0.0.0:47821
2. 安装 APK 到电视（当贝流程，按 ${TV_GUIDE} 的坐标注入；若列表未刷新先 force-stop 当贝）
3. 启动应用：${ADB} -s ${TV} shell am start -n com.lanscreen.tv/.ui.MainActivity
4. 若应用停在设备列表：点击扫描（uiautomator dump 找坐标），等 8 秒，点击 PC 项
5. 若进入配对页且显示 6 位码：检查服务端日志是否已 \`HELLO 接受 ... 已配对: true\`（TOFU 已信任会自动认证）
6. 等 15 秒，抓电视截图
7. **首帧判定（必须量化，不能只看"不崩溃"）**：
   - 用 PowerShell 读取截图 1920x1080 每 50px 采样亮度总和；> 200000 视为有画面（全黑接近 0~5000）
   - 再用 Read 工具肉眼确认是桌面画面（有窗口/图标/任务栏），而不是应用 UI 或纯色
8. 同时记录服务端日志尾部（是否出现 采集/编码/推流 相关行）与电视 logcat 中 MediaCodec 输出
9. 记录当前采集后端（GDI 或 DXGI）——服务端日志里应有该行

返回 FrameCheck（firstFrame 以亮度数值 + 肉眼确认双重证据为准）。`,
});

const frame = await frameTest.ask<FrameCheck>(
  `请完成电视首帧验证：启动服务端 → 当贝装 APK → 启动应用 → 扫描配对 → 截图量化亮度 → 确认是否为桌面画面。`,
);

log(`首帧：firstFrame=${frame.firstFrame} backend=${frame.backend} brightness=${frame.brightness}`);

// ============ 阶段 5：配对页与多屏 ============

phase("配对页与多屏：C12/C13 补验 + 两台设备并发");

const multiTest = agent("多屏验证工程师", {
  model: "new-provider/cn:glm-5.3-flash",
  system: `你是多设备验证工程师。完成两项验证。

**A. 配对页 C12/C13 补验（此前标记"无法验证"）**
- 在电视或模拟器上进入配对页，确认：显示 6 位真实配对码（非 XXXXXX）、指纹按 XX-XX-XX-XX 分组、状态胶囊文案正确
- 确认点击"取消"能退出且不崩溃；再次进入能重试
- 截图留证

**B. 多屏并发（至少 2 台）**
- 设备候选（按可用性排序）：电视 ${TV}、手机 ${PHONE_USB} 或 ${PHONE_WIFI}、模拟器 emulator-5554/5556
- 至少让 2 台设备同时完成配对并处于推流状态（电视 + 一台模拟器即可）
- 检查服务端日志出现两条不同的 session 且都进入串流；检查两台设备截图都非全黑
- 若某台设备不可用（离线/无镜像），记录原因并继续用剩下的设备

**要求**：每步截图 + 日志；不允许口头结论。

返回 ScreenCheck。`,
});

const multi = await multiTest.ask<ScreenCheck>(
  `请补验配对页 C12/C13，并完成至少 2 台设备的并发投屏验证。设备：电视 ${TV}、手机/模拟器。`,
);

log(`多屏：screens=${multi.screens} passed=${multi.passed}`);

// ============ 阶段 6：音频链路 ============

phase("音频链路：Windows 采集编码 + TV 解码播放");

const audioDev = agent("音频链路工程师", {
  model: "new-provider/cn:deepseek-v4.1-flash",
  system: `你是资深音视频工程师。实现 LanScreen 的音频链路（当前只有端口与收包，没有编解码与播放）。

**Windows 端**
1. 用 WASAPI loopback 采集系统混音（48kHz 立体声 16bit），无音频设备时静默降级并记日志
2. 编码：优先 Opus（若 vcpkg 的 ffmpeg 含 libopus），否则 AAC（ffmpeg 内置）
3. 复用现有 UDP 47823 与 24B 媒体头（payloadType=3），沿用 audioKey/audioSalt 加密
4. 无音频时不影响视频链路

**Android 端**
1. 收到 audio 帧后解密 → MediaCodec 音频解码（audio/opus 或 audio/mp4a-latm）→ AudioTrack 播放
2. 低延迟配置：AudioTrack 用 PERFORMANCE_MODE_LOW_LATENCY（API 26+），缓冲 ~40ms
3. 设备不支持解码器时禁用音频并提示，不崩溃

**验证**
- 编译两端通过
- 电视上连接成功后：logcat 出现音频解码器创建与首帧播放日志；Windows 日志出现音频采集启动
- 无法验证"是否有声音"时，至少证明：音频包在发、解码器在跑、AudioTrack 在写（用日志与 dumpsys audio 佐证）

返回 AudioOutcome。`,
});

const audio = await audioDev.ask<AudioOutcome>(
  `请实现 Windows 音频采集编码与 Android 音频解码播放，并给出可观测证据。`,
);

log(`音频：win=${audio.windowsEncode} android=${audio.androidPlayback} packets=${audio.packetsObserved}`);

// ============ 阶段 7：性能量化与 4K ============

phase("性能与 4K：放开分辨率上限并量化");

const perfDev = agent("性能工程师", {
  model: "new-provider/cn:glm-5.3-flash",
  system: `你是性能工程师。完成 4K 能力放开与性能量化。

**4K**
1. \`EncoderManager.cpp\` 的容量探测把 maxWidth/maxHeight 写死为 1920x1080 → 改为按硬件能力探测
   （先用 3840x2160 尝试创建编码器，失败则回退 2560x1440/1920x1080，记录实际值）
2. 确认 4K 时码率上限相应提高（如 40Mbps），并保持 1080p 默认

**量化**（在电视会话中测）
1. 帧率：服务端日志/统计里的实际 fps（若没有，增加每秒一行 INFO：fps/码率/发送包数）
2. 端到端延迟：若已有 RTT 统计就用；没有则用"采集时间戳 → 编码完成"近似，并明确标注口径
3. 码率：实际发送字节数/时长
4. 输出一张表：分辨率、fps、码率、延迟（含口径说明）

**要求**：测量数据必须来自真实运行日志，不允许估算后写成实测。

返回 PerfOutcome。`,
});

const perf = await perfDev.ask<PerfOutcome>(
  `请放开 4K 编码上限（带能力探测回退），并在真实会话中量化 fps/码率/延迟。`,
);

log(`性能：fps=${perf.fps} latency=${perf.latencyMs}ms bitrate=${perf.bitrateKbps}kbps res=${perf.resolution}`);

// ============ 最终报告 ============

const verified: string[] = [];
if (capFix.buildOk && capFix.selftestOk) verified.push(`采集回退链已实现并自测通过（${capFix.backendChain}）`);
if (build.windowsOk) verified.push("Windows Release 构建成功");
if (build.androidOk) verified.push("Android APK 构建成功");
if (frame.firstFrame) verified.push(`电视首帧验证通过（采集后端 ${frame.backend}，亮度采样 ${frame.brightness}）`);
if (frame.paired) verified.push("配对握手在真机复验通过");
if (multi.passed) verified.push(`多屏并发验证通过（${multi.screens} 台）`);
if (audio.packetsObserved) verified.push("音频包已端到端流动");
if (audio.androidPlayback) verified.push("TV 端音频解码播放已接入");
if (perf.fps > 0) verified.push(`性能量化：${perf.fps}fps / ${perf.bitrateKbps}kbps / ${perf.resolution}`);

const notCovered: string[] = [];
if (!frame.firstFrame) notCovered.push(`首帧仍未通过：${frame.failure}`);
if (!multi.passed) notCovered.push("多屏并发未完全通过");
if (!audio.windowsEncode) notCovered.push("Windows 音频采集未实现或未验证");
if (!audio.androidPlayback) notCovered.push("TV 端音频播放未实现或未验证");
if (!perf.fourKAvailable) notCovered.push("4K 编码能力未确认（可能受 GPU 限制）");
notCovered.push("8 小时拷机未执行");
notCovered.push("ABR 自适应码率仍未实现");

return {
  conclusion: frame.firstFrame
    ? "投屏闭环打通：电视已显示 Windows 桌面，配对/多屏/音频/性能按项验证。"
    : "采集回退链已实现，但首帧仍未通过，详见 notCovered。",
  verified,
  notCovered,
};
