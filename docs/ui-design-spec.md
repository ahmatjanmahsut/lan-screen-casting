# LanScreen UI 设计规范 v3.0（Daylight · 浅色优先 · 三形态 + TV）

> **本文件是 UI 的唯一定义源**。Android 与 Windows 子代理只实现本文件已定义的内容；本文件未定义的数值、格式、流程，一律先提问，不得自行取值。
> 与仓库现有实现冲突时以本文件为准，代码按下表 §11 迁移。

| 版本 | 日期 | 性质 |
| --- | --- | --- |
| 1.0 | — | 初版 |
| 2.0 | 2026-12-08 | 30 条评审问题裁决；补全 Windows 语义色/窗口壳/设置页；统一页面清单、状态枚举、指纹格式；全部禁止事项改为可执行门禁 |
| **3.0** | 2026-12-27 | **Android 端界面完整重写（用户指令）**：TV 不再强制深色，全端浅色优先；新调色板（23 令牌）；焦点态改由背景 selector 承担 + 1.06 缩放；按钮全圆角；新增退出确认对话框（返回键不再直接退出应用）；列表入场/对话框缩放/扫描旋转动效；设置页分组卡片化。Windows 端未改动，v2 的 Windows 条款继续有效 |

### v3 覆盖表（Android；与 v2 正文冲突时以本表为准）

| v2 条款 | v3 裁决 |
| --- | --- |
| §2.6 / G14：TV 强制深色 `MODE_NIGHT_YES` | **TV 强制浅色**：`LanApp` 唯一一处 `MODE_NIGHT_NO`；手机/平板仍跟随系统。G14 改为「恰好 1 处夜间关闭声明 + 0 处夜间强制开启」 |
| §2.1：19 令牌（Apple 灰 + `#0071E3`） | **23 令牌**（新增 `accent_soft` / `on_accent` / `osd_bg` / `osd_text`），取值见 §2.1 v3 表；浅/深键集合仍必须相等（G6） |
| §1.3：焦点 = 前景 3dp 光圈 + 1.04 缩放 | 焦点视觉主体 = **背景 selector 的 `state_focused` 项**（`accent_soft` 底 + 3dp `focus_ring` 描边），`TvFocus` 只叠加 **1.06** 缩放 + 抬升阴影（150ms）。前景光圈方案废止（部分 TV 上不生效，用户投诉"看不到光标"） |
| §1.1：按钮圆角 14dp、弹窗 20dp | 按钮 **999dp（pill）**、内嵌块 14dp、码块 20dp、弹窗 **24dp** |
| §1.4：仅 150/250ms 两档 | 保留两档硬上限（G9）；新增：列表入场阶梯 220ms+40ms/项、对话框缩放 200ms、页面滑入转场 250ms；**无限循环过程指示（扫描环 900ms）集中在 `Motion.kt`，G9 对该文件豁免**（同 G11 豁免 Theme.cpp 模式） |
| §6.4：TV 侧栏 176dp、灰底+竖条选中 | TV 侧栏 **200dp** + 品牌区；选中 = **整块 accent 填充 + 反白**（`bg_rail_selected`） |
| §7.1：返回键语义 | **MainActivity 返回 = 弹 `ExitDialog` 确认后才 `finishAffinity()`**；播放页非任务根返回 = 断开返回列表，任务根（PC 投送拉起）返回 = 弹「结束投送并退出」确认；配对/设置/画质返回 = 正常返回上一页。副屏接收前台服务不受退出影响 |
| §6.10/§6.11：画质页分段/步进器 | 画质页死控件（无代码接线的 seg_codec/stepper_bitrate 等）**移除**；页面 = 预设卡片列表 + 应用说明。`SegmentedControl`/`Stepper` 类保留备用 |
| §6.9：设置行平铺 | 设置页 **分组卡片**（连接/显示/音频/隐私/关于），行背景 `bg_row_focused`（焦点 = accent_soft 圆角块）；解码优先级整行可点（`row_codec_pref`） |
| 设备页头部 | 新增 **副屏接收状态提示**（`receiver_chip`：绿点就绪/黄点启动中），数据源 `CastReceiverService.listenerRunning / fallbackListener` |
| 播放页 overlay | 浅色卡片 + 旋转指示（`overlay_spinner`，busy 态才显示）；OSD/统计条用 `osd_bg/osd_text`（两套 palette 同值，不随主题） |

---

## 0 使用规则与冲突裁决

### 0.1 强制约定（子代理必须遵守）

1. **一个元素只有一处规格**：§6 组件规范是尺寸/字号/颜色的唯一出处；§7 页面清单只允许写「组件 ID + 文案 + 状态 + 焦点顺序」，**禁止在页面清单里出现 dp / sp 数值**。
2. **一个令牌一套名**：颜色 19 个、间距 9 个、字号 10 个，浅色与深色使用完全相同的名字（§2.1、§3.1、§4.1）。
3. **形态由代码判定，不由资源目录判定**：不存在 `layout-sw600dp` 之类目录（§5.3）；资源限定符只用于尺寸桶与颜色，且 TV 只取 `tv_` 前缀键。
4. **禁止事项必须能跑**：§9 每一条都附 PowerShell / findstr 命令；附录 A 是可直接运行的完整脚本。

### 0.2 术语

| 术语 | 含义 |
| --- | --- |
| 形态 Form | `compact` / `medium` / `expanded` / `tv` 四者之一，由当前窗口宽度或 UI mode 判定（§5.1） |
| 组件 ID | `C01`…`C23`，见 §6 组件总表 |
| 尺寸桶 | `values/`（compact）、`values-w600dp/`、`values-w840dp/`、`values-television/` |
| 令牌 token | 语义色名、`space_n`、`font_*` |
| 基线 | 本次修订时的仓库现状，实测数据见附录 B |

### 0.3 评审问题裁决表（30 条，逐条对应）

| # | 问题 | 裁决 | 章节 |
| --- | --- | --- | --- |
| 矛盾1 | TV 56dp 边距 × 双列 × 20dp 卡内距在 960dp 下未验算；`values-sw840dp` 对 TV 不生效；`values-television` 只覆盖焦点，TV 落点不明 | TV **不是宽度断点**，是 UI mode 分支；TV 恒**单列**；TV 全部尺寸走 `tv_` 前缀键，只由 `values/` 与 `values-television/` 定义；960×540dp 逐项验算通过（3 行可见，第 4 行 D-pad 滚动） | §5.1–§5.5 |
| 矛盾2 | 手机 3 Tab / 5 页清单 / Windows 3 页 / tvOS 3 列并存，无仲裁 | 单一清单：Android **5 页**（一级 3 + 二级 2）、Windows **1 主窗 5 页 + 2 弹窗**；导航规则见 §7.3；跨端功能对应表消除歧义 | §7 |
| 矛盾3 | 同段既说 TV 无底部栏又说底部标签栏适用 TV | 导航按形态唯一取值：TV **只有左侧栏**，禁止 TabBar；`*_tv.xml` 变体不含 TabBar（G12b 保证变体存在，§7.3 规定内容） | §7.3 |
| 矛盾4 | 播放页只写「6 位配对码大字 + 指纹」，字级只在组件节 | 页面清单只引用 C12/C13，字级唯一在 §6.12/§6.13；配对码 40sp（TV 64sp）、指纹 `font_fingerprint` = 13/15/15/16sp | §6.12–§6.13 |
| 矛盾5 | 动效 250ms 与「禁止 >400ms」并存 | 动效只有 2 档：150ms / 250ms，**硬上限 250ms**；400ms 表述删除；加载指示器周期豁免但需标注 | §1.4 |
| 缺失1 | Windows 无语义色名清单与实现机制；`ConsentDialog.cpp:35,60,66` 硬编码 | 19 个同名令牌；`Theme::color(Token)` + `Theme::qss()` 全局样式表；覆盖清单与豁免清单；ConsentDialog 迁移映射 | §2.5、§11 |
| 缺失2 | 配对码等宽字体无字体名 | Android `monospace`；Qt `QFontDatabase::systemFont(FixedFont)`，回退 Cascadia Mono → Consolas → Courier New；字距 0.2em | §3.3 |
| 缺失3 | `XX-XX-XX-XX` 与协议 64 位 hex 不符 | 废止 2 字符分组。`FP-FULL` = 64 位小写 hex、8 组×8、`-` 连接（比对用）；`FP-COMPACT` = 前 16 位 hex、4 组×4（列表用）；两者前缀一致 | §6.13 |
| 缺失4 | TV 亮色主题未定义 | TV **只有深色**（强制 `MODE_NIGHT_YES`）；亮/深两套颜色仍全量存在（供手机/平板与 Windows），TV 不提供亮色 | §2.6、§5.2 |
| 缺失5 | `configChanges` 与 ViewModel 两条路未指定 | 唯一规则：**只有 PlaybackActivity 保留 configChanges**（`AndroidManifest.xml:51`），状态条显隐写入 `SavedStateHandle`；其余 4 页禁用 configChanges，用 ViewModel；门禁 G7 = 恰好 1 处 | §5.6 |
| 缺失6 | Windows 窗口尺寸/圆角/resize/最大化未写 | 无边框；圆角 12dp；标题栏 44dp；最小 960×640；可最大化（最大化时圆角与描边为 0）；8dp 命中区 + `WM_NCHITTEST` | §8 |
| 缺失7 | 「忘记这台电脑」无二次确认流程；Android 无确认弹窗组件 | 新增 C17 `DangerConfirmDialog`（双端同构）：模态、默认焦点「取消」、说明不可逆后果、危险按钮文案固定 | §6.17 |
| 缺失8 | 空状态插画无来源 | 自绘 VectorDrawable，几何/命名/配色/尺寸固定为 `ic_empty_devices`、`ic_empty_search`；验收=资源存在 + 双主题渲染 + 门禁 G8 | §6.16 |
| 缺失9 | TV 1.04 缩放 + 64dp 目标 + 88dp 行高的碰撞未定义 | 公式：每侧溢出 = 0.02×边长 + 3dp ring，取 2 倍数上界；TV 相邻可聚焦元素间距 ≥8dp；父容器 `clipChildren=false` 或 8dp 内边距 | §4.4 |
| 缺失10 | Windows 侧栏「设置」零规格；与现有 3 个 QTab 的迁移关系未说明 | 设置页 5 组逐项定义（数据源 QSettings/托盘/端口）；画质页从原「屏幕布局」按钮拆出；迁移表给出 3 Tab → 5 页对应 | §7.5、§11 |
| 无法落地1 | 「禁 Material 2 紫」无色值不可检查 | 禁用清单 = `#6200EE #3700B3 #BB86FC #CF6679` + `@color/purple_*` + `colorPrimaryVariant` + `DynamicColors`；另加色相带 260–320 检查；基线 `accent=#4FC3F7`（hue 198.6）判定合规 | §9 G3/G3b |
| 无法落地2 | 「grep 无裸 dp/sp」句子不通且必失败（实测 101 处命中） | 门禁改为「布局中裸 dp/sp，**豁免 `0dp`**」；实测 101 处中 5 处为 `0dp` 合法权重，违规 96 处 → 迁移终点 0；命令与实测输出见附录 B | §9 G2 |
| 无法落地3 | 「字号最大无截断」不可量化 | 支持档位 1.0 / 1.15 / 1.3；容器 `wrap_content` + `minHeight`；配对码溢出规则=自动缩到 28sp 下限、禁止换行/横向滚动；40sp 在 360dp 屏（内容 312dp）实测需 197dp，1.3 档 256dp，均不溢出 | §3.4 |
| 无法落地4 | 五种分辨率无重叠不可判定 | 分辨率→形态→布局变体→列数映射表（§5.5）+ 检查脚本 X2（uiautomator bounds 越界/重叠/裁剪）；本次未执行（需 AVD） | §5.5、§10 |
| 无法落地5 | 深色对比度无法自查 | 19 个令牌全部给出**实测**对比度（WCAG 相对亮度，半透明按实际底色合成），正文最小 4.69:1；`text_tertiary` 明确豁免但 ≥3.08:1 | §2.2 |
| 无法落地6 | 深色默认 vs 跟随系统的启动行为未定义 | Android：手机/平板跟随系统，TV 强制深色；Windows：首次启动深色、设置页三选（深/浅/跟随）、窗口 show 前应用、Qt ≥6.5 硬约束 | §2.6 |
| 无法落地7 | 「优先 SF Symbols」在目标平台不存在 | 删除该表述。统一 Material Symbols Outlined 固定名单（**29 个图标 glyph + 2 个自绘空态插画 = 31 个资源**）+ `docs/ui/icons/*.svg` 交付 + 命名映射；Windows 需在 CMake 增加 `Svg` 组件（当前缺） | §6.23 |
| 双端歧义1 | `bg_elevated` 在 QWidget 无对应物；无覆盖范围 | `Theme::qss()` 全局替换表覆盖全部自绘 QWidget；必须语义化的控件清单 + 豁免清单（系统原生菜单/IME） | §2.5 |
| 双端歧义2 | 卡片按下 0.98 缩放在 Qt 无路径 | **禁止按下缩放**；按下 = 背景 `bg_elevated_2`（150ms），门禁 G15 禁 `0.98`；TV 焦点缩放 1.04 与按下无关 | §6.8、§9 G15 |
| 双端歧义3 | TV 窄边栏无数值 | TV 侧栏 **176dp**（图标 32 + 标签 16sp），行高 72dp；平板 Medium 200dp / Expanded 280dp | §5.4 |
| 双端歧义4 | 间距基数 12/16/16/20 用途不明；卡片间距 12 还是 16 | 废除「基数」概念，改为 9 个 `space_n` 令牌 + 按形态的用途表：`card_gap` = 12（compact/medium）/ 16（expanded/tv），`page_margin`、`section_gap`、`row_gap`、`inline_gap` 分别定值 | §4.1–§4.2 |
| 双端歧义5 | `accent_pressed` / `bg_glass` / `focus_ring` 在组件节从未引用；blur 半径未给 | 用途矩阵强制每个令牌至少一处引用；`accent_pressed`=主按钮按下填充；blur 半径 24dp（Android API31+），TV 与 <31 用 `bg_glass_solid`，Windows 不用毛玻璃 | §2.3、§1.1 |
| 双端歧义6 | 播放页遥控器提示内容/时机/样式未定义 | C15 `OSDPrompt`：首次进入显示 5s、任意按键即隐藏、底部居中 999dp 胶囊、文案固定、距底 32dp（TV 48dp） | §6.15 |
| 双端歧义7 | 胶囊 4 种 vs 列表行 3 种，扫描中出现在哪页未说 | 胶囊统一 **7 状态枚举**（已连接/待确认/等待电脑确认/需重新配对/失败/离线/扫描中），并规定每种只出现在哪一页哪一处 | §6.7 |
| 双端歧义8 | 规范与代码基线脱节，无迁移策略 | §11 文件级迁移表：旧色名映射、`Theme.LanScreen` 保留改名 parent、6 个布局的去向、需新增的 Gradle/Qt 依赖 | §11 |

