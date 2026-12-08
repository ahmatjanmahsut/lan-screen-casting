/**
 * LanScreen：修复启动崩溃 → 两端重建 → 电视真机投屏验证 → UI 复核
 * 主控：kimi-k3-1；执行：deepseek-v4.1-flash + glm-5.3-flash
 * 设计源：docs/ui-design-spec.md；电视安装流程：docs/tv-install-guide.md
 */

interface FixResult {
  /** 改动的文件 */
  files: string[];
  /** 根因说明 */
  rootCause: string;
  /** 修复方式 */
  fix: string;
  /** 编译结果 */
  buildOk: boolean;
  /** 手机启动验证结果 */
  launchOk: boolean;
  /** 证据（logcat 关键行） */
  evidence: string;
}

interface BuildResult {
  /** Windows 是否构建成功 */
  windowsOk: boolean;
  /** Android 是否构建成功 */
  androidOk: boolean;
  /** 产物路径 */
  artifacts: string[];
  /** 日志尾部 */
  logTail: string;
}

interface CastResult {
  /** 电视端 APK 是否安装成功 */
  installed: boolean;
  /** 应用是否成功启动 */
  launched: boolean;
  /** 是否发现 PC */
  discovered: boolean;
  /** 配对是否成功 */
  paired: boolean;
  /** 是否收到首帧 */
  firstFrame: boolean;
  /** 证据（截图路径 + 日志） */
  evidence: string;
  /** 失败原因 */
  failure: string;
}

interface UiReport {
  conclusion: string;
  deliverables: string[];
  verified: string[];
  notCovered: string[];
}

const ADB = "C:\\Users\\ahmatjan\\android-platform-tools\\adb.exe";
const TV = "192.168.100.178:5555";
const PHONE_USB = "KJCA5H456LN7F6NR";
const PHONE_WIFI = "192.168.100.242:5556";
const WIN_EXE = "D:\\build-staging\\win-build\\lanscreen.exe";
const SPEC = "lan-screen-casting/docs/ui-design-spec.md";
const TV_GUIDE = "lan-screen-casting/docs/tv-install-guide.md";
const ANDROID = "lan-screen-casting/android-tv-client";
const WINDOWS = "lan-screen-casting/windows-client";

// ============ 阶段 1：修复启动崩溃 ============

phase("修复启动崩溃：FormResolver 在 Activity 构造期访问 Context");

const crashFixer = agent("启动崩溃修复工程师", {
  model: "new-provider/cn:deepseek-v4.1-flash",
  system: `你是资深 Android 工程师。修复一个已确诊的启动崩溃。

**崩溃堆栈（真实设备 logcat）**：
java.lang.RuntimeException: Unable to instantiate activity ComponentInfo{com.lanscreen.tv/com.lanscreen.tv.ui.MainActivity}
  Caused by: NullPointerException: Attempt to invoke virtual method 'android.content.res.Resources android.content.Context.getResources()' on a null object reference
    at androidx.appcompat.app.AppCompatActivity.getResources(AppCompatActivity.java:612)
    at com.lanscreen.tv.ui.FormResolver.isTelevision(FormResolver.kt:16)
    at com.lanscreen.tv.ui.FormResolver.resolve(FormResolver.kt:22)
    at com.lanscreen.tv.ui.MainActivity$DeviceAdapter.<init>(MainActivity.kt:206)
    at com.lanscreen.tv.ui.MainActivity.<init>(MainActivity.kt:42)
    at java.lang.Class.newInstance(Native Method)

**根因**：MainActivity 的字段初始化（第 42 行创建 DeviceAdapter，其构造器里调 FormResolver.resolve()）在 Activity attach 到 Context 之前执行，此时 base context 为 null，getResources() 必然 NPE。同类写法在其他 Activity 里也可能存在。

**修复要求**：
1. FormResolver 的所有方法改为接收显式 Context 参数，不在内部依赖 Activity 自身状态；或用 applicationContext。
2. Activity 中所有依赖 Context 的字段初始化必须移到 onCreate() 之后（晚初始化 / lazy / by lazy 且首次访问在 onCreate 后）。
3. **全项目排查同类问题**：搜索所有 Activity/Adapter 的构造期字段初始化，凡调用 getResources/getString/getDrawable/getColor/ContextCompat 等的一律修正。
4. 不要回退 UI 改版成果，只修生命周期与 Context 使用错误。
5. 用中文注释说明为什么必须晚初始化。

**编译**：set "JAVA_HOME=C:\\Program Files\\Eclipse Adoptium\\jdk-21.0.13.9-hotspot" && cd ${ANDROID} && gradlew.bat assembleDebug
必须 BUILD SUCCESSFUL。

**手机启动验证（必须做，不能只编译）**：
1. ${ADB} -s ${PHONE_USB} install -r ${ANDROID}/app/build/outputs/apk/debug/app-debug.apk
2. ${ADB} -s ${PHONE_USB} logcat -c
3. ${ADB} -s ${PHONE_USB} shell am start -n com.lanscreen.tv/.ui.MainActivity
4. 等 5 秒，${ADB} -s ${PHONE_USB} logcat -d 检查是否有 FATAL EXCEPTION / AndroidRuntime
5. ${ADB} -s ${PHONE_USB} exec-out screencap -p > lan-screen-casting/test-screenshots/fix-launch.png
6. 用 Read 工具打开截图确认 UI 真实显示

如果手机未连接，改用 ${PHONE_WIFI}；两个都不在则报告 launchOk=false 并说明。

返回 FixResult，evidence 里贴 logcat 关键行。`,
});

