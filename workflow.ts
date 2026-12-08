/**
 * 局域网投屏软件（Windows + Android TV）分工开发工作流
 * 主控：kimi-k3-1；开发：deepseek-v4.1-flash + glm-5.3-flash；交叉复核：互换模型
 */

// ============ 类型定义 ============

interface ToolchainStatus {
  /** 各工具链是否就绪及路径 */
  androidSdk: string;
  vsBuildTools: string;
  cmake: string;
  nsis: string;
  vcpkg: string;
  /** 安装日志摘要 */
  notes: string[];
}

interface ArchitecturePlan {
  /** 系统架构描述 */
  overview: string;
  /** 模块划分 */
  modules: string[];
  /** 关键接口定义 */
  interfaces: string;
  /** 协议设计 */
  protocol: string;
  /** 技术选型理由 */
  techChoices: string;
}

interface ModuleResult {
  /** 模块名称 */
  module: string;
  /** 写入的文件列表 */
  files: string[];
  /** 实现摘要 */
  summary: string;
  /** 自测情况 */
  selfTest: string;
}

interface CodeReview {
  /** 被复核模块 */
  module: string;
  /** 发现的问题 */
  issues: string[];
  /** 是否通过 */
  approved: boolean;
  /** 复核证据 */
  evidence: string;
}

interface BuildResult {
  /** 构建目标 */
  target: string;
  /** 是否成功 */
  success: boolean;
  /** 输出产物路径 */
  artifacts: string[];
  /** 构建日志尾部 */
  logTail: string;
}

interface TestReport {
  /** 测试名称 */
  name: string;
  /** 通过/失败 */
  passed: boolean;
  /** 证据（日志/截图路径） */
  evidence: string;
}

interface DesignDoc {
  /** 文档路径 */
  path: string;
  /** 章节清单 */
  sections: string[];
}

interface FinalReport {
  /** 结论：是否完成全部需求 */
  conclusion: string;
  /** 交付物清单 */
  deliverables: string[];
  /** 已验证项 */
  verified: string[];
  /** 未覆盖项 */
  notCovered: string[];
}

// ============ 常量 ============

const PROJECT_ROOT = "lan-screen-casting";
const TOOLS_DIR = "dev-tools";
const ANDROID_SDK_DIR = `${TOOLS_DIR}/android-sdk`;
const VCPKG_DIR = `${TOOLS_DIR}/vcpkg`;

// ============ 阶段 1：工具链安装 ============

phase("工具链安装：下载并安装 Android SDK、VS Build Tools、Qt、CMake、NSIS");

const toolchainInstaller = agent("工具链安装工程师", {
  model: "new-provider/cn:deepseek-v4.1-flash",
  system: `你是 Windows 平台资深构建工程师。任务：在 D:\\本机项目\\lan-screen-casting\\dev-tools 目录下现场下载并安装以下工具链，全部使用便携/本地路径，不污染系统 PATH：
1. Android SDK：下载 commandlinetools-win-11076708_latest.zip（https://dl.google.com/android/repository/commandlinetools-win-11076708_latest.zip），解压到 ${ANDROID_SDK_DIR}，用 sdkmanager 安装 platform-tools、platforms;android-35、build-tools;35.0.0、system-images;android-35;android-tv;x86_64、emulator。接受所有 license。
2. VS Build Tools：下载 https://aka.ms/vs/17/release/vs_BuildTools.exe，静默安装 C++ 生成工具（Microsoft.VisualStudio.Component.VC.Tools.x86.x64）和 Windows 11 SDK（Microsoft.VisualStudio.Component.Windows11SDK.22621），安装路径 ${TOOLS_DIR}/vs-build-tools。
3. CMake：下载便携版 zip（https://github.com/Kitware/CMake/releases/download/v3.30.0/cmake-3.30.0-windows-x86_64.zip），解压到 ${TOOLS_DIR}/cmake。
4. NSIS：下载 https://prdownloads.sourceforge.net/nsis/nsis-3.10-setup.exe，静默安装到 ${TOOLS_DIR}/nsis。
5. vcpkg：git clone https://github.com/microsoft/vcpkg.git 到 ${VCPKG_DIR}，执行 bootstrap-vcpkg.bat。
6. Qt 6：用 pip 安装 aqtinstall，然后用 aqt 安装 Qt 6.7.2 windows desktop win64_msvc2022_64 到 ${TOOLS_DIR}/Qt。

每装完一个工具，验证其可执行文件存在。返回 ToolchainStatus，记录每个工具的绝对路径和安装日志摘要。若某工具下载失败，重试 2 次；仍失败则在 notes 中说明并继续装其他的。所有下载用 curl 或 PowerShell Invoke-WebRequest。工作目录：D:\\本机项目。`,
});