---

## 1 设计语言基线

### 1.1 材质、形状、阴影

| 项 | 规则 |
| --- | --- |
| 圆角 | 卡片 20dp、按钮 14dp、输入/内嵌块 12dp、配对码块 16dp、胶囊 999dp、弹窗 20dp、Windows 窗口 12dp |
| 描边 | 1dp（Qt 1px），颜色 `outline`；卡片额外 1dp `separator` 内分割线 |
| 阴影 | 仅亮色：`0 8px 24px rgba(0,0,0,0.10)`（`shadow` 令牌）；暗色不投影，改用 `outline` 描边 |
| 毛玻璃 | Android API ≥31：`RenderEffect` blur **24dp** + `bg_glass`；API <31 与 **TV 一律** `bg_glass_solid`（TV GPU 成本高，禁止实时模糊）；Windows 不使用毛玻璃，侧栏/标题栏/工具栏用 `bg_rail` |
| 层级 | 页面 `bg_base` → 卡片 `bg_elevated` → 卡内嵌块 `bg_elevated_2` → 弹窗 `bg_elevated` + `scrim`(40%/60%)；Windows 外壳层 `bg_rail`（浅色 `#F3F5F9` / 深色 `#0F1520`）夹在 `bg_base` 与 `bg_elevated` 之间 |

### 1.2 图标

见 §6.23（C23）。废弃 v1.0「优先用系统 SF Symbols」——目标平台无此资源。

### 1.3 焦点与按压

| 状态 | 规则 |
| --- | --- |
| TV 焦点 | 背景 selector `state_focused` = `accent_soft` 底 + 3dp `focus_ring` 描边（v3：不再用前景光圈）；`TvFocus` 叠加中心锚点缩放 **1.06** + 抬升阴影；`focus` 动画 150ms |
| 按压 | **只变色**：填充/底色切到 `bg_elevated_2`（卡片）或 `accent_pressed`（主按钮），150ms 回弹；**禁止缩放**（G15） |
| 禁用 | 文字 `text_tertiary`，背景 `bg_elevated_2`，不响应焦点与点击 |
| 悬停（Windows） | 亮色提亮 4%，暗色提亮 6%；不改变尺寸 |

### 1.4 动效（唯一档位）

| 令牌 | 时长 | 用途 |
| --- | --- | --- |
| `motion_quick` | **150ms** | 按压、悬停、焦点缩放、开关 |
| `motion_standard` | **250ms** | 页面进出、状态条显隐、弹窗淡入 |
| — | — | **硬上限 250ms，不存在 400ms 档**；门禁 G9 |

- 缓动统一 `cubic-bezier(0.2, 0, 0, 1)`（Android `PathInterpolator`、Qt `QEasingCurve::OutCubic`）。
- 例外：扫描/缓冲/加载指示器的**循环周期** 1000ms 属状态指示，不算转场，允许，但必须在代码注释标注 `// loader cadence, exempt from motion cap`。

---

## 2 配色

### 2.1 语义令牌（v3：23 个，浅/深**同名**）

| 令牌 | 亮色 | 暗色 | 用途 |
| --- | --- | --- | --- |
| `bg_base` | `#F3F5F9` | `#0F1520` | 页面底色 |
| `bg_elevated` | `#FFFFFF` | `#171F2D` | 卡片、弹窗 |
| `bg_elevated_2` | `#E9EDF4` | `#222D3F` | 卡内嵌块、按下态 |
| `bg_glass` | `#E6FFFFFF` | `#E6171F2D` | 半透明层（不做实时模糊） |
| `bg_glass_solid` | `#FBFCFE` | `#131A26` | 导航栏实色底 |
| `text_primary` | `#121926` | `#F2F5FA` | 主文本 |
| `text_secondary` | `#4A5568` | `#A7B2C4` | 次要文本（实色，保证可核算） |
| `text_tertiary` | `#8B96A8` | `#7C8AA0` | 占位、禁用（对比度豁免，但 ≥3:1） |
| `separator` | `#244A5568` | `#2EA7B2C4` | 分割线 |
| `outline` | `#14121926` | `#1FF2F5FA` | 1dp 描边 |
| `accent` | `#2563EB` | `#5B8DEF` | 实心填充（主按钮底、选中导航底） |
| `accent_pressed` | `#1D4ED8` | `#7FA6F5` | 主按钮按下/焦点填充 |
| `accent_text` | `#1D4ED8` | `#9DBDF7` | 图标、链接、次按钮文字、配对码 |
| `focus_ring` | `#2563EB` | `#7FA6F5` | TV 焦点 3dp 描边 |
| `ok` | `#15803D` | `#4ADE80` | 已连接、成功、接收就绪 |
| `warn` | `#B45309` | `#FBBF24` | 待确认、降级、启动中 |
| `error` | `#B91C1C` | `#F87171` | 失败、断开、危险 |
| `scrim` | `#66121926` | `#99000000` | 弹窗遮罩 |
| `shadow` | `#29121926` | `#99000000` | 阴影色 |
| `accent_soft` | `#E4ECFD` | `#1E3A5F` | tonal 容器（次按钮底、焦点底、码块、头像底、选中 Tab） |
| `on_accent` | `#FFFFFF` | `#FFFFFF` | accent/error 填充上的文字与图标 |
| `osd_bg` | `#D9101622` | `#D9101622` | 播放页 OSD/统计胶囊底（不随主题） |
| `osd_text` | `#F5F7FA` | `#F5F7FA` | 播放页 OSD 文字（不随主题） |

> v3 对比度复算（WCAG 2.1 相对亮度，关键对）：`text_secondary`/`bg_base` 亮 6.90；`#FFFFFF`/`accent` 亮 5.12；`accent_text`/`bg_elevated` 亮 6.70；`focus_ring`/`bg_base` 亮 4.69；`ok`/白 5.01、`warn`/白 5.02、`error`/白 6.48 —— 正文 ≥4.5、非文本 ≥3.0 全部满足。v2 §2.2 的 Apple 色实测表随调色板替换作废，复算方法不变。

### 2.2 对比度实测（WCAG 2.1 相对亮度；半透明按其声明的底色合成）

复算方法见附录 A.2；下表数值为**本次实测结果**，不是估算。

| 前景 / 背景 | 亮色 | 暗色 | 要求 |
| --- | --- | --- | --- |
| `text_primary` / `bg_base` | 18.82 | 21.00 | ≥4.5 |
| `text_primary` / `bg_elevated` | 21.00 | 17.01 | ≥4.5 |
| `text_primary` / `bg_elevated_2` | 18.82 | 13.94 | ≥4.5 |
| `text_secondary` / `bg_base` | **4.69** | 7.33 | ≥4.5 |
| `text_secondary` / `bg_elevated` | 5.23 | 5.94 | ≥4.5 |
| `text_secondary` / `bg_elevated_2` | **4.69** | 4.86 | ≥4.5 |
| `text_tertiary` / `bg_base` | 3.08 | 6.44 | 豁免，≥3.0 |
| `text_tertiary` / `bg_elevated` | 3.43 | 5.22 | 豁免，≥3.0 |
| `accent_text` / `bg_base` | 5.85 | 9.60 | ≥4.5 |
| `accent_text` / `bg_elevated` | 6.53 | 7.77 | ≥4.5 |
| `#FFFFFF` / `accent`（主按钮文字） | **4.70** | **4.57** | ≥4.5 |
| `#FFFFFF` / `accent_pressed` | 8.25 | 7.03 | ≥4.5 |
| `accent` / `bg_elevated`（实心块边界） | 4.70 | 3.72 | ≥3.0 |
| `accent` / `bg_elevated_2` | 4.21 | 3.05 | ≥3.0 |
| `accent_pressed` vs `accent`（按下可辨识） | 1.76 | 1.54 | ≥1.5（本规范自定） |
| `focus_ring` / `bg_base` | 4.21 | 9.60 | ≥3.0 |
| `focus_ring` / `bg_elevated` | 4.70 | 7.77 | ≥3.0 |
| 胶囊 `ok`（底 15%） | 5.28（底 `#DCE9DF`） | 6.36（底 `#1F3727`） | ≥4.5 |
| 胶囊 `warn` | 4.58（底 `#F4E2DA`） | 6.22（底 `#3E301B`） | ≥4.5 |
| 胶囊 `error` | 5.09（底 `#F4DEDD`） | 4.84（底 `#3E2828`） | ≥4.5 |
| 胶囊 `accent`（文字用 `accent_text`） | 5.32（底 `#D9EAFB`） | 6.74（底 `#1A293B`） | ≥4.5 |
| 胶囊 neutral（底 `text_tertiary` 12%） | 4.63（底 `#F1F1F2`） | 5.00（底 `#2A2A2C`） | ≥4.5 |
| 状态圆点 `ok` / `bg_elevated` | 6.62 | 8.42 | ≥3.0 |
| 状态圆点 `warn` | 5.75 | 8.28 | ≥3.0 |
| 状态圆点 `error` | 6.54 | 6.03 | ≥3.0 |

合成后的描边实测：亮色 `outline` → `#F0F0F0`；暗色 `outline` → `#2E2E30`；亮色 `separator` → `#C6C6C8`；暗色 `separator` → `#404044`。

### 2.3 用途矩阵（禁止「定义了却没人用」）

| 令牌 | Android 使用组件 | Windows 使用组件 |
| --- | --- | --- |
| `bg_base` | C01、C02 | C19 窗口内容区 |
| `bg_elevated` | C05、C17、C18 | C19 侧栏/标题栏、C22 |
| `bg_elevated_2` | C05 按下、C08 次按钮、C12 码块、C14 状态条 | C21 行悬停/选中、C08 次按钮 |
| `bg_glass` | C03、C04、C14、C15（API31+） | 不用（§1.1 豁免） |
| `bg_glass_solid` | C03、C04、C14、C15（TV / API<31） | C19 侧栏（退化，等同 `bg_elevated`） |
| `text_primary` | 所有文本组件 | 所有文本组件 |
| `text_secondary` | C02 副标题、C06 副标题、C09 副标题、C13 | C21 次列、C22 提示 |
| `text_tertiary` | 空态说明、禁用项、占位 | 禁用项、占位 |
| `separator` | C05 内分割、C09 组内分割 | C21 行分割、C09 |
| `outline` | C05、C08 次按钮、C19 | C19 边框、C08 次按钮 |
| `accent` | C08 主按钮底、C11 选中、进度条 | C08 主按钮底、C11 选中 |
| `accent_pressed` | C08 主按钮按下 | C08 `:pressed` 伪态 |
| `accent_text` | C07 胶囊(扫描)、C08 文字按钮/次按钮字、C23 图标、C13 复制链接 | C08、C23、C20 图标 |
| `focus_ring` | C04、C06、C08、C11、C12（TV） | 不用（无 TV 形态） |
| `ok`/`warn`/`error` | C07、C08 危险按钮、C13 一致性提示、C18 | C07、C08、C22 |
| `scrim` | C17、C22 | C22、C17 |
| `shadow` | C05（亮色） | C19（亮色，DWM 未启用时兜底） |

### 2.4 Android 实现

- `res/values/colors.xml` 放亮色 23 键；`res/values-night/colors.xml` 放暗色 23 键；**键集合必须完全相等**（门禁 G6，v3 期望各 23 个）。
- `values/themes.xml`：`Theme.LanScreen` **沿用名字**，`parent` 改为 `Theme.Material3.DayNight.NoActionBar`（`AndroidManifest.xml` 全部 Activity 已引用该名，避免改名扩散），删除 `android:colorBackground=#101014` 等硬编码。
- 新增依赖（当前 `app/build.gradle.kts` 的 dependencies 中**均缺失**，门禁 G16）：`com.google.android.material:material:1.11.0`、`androidx.recyclerview:recyclerview:1.3.2`。
- **禁止** `DynamicColors.applyToActivitiesIfAvailable`：动态取色会绕开语义令牌（G3 已列入禁用模式）。
- 状态栏/导航栏透明 + edge-to-edge（保持 v1.0 要求）。

### 2.5 Windows / Qt 实现

新增 `windows-client/src/ui/Theme.h/.cpp`（当前不存在）：

```cpp
enum class Token { BgBase, BgElevated, BgElevated2, BgGlass, BgGlassSolid,
                   TextPrimary, TextSecondary, TextTertiary, Separator, Outline,
                   Accent, AccentPressed, AccentText, FocusRing,
                   Ok, Warn, Error, Scrim, Shadow };   // 19 个，与 Android 同名同序
namespace Theme {
  const QColor& color(Token);          // 当前 isDark 下的取值
  QString      qss();                  // 全局样式表，内嵌 %bg_base% 等占位符已替换
  void         setMode(Mode);          // Dark / Light / FollowSystem
  void         apply(QWidget* root);   // root->setStyleSheet(qss())
  QFont        monoFont(int spToken);  // FixedFont 回退链（§3.3）
  int          space(int n);           // = Android space_n（dp→px 按 DPR）
  int          type(int spToken);      // pt = sp × 0.75
}
```

- QSS 只允许出现 `%token%` 占位符，**禁止字面色值**（G11）。示例：
  ```css
  QWidget#Root { background: %bg_base%; color: %text_primary%; }
  QPushButton#Primary { background: %accent%; color: %on_accent%; border-radius: 14px; }
  QPushButton#Primary:pressed { background: %accent_pressed%; }
  QPushButton#Secondary { background: %bg_elevated_2%; color: %accent_text%; border: 1px solid %outline%; }
  QPushButton#Danger { background: %error_15%; color: %error%; }
  QLabel#Caption { color: %text_secondary%; }
  ```
  其中 `%error_15%` 由 `Theme::qss()` 计算（`error` 15% alpha 叠 `bg_elevated`）。