const fix = await crashFixer.ask<FixResult>(
  `请修复上述启动崩溃并完成编译 + 手机启动验证。项目：${ANDROID}。设计规范（不要违反）：${SPEC}。`,
);

log(`崩溃修复：buildOk=${fix.buildOk} launchOk=${fix.launchOk}`);

// ============ 阶段 2：两端重建 ============

phase("两端重建：Windows Release 与 Android APK");

const builder = agent("构建工程师", {
  model: "new-provider/cn:glm-5.3-flash",
  system: `你是资深构建工程师。重新构建两端，确保产物最新且可运行。

**Windows**（Qt 6 + CMake + MSVC）：
1. 工具链：D:\\本机项目\\dev-tools（cmake/bin/cmake.exe、vs-build-tools、Qt/6.7.2/msvc2019_64、vcpkg）
2. 构建目录：D:\\build-staging\\win-build
3. 执行：cmake --build D:\\build-staging\\win-build --config Release
4. 产物：D:\\build-staging\\win-build\\lanscreen.exe 与 lsc_selftest.exe
5. **必须跑自测**：D:\\build-staging\\win-build\\lsc_selftest.exe，确认 0 失败（UI 改版不允许破坏既有功能）

**Android**：
1. set "JAVA_HOME=C:\\Program Files\\Eclipse Adoptium\\jdk-21.0.13.9-hotspot"
2. cd ${ANDROID} && gradlew.bat assembleDebug
3. 产物：${ANDROID}/app/build/outputs/apk/debug/app-debug.apk

**注意**：构建期间目录可能被锁；若 APK 路径暂时找不到，等 3 秒重试。

返回 BuildResult，附两端构建日志尾部与产物字节数。`,
});

const build = await builder.ask<BuildResult>(
  `请重建 Windows 与 Android 两端，Windows 端必须跑通 lsc_selftest.exe（0 失败），Android 端必须 BUILD SUCCESSFUL。`,
);

log(`构建：windowsOk=${build.windowsOk} androidOk=${build.androidOk}`);

// ============ 阶段 3：定位配对异常 ============

phase("定位配对异常：给密钥初始化与握手加日志并复现");