const toolchain = await toolchainInstaller.ask<ToolchainStatus>(
  `请在 D:\\本机项目\\${TOOLS_DIR} 下安装全部工具链。下载前先创建目录。安装完成后，把 Android SDK、VS Build Tools、CMake、NSIS、vcpkg、Qt 的绝对路径写入 ToolchainStatus。验证方法：检查关键 exe 文件存在（sdkmanager.bat、cl.exe、cmake.exe、makensis.exe、vcpkg.exe、qmake.exe）。`,
);

log(`工具链安装完成：${JSON.stringify(toolchain.notes)}`);

// ============ 阶段 2：架构设计 ============

phase("架构设计：系统架构、模块划分、协议设计");

const architect = agent("架构师", {
  model: "new-provider/cn:deepseek-v4.1-flash",
  system: `你是资深流媒体与跨平台架构师。为局域网投屏软件做完整架构设计，目标：让局域网内所有 Android TV 成为 Windows 笔记本的附属屏幕，功能对标并超越网易 UU 远程桌面。要求：
1. 系统架构：清晰划分 Windows 服务端（采集、编码、串流、设备管理）与 Android TV 客户端（发现、解码、渲染、输入回传）。
2. 功能模块清单：每个客户端的完整模块列表。
3. 发现与配对：Android TV 主动扫描局域网网段，发现 Windows 客户端并完成配对握手（含安全认证）。
4. 权限确认：Windows 端收到连接请求后弹出用户确认，同意后自动注册 TV 为附属屏幕。
5. 多屏管理：多台附属屏幕的显示、布局、独立配置。
6. 状态监控：连接状态监控、心跳、异常断线重连。
7. 画质调节：码率、分辨率、帧率可调，预设档位 + 自定义。
8. 硬件解码：Windows 端 NVENC/AMF/QSV 编码，Android TV MediaCodec 硬件解码，保障 1080p60 流畅。
9. 超越 UU 的差异化：明确列出功能、性能、体验上的超越点。

输出 ArchitecturePlan，包含系统架构图（ASCII）、模块划分、协议设计（消息格式、状态机）、技术选型理由。用中文。`,
});

let plan = await architect.ask<ArchitecturePlan>(
  `请完成完整架构设计。项目目录：${PROJECT_ROOT}。技术要求：Windows 端用 Qt 6 + C++ + CMake + vcpkg；Android TV 端用 Kotlin + Gradle；协议用私有二进制 over TCP/UDP；编码 H.264/H.265；必须支持硬件编解码。`,
);

log(`架构设计完成，模块数：${plan.modules.length}`);

// ============ 阶段 3：架构独立复核 ============

phase("架构复核：请没看过方案的人再审一遍");

const archReviewer = agent("架构复核员", {
  model: "new-provider/cn:glm-5.3-flash",
  system: `你是独立的架构评审专家，只读复核，不写代码。对架构设计文档做批判性审查：找出设计缺陷、安全隐患、协议漏洞、性能瓶颈、与需求（局域网投屏、附属屏幕、多屏管理、硬件编解码）不符之处。逐条列出问题并给出修改建议。用中文。`,
});