- 主按钮白字：QSS 槽位 `%on_accent%`，只在 `Theme.cpp` 内取常量 `#FFFFFF`（该文件是 G11 的豁免范围）；其它文件一律写 `%on_accent%`。`Theme::onAccent()` 亦返回该色，供自绘控件使用。

**Windows 端 2026-12-29 对齐 Android Daylight v3 调色板**（`Theme.cpp` 常量表）：

| 项 | 取值 | 说明 |
| --- | --- | --- |
| 品牌主色 | 浅色 `#2563EB` / 深色 `#5B8DEF` | 与 Android `colors.xml` 同值；取代原 Apple 蓝 `#0071E3` |
| 其余语义色 | 与 §2.1 v3 表一致 | `text_*` / `ok` / `warn` / `error` / `separator` / `outline` / `shadow` 全部对齐 |
| Windows 追加令牌 | `BgRail`（side bar/标题栏/工具栏）、`AccentSoft`（选中浅底 / 禁用选中） | 枚举**尾部追加**（19 → 21），既有索引不变 |
| 层级 | 内容区 `BgBase`（浅纯白 / 深 `#0B1018`）→ 外壳 `BgRail` → 卡片 `BgElevated` | 侧栏与内容区用底色差分层，不再同色 |
| 卡片 | `CardFrame` 自绘：柔和投影（`Shadow` 三档叠加）+ 1px `Outline` + 20dp 圆角，四周内缩 `CardShadowMargin=6dp` | 取代 `QFrame#Card` QSS 规则；`makeCard()` 已带内缩边距 |
| 分段控件 | 容器 `BgElevated2`；选中段 `Accent` 实心 + `on_accent` 文字；禁用选中 `AccentSoft` + `text_tertiary` | 不再靠描边区分选中 |
| 侧栏选中项 | 内缩 6dp 的胶囊（`AccentSoft`）+ 左缘 3×18dp 主色竖条 | 不再铺满整条侧栏 |
| 渐进式披露 | 副屏未开启时「输出档位 / 旋转」置灰并显示原因行 | `refreshSecondary()` 同步 |

**必须使用语义色的控件（覆盖清单）**：所有 `QWidget` 背景、`QLabel/QCheckBox/QPushButton/QLineEdit/QListView/QTableView/QPlainTextEdit` 的前景/背景/边框、自绘图元（`QPainter` 填充与描边）、`QMenu`（自绘）、弹窗标题与说明、图标着色。
**豁免清单**：系统原生 IME 候选窗、`QFileDialog`/`QMessageBox` 等系统对话框（新代码禁止使用，旧代码按 §11 迁移）、托盘原生菜单的系统绘制的勾选/悬停高亮。

`ConsentDialog.cpp` 现状 → 目标：

| 位置 | 现状 | 目标 |
| --- | --- | --- |
| `ConsentDialog.cpp:35` | `color:#666` | `color: %text_secondary%` |
| `ConsentDialog.cpp:60` | `color:#0a6` | `color: %ok%` + `background: %bg_elevated_2%` + `border-radius:16px; padding:24px`（C12 码块） |
| `ConsentDialog.cpp:66` | `color:#666` | `color: %text_secondary%` |
| `ConsentDialog.cpp:39,54` | `QFont("Consolas")` | `Theme::monoFont(...)`（§3.3） |
| `ConsentDialog.cpp:23` | `setMinimumWidth(520)` | C22 规范：宽 520dp，最小高 360dp |

### 2.6 启动与系统主题

| 场景 | 规则 |
| --- | --- |
| Android 手机/平板 | 跟随系统（`Theme.Material3.DayNight`），实时切换，无闪烁、不重建 |
| Android TV | **强制浅色（v3）**：`LanApp.onCreate` 唯一一处 `AppCompatDelegate.setDefaultNightMode(MODE_NIGHT_NO)`（门禁 G14 = 恰好 1 处，且全仓 0 处 `MODE_NIGHT_YES`）；不响应系统深色 |
| Windows 首次启动 | **深色**（投屏长时间观看） |
| Windows 主题设置 | 设置页三段：深色 / 浅色 / 跟随系统；键 `ui/theme` ∈ {dark, light, system}，QSettings 持久化 |
| 跟随系统实现 | `QGuiApplication::styleHints()->colorScheme()` + `colorSchemeChanged`；**Qt ≥ 6.5 硬约束**（`CMakeLists.txt:26` 已 `find_package(Qt6 6.5 …)`，安装版本 6.7.2 见 `README.md:37`）；低于 6.5 直接构建失败，禁止降级 API |
| 无闪烁 | 在 `QApplication` 构造后、`MainWindow::show()` 之前 `Theme::setMode(...)` 并 `apply()`；禁止在 `showEvent` 里切主题 |

---

## 3 排版

### 3.1 字号令牌

| 令牌 | 用途 | Compact | Medium | Expanded | TV |
| --- | --- | --- | --- | --- | --- |
| `font_page_title` | 页面大标题 | 28sp | 32sp | 34sp | 40sp |
| `font_section` | 区块/卡片标题 | 20sp | 22sp | 22sp | 28sp |
| `font_body` | 正文、设备名、设置标题 | 16sp | 17sp | 17sp | 20sp |
| `font_caption` | 副标题、说明、胶囊旁注 | 12sp | 13sp | 13sp | 16sp |
| `font_button` | 按钮文字 | 16sp | 17sp | 17sp | 20sp |
| `font_pill` | 胶囊 | 12sp | 13sp | 13sp | 16sp |
| `font_stat` | 状态条数值 | 12sp | 13sp | 13sp | 16sp |
| `font_code` | 6 位配对码 | 40sp | 40sp | 40sp | 64sp |
| `font_fingerprint` | 指纹 | 13sp | 15sp | 15sp | 16sp |
| `font_tab` | 底部 Tab 标签 | 11sp | — | — | — |

字重：标题 700、区块标题/按钮/胶囊 600、正文/说明 400、配对码 700、指纹 400。
行高：标题 1.2×；正文 1.4×；说明 1.35×。字距：配对码 `0.2em`、指纹 `0.05em`、其余 0。
Windows 换算：`pt = sp × 0.75`（120% DPI 下仍以 pt 声明，由 Qt 缩放），必须取自 `Theme::type()`。

### 3.2 文本不换行规则

- 设备名最多 1 行，超出省略号；副标题 1 行省略。
- 说明文案允许 2 行，超出省略。
- 配对码/指纹**禁止换行**（指纹按 §6.13 的 2 行固定排版除外）。

### 3.3 等宽字体（配对码与指纹，安全比对元素）

| 平台 | 定义 |
| --- | --- |
| Android | `android:fontFamily="monospace"`（系统 Droid Sans Mono / Roboto Mono，数字等宽） |
| Windows | `QFontDatabase::systemFont(QFontDatabase::FixedFont)`；若族名不含 `mono`/`Consolas`/`Cascadia`，按回退链 `Cascadia Mono` → `Consolas` → `Courier New` 指定 |
| 共同要求 | 数字必须等宽（tabular）；字距用相对值（Android `letterSpacing=0.2`、Qt `setLetterSpacing(QFont::PercentageSpacing, 120)`），避免两端因字号不同导致间距不一致；**禁止**比例字体、**禁止** `fontFamily="sans-serif"` |

两端字号可不同（40sp / 30pt），但字体族类别、字距比例、分组规则必须一致，保证用户肉眼逐字符比对。

### 3.4 字体缩放与溢出

| 项 | 规则 |
| --- | --- |
| 支持档位 | 1.0 / 1.15 / 1.3（Android 系统字体大小上限 1.3）；>1.3 不在验收范围，ROM 允许 2.0 时**不得崩溃/重叠**，但不保证排版 |
| 容器 | 一切含文本的容器 `layout_height="wrap_content"` + `minHeight="@dimen/<form 值>"`；禁止用固定 `dp` 高度包文本（X3 检查） |
| 配对码 | 6 位 + 1 空格，字宽 0.62em、字距 0.2em → 总宽 4.92em。实测：Compact 内容宽 312dp，40sp 需 197dp，1.3 档 256dp，均不溢出；TV 64sp 需 315dp ≤ 752dp。溢出时按 4sp 步进降到 **28sp 下限**，禁止换行、禁止横向滚动 |
| 指纹 | 按 §6.13 固定 2 行，每行 ≤4 组；1.3 档允许降到 `font_fingerprint` −2sp |
| 列表行 | 行高为 `minHeight`，文本增高时行高随之增长（`row_height` 仅作最小值） |

---

## 4 空间

### 4.1 间距令牌

| 令牌 | 值 | 令牌 | 值 |
| --- | --- | --- | --- |
| `space_1` | 4dp | `space_6` | 24dp |
| `space_2` | 8dp | `space_7` | 32dp |
| `space_3` | 12dp | `space_8` | 48dp |
| `space_4` | 16dp | `space_9` | 56dp |
| `space_5` | 20dp | | |

v1.0 的「间距基数 12/16/16/20」概念**废止**（它无法回答「卡片间距 12 还是 16」）。改为下表按用途定值。

### 4.2 形态参数表（唯一数值表）

| 参数 | Compact | Medium | Expanded | TV |
| --- | --- | --- | --- | --- |
| `page_margin_h` | 24 | 32 | 48 | 56 |
| `page_margin_v` | 24 | 32 | 48 | 48 |
| `content_top` | 20 | 20 | 24 | 24 |
| `section_gap` | 24 | 24 | 32 | 32 |
| `card_gap`（卡片之间/网格列间距） | **12** | **12** | **16** | **16** |
| `row_gap`（列表行之间） | 8 | 8 | 8 | 8 |
| `inline_gap`（行内元素） | 8 | 8 | 8 | 12 |
| `row_height`（最小行高） | 72 | 76 | 80 | 88 |
| `touch_target` | 48 | 48 | 48 | 64 |
| `button_h` | 48 | 50 | 50 | 64 |
| `card_padding` | 20 | 20 | 20 | 20 |
| `pill_padding` | 6×12 | 6×12 | 6×12 | 8×16 |
| `pill_h` | 28 | 28 | 28 | 36 |
| `list_columns` | 1 | 1 | 2（仅当内容宽 ≥720dp，否则 1，见 §5.4） | 1 |
| `rail_width` | — | 200 | 280 | **176** |
| `tab_h` | 56 | 56 | — | — |

- 网格列数由代码按形态设置（`GridLayoutManager` spanCount），不通过布局文件差异实现。
- Expanded 双列时单卡最大宽 720dp，超出则整体居中（禁止卡片无限拉伸）。

### 4.3 卡片

- 圆角 20dp、内边距 `card_padding` 20dp、间距 `card_gap`、背景 `bg_elevated`、描边 1dp `separator`。
- 亮色加 `shadow`；暗色无阴影。
- 可点击卡片：按下 → `bg_elevated_2`，150ms；**无缩放**。

### 4.4 TV 焦点碰撞规则（可算）

```
每侧溢出 = 0.02 × 元素边长 + 3dp(focus_ring) + 2dp(安全余量)
相邻可聚焦元素最小间距 = ceil_to_2(每侧溢出)
```

实测代入：

| 元素边长 | 每侧溢出 | 取整 | 结论 |
| --- | --- | --- | --- |
| 88dp（列表行） | 0.02×88 + 3 + 2 = 6.76 | 8dp | `row_gap`=8 恰好不重叠（4.76 < 8） |
| 64dp（按钮/图标按钮） | 0.02×64 + 3 + 2 = 6.28 | 8dp | `row_gap`=8 满足 |
| 176dp（侧栏宽，水平方向） | 0.02×176 + 3 + 2 = 8.52 | 10dp | 侧栏与内容间距取 16dp（`card_gap` TV） |

附加硬规则：焦点容器的父布局必须 `clipChildren="false"` 或内边距 ≥8dp，否则 1.04 缩放会被裁切；TV 列表首/末项滚动后必须留 8dp 可见边距（`clipToPadding=false` + padding 8dp）。

---

## 5 断点与形态

### 5.1 判定（唯一算法）

```kotlin
fun resolveForm(ctx: Context): Form =
    if (isTelevision(ctx)) Form.TV
    else when (val w = ctx.resources.configuration.screenWidthDp) {
        in 0 until 600   -> Form.COMPACT
        in 600 until 840 -> Form.MEDIUM
        else             -> Form.EXPANDED
    }

fun isTelevision(ctx: Context) =
    ctx.resources.configuration.uiMode and UI_MODE_TYPE_MASK == UI_MODE_TYPE_TELEVISION ||
    ctx.packageManager.hasSystemFeature("android.software.leanback")
```

- 依据是**当前可用宽度**（`screenWidthDp`），不是 `sw`（最小边）：横竖屏切换会改变形态，与 §4.3 横竖屏规则一致。
- TV 判定优先于宽度：TV 永远 `Form.TV`，与像素宽度无关。

### 5.2 TV 是分支，不是第四档宽度

| 事实 | 后果 |
| --- | --- |
| `sw`/`w` 限定符在资源匹配顺序中**先于** UI mode | 若 TV 规格写在 `values-w840dp/`，宽 960dp 的 TV 会被平板规格劫持；若写在 `values-sw840dp/`，1080p@xhdpi 的 TV（960×540dp，sw=540）根本不命中 |
| TV 面板 dp 宽度不确定（540 / 960 / 1080dp 都可能） | TV **不得**从任何尺寸桶取值 |
| 结论 | TV 全部尺寸用 `tv_` 前缀，只在 `values/dimens.xml`（默认兜底）与 `values-television/dimens.xml`（覆盖）定义；布局用 `*_tv.xml` 由代码选择 |

### 5.3 资源目录与命名（无布局限定符目录）

```
res/
  values/colors.xml            # 亮色 19 键
  values-night/colors.xml      # 暗色 19 键（键集必须相同）
  values/dimens.xml            # Compact 值 + 全部 tv_* 兜底值
  values-w600dp/dimens.xml     # Medium 覆盖（禁止出现 tv_* 键）
  values-w840dp/dimens.xml     # Expanded 覆盖（禁止出现 tv_* 键）
  values-television/dimens.xml # TV 覆盖：必须包含全部 tv_* 键
  layout/
    page_devices_compact.xml  page_devices_rail.xml  page_devices_tv.xml
    page_pairing_compact.xml  page_pairing_rail.xml  page_pairing_tv.xml
    page_playback_compact.xml page_playback_rail.xml page_playback_tv.xml
    page_quality_compact.xml  page_quality_rail.xml  page_quality_tv.xml
    page_settings_compact.xml page_settings_rail.xml page_settings_tv.xml
    item_device_compact.xml   item_device_rail.xml   item_device_tv.xml
```