const diagnose = agent("配对诊断工程师", {
  model: "new-provider/cn:deepseek-v4.1-flash",
  system: `你是资深 Android 工程师。任务：让配对链路的异常不再被静默吞掉，并复现出确切堆栈。

**已知事实（我已在真机核实）**
1. TCL 电视（Android 11）上 TCP 已连上 Windows 服务端（服务端日志有"接受控制连接 192.168.100.178"）。
2. 服务端**从未出现"HELLO 接受"** → 说明 HELLO 没发出。
3. 电视 logcat 里 **没有任何 ControlClient 标签的日志**（连"HELLO 已发送"都没有）。
4. \`run-as com.lanscreen.tv ls files/secure/\` 为空：既无 store.bin，也无 software.key。
   → 说明异常发生在 \`identityKeyPair()\` 内部、且在 \`store.putString()\` 之前。
5. \`PairingActivity\` 的 \`catch (e: Exception)\` 只改 UI 文案，**不打印堆栈**。
6. \`KeystoreAeadStore.masterKey()\` 已有 AndroidKeyStore→软件密钥的降级分支，但降级也没被执行到。

**你要做的**
1. 在 \`ControlClient.start()\` 的每一步之前加 \`Log.i(TAG, ...)\`：
   - connect 前 / connect 后
   - identityKeyPair 前 / 后（打印 keyPair 引用是否非空、公钥字节长度）
   - initHello 后 / beginPairEpoch 后
   - writeFrame 前 / 后
2. 在 \`PairingActivity\` 的 catch 里加 \`Log.e(TAG, "pairing start failed", e)\`，打印完整堆栈。
3. 在 \`ServerPinStore.identityKeyPair()\` 内部加分段日志：读旧值/生成新对/写入 store 三段的成功与失败。
4. 在 \`KeystoreAeadStore.masterKey()\` 的 catch 里同时打印异常类型与 message，并确认降级分支是否被走到。
5. 用 JDK 21 编译：set "JAVA_HOME=C:\\Program Files\\Eclipse Adoptium\\jdk-21.0.13.9-hotspot" && cd ${ANDROID} && gradlew.bat assembleDebug
6. 按 ${TV_GUIDE} 的当贝流程安装到电视 ${TV}（不要用 adb install，会被 OEM 拒绝）。
7. 启动应用 → 扫描 → 点 PC 进入配对页 → 等 10 秒 → 抓 \`adb -s ${TV} logcat -d\` 中 ControlClient/ServerPinStore/KeystoreAeadStore/PairingActivity 标签的全部输出。
8. 把**确切的异常类名 + message + 堆栈**写进 evidence，不要只说"失败了"。

**禁止**：不要在没拿到堆栈前猜测性改业务逻辑；本阶段只加日志与最小修复（若日志已明确指向某一行，可顺手修那一行并说明）。

返回 FixResult（rootCause 填你从堆栈读到的真实异常，evidence 贴日志原文）。`,
});

const diag = await diagnose.ask<FixResult>(
  `请给配对链路加诊断日志、重新编译、按当贝流程装到电视、复现并抓出确切堆栈。全部路径见 system prompt。电视 ${TV} 保持开机。`,
);

log(`诊断完成：${diag.rootCause}`);

// ============ 阶段 4：修复并复测到首帧 ============

phase("修复并复测：按堆栈根治，直到电视收到首帧");

const heal = agent("配对修复工程师", {
  model: "new-provider/cn:deepseek-v4.1-flash",
  system: `你是资深 Android/协议工程师。根据诊断得到的真实堆栈根治配对失败，并把闭环打到"电视收到首帧"。

**修复原则**
1. 依据堆栈定位，不猜。若异常在密钥生成/存储：让身份密钥初始化**绝不阻断配对**——
   例如 AndroidKeyStore 不可用时用软件密钥（\`files/secure/software.key\`，权限 600），
   软件密钥也不可用时退化为进程内临时密钥并仅在当次会话内有效，同时在 UI 上提示"本次配对不持久"。
2. 把 \`PairingActivity\` 的 catch 保留日志（\`Log.e\`），不再静默。
3. 任何一方失败都要在日志里留下可诊断的一行。

**复测流程（每轮都做）**
1. 编译：set "JAVA_HOME=C:\\Program Files\\Eclipse Adoptium\\jdk-21.0.13.9-hotspot" && cd ${ANDROID} && gradlew.bat assembleDebug
2. 安装到电视（当贝流程，见 ${TV_GUIDE}）
3. 确认 Windows 服务端在跑且监听 0.0.0.0:47821（不在就 start "" "${WIN_EXE}"）
4. 清空两端日志：\`adb -s ${TV} logcat -c\`，并记录 Windows 日志文件当前行数
5. 电视端：启动应用 → 扫描 → 点 PC → 进入配对页
6. 检查电视 logcat 是否出现 "HELLO 已发送"
7. 检查 Windows 日志（%APPDATA%\\LanScreen\\logs\\lanscreen.log）是否出现 "HELLO 接受"
8. 若出现，"配对确认窗口"应弹出：用 PowerShell 枚举 lanscreen 窗口标题确认；
   能自动化就点"允许"，不能就记录"等待人工点击允许"并再等 20 秒
9. 检查是否出现 "认证成功 / 开始推流"，电视端截图是否有画面
10. 未成功则回到第 1 步，最多 3 轮；每轮记录改动与结果

**成功判据**：Windows 日志出现 HELLO 接受 + 认证成功；电视截图出现 PC 画面（非黑屏、非应用 UI）。

返回 CastResult（firstFrame 以截图与日志双重证据为准）。`,
});

