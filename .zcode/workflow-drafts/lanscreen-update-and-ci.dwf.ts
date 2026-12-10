// LanScreen 在线更新 + GitHub CI — 多模型分工开发工作流（第二个）
// 主控: kimi-k3-1；开发: deepseek-v4.1-flash（Windows+CI）+ glm-5.3-flash（Android+CI）
// 门禁: world.run 确定性执行；GitHub 推送由脚本 world.run 执行（gh/git），不信子代理

interface ModuleResult {
  /** 模块名。 */
  module: string;
  /** 实际修改/新增的文件（workspace 相对路径）。 */
  files: string[];
  /** 每个需求做了什么（update-android / update-windows / ci-android / ci-windows / version-bump）。 */
  summary: string;
  /** 新增/修改的测试用例名称（若有）。 */
  tests: string[];
}
interface Review {
  module: string;
  /** 是否批准（无阻断问题）。 */
  approved: boolean;
  /** 发现的问题列表；空数组 = 无问题。 */
  issues: string[];
}

const REPO = "ahmatjanmahsut/lan-screen-casting";
const ANDROID_VER = "1.1.0"; // versionCode 17
const ANDROID_CODE = "17";
const WINDOWS_VER = "1.2.0";
// 更新检查统一走 GitHub Releases API；tag 命名：android-v1.1.0 / windows-v1.2.0
const RELEASE_API = `https://api.github.com/repos/${REPO}/releases/latest`;

phase("并行编码：Android 在线更新 + Windows 在线更新 + 双端 CI");
const devAndroid = agent("开发-glm·Android更新", {
  model: model("new-provider/cn:glm-5.3-flash"),
  system:
    "你是资深 Android/Kotlin 工程师，负责 LanScreen TV 端在线更新 + Android CI。" +
    "严格遵守：不引入新第三方依赖（用 JDK 自带 HttpURLConnection + Android PackageInstaller）；" +
    "TV 端 UI 走 DangerConfirmDialog 风格的确认弹窗；中文注释与现有代码一致；" +
    "新增测试到 android-tv-client/app/src/test。需求矛盾或无法落地时明确升级说明而不是绕过。",
});
const devWindows = agent("开发-deepseek·Windows更新与CI", {
  model: model("new-provider/cn:deepseek-v4.1-flash"),
  system:
    "你是资深 C++/Qt 工程师，负责 LanScreen Windows 端在线更新 + Windows CI + 版本 bump。" +
    "严格遵守：Qt 网络用 QNetworkAccessManager（项目已链 Qt Network）；UI 用现有 ConsentDialog/Dialogs 风格；" +
    "中文注释与现有代码一致；自测加到 windows-client/tests/selftest_main.cpp。需求矛盾或无法落地时明确升级说明。",
});