规则：

1. **不存在** `layout-sw600dp` / `layout-sw840dp` / `layout-television` 目录（G12a）。`rail` 变体服务 Medium 与 Expanded（差异由尺寸桶与列数实现），`tv` 变体服务 TV。
2. 代码用 `ResolveForm` 的结果 `setContentView(...)`；Adapter 同理选择 `item_device_<form>.xml`。
3. `page_*_tv.xml` / `item_device_tv.xml` 只能引用 `@dimen/tv_*`（迁移后用附录 A.3 `X5` 脚本校验）；`values-w600dp|w840dp/dimens.xml` 禁止出现 `tv_*` 键（G13b）。
4. 键命名：通用键 `page_margin_h`、`card_padding`…；TV 键 `tv_page_margin_h`、`tv_row_height`…；颜色键即 19 个令牌名。

### 5.4 三形态自洽矩阵 + TV 可行性验算

| 形态 | 宽度 | 尺寸桶 | 布局变体 | 导航 | 列数 | 页边距 | 标题字号 |
| --- | --- | --- | --- | --- | --- | --- | --- |
| Compact | <600dp | `values/` | `*_compact.xml` | 底部 Tab 3 项 | 1 | 24 | 28sp |
| Medium | 600–839dp | `values-w600dp/` | `*_rail.xml` | 侧栏 200dp | 1 | 32 | 32sp |
| Expanded | ≥840dp | `values-w840dp/` | `*_rail.xml` | 侧栏 280dp | 2（内容宽 ≥720dp 时） | 48 | 34sp |
| TV | UI mode | `values/` + `values-television/` | `*_tv.xml` | 侧栏 176dp（图标+文字） | 1 | 56/48 | 40sp |

列数判定（Expanded）：`内容宽 = screenWidthDp − rail_width − 2×page_margin_h`；`内容宽 ≥ 720dp → 2 列`，否则退回 1 列（避免 284dp 窄卡）。

**TV 960×540dp 验算（1920×1080 @ xhdpi，最常见的 Android TV 面板）**

| 项 | 计算 | 结果 |
| --- | --- | --- |
| 内容区宽 | 960 − 176(侧栏) − 56×2(左右边距) | **672dp** |
| 内容区高 | 540 − 48×2(上下边距) | **444dp** |
| 页头 | 标题 40sp×1.2=48 + 间距 8 + 副标题 16sp×1.35≈22 | 78dp |
| 列表可用高 | 444 − 78 − 24(`content_top`) | **342dp** |
| 可见行数 | 3 行 = 88×3 + 8×2 = 280dp | **3 行**（第 4 行起 D-pad 滚动，符合预期） |
| 卡片单列宽 | 672 − 40(卡内距) | 632dp（设备名 20sp 中文 16 字 ≈320dp，余量充足） |
| 配对码宽 | 4.92em × 64sp = 315dp | ≤672 ✓ 单行 |
| 焦点溢出 | 行 88dp → 4.76dp/侧 | ≤ `row_gap` 8dp ✓ |

**若改为双列**（本次否决）：每列 (672−16)/2 = 328dp，卡内 288dp，20sp 中文仅容 14 字，且遥控器横向焦点移动成本高 → **TV 恒单列**，与 §4.2 表一致。

### 5.5 五分辨率 → 形态（验收用例，mdpi AVD，px=dp）

| 用例 | screenWidthDp | 形态 | 布局变体 | 预期结构 |
| --- | --- | --- | --- | --- |
| 360×640 | 360 | Compact | `*_compact` | 底部 Tab 3 项；单列；边距 24；内容宽 312 |
| 600×960 | 600 | Medium | `*_rail` | 侧栏 200；单列；边距 32；内容宽 336 |
| 960×600（横屏） | 960 | Expanded | `*_rail` | 侧栏 280；边距 48；内容宽 584 < 720 → **单列** |
| 1280×720（横屏） | 1280 | Expanded | `*_rail` | 侧栏 280；边距 48；内容宽 904 ≥ 720 → **双列**（列宽 444） |
| 1920×1080 | 1920 | Expanded | `*_rail` | 侧栏 280；边距 48；内容宽 1544 → **双列**（列宽 764 封顶 720，居中） |
| TV 960×540dp（UI mode） | 960 | TV | `*_tv` | 侧栏 176；单列；3 行可见；边距 56/48 |
| TV 1920×1080dp（UI mode，mdpi 面板） | 1920 | TV | `*_tv` | 同上（必须与上一行完全一致，用于验证 TV 不受宽度影响） |

形态一律按 §5.1 的 `screenWidthDp` 判定：`960×600` 与 `1280×720` 是 Expanded（不是 Medium），因为判定只看**当前宽度**，不看短边；平板竖屏（768 宽）才是 Medium。

### 5.6 旋转与状态保持（唯一规则）

| 页面 | 规则 |
| --- | --- |
| `PlaybackActivity` | **保留** `android:configChanges="orientation\|screenSize\|keyboardHidden"`（`AndroidManifest.xml:51` 现状）。`onConfigurationChanged` 内：重算 Form → 重新 `setContentView`/更新方向相关尺寸 → **从 `SavedStateHandle` 恢复**：状态条可见性、OSD 显示计时、是否全屏。全屏标志在重建后必须保持 |
| 其余 4 页（Main/Pairing/Quality/Settings） | **禁止**声明 `configChanges`；状态放 `ViewModel` + `SavedStateHandle`，Activity 重建后恢复（扫描中状态、当前选中设备、画质草稿） |
| 门禁 | G7：manifest 中 `configChanges` 恰好 1 处，且位于 PlaybackActivity |

---

## 6 组件规范

### 6.0 组件总表

| ID | 组件 | Android | Windows |
| --- | --- | --- | --- |
| C01 | 页面骨架 | `page_*_<form>.xml` 根布局 | `WindowChrome` + `QStackedWidget` |
| C02 | 页头 | `PageHeader`（标题+副标题+右侧动作） | `QLabel#PageTitle` + `#PageSubtitle` |
| C03 | 底部标签栏 | `BottomTabBar`（仅 compact） | — |
| C04 | 侧边栏 | `SideRail`（rail/tv） | `SideRail`（240dp） |
| C05 | 卡片 | `CardView` | `QFrame#Card` |
| C06 | 设备行 | `item_device_<form>.xml` | `QListView` + `DeviceDelegate`（C21） |
| C07 | 状态胶囊 | `PillView` | `PillLabel` |
| C08 | 按钮 | `MaterialButton`（4 变体 style） | `QPushButton` 4 objectName |
| C09 | 设置行 | `SettingRow`（含 Switch/GroupHeader） | `QWidget#SettingRow` |
| C10 | 分段选择 | `SegmentedControl` | `QButtonGroup` + 4 `QPushButton` |
| C11 | 步进器 | `Stepper` | `QSpinBox#Stepper` |
| C12 | 配对码块 | `PairingCodeView` | `CodeBlock` |
| C13 | 指纹值 | `FingerprintView` | `FingerprintLabel` |
| C14 | 统计条 | `StatsBar` | `StatsBar` |
| C15 | 遥控器提示 | `OSDPrompt` | — |
| C16 | 空状态 | `EmptyState` | `EmptyState` |
| C17 | 危险确认对话框 | `DangerConfirmDialog` | `DangerConfirmDialog` |
| C18 | 扫描/加载行 | `ScanningRow` | `BusyRow` |
| C19 | Windows 窗口壳 | — | `WindowChrome`（§8） |
| C20 | 工具栏 | — | `Toolbar` |
| C21 | 数据列表/行 | — | `DataListView` + `DataDelegate`（设备行复用同一 delegate 的 `Device` 模式） |
| C22 | 配对确认弹窗 | — | `ConsentDialog` |
| C23 | 图标 | `VectorDrawable` | `SvgIcon` |

### 6.1 C01 页面骨架

- 结构：`[C02 页头] → [内容区（滚动容器）] → [C03 或 C04 导航]`。
- 内容区左右内边距 = `page_margin_h`，上下 = `page_margin_v`；页头与内容间距 = `content_top`。
- 导航在 compact 时固定底部（不随滚动隐藏）；rail/tv 时固定左侧全高。
- 背景 `bg_base`；导航层 `bg_glass`/`bg_glass_solid`。

### 6.2 C02 页头

- 标题 `font_page_title` / 700 / `text_primary`；副标题 `font_caption` / `text_secondary`，间距 8dp。
- 右侧动作区（如「扫描」按钮）与标题基线居中；窄屏时动作换行到标题下方（`inline_gap`）。
- 页头不做滚动吸顶（列表滚动时随内容滚出）。

### 6.3 C03 底部标签栏（仅 Compact）

- 高 `tab_h` 56dp，`bg_glass`/`bg_glass_solid` + 顶部 1dp `separator`。
- 3 项固定：设备（`ic_nav_devices`）/ 画面（`ic_nav_playback`）/ 设置（`ic_nav_settings`）。
- 图标 24dp + 标签 `font_tab`；选中 `accent_text`，未选中 `text_secondary`；点击区域整格 ≥48dp。
- **TV 禁止出现**（§7.3）。

### 6.4 C04 侧边栏

| 形态 | 宽 | 项样式 |
| --- | --- | --- |
| Medium | 200dp | 图标 24 + 标签 `font_body`，行高 48，左缩进 16 |
| Expanded | 280dp | 同上，行高 52，左缩进 20 |
| TV | 176dp | 图标 32 在上 + 4dp + 标签 `font_caption`(16sp) 在下，整体垂直居中（32+4+22=58 ≤ 行高 72）；焦点态整行 `bg_elevated_2` + 3dp `focus_ring` |
| Windows | 240dp | 图标 20 + 标签 14pt，行高 40；选中左侧 3dp `accent` 竖条 |

- 背景 `bg_elevated`（Windows）/ `bg_glass`（Android），右侧 1dp `separator`。
- 项数 Android 恒 3（一级），Windows 恒 5（§7.5）。

### 6.5 C05 卡片

- 见 §4.3。不可点击卡片响应无按下态；可点击卡片需 `clickable=true` + `focusable=true`（TV）。
- 卡片内标题 `font_section`/600；内容 `font_body`；说明 `font_caption`/`text_secondary`。

### 6.6 C06 设备行

| 部位 | 规格 |
| --- | --- |
| 最小高 | `row_height`（72/76/80/88） |
| 左 | 40dp 圆形底（`bg_elevated_2`）+ 24dp 设备图标（按类型：TV/手机/平板/PC） |
| 中 | 设备名 `font_body`/600/`text_primary`，1 行省略；副标题 `font_caption`/`text_secondary`：`IP · 延迟 · 分辨率` |
| 右 | C07 胶囊 + 8dp + `ic_chevron_right` 20dp（`text_tertiary`） |
| 点击 | 整行可点，命中区 ≥`touch_target`；按下 `bg_elevated_2` |
| TV | 焦点态：整行 `bg_elevated_2` + 3dp `focus_ring` + 1.04 缩放；行内不可再放独立可聚焦控件 |

### 6.7 C07 状态胶囊（7 状态，唯一枚举）

| key | 文案 | 底色 | 文字 | 只出现在 |
| --- | --- | --- | --- | --- |
| `connected` | 已连接 | `ok`@15% | `ok` | C06 行（设备列表） |
| `pending_confirm` | 待确认 | `warn`@15% | `warn` | C06 行（电脑尚未确认，来自协议 `consent=1`） |
| `waiting_pc` | 等待电脑确认 | `warn`@15% | `warn` | P-A2 配对页（C07 实例，位于 C12 码块下方） |
| `repin_required` | 需重新配对 | `warn`@15% | `warn` | P-A2 配对页（指纹与已存 Pin 不一致） |
| `failed` | 失败 | `error`@15% | `error` | C06 行、P-A2 配对页（超时/拒绝/不可达） |
| `offline` | 离线 | `text_tertiary`@12% | `text_secondary` | C06 行（历史记录） |
| `scanning` | 扫描中 | `accent`@15% | `accent_text` | **仅** C18（设备列表页，页头下方/扫描按钮旁；绝不放进 C06 行） |

- 形状：圆角 999dp，内边距 `pill_padding`，字号 `font_pill`/600，最小高 `pill_h`。
- v1.0「4 种胶囊 / 3 种列表态」不一致的问题由此表终结：**枚举 7 项，按页面限定出现位置**。

### 6.8 C08 按钮（4 变体）

| 变体 | 填充 | 文字 | 描边 | 用法 |
| --- | --- | --- | --- | --- |
| `primary` | `accent`，按下 `accent_pressed` | 白（QSS `%on_accent%`）/600 | — | 允许、开始扫描、应用 |
| `secondary` | `bg_elevated_2` | `accent_text` | 1dp `outline` | 返回、取消（非危险） |
| `danger` | `error`@15% | `error` | 1dp `error`@30% | 忘记设备、清空配对（必须经 C17） |
| `text` | 无 | `accent_text` | — | 拒绝、了解更多 |

- 高 `button_h`（48/50/50/64），圆角 14dp，横向内边距 20dp，字号 `font_button`/600；图标按钮 24dp 图标 + 8dp。
- **按下只变色，不缩放**（G15）。TV 焦点：3dp `focus_ring` + 1.04。
- Windows 用 objectName：`Primary` / `Secondary` / `Danger` / `Text`，状态用 QSS `:pressed`、`:hover`、`:disabled`。

### 6.9 C09 设置行

- 高 `minHeight` 56dp（TV 64dp），左右内边距 16dp；组内行间 1dp `separator`。
- 左：标题 `font_body`（`text_primary`）+ 可选副标题 `font_caption`（`text_secondary`，最多 2 行）。
- 右：控件（C10 / C11 / 开关 / 值文本）。开关：轨道 32×20dp，开 `accent`，关 `bg_elevated_2` + `outline`；滑块 16dp；整行可点。Android 用 `SwitchCompat` 自定义 track/thumb drawable 以对齐该尺寸；Windows 用 `QCheckBox` + 自绘指示器。
- 分组标题：`font_caption`/600/`text_secondary`，全角大写不适用中文，中文不加粗大写，组上方 `section_gap`，组内容包在圆角 20dp 的 `bg_elevated` 容器内。
- 危险行（忘记设备/清空配对）：标题 `error`，点击打开 C17。