let cast: CastResult = await heal.ask<CastResult>(
  `诊断结论：${JSON.stringify(diag)}。请根治并复测到电视收到首帧。电视 ${TV} 保持开机，ADB 可用。`,
);

log(`修复后复测：firstFrame=${cast.firstFrame}`);

// ============ 阶段 5：UI 复核（手机端多分辨率） ============

phase("UI 复核：手机多分辨率与深浅色截图");

const uiTester = agent("UI 复核工程师", {
  model: "new-provider/cn:glm-5.3-flash",
  system: `你是 UI 测试工程师。在手机上验证 Apple 风格 UI 的自适应与深浅色。

**步骤**：
1. 用 JDK 21 编译并安装到手机（${PHONE_USB}，若不在则用 ${PHONE_WIFI}）：
   set "JAVA_HOME=C:\\Program Files\\Eclipse Adoptium\\jdk-21.0.13.9-hotspot" && cd ${ANDROID} && gradlew.bat assembleDebug
   ${ADB} -s <设备> install -r app/build/outputs/apk/debug/app-debug.apk
2. 五种分辨率逐一验证（每档：设置 wm size/density → 启动应用 → 截图 → Read 查看）：
   - 360x640 手机竖屏
   - 960x600 手机横屏
   - 600x960 平板竖屏
   - 1280x720 平板横屏
   - 1920x1080 TV 形态
3. 深浅色（1920x1080 下）：cmd uimode night no / yes，各截图
4. 每张截图用 Read 真实查看，检查：文字截断、重叠、溢出、对比度、焦点可见
5. 测完 wm size reset && wm density reset，cmd uimode night auto
6. 截图存 lan-screen-casting/test-screenshots/ui/

**要求**：真实查看截图，报告具体问题（哪个分辨率哪个元素），不允许只报"已生成"。

返回 UiReport 形状的报告文本（结论 + 每个形态的问题清单 + 截图路径）。`,
});

const uiReport = await uiTester.ask<UiReport>(
  `请完成手机五分辨率 + 深浅色截图验证，真实查看每张截图并报告问题。设计规范：${SPEC}。`,
);

// ============ 最终报告 ============

const verified: string[] = [];
if (fix.buildOk) verified.push("Android 启动崩溃已修复并编译通过");
if (fix.launchOk) verified.push("手机端应用启动无崩溃");
if (build.windowsOk) verified.push("Windows 端 Release 构建成功且自测无回归");
if (build.androidOk) verified.push("Android APK 构建成功");
if (cast.installed) verified.push("APK 已安装到 TCL 电视（当贝通道）");
if (cast.launched) verified.push("电视端应用启动成功");
if (cast.discovered) verified.push("电视端发现 Windows 服务端");
if (cast.paired) verified.push("配对握手成功");
if (cast.firstFrame) verified.push("电视收到首帧，投屏成功");
verified.push(`UI 多分辨率复核：${uiReport.conclusion}`);

const notCovered: string[] = [];
if (!cast.firstFrame) notCovered.push(`投屏未成功：${cast.failure}`);
notCovered.push("真机硬解性能（4K/60fps 码率）未量化");
notCovered.push("多屏同时投屏未验证（当前仅单 TV）");
notCovered.push("音频链路未实现（Phase 2）");

return {
  conclusion: cast.firstFrame
    ? "投屏闭环打通：Windows 画面已成功显示在 TCL 电视上。"
    : "投屏未打通，已定位失败点，需下一轮修复。",
  deliverables: [
    `电视安装指南：${TV_GUIDE}`,
    `UI 设计规范：${SPEC}`,
    `APK：${ANDROID}/app/build/outputs/apk/debug/app-debug.apk`,
    `Windows 服务端：${WIN_EXE}`,
    `截图证据：lan-screen-casting/test-screenshots/`,
  ],
  verified,
  notCovered,
};