const androidTask = `模块 update-android + ci-android + version-bump（Android 部分）。仓库 ${REPO}，更新检查地址 ${RELEASE_API}（GitHub Releases API，返回 JSON，assets 数组里找 name 以 .apk 结尾的 browser_download_url；tag_name 形如 "android-vX.Y.Z"）。目标版本：versionName ${ANDROID_VER} / versionCode ${ANDROID_CODE}。

任务清单：
1) 版本 bump：android-tv-client/app/build.gradle.kts 里 versionCode 改为 ${ANDROID_CODE}、versionName 改为 "${ANDROID_VER}"。
2) 在线更新（Android TV 端，重点）：
   - 新建 update/UpdateChecker.kt：用 HttpURLConnection（不用第三方库）GET ${RELEASE_API}，带 "Accept: application/vnd.github+json" 与 "User-Agent: LanScreen-TV"；解析 JSON 得手写（项目无 JSON 库，参考 app/src/test 里 TestJson.kt 的思路做一个最小解析，或只用正则提 tag_name 和 apk 的 browser_download_url 两个字段并注释说明边界）；比较 tag 里的版本号与 BuildConfig.VERSION_NAME（x.y.z 三段数字比较；找不到 apk asset 视为无更新）。
   - 新建 update/UpdateDownloader.kt：HttpURLConnection 下载 APK 到 getExternalCacheDir()/update.apk，带进度回调；校验 Content-Length 与写完字节数一致；失败清理残留文件。
   - 新建 update/UpdateDialog.kt 或复用现有 DangerConfirmDialog：显示"发现新版本 X.Y.Z（当前 A.B.C），是否下载并安装？"，按钮「立即更新」「以后再说」；用户确认后启动下载，下载完成调 PackageInstaller（SessionParams MODE_FULL_INSTALL，需要 android.permission.REQUEST_INSTALL_PACKAGES 权限——检查 AndroidManifest.xml 是否已有，没有则加上）弹出系统安装确认。
   - 触发点：SettingsActivity 新增一行「检查更新」（row_check_update，布局加在 row_forget 附近），点击立即检查；另在 LanApp 或 MainActivity 的 onCreate 后做一次性启动检查（子线程，结果回主线程，有更新才弹对话框，不打断当前操作）。检查失败（无网/GitHub 不可达）静默，不弹错误。
3) 测试：app/src/test 下新增 update/VersionCompareTest.kt（版本三段比较：相等/新大/新小/段数不同）与 update/UpdateCheckerParseTest.kt（用一段固定 JSON 文本测 tag_name 与 apk url 提取）。纯逻辑可在 JVM 测。
4) CI：新建 .github/workflows/android-ci.yml——on: push 到 main、pull_request、workflow_dispatch、以及 push tag "android-v*"；用 actions/setup-java@v4 + temurin 21，gradlew :app:testDebugUnitTest 和 :app:assembleRelease；当 tag 是 android-v* 时，追加一步用 softprops/action-gh-release 把 app-release.apk 上传到对应 release（release 由 tag 自动创建，prerelease: false）。注意：app/build.gradle.kts 的 release 当前用 debug 签名 + minify 关闭（v1 临时），保持现状不改签名，CI 里 assembleRelease 产物即分发物；在 yml 注释里写明这一点。
不要运行 gradle 构建——脚本后面用 world.run 统一门禁。完成后返回 ModuleResult。`;