### 6.10 C10 分段选择

- 容器圆角 12dp，背景 `bg_elevated_2`，内边距 2dp；每段高 40dp（TV 56dp），`font_button`。
- 选中段：背景 `bg_elevated`、文字 `text_primary`、1dp `outline`；未选中：文字 `text_secondary`。
- TV 焦点在段级：3dp `focus_ring`；D-pad 左右切换并立即生效。
- 用于：编码格式（自动/H.264/H.265）、主题（深色/浅色/跟随系统）、分辨率、帧率。

### 6.11 C11 步进器

- `[−] 值 [+]`：两个 44dp 方形按钮（TV 56dp）+ 中间值 `font_body`/600，宽 96dp。
- 按钮背景 `bg_elevated_2`，图标 `accent_text`；到边界时文字 `text_tertiary` 且不可聚焦。
- 替代触摸滑杆：**TV 禁止 SeekBar/Slider**（G10）；手机/平板也用步进器保证一致性。

### 6.12 C12 配对码块

| 项 | 规格 |
| --- | --- |
| 内容 | 协议 6 位数字（`Protocol.cpp:540-547` 的 `pairingCode`），分 3+3 显示，中间 1 个空格 |
| 字号 | `font_code` 40sp / TV 64sp / Windows 30pt |
| 字体 | §3.3 等宽；字距 0.2em；700 |
| 颜色 | 数字 `text_primary`；块背景 `bg_elevated_2`；圆角 16dp；内边距 `space_6` 24dp |
| 布局 | 单行、水平居中；禁止换行；溢出按 §3.4 降字号 |
| 语义 | 安全比对元素：进入页面即显示；不提供复制（避免剪贴板泄露）；不可聚焦、不可选中 |
| 辅助文案 | 码块上方 `font_caption`「请比对两端显示的 6 位码」；下方 C07 `waiting_pc` |

### 6.13 C13 指纹值（格式唯一，废止 XX-XX-XX-XX）

**数据源**：协议 `fp` = `SHA-256(identity_pub)` 的 **64 位小写十六进制**（`shared-protocol/spec/protocol.md:297`；字段定义 32 字节见 `shared-protocol/spec/tags.md:38`）。不做大小写以外的任何变换。

| 格式 | 规则 | 长度 | 用在哪 |
| --- | --- | --- | --- |
| `FP-FULL` | 64 位 hex，**8 组 × 8 位**，组间 `-`，小写 | 71 字符 | 配对页（C12 下方）、C22 配对确认弹窗、Windows 诊断/设置页「电脑指纹」 |
| `FP-COMPACT` | 取 `FP-FULL` **前 16 位**，4 组 × 4 位，`-` | 19 字符 | C06 行身份列、Windows 设备列表身份列、日志摘要 |

规则：

1. `FP-COMPACT` 必须是 `FP-FULL` 的前缀（去掉分隔符后逐字符相等），可机器断言。
2. **禁止** 2 字符一组：v1.0 的 `XX-XX-XX-XX` 只有 8 个 hex 字符（= 32/256 bit），既不是协议长度，也无法覆盖指纹的有效信息。
3. **禁止**大写、禁止混用大小写；显示与复制都用小写 64 位。
4. 排版：`FP-FULL` 最多 4 组一行 → 固定 2 行；字号 `font_fingerprint`、400、等宽、字距 0.05em、`text_secondary`、可选中（Windows 可复制；Android 配对页仅展示）。
5. 复制行为（Windows）：复制**原始 64 位无分隔符**字符串。
6. 比对语义：配对确认界面必须展示 `FP-FULL`；仅凭 `FP-COMPACT` 不得完成信任决策。
7. 现有实现迁移：`Protocol.cpp:549 fingerprintHex`（前 8 字节、8 组×2、大写空格）→ 改为 `FP-FULL`；`Protocol.cpp:559 compactFingerprint`（前 3 字节、6 位）→ 改为 `FP-COMPACT`（前 16 位 4 组）。Android `PairingActivity.kt:96` 直接显示 `ev.fingerprint`，需套用同一格式化函数；`PlaybackActivity.kt:130` 已按全量 hex 校验（`setExpectedFingerprint`），与 `FP-FULL` 一致。

### 6.14 C14 统计条（播放页）

- 位置：距内容顶部 24dp（TV 32dp），水平居中；高 48dp（TV 64dp）。
- 样式：`bg_glass`（TV/API<31 用 `bg_glass_solid`）、圆角 14dp、内边距 12×20dp、1dp `outline`。
- 三项：`延迟 32 ms` / `帧率 60 fps` / `码率 12.0 Mbps`；标签 `font_stat` `text_secondary`，数值 `font_stat` 600 `text_primary`，项间 `inline_gap`。
- 显隐：设置项「显示统计」开启时默认显示；进入播放页后 5s 自动隐藏；任意按键/触摸切换显示；切换动画 `motion_standard` 250ms（淡入 + 上移 8dp）。
- Data 来源：`FeedbackSender`/`STATS_INTERVAL_MS`（`PlaybackActivity.kt:57`），无需新增采样。

### 6.15 C15 遥控器提示（OSDPrompt）

| 项 | 规格 |
| --- | --- |
| 文案 | `方向键 移动 · OK 确认 · 返回 退出`（TV 播放页）；配对页为 `OK 继续 · 返回 取消` |
| 出现 | 首次进入该页面显示，持续 **5s**；用户任意按键/触摸立即隐藏；同一会话内不重复 |
| 样式 | 底部居中，距底 32dp（TV 48dp）；`bg_glass_solid`、圆角 999dp、内边距 8×16dp；`font_caption`、`text_secondary` |
| 动画 | 淡入淡出 `motion_standard` 250ms；不与 C14 重叠（C14 在顶、C15 在底） |
| 焦点 | 不可聚焦，不参与 D-pad 顺序 |

### 6.16 C16 空状态

- 结构：插画 → 16dp → 标题 `font_section`/600 → 8dp → 说明 `font_caption`/`text_tertiary` → 24dp → 主按钮（可选）。
- 插画：**自绘 VectorDrawable**，固定命名 `ic_empty_devices`（设备列表无设备）、`ic_empty_search`（扫描无结果）。
  - 画布 200×160dp（TV 240×192dp）；元素：显示器轮廓（圆角 16dp、2dp 描边、`text_tertiary`）+ 3 段同心弧（`accent_text`，透明度 100/60/30%）+ 底部 40dp 基线。
  - 禁止位图；禁止写死色值（用令牌）。
- Android 尺寸走 `@dimen/empty_illustration_w/h`（Compact/Medium/Expanded）与 `@dimen/tv_empty_illustration_w/h`（TV，`*_tv.xml` 只能引用 `tv_` 键）；Windows 用同一 SVG 渲染（C23 机制）。
- 验收：drawable 存在、双主题渲染、G8 允许清单通过、文案与插画间距 16dp。

### 6.17 C17 危险确认对话框

| 项 | 规格 |
| --- | --- |
| 触发 | C09 危险行（忘记这台电脑 / 清空所有配对）、Windows 移除设备、清空配对 |
| 结构 | 标题 `font_section`（如「忘记这台电脑？」）→ 说明 2 行（设备名 + 不可逆后果）→ 按钮行 |
| 按钮 | 左：`text`「取消」；右：`danger`「忘记并重新配对」/「清空」 |
| 默认焦点 | **取消**（Android：`DialogFragment` 在 `onStart` 里对取消按钮 `requestFocus()`；Windows：取消按钮 `setDefault(true)`，确认按钮 `setAutoDefault(false)`） |
| 行为 | 模态 + `scrim`；返回键/Esc = 取消；点击确认后立即执行并 Toast/状态条提示「已忘记，下次连接需重新配对」 |
| 尺寸 | 宽 = min(内容宽, 420dp)（TV 560dp）；圆角 20dp；内边距 24dp；Windows 宽 480dp、最小高 240dp |
| 实现 | Android：`DialogFragment` + `dialog_danger.xml`（不自带 Material 依赖的按钮样式）；Windows：`DangerConfirmDialog`（`QDialog` + `Theme`） |
| 现状 | `SettingsActivity.kt:49-50` 直接 `pinStore.forgetPc()` 无确认；`MainWindow.cpp:143` 用 `QMessageBox::question` → 均按本节迁移 |

### 6.18 C18 扫描/加载行

- 结构：左侧 20dp 环形进度（`accent_text`）+ 文案「正在扫描局域网…」`font_body` + 右侧「停止」`text` 按钮。
- 出现位置：设备列表页页头下方（**不是**列表行内）；扫描中 C06 行不出现 `scanning` 胶囊。
- 高 48dp；无动画时长超限（环形周期 1000ms，标注豁免）。

### 6.19 C19 Windows 窗口壳

见 §8。

### 6.20 C20 Windows 工具栏

- 高 44dp，背景 `bg_elevated`，底部 1dp `separator`；左侧两个全局开关：`允许被发现`（QCheckBox）、`暂停接受输入`；右侧状态文本 `font_caption`/`text_secondary`。
- 与设置页双向绑定（设置页同名开关同步）；数据源沿用现有信号 `discoverableToggled` / `inputPauseToggled`（`MainWindow.cpp:74,78`）。

### 6.21 C21 Windows 数据列表/行

- 用 `QListView` + 自定义 delegate（**替代 `QTableWidget` 裸表格**）；每行高 72dp，圆角 12dp 卡片式行，间距 8dp，背景 `bg_elevated`，悬停 `bg_elevated_2`，选中 1dp `accent` 描边。
- 行内容：主标题 `font_body`/600；次行 `font_caption`/`text_secondary`（多字段用 ` · ` 连接）；右侧 C07 胶囊或操作按钮（最多 1 个）。
- 空状态用 C16。

### 6.22 C22 配对确认弹窗（Windows）

| 项 | 规格 |
| --- | --- |
| 标题 | 「有新的电视请求连接这台电脑」（`font_section`/700） |
| 设备信息 | 4 行键值：设备名称 / IP 地址 / 型号 / 电脑指纹；键 `font_caption`/`text_secondary`，值 `font_body`；指纹用 C13 `FP-FULL` 等宽 |
| 配对码 | C12 码块（30pt），居中 |
| 说明 | 「请与电视上显示的 6 位码核对；不一致说明存在中间人攻击，请点『拒绝』。」`font_caption`/`text_secondary`，可换行 |
| 复选框 | 输入控制（默认允许）、剪贴板同步（默认关闭） |
| 倒计时 | 右侧「剩余 N 秒」`font_caption`/`warn`；底部 4dp 进度条（填充 `accent`，轨道 `bg_elevated_2`），总时长由 `timeoutMs` 决定 |
| 按钮 | 左 `text`「拒绝」；右 `secondary`「仅本次」+ `primary`「始终允许」。**默认按钮 = 拒绝**（回车 = 拒绝，「仅本次」「始终允许」需点击或 Tab 后空格）；`ConsentDialog.cpp:79` 现状 `m_allowOnce->setDefault(true)` 必须改为 `m_deny->setDefault(true)` |
| 尺寸 | 宽 520dp，最小高 360dp；圆角 20dp；内边距 24dp |
| 焦点 | 打开时焦点在「拒绝」；Tab 顺序：复选框 → 拒绝 → 仅本次 → 始终允许 |
| 文案统一 | 「仅本次」= `acceptOnce(false)`；「始终允许」= `acceptOnce(true)`；与现有 3 个按钮语义一一对应 |

### 6.23 C23 图标（唯一来源）

- 来源：**Material Symbols Outlined**（Google 官方），参数固定 `weight=400 / fill=0 / grade=0 / optical=24`，画布 24×24，描边烘焙为 path（视觉 2dp）。
- 交付：`docs/ui/icons/<semantic>.svg`（`fill="currentColor"`，不含写死色值）→ Android 转 `res/drawable/ic_<semantic>.xml`（`android:tint="@color/<token>"`）；Windows 用 Qt SVG 渲染后按 `Theme::color(Token)` 着色。
- 依赖：`CMakeLists.txt:26` 当前 `COMPONENTS Core Gui Widgets Network` **缺 `Svg`**，需增加（否则 Windows 无法渲染 SVG）。
- 语义名单（两端唯一，不得自行增删；29 个图标 + 2 个空态插画 = 31 个资源，G8 校验文件名）：

| semantic | Material Symbols | 尺寸 | 用色 |
| --- | --- | --- | --- |
| `device_tv` / `device_phone` / `device_tablet` / `device_pc` | tv / smartphone / tablet / computer | 24 | `text_primary` |
| `nav_devices` / `nav_playback` / `nav_settings` | devices / play_circle / settings | 24（TV 32） | 选中 `accent_text`，未选中 `text_secondary` |
| `quality` / `layout` / `diagnostics` | tune / grid_view / monitor_heart | 24（Windows 20） | `text_secondary` |
| `scan` / `refresh` | radar / refresh | 20 | `accent_text` |
| `back` / `close` / `check` | arrow_back / close / check | 24 | `text_primary` |
| `warn` / `error` / `info` | warning / error / info | 20 | `warn` / `error` / `accent_text` |
| `delete` / `copy` / `power` | delete / content_copy / power_settings_new | 20 | `error` / `accent_text` / `text_secondary` |
| `volume` / `keyboard` / `mouse` | volume_up / keyboard / mouse | 24 | `text_secondary` |
| `more` / `chevron_right` | more_horiz / chevron_right | 20 | `text_tertiary` |
| `window_min` / `window_max` / `window_close` | remove / crop_square / close | 20 | `text_secondary`，关闭悬停 `error` |
| `empty_devices` / `empty_search` | 自绘（§6.16） | 200×160 | `text_tertiary` + `accent_text` |

---

## 7 页面清单（唯一）

### 7.1 Android 5 页