const archReview = await archReviewer.ask<CodeReview>(
  `请复核以下架构设计：${JSON.stringify(plan)}。对照需求：1)系统架构及组件划分 2)功能模块清单 3)TV主动扫描+配对握手 4)Windows权限确认 5)多屏布局管理 6)连接监控与异常处理 7)画质码率分辨率可调 8)硬件解码。找出所有问题，给出 approved 结论。`,
);

if (!archReview.approved) {
  log(`架构复核发现问题：${JSON.stringify(archReview.issues)}`);
  // 让架构师根据复核意见修订
  const revisedPlan = await architect.ask<ArchitecturePlan>(
    `复核发现以下问题：${JSON.stringify(archReview.issues)}。请修订架构设计，输出完整的修订版 ArchitecturePlan。`,
  );
  plan = revisedPlan;
}

// ============ 阶段 4：并行开发 ============

phase("并行开发：协议库、Windows 客户端、Android TV 客户端");

// 协议库（共享）
const devProtocol = agent("协议库开发-deepseek", {
  model: "new-provider/cn:deepseek-v4.1-flash",
  system: `你是资深 C++/Kotlin 开发工程师。在 ${PROJECT_ROOT}/shared-protocol 目录下实现共享协议库，包含：
1. 协议消息定义（发现、配对、认证、视频流、控制信令、心跳、画质调节）
2. 消息编解码（C++ 头文件 + Kotlin data class，二进制序列化）
3. mDNS/NSD 服务发现协议
4. 安全配对握手（PIN 码 + 密钥交换）
按架构设计：${JSON.stringify(plan)}。写完整的可编译代码 + 单元测试。用中文注释。`,
});

// Windows 客户端 - 核心采集编码模块
const devWindowsCore = agent("Windows核心开发-deepseek", {
  model: "new-provider/cn:deepseek-v4.1-flash",
  system: `你是资深 Windows C++ 开发工程师。在 ${PROJECT_ROOT}/windows-client 目录下实现 Windows 客户端核心模块：
1. Desktop Duplication API 屏幕采集（支持多显示器）
2. H.264/H.265 硬件编码（NVENC/AMF/QSV，自动检测）
3. 网络串流服务器（TCP 控制 + UDP 视频流）
4. mDNS 服务广播
5. 设备管理与配对确认 UI（Qt Widgets 弹窗）
6. 多附属屏幕管理（虚拟显示驱动或扩展屏注册）
按架构设计：${JSON.stringify(plan)}。使用 Qt 6 + CMake + vcpkg。写完整可编译代码。用中文注释。`,
});

// Android TV 客户端
const devAndroidTV = agent("AndroidTV开发-glm", {
  model: "new-provider/cn:glm-5.3-flash",
  system: `你是资深 Android TV 开发工程师。在 ${PROJECT_ROOT}/android-tv-client 目录下实现 Android TV 客户端：
1. NSD 局域网扫描，发现 Windows 客户端
2. 配对握手 UI（TV 端大按钮、遥控器友好）
3. MediaCodec H.264/H.265 硬件解码
4. SurfaceView/TextureView 低延迟渲染
5. 画质设置界面（码率、分辨率、帧率）
6. 连接状态监控与自动重连
7. 遥控器/手柄输入回传（可选）
按架构设计：${JSON.stringify(plan)}。使用 Kotlin + Gradle Wrapper。写完整可编译代码。用中文注释。`,
});

const [protocolResult, windowsResult, androidResult] = await Promise.all([
  devProtocol.ask<ModuleResult>(`实现共享协议库。项目目录：${PROJECT_ROOT}/shared-protocol。`),
  devWindowsCore.ask<ModuleResult>(`实现 Windows 客户端核心模块。项目目录：${PROJECT_ROOT}/windows-client。`),
  devAndroidTV.ask<ModuleResult>(`实现 Android TV 客户端。项目目录：${PROJECT_ROOT}/android-tv-client。`),
]);