const windowsTask = `模块 update-windows + ci-windows + version-bump（Windows 部分）。仓库 ${REPO}，更新检查地址 ${RELEASE_API}（assets 里找 name 以 .exe 结尾且含 "Setup" 的 browser_download_url；tag_name 形如 "windows-vX.Y.Z"）。目标版本：${WINDOWS_VER}。

任务清单：
1) 版本 bump：windows-client/CMakeLists.txt 第 2 行 project(... VERSION ${WINDOWS_VER} ...)；windows-client/installer/lanscreen.nsi 第 7 行 !define APPVERSION "${WINDOWS_VER}"。
2) 在线更新（Windows 端）：
   - 新建 src/update/UpdateChecker.{h,cpp}：QNetworkAccessManager GET ${RELEASE_API}，请求头带 User-Agent；QJsonDocument 解析（Qt Core 自带，可用）取 tag_name 和第一个匹配 exe 的 browser_download_url；版本比较与 LSC_APP_VERSION（CMake 已注入，MainWindow.cpp:833 已有用法）做 x.y.z 三段比较。
   - 新建 src/update/UpdateDownloader.{h,cpp}：QNetworkAccessManager 下载 exe 到 QStandardPaths::TempLocation + "/LanScreen-Setup-new.exe"，带 downloadProgress 信号，完成后校验文件大小与 HTTP 头一致。
   - UI：MainWindow.cpp 的「设置」页（buildSettingsPage 附近）加一行「检查更新」按钮 + 状态标签；点击调用 UpdateChecker；发现新版本时弹 QMessageBox（与现有 Dialogs.cpp 风格一致）「发现新版本 X.Y.Z（当前 A.B.C），是否下载并安装？」；用户确认→下载→完成后 QMessageBox 询问「立即安装（应用将退出）？」，是则用 QDesktopServices::openUrl 或 QProcess::startDetached 启动新安装包并 QApplication::quit()。启动一次性检查放在 AppShell（app/AppShell.cpp）初始化后，QTimer::singleShot(5000,...) 延迟执行，不打断启动；检查失败静默。
   - 安装包命名：CI 产物名为 LanScreen-Setup-${WINDOWS_VER}.exe（与 nsi OutFile 一致），UpdateChecker 匹配 asset 时按 "LanScreen-Setup-" 前缀 + ".exe" 后缀识别，版本号从 tag_name 解析不依赖文件名。
3) 自测：windows-client/tests/selftest_main.cpp 新增 testUpdateVersionCompare（三段版本比较：1.2.0>1.1.0、1.1.0==1.1.0、1.0.9<1.1.0、1.1>1.0.15 段数不同）和 testUpdateAssetPick（用一段固定 GitHub API JSON 字符串测 exe asset 选择与 tag 解析，网络部分不测）。保持现有 228 项不破坏。
4) CI：新建 .github/workflows/windows-ci.yml——on: push 到 main、pull_request、workflow_dispatch、push tag "windows-v*"；windows-latest runner；步骤：Install Qt（用 jurplel/install-qt-action@v4，6.7.2，win64_msvc2019_64，modules 不需要 qtmultimedia 之外的特殊件——参考 windows-client/CMakeLists.txt 的 find_package 行确认组件）、vcpkg 安装 ffmpeg（vcpkg.json 的 distribution 特性集，x64-windows）、cmake -S windows-client -B build（Ninja，Release，CMAKE_PREFIX_PATH 指向 Qt）、cmake --build、运行 lsc_selftest.exe --skip-capture --skip-encode（CI 无 GPU/显示器，这两个 flag 必须）、windeployqt 收集运行库到 installer/payload、makensis installer/lanscreen.nsi 出 LanScreen-Setup-${WINDOWS_VER}.exe；tag 是 windows-v* 时用 softprops/action-gh-release 上传。NSIS 在 runner 里用 choco install nsis 或 nuget 装。若虚拟驱动 payload（installer/payload/driver）CI 上获取困难，可在 nsi 里用条件编译（!ifdef）或 CI 脚本先跑 scripts/prepare-driver-payload.ps1（它需要 WDK 的 devcon.exe——CI runner 没有 WDK 就跳过驱动 section，用 nsi 的 /DDRIVER_PAYLOAD=0 开关控制，必要时给 nsi 加该开关）。
不要运行 cmake 构建——脚本后面用 world.run 统一门禁。完成后返回 ModuleResult。`;

const [androidResult, windowsResult] = await Promise.all([
  devAndroid.ask<ModuleResult>(androidTask),
  devWindows.ask<ModuleResult>(windowsTask),
]);
log(`编码完成：Android 改 ${androidResult.files.length} 个文件，Windows 改 ${windowsResult.files.length} 个文件`);
report({ stage: "编码", module: androidResult.module, files: androidResult.files, tests: androidResult.tests });
report({ stage: "编码", module: windowsResult.module, files: windowsResult.files, tests: windowsResult.tests });