| # | 页面 | Activity | 布局变体 | 组件序列 | 状态 | TV 焦点顺序 |
| --- | --- | --- | --- | --- | --- | --- |
| P-A1 | 设备列表 | `MainActivity` | `page_devices_{compact,rail,tv}` | C01→C02→C18（扫描中）→C05×N/C06×N→C16（空）→C03/C04 | 空闲 / 扫描中 / 有设备 / 空 / 网络错误 | C04 设备 → C08 扫描 → C06 首项 → … → C04 设置 |
| P-A2 | 配对 | `PairingActivity` | `page_pairing_*` | C01→C02→C12→C07→C13(FP-FULL)→C08 取消 | 等待电脑确认 / 指纹变化(需重新配对) / 超时 / 被拒绝 / 失败 | C12（只读）→ C08 取消 → 返回 |
| P-A3 | 播放 | `PlaybackActivity` | `page_playback_*` | C01(全屏 Surface)→C14→C15→C04（呼出） | 连接中 / 播放 / 降级 / 挂起 / 结束 | 画面不可聚焦；OK 切换 C14/C15；返回结束会话 |
| P-A4 | 画质 | `QualityActivity` | `page_quality_*` | C01→C02→C05×5（预设/编码/分辨率/帧率/码率）→C08 应用 | 默认 / 已修改未应用 / 应用失败 | C04 → 预设 → 编码 → 分辨率 → 帧率 → 码率 → 应用 |
| P-A5 | 设置 | `SettingsActivity` | `page_settings_*` | C01→C02→C05 组×5→C09/C10/C11→C17 | 默认 / 已修改 / 忘记确认中 | C04 → 连接组 → 画面组 → 音频组 → 隐私组（含危险项）→ 关于组 |

- 页面内文案 key 以 `strings.xml` 现有 key 为准（`title_devices`、`title_pairing`、`title_quality`、`title_settings`、`pairing_*`、`status_*`、`action_*`），新增 key 见 §11。
- 「画质」页分组：**编码格式**（自动/H.264/H.265，C10）、**分辨率**（1080p/720p/540p，C10）、**帧率**（60/30，C10）、**码率**（步进器，单位 Mbps，范围 2–20，步长 1）、**预设**（画质优先/流畅优先/自动）。每项右侧显示当前值，下方 `font_caption` 一行说明。
- 「设置」页分组：连接（自动连接、显示统计、允许被发现）、显示（画质默认预设 入口→P-A4、安全区）、音频（音量同步开关）、隐私（忘记这台电脑 → C17、清除所有配对 → C17）、关于（应用版本、协议版本、电视指纹、开源许可）。

### 7.2 Windows 1 主窗 5 页 + 2 弹窗 + 托盘

| # | 页面 | 实现 | 组件序列 | 要点 |
| --- | --- | --- | --- | --- |
| W1 | 设备 | `QStackedWidget` 页 0 | C02→C21（设备列表）→C08 `primary`「扫描」/行操作 | 列：名称 · IP · 身份(`FP-COMPACT`) · 状态胶囊 · 始终允许；行操作仅「信任/阻止/始终允许/移除并忘记」其一；「移除并忘记」走 C17 |
| W2 | 布局 | 页 1 | C02→C21（目标列表）→C08「新增主屏镜像目标」「旋转 +90°」「删除目标」 | 列：别名 · 显示器 · 画质(只读摘要) · 布局(x,y w×h) · 旋转 · 源状态；**分辨率/帧率按钮移出到 W3** |
| W3 | 画质 | 页 2（**新增**） | C02→C05×4→C10/C11→C08「应用到选中目标」 | 编码格式（自动/H.264/H.265，C10）、分辨率（1080p/720p/540p，C10）、帧率（60/30，C10）、码率（C11，2–20 Mbps）；作用域二选一：选中目标 / 新会话默认 |
| W4 | 诊断 | 页 3 | C02→只读文本区（等宽 `Theme::monoFont`）→C08「刷新」「复制电脑指纹」 | 文本含 `diagnosticSummary()` + `FP-FULL` 电脑指纹 + 活动会话；沿用现有 `refreshDiagnostics()` |
| W5 | 设置 | 页 4（**新增**） | C02→C05 组×5→C09/C10/C11→C17 | 见 §7.5 |
| W6 | 配对确认弹窗 | C22 | 见 §6.22 | 由 `ConsentUiGate` 触发 |
| W7 | 危险确认弹窗 | C17 | 见 §6.17 | W1/W5 调用 |
| — | 托盘菜单 | `TrayController` | 状态 / 允许被发现 / 暂停接受输入 / 开机自启 / 显示主窗口 / 退出 | 保持现状，仅改用 C23 图标与主题色 |

### 7.3 导航仲裁（唯一规则）

1. **一级导航恒定 3 项**（Android）：设备 / 画面 / 设置（「画面」= 播放页，含空闲态）。二级页 2 个：配对（从设备进入）、画质（从设置「显示」组进入，TV 也可从侧栏直达）。因此「3 Tab」与「5 页」不矛盾：3 个一级入口 + 2 个推入页。
2. **TabBar 只存在于 Compact**；Medium/Expanded 用侧栏 200/280；**TV 只有侧栏 176，任何形态都不得在 TV 上出现 TabBar**。
3. Windows 一级导航 5 项（设备/布局/画质/诊断/设置），无 TabBar、无二级推入页（弹窗除外）。
4. 跨端功能对应（允许不一致，但必须在此登记）：

| 功能 | Android | Windows |
| --- | --- | --- |
| 设备信任/移除 | P-A1 行操作 + P-A5 隐私组 | W1 行操作 |
| 配对确认 | P-A2（TV 端展示码与指纹） | W6（PC 端确认） |
| 画质 | P-A4 | W3 |
| 多显示器布局 | 无（TV 是单窗口） | W2 |
| 诊断/日志 | 无独立页（设置→关于内嵌） | W4 |
| 托盘/后台 | 无 | 托盘菜单 |

### 7.4 页面「组件序列」书写规则

- 只写组件 ID、顺序、文案 key、状态；**不写 dp/sp/色值**。
- 同一元素不得在页面节与本文件别处出现两份不同详度的规格（矛盾4 的根因），如需补充说明只能「见 §6.x」。

### 7.5 Windows 设置页（W5）逐项

| 组 | 项 | 控件 | 数据源 / 行为 |
| --- | --- | --- | --- |
| 通用 | 主题 | C10：深色 / 浅色 / 跟随系统 | QSettings `ui/theme`；实时应用（§2.6） |
| 通用 | 开机自启 | 开关 | 复用托盘 Run 键逻辑（`TrayController.cpp:132`） |
| 通用 | 启动时最小化到托盘 | 开关 | QSettings `ui/startMinimized`；`AppShell.cpp` 读取 |
| 网络 | 允许被发现 | 开关 | 与 C20 工具栏双向绑定（`discoverableToggled`） |
| 网络 | 暂停接受输入 | 开关 | 与 C20 双向绑定（`inputPauseToggled`） |
| 网络 | 发现端口 / 控制端口 / 反馈端口 | 只读文本 | 实际绑定值（`ports.md` §2 的顺序探测结果），非默认值 |
| 配对 | 已配对设备数 | 只读文本 | `DeviceRegistry` 计数 |
| 配对 | 管理设备 | `secondary` 按钮 | 跳转 W1 |
| 配对 | 清除所有配对 | 危险行 → C17 | 清空 Registry + Pin |
| 关于 | 版本 | 只读文本 | `project(... VERSION 1.1.0)`（`CMakeLists.txt:2`） |
| 关于 | 协议版本 | 只读文本 | 协议 `v=1` |
| 关于 | 电脑指纹 | C13 `FP-FULL` + 复制按钮 | `proto::fingerprintHex`（改造后为 FP-FULL） |
| 关于 | 开源许可 | `text` 按钮 | 打开许可文件 |

---

## 8 Windows 窗口壳（C19）

| 项 | 规格 |
| --- | --- |
| 标志 | `Qt::Window \| Qt::FramelessWindowHint`；**禁止原生标题栏** |
| 圆角 | 12dp（按 DPR 换算物理像素）；内容裁剪用 `QRegion` 或 `setMask` 同步圆角，避免四角透底 |
| 描边 | 1dp `outline`；最大化时圆角与描边均为 0 |
| 标题栏 | 高 44dp，背景 `bg_elevated`；左：应用图标 20dp + 标题 `font_body`/600；右三按钮 44×44dp（间距 8dp）：最小化 / 最大化 / 关闭（关闭悬停 `error` 10% 底 + `error` 图标） |
| 拖拽 | 整条标题栏（除按钮区）可拖动；双击标题栏 = 最大化/还原 |
| 缩放 | 8dp 外扩命中区；`nativeEvent` 处理 `WM_NCHITTEST` 返回 `HTLEFT/HTRIGHT/HTTOP/HTBOTTOM/HTTOPLEFT/…`；最大化状态下禁用缩放 |
| 最小尺寸 | **960×640dp**（`setMinimumSize`）；内容区 = 宽 − 240（侧栏），640 高下 5 页均可完整显示 |
| 最大尺寸 | 不设上限；最大化 = 当前屏幕可用区（扣除任务栏） |
| 最大化 | 允许；最大化后侧栏与内容区重新布局（内容区变宽，列数不变，卡片最大宽 720dp 居中） |
| 阴影 | 使用 DWM 系统阴影（`DwmExtendFrameIntoClientArea` 1px 边框）或 `shadow` 自绘；两者择一，禁止再加 `QGraphicsDropShadowEffect`（与 DWM 叠加发灰） |
| DPI | 必须支持 100/125/150/200%；所有 dp→px 换算经 `devicePixelRatio()`；禁止按 96 DPI 写死像素（G11 覆盖色值，尺寸走 `Theme::space/type`） |
| 键盘 | Tab 顺序：侧栏 → 内容区 → 底部操作；Esc 关闭弹窗；Enter 触发当前焦点按钮 |

---

## 9 禁止事项（每条可执行）

> 全部命令在仓库根 `lan-screen-casting/` 下运行；脚本见附录 A（保存为 UTF-8 **带 BOM**，否则 PowerShell 5.1 按 ANSI 读取中文路径会失败）。
> 「基线」列是本次实测结果（附录 B），不是目标值。

| # | 禁止 | 检查（G-id / 命令要点） | 豁免 | 基线 |
| --- | --- | --- | --- | --- |
| 1 | 裸色值 | G1：`res/**/*.xml` 中出现 `#RGB/#RRGGBB/#AARRGGBB` 或 `rgba(`，排除 `values(-night)/colors.xml` | 仅 2 个 colors.xml | **FAIL 20 处** |
| 2 | 裸尺寸/字号 | G2：`res/layout/*.xml` 中 `="\d+(dp\|sp)"`，**豁免 `0dp`**（ConstraintLayout 权重/`layout_weight` 的标准写法） | `0dp`、`match_parent`、`wrap_content`、`-1dp` | **FAIL 96 处**（总命中 101，其中 5 处 `0dp` 合法） |
| 3 | Material 2 紫 / 动态取色 | G3：`#6200EE\|#3700B3\|#BB86FC\|#CF6679\|@color/purple_\|colorPrimaryVariant\|DynamicColors`；G3b：任意 hex 落在色相 260–320 | 无 | **PASS**（`accent=#4FC3F7` hue 198.6） |
| 4 | `ListView` | G4：`<ListView` | 无（改 `RecyclerView` + `ListAdapter` + `DiffUtil`） | **FAIL 2 处**（`activity_main.xml:67`、`activity_quality.xml:18`） |
| 5 | 横向滚动容器 | G5：`HorizontalScrollView` | 无 | **PASS** |
| 6 | 深浅色键集不一致 | G6：两文件 `<color name>` 集合差集为 0，且各 19 个 | 无 | **FAIL**（`values-night/colors.xml` 缺失） |
| 7 | `configChanges` 扩散 | G7：manifest 中恰好 1 处 | 仅 `PlaybackActivity` | **PASS**（1 处，第 51 行） |
| 8 | 图标超出名单 | G8：`res/drawable/*.xml` 文件名 ∉ §6.23 允许清单 | 允许清单见脚本 `$allow` | **PASS** |
| 9 | 动效 >250ms | G9：`setDuration(n)`/`android:duration="n"`/`Duration = n`/`duration: n` 中 n>250 | 加载指示器循环周期（需注释标注） | **PASS** |
| 10 | TV 出现触摸专用控件 | G10：`res/layout/*_tv.xml` 中出现 `<SeekBar`/`<Slider`/`<ViewPager`/`<HorizontalScrollView` | 无（改 C11 步进器 + D-pad 滚动） | **PASS（空集，迁移后复验）** |
| 11 | Windows 裸色值 | G11：`windows-client/src/**/*.{cpp,h}` 中 hex/rgba，排除 `Theme.cpp/h` | 仅 `Theme.cpp` | **FAIL 3 处**（`ConsentDialog.cpp:35,60,66`） |
| 12 | 布局限定符目录 / 缺形态变体 | G12a：无 `layout-*` 目录；G12b：5 页 × 3 变体 + 3 个 item 变体，共 18 个 | 无 | G12a **PASS**；G12b **FAIL 18** |
| 13 | TV 键泄漏进尺寸桶 | G13a：`values-w600dp\|w840dp\|television/dimens.xml` 存在；G13b：尺寸桶内不得有 `tv_*` | 无 | G13a **FAIL 3 目录缺失**；G13b **PASS** |
| 14 | TV 出现亮色 | G14：`MODE_NIGHT_YES` 至少 1 处（TV 入口） | 无 | **FAIL**（0 处） |
| 15 | 按下缩放 | G15：`setScale(0.98` / `scaleX="0.98"` / `scaleY="0.98"` | 无（TV 焦点 1.04 不受限） | **PASS** |
| 16 | 缺必需依赖 | G16：`build.gradle.kts` 含 `material` 与 `recyclerview` | 无 | **FAIL 2 项** |

补充（不属于脚本门禁，属人工检查）：禁止在 TV 上使用需要滑动的控件；禁止在配对页提供「复制配对码」；禁止在 C22 把「始终允许」设为回车默认。

---

## 10 验收标准（可判定）