log(`开发完成：协议库 ${protocolResult.files.length} 文件，Windows ${windowsResult.files.length} 文件，Android TV ${androidResult.files.length} 文件`);

// ============ 阶段 5：交叉复核 ============

phase("交叉复核：换模型复核对方代码");

const reviewWindows = agent("复核-glm", {
  model: "new-provider/cn:glm-5.3-flash",
  system: `你是资深代码评审专家，只读复核，不改任何文件。审查 Windows 客户端 C++ 代码：找出缺陷、内存泄漏、线程安全问题、协议不一致、与架构设计偏差。逐条列出。用中文。`,
});

const reviewAndroid = agent("复核-deepseek", {
  model: "new-provider/cn:deepseek-v4.1-flash",
  system: `你是资深代码评审专家，只读复核，不改任何文件。审查 Android TV 客户端 Kotlin 代码：找出缺陷、性能问题、协议不一致、与架构设计偏差。逐条列出。用中文。`,
});

const reviewProtocol = agent("复核-glm-2", {
  model: "new-provider/cn:glm-5.3-flash",
  system: `你是资深代码评审专家，只读复核，不改任何文件。审查共享协议库代码：找出编解码缺陷、协议设计漏洞、跨平台不一致。逐条列出。用中文。`,
});

const [rWindows, rAndroid, rProtocol] = await Promise.all([
  reviewWindows.ask<CodeReview>(`复核 Windows 客户端实现：${JSON.stringify(windowsResult)}`),
  reviewAndroid.ask<CodeReview>(`复核 Android TV 客户端实现：${JSON.stringify(androidResult)}`),
  reviewProtocol.ask<CodeReview>(`复核共享协议库实现：${JSON.stringify(protocolResult)}`),
]);

const allIssues = [...rWindows.issues, ...rAndroid.issues, ...rProtocol.issues];
log(`交叉复核完成，共发现 ${allIssues.length} 个问题`);

// ============ 阶段 6：修复循环 ============

if (allIssues.length > 0) {
  phase("问题修复：根据复核意见修复代码");

  const fixer = agent("修复工程师-deepseek", {
    model: "new-provider/cn:deepseek-v4.1-flash",
    system: `你是资深开发工程师，负责根据代码评审意见修复缺陷。逐条修复，保持代码风格一致。用中文注释。`,
  });

  await fixer.ask(`请修复以下问题：${JSON.stringify(allIssues)}。涉及文件：${JSON.stringify([...windowsResult.files, ...androidResult.files, ...protocolResult.files])}。修复后确认每个问题都已解决。`);
}

// ============ 阶段 7：构建门禁 ============

phase("构建门禁：编译 Windows 客户端与 Android TV APK");

const builder = agent("构建工程师-glm", {
  model: "new-provider/cn:glm-5.3-flash",
  system: `你是资深构建工程师。在 ${PROJECT_ROOT} 目录下：
1. 用 vcpkg 安装 Windows 依赖（如 protobuf、libdatachannel 等，根据协议库代码确定）
2. 用 CMake + VS Build Tools 编译 Windows 客户端，生成 Release 版本 exe
3. 用 NSIS 打包 Windows 客户端为安装包
4. 用 Gradle Wrapper 编译 Android TV 客户端，生成 APK
5. 验证构建产物存在且可执行
工具链路径：${JSON.stringify(toolchain)}。构建失败时修复 CMakeLists.txt 或 build.gradle 中的配置问题。返回 BuildResult。`,
});

const buildResult = await builder.ask<BuildResult>(
  `请构建整个项目。Windows 端用 CMake 配置 Release 构建并编译，然后用 NSIS 打包。Android 端用 gradlew assembleRelease。验证产物存在。`,
);