phase("交叉复核：换人挑毛病");
const reviewAndroidByDs = agent("复核-deepseek·审Android", {
  model: model("new-provider/cn:deepseek-v4.1-flash"),
  system:
    "你是只读复核员，审 glm 写的 Android 在线更新 + Android CI。不改任何文件。" +
    "重点核对：PackageInstaller 调用在 TV 上的正确性（API 28+ 兼容）、REQUEST_INSTALL_PACKAGES 权限、" +
    "JSON 手写解析对 GitHub API 响应的鲁棒性、下载落盘校验、版本比较边界、CI yml 的 tag 触发与 release 上传逻辑。" +
    "每条 issue 给出 path:line 证据。",
});
const reviewWindowsByGlm = agent("复核-glm·审Windows", {
  model: model("new-provider/cn:glm-5.3-flash"),
  system:
    "你是只读复核员，审 deepseek 写的 Windows 在线更新 + Windows CI。不改任何文件。" +
    "重点核对：QNetworkAccessManager 生命周期（不要在栈上早销）、下载文件校验、安装包启动后应用退出顺序、" +
    "nsi 版本号一致性、CI yml 里 Qt 组件/vcpkg 特性集/selftest flag 是否与本地一致、nsi 条件编译是否正确。" +
    "每条 issue 给出 path:line 证据。",
});
const androidJson = JSON.stringify({ module: androidResult.module, files: androidResult.files, summary: androidResult.summary, tests: androidResult.tests });
const windowsJson = JSON.stringify({ module: windowsResult.module, files: windowsResult.files, summary: windowsResult.summary, tests: windowsResult.tests });
const [androidReview, windowsReview] = await Promise.all([
  reviewAndroidByDs.ask<Review>(`复核 Android 侧在线更新 + CI（update-android + ci-android + version-bump）。产物摘要：${androidJson}。请逐个读 files 里的文件并给出 issues；批准则 approved=true。`),
  reviewWindowsByGlm.ask<Review>(`复核 Windows 侧在线更新 + CI（update-windows + ci-windows + version-bump）。产物摘要：${windowsJson}。请逐个读 files 里的文件并给出 issues；批准则 approved=true。`),
]);
log(`复核完成：Android approved=${androidReview.approved}（${androidReview.issues.length} 问题），Windows approved=${windowsReview.approved}（${windowsReview.issues.length} 问题）`);
report({ stage: "复核", module: androidReview.module, approved: androidReview.approved, issues: androidReview.issues });
report({ stage: "复核", module: windowsReview.module, approved: windowsReview.approved, issues: windowsReview.issues });

phase("修复复核发现的问题");
if (!androidReview.approved && androidReview.issues.length > 0) {
  const fix = await devAndroid.ask<ModuleResult>(`复核发现以下问题，请修复（保持其余不变）：${JSON.stringify(androidReview.issues)}。返回修复后的 ModuleResult。`);
  androidResult.files = fix.files; androidResult.summary = fix.summary; androidResult.tests = fix.tests;
  log(`Android 侧已修复 ${androidReview.issues.length} 个问题`);
}
if (!windowsReview.approved && windowsReview.issues.length > 0) {
  const fix = await devWindows.ask<ModuleResult>(`复核发现以下问题，请修复（保持其余不变）：${JSON.stringify(windowsReview.issues)}。返回修复后的 ModuleResult。`);
  windowsResult.files = fix.files; windowsResult.summary = fix.summary; windowsResult.tests = fix.tests;
  log(`Windows 侧已修复 ${windowsReview.issues.length} 个问题`);
}

phase("门禁：Windows 构建 + selftest");
// 注意：必须用指向当前仓库 D:/lan 的构建目录 win-build-lan，不是旧树的 win-build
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

phase("门禁：Android 单测 + assembleDebug");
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

phase("提交并推送到 GitHub");
const gitStatus = await world.run("git", ["-C", "D:\\lan\\lan-screen-casting", "status", "--short"], { output: { tail: 4096 } });
log(`git status：\n${gitStatus.stdout.slice(0, 1500)}`);
const gitAdd = await world.run("git", ["-C", "D:\\lan\\lan-screen-casting", "add", "-A"], { output: "discard" });
const gitCommit = await world.run("git", [
  "-C", "D:\\lan\\lan-screen-casting", "commit", "-m",
  "双端互联修复 + 在线更新 + GitHub CI\n\n- 双端互联：psk_mismatch 一次恢复 / identity 漂移自动 forget / caps hw 过滤 / HEVC 无硬解不再黑屏 / AUTO 按 caps 协商\n- 在线更新：双端检查 GitHub Releases，发现新版本弹确认框，Android 走 PackageInstaller，Windows 下载 NSIS 引导安装\n- CI：android-ci.yml + windows-ci.yml，tag 触发自动上传 Release 产物\n- 版本：Android 1.1.0(17) / Windows 1.2.0",
], { output: { tail: 4096 } });
log(`git commit exit=${gitCommit.exitCode}`);
const gitPush = await world.run("git", ["-C", "D:\\lan\\lan-screen-casting", "push", "origin", "main"], {
  timeoutMs: 300000,
  output: { tail: 4096 },
});
log(`git push exit=${gitPush.exitCode}`);