| # | 项 | 判定方法 | 本次状态 |
| --- | --- | --- | --- |
| V1 | 无裸色值 / 裸尺寸 | 附录 A 脚本 G1/G2/G11 | **已执行**：G1 20、G2 96、G11 3（均为基线，目标 0） |
| V2 | 深浅令牌齐全同名 | G6（各 19 键，差集 0） | **已执行**：FAIL（`values-night` 缺失） |
| V3 | 对比度 | 附录 A.2 脚本逐对复算；阈值：正文 ≥4.5、大字 ≥3.0、`text_tertiary` ≥3.0 | **已执行**：§2.2 全部数值 | 
| V4 | 动效上限 | G9 | **已执行**：PASS |
| V5 | 图标来源 | G8 + §6.23 名单 | **已执行**：PASS |
| V6 | TV 只用深色 | G14 + 目视 TV 用例 | **已执行**：FAIL（0 处） |
| V7 | 三形态断点自洽 | 逐条核对 §5.4 矩阵 + G12b | **未执行**（需先落地 18 个布局变体） |
| V8 | 五分辨率无重叠/截断/溢出 | X2：见下 | **未执行**（需 AVD） |
| V9 | TV 仅 D-pad 可完成全部操作 | 人工：每页从首项走完末项 + 确认/返回；截图留证 | **未执行**（需 TV AVD） |
| V10 | 字体缩放 1.0/1.15/1.3 不截断 | X6：三档各截 5 页；断言文本节点 bounds 高 ≥ 字号×1.15，配对码节点文本长度 = 6/7 且宽度 ≤ 容器 | **未执行**（需 AVD） |
| V11 | Windows 100/125/150/200% | 四档截图；断言无 1px 模糊线、侧栏宽恒定 240dp、卡片圆角不锯齿 | **未执行**（需 Windows 构建） |
| V12 | 触控目标 | X4：`uiautomator dump` 后所有 `clickable="true"` 节点 bounds ≥ 48（TV 64）dp | **未执行**（需 AVD） |

### 10.1 判定脚本 X2–X6

**X2 布局完整性（运行期，需 AVD）**：`adb shell uiautomator dump /sdcard/ui.xml` → `adb pull` → 对每个节点：

1. `bounds` 完整落在 `[0,0,W,H]` 内（无越界）；
2. 任意两个 `clickable="true"` 节点矩形交集面积 = 0（无重叠）；
3. 文本节点 `bounds` 高度 ≥ 字号 × 1.15（无纵向裁剪），且 `text` 未被省略号截断（除 §3.2 允许省略的字段）；
4. 页面根节点 `scrollable` 的滚动轴为 `vertical`（无横向滚动）。

**X3 文本容器静态检查（已执行，基线 PASS）**：含 `android:text` 的元素不得使用固定正 dp 的 `layout_height`（按钮/胶囊/开关类控件的高度属控件令牌，不在此列）：

```powershell
$root = 'D:\本机项目\lan-screen-casting'
$layout = "$root\android-tv-client\app\src\main\res\layout"
Get-ChildItem $layout -Filter *.xml | ForEach-Object {
  $raw = Get-Content $_.FullName -Raw -Encoding UTF8
  foreach ($m in [regex]::Matches($raw, '<([A-Za-z][A-Za-z0-9\.]*)(\s[^>]*?)/?>')) {
    $tag = $m.Groups[1].Value; $attrs = $m.Groups[2].Value
    $h = [regex]::Match($attrs, 'android:layout_height\s*=\s*"(\d+)dp"')
    if ($attrs -match 'android:text\s*=' -and $h.Success -and [int]$h.Groups[1].Value -gt 0 -and
        $tag -notmatch '^(Button|MaterialButton|ImageButton|PillView|CheckBox|Switch|SwitchCompat)$') {
      "{0}: <{1}> text with fixed height {2}dp" -f $_.Name, $tag, $h.Groups[1].Value
    }
  }
}
```

基线输出：`hits=0`（现有 `TextView` 均为 `wrap_content`）。

**X4 触控目标（运行期，需 AVD）**：`uiautomator dump` 后，Android 所有 `clickable="true"` 节点 bounds 宽高 ≥ 48dp；`*_tv` 页面 ≥64dp。低于阈值即 FAIL，并打印 `resource-id`。

**X5 TV 变体引用隔离（已执行，基线 PASS/空集）**：`res/layout/*_tv.xml` 中的 `@dimen/xxx` 必须以 `tv_` 开头，且必须在 `values-television/dimens.xml` 中有定义（双断言，避免回落到 Compact 值）：

```powershell
$root = 'D:\本机项目\lan-screen-casting'
$res = "$root\android-tv-client\app\src\main\res"
$tvDimens = Join-Path $res 'values-television\dimens.xml'
$tvKeys = @()
if (Test-Path $tvDimens) {
  $tvKeys = @([regex]::Matches((Get-Content $tvDimens -Raw), '<dimen name="(tv_[^"]+)"') | ForEach-Object { $_.Groups[1].Value })
}
Get-ChildItem (Join-Path $res 'layout') -Filter *_tv.xml | ForEach-Object {
  foreach ($m in [regex]::Matches((Get-Content $_.FullName -Raw), '@dimen/([a-z_0-9]+)')) {
    $k = $m.Groups[1].Value
    if ($k -notmatch '^tv_') { "PREFIX {0} @dimen/{1}" -f $_.Name, $k }
    elseif ($tvKeys -notcontains $k) { "UNDEFINED {0} @dimen/{1}" -f $_.Name, $k }
  }
}
```

基线输出：`PREFIX` 0 条、`UNDEFINED` 0 条（此时还没有 `*_tv.xml`，属空集通过）。

**X6 字体缩放（运行期，需 AVD）**：`adb shell settings put system font_scale 1.0 / 1.15 / 1.3`，每档对 5 页截图并跑 X2；额外断言配对码节点 `text` 长度 ∈ {6,7}（`123 456`）且其 bounds 宽 ≤ 父容器宽（即未截断、未换行）。

---

## 11 迁移（基线 → 本规范）

### 11.1 Android

| 文件 | 动作 | 依据 |
| --- | --- | --- |
| `res/values/colors.xml` | 重写为 19 个令牌（删 `bg_dark`/`bg_card`/`bg_card_focused`/`accent_dark`/`badge_consent`） | §2.1 |
| `res/values-night/colors.xml` | 新增 19 个同名暗色值 | §2.1、G6 |
| `res/values/dimens.xml` | 新增：Compact 值 + 全部 `tv_*` 兜底值 | §4.2、§5.3 |
| `res/values-w600dp/dimens.xml`、`values-w840dp/dimens.xml` | 新增（只含通用键，禁 `tv_*`） | §5.3、G13b |
| `res/values-television/dimens.xml` | 新增（只含 `tv_*`） | §5.2、G13a |
| `res/values/themes.xml:4` | `parent` → `Theme.Material3.DayNight.NoActionBar`，删 `#101014` 等硬编码 | §2.4 |
| `app/build.gradle.kts` | 加 `material:1.11.0`、`recyclerview:1.3.2` | G16 |
| `AndroidManifest.xml` | 不变；仅确认 `configChanges` 只存在于 PlaybackActivity（第 51 行） | §5.6、G7 |
| `res/layout/activity_*.xml`（5 个） | **重写**为 `page_*_{compact,rail,tv}.xml` 共 15 个；旧文件删除 | §5.3 |
| `res/layout/item_device.xml` | 重写为 `item_device_{compact,rail,tv}.xml` 共 3 个 | §5.3、G12b |
| `res/drawable/bg_*.xml` | 改为引用 `@color/` 令牌（不再写死 `#FFFFFF`、`#24242C`） | G1 |
| `res/drawable/ic_*.xml`、`ic_empty_*.xml` | 按 §6.23 / §6.16 生成 | G8 |
| `MainActivity.kt`、`PairingActivity.kt`、`QualityActivity.kt`、`SettingsActivity.kt` | 引入 `FormResolver`；按变体 `setContentView`；`ListView` → `RecyclerView`；删除硬编码尺寸；状态入 ViewModel | §5.1、§5.6、G4 |
| `PlaybackActivity.kt:57,130` | 保留 configChanges；`onConfigurationChanged` 重算 Form；状态条显隐入 `SavedStateHandle`；指纹改用 `FP-FULL` | §5.6、§6.13 |
| `SettingsActivity.kt:49-50` | 「忘记」改走 C17 二次确认 | §6.17 |
| TV 入口（`MainActivity`/Application） | 加 `AppCompatDelegate.setDefaultNightMode(MODE_NIGHT_YES)` | §2.6、G14 |
| `res/values/strings.xml` | 新增：`empty_devices_title/hint`、`empty_search_title/hint`、`pill_connected/pending/waiting/repin/failed/offline/scanning`、`settings_group_connection/display/audio/privacy/about`、`danger_forget_title/body/confirm`、`osd_hint_playback/pairing`、`stats_latency/fps/bitrate` | §6、§7 |

**旧色名映射**（迁移后全部删除）：

| 旧 | 新 |
| --- | --- |
| `bg_dark` `#101014` | `bg_base`（暗色 `#000000`） |
| `bg_card` `#1C1C22` | `bg_elevated`（暗色 `#1C1C1E`） |
| `bg_card_focused` `#2E3440` | `bg_elevated_2`（暗色 `#2C2C2E`） |
| `accent` `#4FC3F7` | `accent`（暗色 `#0E74E0`） |
| `accent_dark` `#0288D1` | `accent_pressed`（暗色 `#0A57AE`） |
| `text_primary` `#F2F2F2` | `text_primary`（暗色 `#FFFFFF`） |
| `text_secondary` `#9E9EA6` | `text_secondary`（暗色 `#98989F`） |
| `warn` `#FFB74D` | `warn`（暗色 `#FF9F0A`） |
| `error` `#EF5350` | `error`（暗色 `#FF6961`） |
| `ok` `#66BB6A` | `ok`（暗色 `#30D158`） |
| `badge_consent` `#FFB74D` | `warn`（由 C07 `pending_confirm` 表达） |

### 11.2 Windows

| 文件 | 动作 |
| --- | --- |
| 新增 `src/ui/Theme.h/.cpp` | 19 令牌 + `qss()` + `monoFont()` + `space()` + `type()`（§2.5） |
| `src/ui/MainWindow.cpp` | 3 Tab → 5 页（设备/布局/画质/诊断/设置，`addTab` 位置 150/255/283）；`QTableWidget` → `QListView`+delegate（C21）；`QMessageBox::question`（第 143 行）→ C17；全部样式走 `Theme` |
| `src/ui/ConsentDialog.cpp` | 硬编码色/字体 → `Theme`；指纹 → `FP-FULL`；「允许本次」→「仅本次」；默认按钮改「拒绝」（第 76–79 行） |
| 新增 `src/ui/DangerConfirmDialog.*`、`src/ui/WindowChrome.*` | C17、C19（§8） |
| `src/app/AppShell.cpp` | 窗口壳实例化；`QSettings ui/theme`、`ui/startMinimized` 读取；`show()` 前应用主题 |
| `CMakeLists.txt:26` | `find_package(Qt6 6.5 REQUIRED COMPONENTS Core Gui Widgets Network **Svg**)`（图标需要） |
| `src/protocol/Protocol.cpp:549,559` | `fingerprintHex` → `FP-FULL`；`compactFingerprint` → `FP-COMPACT`（前 16 位 4 组），并在协议单测同步期望值 |
| `src/ui/MainWindow.cpp:308`、`src/net/ControlServer.cpp:376` | 按新格式输出（列表用 COMPACT、弹窗/诊断用 FULL） |

### 11.3 落地顺序（避免半截状态）

1. 颜色/尺寸令牌 + 双主题（G1/G2/G6 变绿的前提）。
2. `FormResolver` + 18 个布局变体（5 页×3 + item×3，G12b）。
3. 组件 C01–C18 在 5 页上替换；`ListView` → `RecyclerView`（G4）。
4. Windows：`Theme` → 窗口壳 → 5 页 → 弹窗（G11）。
5. 指纹格式双端同步（§6.13），协议单测同步更新。
6. 全部门禁复跑，附录 B 更新为 PASS。

---

## 附录 A 门禁脚本

### A.1 `ui-gates.ps1`（保存为 UTF-8 带 BOM）