if (!buildResult.success) {
  log(`构建失败：${buildResult.logTail}`);
  // 让构建工程师修复
  const buildFix = await builder.ask<BuildResult>(
    `构建失败，日志：${buildResult.logTail}。请修复构建配置并重新构建。`,
  );
  buildResult.success = buildFix.success;
  buildResult.artifacts = buildFix.artifacts;
}

// ============ 阶段 8：Android 模拟器部署与测试 ============

phase("模拟器测试：部署 APK 到 Android TV 模拟器并验证");

const emulatorTester = agent("模拟器测试工程师", {
  model: "new-provider/cn:deepseek-v4.1-flash",
  system: `你是 Android 测试工程师。使用 Android SDK 工具：
1. 用 avdmanager 创建 Android TV 模拟器（system-images;android-35;android-tv;x86_64），命名为 TV_Test
2. 启动模拟器
3. 用 adb 安装构建好的 APK
4. 启动应用，验证能正常显示 UI
5. 用 adb 截图保存到 ${PROJECT_ROOT}/test-screenshots/
工具链路径：${JSON.stringify(toolchain)}。返回 TestReport。`,
});

const emulatorTest = await emulatorTester.ask<TestReport>(
  `请创建 Android TV 模拟器，安装 ${JSON.stringify(buildResult.artifacts)} 中的 APK，启动应用并截图验证 UI 正常显示。`,
);

// ============ 阶段 9：协议修复与真机测试循环 ============

phase("修复配对协议 bug");

const protocolFixer = agent("协议修复工程师-deepseek", {
  model: "new-provider/cn:deepseek-v4.1-flash",
  system: `你是资深 C++/网络协议工程师。修复 Windows 服务端与 Android 客户端之间的配对握手 bug。

**已确诊的问题**：Windows 端 ControlServer.cpp 的 handlePlainMessage 中，PairConfirm 和 AuthReq 被要求必须加密，但配对握手（ECDH 密钥交换）在 Hello 阶段未完成，导致手机端发送 PairConfirm 时被直接拒绝（sendError），Windows 端不弹出配对确认对话框。

**修复目标**：
1. 修改 Windows 端代码，让配对流程正确完成 ECDH 密钥交换后再要求加密
2. 或者允许 PairConfirm 在完成密钥交换前以明文方式处理（仅限配对阶段）
3. 确保 Windows 端收到配对请求后正确弹出 ConsentDialog 确认窗口

**约束**：
- 项目目录：${PROJECT_ROOT}
- Windows 端源码：${PROJECT_ROOT}/windows-client/src/
- Android 端源码：${PROJECT_ROOT}/android-tv-client/app/src/main/java/
- 协议定义：${PROJECT_ROOT}/shared-protocol/
- 修复后重新编译 Windows 服务端（用 CMake + VS Build Tools，Release 模式）
- 重新编译 Android APK（用 Gradle Wrapper，JDK 21）

返回 ModuleResult，说明修复了哪些文件、重新编译的结果。`,
});

const fixResult = await protocolFixer.ask<ModuleResult>(
  `请修复配对协议 bug。先阅读 Windows 端 ControlServer.cpp 的 handlePlainMessage 和 handleEncryptedMessage，理解当前配对流程。然后阅读 Android 端 ControlClient.kt 的配对流程。找出为什么 ECDH 握手没有完成，或者为什么 PairConfirm 被错误地要求加密。修复后重新编译 Windows 服务端和 Android APK。`,
);

log(`协议修复完成：${JSON.stringify(fixResult.files)}`);

phase("真机测试：手机连接 Windows 服务端");