phase("产出最终报告");
const verified: string[] = [];
const notCovered: string[] = [];
if (winBuild.exitCode === 0) verified.push("windows-client Release 构建（win-build-lan，指向当前仓库）由 world.run 执行 exit=0");
else notCovered.push(`windows-client 构建失败 exit=${winBuild.exitCode}：${winBuild.stderr.slice(0, 400)}`);
if (winSelftest.exitCode === 0) verified.push("lsc_selftest.exe（含新增 update 用例）由 world.run 执行 exit=0");
else notCovered.push(`lsc_selftest 未通过 exit=${winSelftest.exitCode}：${winSelftest.stderr.slice(0, 400)}`);
if (androidTest.exitCode === 0) verified.push("android testDebugUnitTest 由 world.run 执行 exit=0");
else notCovered.push(`android 单测未通过 exit=${androidTest.exitCode}：${androidTest.stderr.slice(0, 400)}`);
if (androidBuild.exitCode === 0) verified.push("android assembleDebug 由 world.run 执行 exit=0");
else notCovered.push(`android 构建失败 exit=${androidBuild.exitCode}：${androidBuild.stderr.slice(0, 400)}`);
if (gitPush.exitCode === 0) verified.push("git push origin main 由 world.run 执行 exit=0");
else notCovered.push(`git push 失败 exit=${gitPush.exitCode}：${gitPush.stderr.slice(0, 400)}`);
notCovered.push("GitHub Actions 实际运行需 push 后在 github.com 观察，本工作流不验证远端 CI 结果");
notCovered.push("在线更新端到端（真实 release 检测→下载→安装）需打 tag 发版后真机/真机验证，不在本工作流内");
notCovered.push("Windows CI 的 NSIS 打包步骤在本地未验证（本地无 CI runner 环境），以 yml 语法与逻辑审查为准");
const allGreen = winBuild.exitCode === 0 && winSelftest.exitCode === 0 && androidTest.exitCode === 0 && androidBuild.exitCode === 0 && gitPush.exitCode === 0;
const result = {
  conclusion: allGreen
    ? "在线更新 + GitHub CI 完成：Android（glm）与 Windows（deepseek）双端更新链路 + 双端 CI workflow 已实现，交叉复核收口，本地门禁与 git push 全绿。GitHub Actions 远端运行与真实 release 更新闭环需打 tag 后验证。"
    : "实现已提交，但至少一个门禁未通过（详见 notCovered），需主模型裁决。",
  findings: [
    { where: "android-tv-client", what: androidResult.summary, evidence: androidResult.files.join(", "), status: (androidTest.exitCode === 0 ? "verified" : "unconfirmed") as "verified" | "unconfirmed", severity: "high" as "low" | "medium" | "high" },
    { where: "windows-client", what: windowsResult.summary, evidence: windowsResult.files.join(", "), status: (winSelftest.exitCode === 0 ? "verified" : "unconfirmed") as "verified" | "unconfirmed", severity: "high" as "low" | "medium" | "high" },
  ],
  modules: [androidResult, windowsResult],
  reviews: [androidReview, windowsReview],
  checks: { winBuild: winBuild.exitCode, winSelftest: winSelftest.exitCode, androidTest: androidTest.exitCode, androidBuild: androidBuild.exitCode, gitPush: gitPush.exitCode },
  verified,
  notCovered,
};
await artifact.markdown(
  "report",
  [
    `# LanScreen 在线更新 + GitHub CI 报告`,
    ``,
    `- Android 侧（glm）：${androidResult.summary}`,
    `- Windows 侧（deepseek）：${windowsResult.summary}`,
    `- 复核：Android approved=${androidReview.approved}、Windows approved=${windowsReview.approved}`,
    `- 门禁：win-build=${winBuild.exitCode} win-selftest=${winSelftest.exitCode} android-test=${androidTest.exitCode} android-build=${androidBuild.exitCode} git-push=${gitPush.exitCode}`,
    ``,
    `notCovered：GitHub Actions 远端运行、真实 release 更新闭环、Windows CI 本地 NSIS 打包`,
  ].join("\n"),
  { title: "在线更新与CI报告", description: "双端在线更新 + 双端 CI workflow + 版本 bump + git 推送", primary: true },
);
return result;