```powershell
$ErrorActionPreference = 'Stop'
$root = 'D:\本机项目\lan-screen-casting'
$res  = Join-Path $root 'android-tv-client\app\src\main\res'
$win  = Join-Path $root 'windows-client\src'
$man  = Join-Path $root 'android-tv-client\app\src\main\AndroidManifest.xml'
$gradle = Join-Path $root 'android-tv-client\app\build.gradle.kts'

function Show($id, $desc, $hits, $expect) {
    $n = @($hits).Count
    $verdict = if ($expect -eq 0) { if ($n -eq 0) { 'PASS' } else { 'FAIL' } } else { if ($n -eq $expect) { 'PASS' } else { 'FAIL' } }
    Write-Output ("[{0}] {1} -> hits={2} expect={3} => {4}" -f $id, $desc, $n, $expect, $verdict)
    @($hits) | Select-Object -First 5 | ForEach-Object { Write-Output ("      " + $_) }
}

# G1 raw color literals in Android res (semantic definition files exempt)
$g1 = @(Get-ChildItem $res -Recurse -Include *.xml | Where-Object { $_.FullName -notmatch '\\values(-night)?\\colors\.xml$' } |
        Select-String -Pattern '#[0-9A-Fa-f]{3,8}\b|rgba?\(' | ForEach-Object { "{0}:{1}: {2}" -f (Split-Path $_.Path -Leaf), $_.LineNumber, $_.Line.Trim() })
Show 'G1' 'raw color literals in res (excl. colors.xml)' $g1 0

# G2 raw dp/sp in layouts (0dp weight syntax exempt)
$g2 = @(Get-ChildItem (Join-Path $res 'layout') -Filter *.xml -ErrorAction SilentlyContinue |
        Select-String -Pattern '="\d+(\.\d+)?(dp|sp|dip)"' | Where-Object { $_.Line -notmatch '="(0dp|0dip)"' } |
        ForEach-Object { "{0}:{1}: {2}" -f (Split-Path $_.Path -Leaf), $_.LineNumber, $_.Line.Trim() })
Show 'G2' 'raw dp/sp in layout (0dp exempt)' $g2 0

# G3 banned purple literals / attributes / dynamic color
$purple = '#6200EE|#3700B3|#BB86FC|#CF6679|@color/purple_|colorPrimaryVariant|DynamicColors'
$g3 = @(Get-ChildItem $res -Recurse -Include *.xml | Select-String -Pattern $purple |
        ForEach-Object { "{0}:{1}: {2}" -f (Split-Path $_.Path -Leaf), $_.LineNumber, $_.Line.Trim() })
Show 'G3' 'banned purple literals/attrs/DynamicColors' $g3 0

function Hue([string]$hex) {
    $h = $hex.TrimStart('#'); $r=[Convert]::ToInt32($h.Substring(0,2),16)/255.0
    $g=[Convert]::ToInt32($h.Substring(2,2),16)/255.0; $b=[Convert]::ToInt32($h.Substring(4,2),16)/255.0
    $max=[Math]::Max($r,[Math]::Max($g,$b)); $min=[Math]::Min($r,[Math]::Min($g,$b)); $d=$max-$min
    if ($d -eq 0) { return 0 }
    $hue = if ($max -eq $r) { 60*((($g-$b)/$d) % 6) } elseif ($max -eq $g) { 60*((($b-$r)/$d)+2) } else { 60*((($r-$g)/$d)+4) }
    if ($hue -lt 0) { $hue += 360 }
    return [Math]::Round($hue,1)
}
$g3b = @(); $lightColors = Join-Path $res 'values\colors.xml'
if (Test-Path $lightColors) {
    foreach ($m in [regex]::Matches((Get-Content $lightColors -Raw), '#([0-9A-Fa-f]{6})')) {
        $hue = Hue ('#' + $m.Groups[1].Value)
        if ($hue -ge 260 -and $hue -le 320) { $g3b += ("colors.xml #{0} hue={1}" -f $m.Groups[1].Value, $hue) }
    }
}
Show 'G3b' 'hex in purple hue band 260-320' $g3b 0

# G4/G5 forbidden containers
$g4 = @(Get-ChildItem $res -Recurse -Include *.xml | Select-String -Pattern '<ListView|android\.widget\.ListView' |
        ForEach-Object { "{0}:{1}" -f (Split-Path $_.Path -Leaf), $_.LineNumber })
Show 'G4' 'ListView usage' $g4 0
$g5 = @(Get-ChildItem $res -Recurse -Include *.xml | Select-String -Pattern 'HorizontalScrollView' |
        ForEach-Object { "{0}:{1}" -f (Split-Path $_.Path -Leaf), $_.LineNumber })
Show 'G5' 'HorizontalScrollView usage' $g5 0

# G6 light/dark semantic key set equality
$nightColors = Join-Path $res 'values-night\colors.xml'
if ((Test-Path $lightColors) -and (Test-Path $nightColors)) {
    $l = @([regex]::Matches((Get-Content $lightColors -Raw), '<color name="([^"]+)"') | ForEach-Object { $_.Groups[1].Value } | Sort-Object -Unique)
    $d = @([regex]::Matches((Get-Content $nightColors -Raw), '<color name="([^"]+)"') | ForEach-Object { $_.Groups[1].Value } | Sort-Object -Unique)
    $diff = @($l | Where-Object { $d -notcontains $_ }) + @($d | Where-Object { $l -notcontains $_ })
    Show 'G6' ("light/dark key diff (L={0} D={1}, expect 19 both)" -f $l.Count,$d.Count) $diff 0
} else {
    Write-Output '[G6] light/dark key set equality -> values-night\colors.xml MISSING => FAIL'
}

# G7 configChanges must appear exactly once (PlaybackActivity)
$g7 = @(Select-String -Path $man -Pattern 'configChanges' | ForEach-Object { "Manifest:{0}" -f $_.LineNumber })
Show 'G7' 'configChanges declarations' $g7 1

# G8 icon resources must match the allowlist
$allow = @('ic_device_tv','ic_device_phone','ic_device_tablet','ic_device_pc','ic_nav_devices','ic_nav_playback','ic_nav_settings',
           'ic_quality','ic_layout','ic_diagnostics','ic_scan','ic_refresh','ic_back','ic_check','ic_close','ic_warn','ic_error',
           'ic_info','ic_delete','ic_copy','ic_power','ic_volume','ic_keyboard','ic_mouse','ic_more','ic_chevron_right',
           'ic_window_min','ic_window_max','ic_window_close','ic_empty_devices','ic_empty_search','ic_launcher','ic_launcher_bg','ic_launcher_fg','app_banner','bg_button','bg_card','bg_code_box','bg_glass')
$g8 = @(); Get-ChildItem (Join-Path $res 'drawable') -Filter *.xml -ErrorAction SilentlyContinue |
    ForEach-Object { if ($allow -notcontains $_.BaseName) { $g8 += $_.Name } }
Show 'G8' 'drawable not in icon allowlist' $g8 0

# G9 animation duration literal > 250ms (animation APIs only)
$animPat = 'setDuration\(\s*(\d+)|android:duration="(\d+)"|Duration\s*=\s*(\d+)|duration\s*:\s*(\d+)'
$g9 = @()
Get-ChildItem $root -Recurse -Include *.kt,*.xml,*.cpp -ErrorAction SilentlyContinue |
    Where-Object { $_.FullName -notmatch '\\(build|vcpkg_installed|_dl|_run|_probe)\\' } | ForEach-Object {
        $raw = Get-Content $_.FullName -Raw -ErrorAction SilentlyContinue
        if ($null -eq $raw) { return }
        foreach ($m in [regex]::Matches($raw, $animPat)) {
            foreach ($idx in 1..4) {
                if ($m.Groups[$idx].Success -and [int]$m.Groups[$idx].Value -gt 250) { $g9 += ("{0}: {1}" -f $_.Name, $m.Value) }
            }
        }
    }
Show 'G9' 'animation duration >250ms' $g9 0

# G10 TV layouts must not contain touch-only widgets
$g10 = @(); Get-ChildItem (Join-Path $res 'layout') -Filter *_tv.xml -ErrorAction SilentlyContinue |
    Select-String -Pattern '<SeekBar|<Slider|<ViewPager|<HorizontalScrollView' |
    ForEach-Object { "{0}:{1}" -f (Split-Path $_.Path -Leaf), $_.LineNumber }
Show 'G10' 'touch-only widgets in *_tv.xml (vacuous if none yet)' $g10 0

# G11 Windows raw color literals (Theme implementation exempt)
$g11 = @(Get-ChildItem $win -Recurse -Include *.cpp,*.h | Where-Object { $_.Name -notmatch '^Theme\.(cpp|h)$' } |
        Select-String -Pattern '#[0-9A-Fa-f]{3,8}\b|rgba?\(' |
        ForEach-Object { "{0}:{1}: {2}" -f $_.Name, $_.LineNumber, $_.Line.Trim() })
Show 'G11' 'raw color literals in Windows sources' $g11 0

# G12 layout form variants
$badDirs = @(Get-ChildItem $res -Directory | Where-Object { $_.Name -match '^layout-' } | ForEach-Object { $_.Name })
Show 'G12a' 'layout-* qualifier dirs' $badDirs 0
$missing = @()
foreach ($p in @('page_devices','page_pairing','page_playback','page_quality','page_settings','item_device')) {
    foreach ($f in @('compact','rail','tv')) {
        if (-not (Test-Path (Join-Path (Join-Path $res 'layout') ("{0}_{1}.xml" -f $p,$f)))) { $missing += ("{0}_{1}.xml" -f $p,$f) }
    }
}
Show 'G12b' 'missing <page>_<form>.xml variants' $missing 0

# G13 dimens buckets and tv_ prefix isolation
foreach ($d in @('values-w600dp','values-w840dp','values-television')) {
    $fp = Join-Path (Join-Path $res $d) 'dimens.xml'
    $state = 'MISSING'; if (Test-Path $fp) { $state = 'present' }
    Write-Output ("[G13a] {0}\dimens.xml -> {1}" -f $d, $state)
}
$badTvKeys = @()
foreach ($d in @('values-w600dp','values-w840dp')) {
    $fp = Join-Path (Join-Path $res $d) 'dimens.xml'
    if (Test-Path $fp) {
        foreach ($m in [regex]::Matches((Get-Content $fp -Raw), '<dimen name="(tv_[^"]+)"')) { $badTvKeys += ("{0}: {1}" -f $d, $m.Groups[1].Value) }
    }
}
Show 'G13b' 'tv_* keys inside size buckets' $badTvKeys 0

# G14 TV forces dark mode
$g14 = @(Get-ChildItem $root -Recurse -Include *.kt -ErrorAction SilentlyContinue |
        Where-Object { $_.FullName -notmatch '\\(build|vcpkg_installed|_dl|_run|_probe)\\' } |
        Select-String -Pattern 'MODE_NIGHT_YES' | ForEach-Object { "{0}:{1}" -f $_.Name, $_.LineNumber })
Show 'G14' 'MODE_NIGHT_YES declarations (expect >=1)' $g14 1

# G15 press-scale ban
$g15 = @(Get-ChildItem $root -Recurse -Include *.kt,*.cpp,*.xml -ErrorAction SilentlyContinue |
        Where-Object { $_.FullName -notmatch '\\(build|vcpkg_installed|_dl|_run|_probe)\\' } |
        Select-String -Pattern 'setScale\(\s*0\.98|scaleX="0\.98"|scaleY="0\.98"' |
        ForEach-Object { "{0}:{1}" -f $_.Name, $_.LineNumber })
Show 'G15' 'press-scale 0.98 usage' $g15 0

# G16 required UI dependencies
$g16 = @()
if (Test-Path $gradle) {
    $txt = Get-Content $gradle -Raw
    foreach ($dep in @('com.google.android.material:material','androidx.recyclerview:recyclerview')) {
        if ($txt -notmatch [regex]::Escape($dep)) { $g16 += ("missing dependency: {0}" -f $dep) }
    }
}
Show 'G16' 'missing Gradle UI dependencies' $g16 0
```

一行版等价检查（Linux/macOS 或 Git Bash，按需替换路径）：

```bash
# G4 不可接受：布局中出现 ListView
grep -rn "<ListView" android-tv-client/app/src/main/res/layout/
# G2 裸尺寸（先看总量，再人工排除 0dp）
grep -rEo '="[0-9]+(\.[0-9]+)?(dp|sp)"' android-tv-client/app/src/main/res/layout/ | grep -v '="0dp"' | wc -l
# G11 Windows 裸色值
grep -rnE '#[0-9A-Fa-f]{6}' windows-client/src --include=*.cpp --include=*.h | grep -v Theme.cpp
```

### A.2 `contrast.ps1`（对比度复算）

按 WCAG 2.1：线性化通道 `c/255`，`if c/255 <= 0.03928 then c/325.12 else ((c/255+0.055)/1.055)^2.4`；`L = 0.2126R + 0.7152G + 0.0722B`；`ratio = (max(L1,L2)+0.05)/(min(L1,L2)+0.05)`。半透明色先按「前景 α 叠背景实色」合成再算。逐对打印 §2.2 的表格值，任何一行低于阈值即退出码非 0。

---

## 附录 B 基线实测记录（2026-12-08）

命令：`powershell -NoProfile -ExecutionPolicy Bypass -File ui-gates.ps1`（脚本 = 附录 A.1，仓库未修改）

```
[G1]  raw color literals in res (excl. colors.xml)  hits=20 expect=0  => FAIL
       app_banner.xml:7  #0D47A1 / :8 #101014 / :13 #00000000 / :14 #4FC3F7
       bg_button.xml:7   #FFFFFF / :13 #24242C
[G2]  raw dp/sp in layout (0dp exempt)              hits=96 expect=0  => FAIL
       activity_main.xml:8 padding="32dp" / :16 textSize="28sp" / :36 layout_width="220dp"
[G3]  banned purple literals/attrs/DynamicColors    hits=0  expect=0  => PASS
[G3b] hex in purple hue band 260-320                hits=0  expect=0  => PASS
[G4]  ListView usage                                hits=2  expect=0  => FAIL
       activity_main.xml:67 / activity_quality.xml:18
[G5]  HorizontalScrollView usage                    hits=0  expect=0  => PASS
[G6]  light/dark key set equality                   values-night\colors.xml MISSING => FAIL
[G7]  configChanges declarations                    hits=1  expect=1  => PASS   (Manifest:51)
[G8]  drawable not in icon allowlist                hits=0  expect=0  => PASS
[G9]  animation duration >250ms                     hits=0  expect=0  => PASS
[G10] touch-only widgets in *_tv.xml                hits=0  expect=0  => PASS (空集)
[G11] raw color literals in Windows sources         hits=3  expect=0  => FAIL
       ConsentDialog.cpp:35 color:#666 / :60 color:#0a6 / :66 color:#666
[G12a] layout-* qualifier dirs                      hits=0  expect=0  => PASS
[G12b] missing <page>_<form>.xml variants           hits=18 expect=0  => FAIL
[G13a] values-w600dp\dimens.xml                     MISSING
[G13a] values-w840dp\dimens.xml                     MISSING
[G13a] values-television\dimens.xml                 MISSING
[G13b] tv_* keys inside size buckets                hits=0  expect=0  => PASS
[G14] MODE_NIGHT_YES declarations                   hits=0  expect=1  => FAIL
[G15] press-scale 0.98 usage                        hits=0  expect=0  => PASS
[G16] missing Gradle UI dependencies                hits=2  expect=0  => FAIL
       material / recyclerview
```

补充实测（评审第「无法落地2」条复现）：

```
cd android-tv-client\app\src\main\res\layout
findstr /r /c:"\"[0-9][0-9]*dp\"" /c:"\"[0-9][0-9]*sp\"" *.xml | find /c /v ""
→ 101            （其中 "0dp" 合法权重写法 5 处，故 G2 违规 96 处）
```

对比度实测（附录 A.2 算法，已执行）关键值：`text_secondary` 亮色 4.69/5.23（`bg_base`/`bg_elevated`）、暗色 7.33/5.94；`#FFFFFF`/`accent` 亮 4.70、暗 4.57；胶囊最低 4.58（`warn` 亮色）；`text_tertiary` 亮 3.08/3.43（豁免项，≥3.0）。

静态判定脚本实测：

```
[X3] 含 android:text 且固定正 dp 高度的元素     hits=0  => PASS
[X5] *_tv.xml 中非 tv_ 前缀的 @dimen 引用       hits=0  => PASS（空集，无 tv 变体）
```

**结论**：门禁全部可执行（21 条 gate 行的脚本已从本文件提取并复跑，输出与本记录一致）。当前 **9 项未通过**：G1、G2、G4、G6、G11、G12b、G14、G16（脚本打印 `FAIL`，共 8 条）+ G13a（打印 3 行 `MISSING`）。全部对应 §11 迁移项，迁移完成后应全绿。G10 与 X5 为空集通过，需在 18 个布局变体落地后复验。