const phoneTester = agent("真机测试工程师-glm", {
  model: "new-provider/cn:glm-5.3-flash",
  system: `你是 Android 测试工程师。使用真实手机（通过 USB ADB 连接，设备 ID 由 adb devices 获取）执行端到端测试：

1. 确认 Windows 服务端已启动（D:\\build-staging\\win-build\\lanscreen.exe）
2. 用 ADB 在手机上安装修复后的 APK：C:\\Users\\ahmatjan\\android-platform-tools\\adb.exe install -r ${PROJECT_ROOT}/android-tv-client/app/build/outputs/apk/debug/app-debug.apk
3. 启动应用：C:\\Users\\ahmatjan\\android-platform-tools\\adb.exe shell am start -n com.lanscreen.tv/.ui.MainActivity
4. 在手机上点击"扫描设备"，验证能发现 Windows 服务端
5. 点击发现的 PC 设备，进入配对画面
6. 验证 Windows 端弹出配对确认对话框
7. 在 Windows 端点击"允许"
8. 验证配对成功，视频流开始传输
9. 用 adb exec-out screencap -p 截图保存到 ${PROJECT_ROOT}/test-screenshots/
10. 生成测试报告

ADB 可执行文件路径：C:\\Users\\ahmatjan\\android-platform-tools\\adb.exe。
如果测试失败，记录失败现象和日志，返回 TestReport（passed=false，evidence 包含日志和截图路径）。`,
});

const phoneTest = await phoneTester.ask<TestReport>(
  `请执行真机端到端测试。先用 adb devices 确认手机已连接，然后按步骤执行。如果配对失败或 Windows 端无反应，记录详细现象。`,
);

// ============ 阶段 10：设计方案文档 ============

phase("设计文档：输出完整设计方案与验收标准");

const docWriter = agent("文档工程师-deepseek", {
  model: "new-provider/cn:deepseek-v4.1-flash",
  system: `你是资深技术文档工程师。在 ${PROJECT_ROOT}/docs 目录下编写完整设计方案文档，包含：
1. 系统架构及客户端与服务端组件划分
2. 各客户端功能模块清单
3. Android TV 主动扫描与配对握手流程（含时序图）
4. Windows 权限确认机制
5. 多台附属屏幕显示与布局管理
6. 连接状态监控与异常处理策略
7. 画质、码率、分辨率可调选项设置方式
8. 硬件解码实现思路
9. 与网易 UU 远程桌面的差异化对比与超越点
10. 完整开发流程
11. 验收标准（功能、性能、兼容性指标）

参考架构设计：${JSON.stringify(plan)}，实际实现：${JSON.stringify([protocolResult, windowsResult, androidResult])}，测试结果：${JSON.stringify([emulatorTest, phoneTest])}。用 Markdown 格式，中文撰写。`,
});

const designDoc = await docWriter.ask<DesignDoc>(
  `请编写完整设计方案文档，保存到 ${PROJECT_ROOT}/docs/design-specification.md。`,
);

// ============ 最终报告 ============

const verified: string[] = [];
if (buildResult.success) verified.push("Windows 客户端与 Android TV APK 构建成功");
if (emulatorTest.passed) verified.push("Android TV 模拟器部署与 UI 验证通过");
if (phoneTest.passed) verified.push("真机端到端发现→配对→投屏流程验证通过");

const notCovered: string[] = [];
if (!buildResult.success) notCovered.push("构建未成功，无法验证产物");
if (!emulatorTest.passed) notCovered.push("模拟器测试未通过或未执行");
if (!phoneTest.passed) notCovered.push("真机测试未通过或未执行");
notCovered.push("真实硬件（NVENC/AMF/QSV 编码器、Android TV 硬件解码）需真机验证");
notCovered.push("多屏管理与画质调节的完整交互需手动验收");

return {
  conclusion: buildResult.success && phoneTest.passed
    ? "项目开发完成，构建、真机测试均通过。等待主模型最终验收。"
    : "项目开发完成，但部分验证未通过，需主模型裁决。",
  deliverables: [
    `设计方案文档：${designDoc.path}`,
    ...buildResult.artifacts,
    `项目源码：${PROJECT_ROOT}`,
  ],
  verified,
  notCovered,
};
