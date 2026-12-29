#pragma once
// 设计令牌 —— 唯一色值 / 字号 / 间距 / 圆角持有者。
// 依据 docs/ui-design-spec.md §2（19 个语义色）、§3（字号）、§4（间距）、§8（窗口壳）。
// 其它源文件禁止出现字面色值（门禁 G11）；所有尺寸从 Theme::Metrics / space() / type() 取值。

#include <QColor>
#include <QFont>
#include <QObject>
#include <QString>

class QWidget;

namespace lsc {

// 21 个语义令牌：前 19 个与 Android 端同名同序（§2.1），
// BgRail / AccentSoft 是 Windows 端「侧栏分层 + 选中态浅底」的补充令牌（追加在尾部，不改既有索引）。
enum class Token {
    BgBase,         // 页面底色（内容区）
    BgElevated,     // 卡片 / 弹窗
    BgElevated2,    // 卡内嵌块 / 次按钮 / 按下态
    BgGlass,        // 毛玻璃层（Windows 不使用，保留同名令牌）
    BgGlassSolid,   // 毛玻璃退化
    TextPrimary,
    TextSecondary,
    TextTertiary,
    Separator,
    Outline,
    Accent,
    AccentPressed,
    AccentText,
    FocusRing,
    Ok,
    Warn,
    Error,
    Scrim,
    Shadow,
    BgRail,         // 侧边栏 / 标题栏 / 工具栏底色（与内容区 BgBase 拉开一层）
    AccentSoft      // 主色浅底：侧栏选中项 / 分段控件禁用选中态
};

// 字号令牌（§3.1）；Windows 以 pt 声明：pt = sp × 0.75。
enum class TypeToken {
    PageTitle,
    Section,
    Body,
    Caption,
    Button,
    Pill,
    Stat,
    Code,
    Fingerprint,
    Tab
};

enum class ThemeMode { Dark, Light, FollowSystem };

// 主题切换广播：自绘控件与弹窗据此重绘 / 重设样式表。
class ThemeSignals : public QObject {
    Q_OBJECT
public:
    static ThemeSignals* instance();
    void notify();

signals:
    void changed();

private:
    explicit ThemeSignals(QObject* parent = nullptr);
};

namespace Theme {

// ---- 颜色 ----
const QColor& color(Token token);
QColor withAlpha(Token token, qreal alpha);
QColor onAccent();  // 主按钮前景；实现内持有唯一常量（G11 豁免范围）

// ---- 样式表 ----
QString qss();
void apply(QWidget* root);
void refresh();

// ---- 模式 ----
void setMode(ThemeMode mode);
ThemeMode mode();
bool isDark();
QString modeKey(ThemeMode mode);
ThemeMode modeFromKey(const QString& key);

// ---- 排版 ----
QFont font(TypeToken token, int weight = 400);
QFont monoFont(TypeToken token);
qreal sp(TypeToken token);   // 设计稿 sp 值
int type(TypeToken token);   // 换算后的 pt（四舍五入）

// ---- 间距 ----
int space(int n);  // space_1..space_9 → 4/8/12/16/20/24/32/48/56

// ---- 尺寸常量（单位：dp，Qt 逻辑像素；DPR 由 Qt 负责） ----
namespace Metrics {
constexpr int WindowRadius = 12;
constexpr int WindowBorder = 1;
constexpr int ResizeHitMargin = 8;
constexpr int TitleBarHeight = 44;
constexpr int WindowButton = 44;
constexpr int RailWidth = 240;
constexpr int RailItemHeight = 36;
constexpr int RailItemSpacing = 2;
constexpr int RailLabelPt = 14;  // C04：Windows 侧栏标签 14pt
constexpr int RailIconSize = 18;
constexpr int RailIconInset = 14;
constexpr int RailLabelInset = 38;      // 图标 14 + 18 + 6 间隙
constexpr int RailSelectedInset = 6;    // 选中胶囊左右内缩，不铺满整条侧栏
constexpr int RailAccentWidth = 3;
constexpr int RailAccentHeight = 18;
constexpr int ToolbarHeight = 44;
constexpr int StatusTextMaxWidth = 320;
constexpr int StatusIconSize = 16;

constexpr int PageMarginH = 32;
constexpr int PageMarginV = 24;
constexpr int ContentTop = 20;
constexpr int ContentMaxWidth = 720;  // §8：最大化时内容列上限并居中

constexpr int SectionGap = 24;
constexpr int CardGap = 12;
constexpr int RowGap = 8;
constexpr int InlineGap = 8;

constexpr int RowHeight = 72;
constexpr int TouchTarget = 48;
constexpr int ButtonHeight = 50;
constexpr int TextButtonHeight = 32;
constexpr int SettingRowHeight = 56;
constexpr int CardPadding = 20;
constexpr int CardShadowMargin = 6;   // 卡片四周留给投影的外边距（内容区自动内缩）
constexpr int SettingLabelWidth = 88; // 行标签固定列宽（副屏页「输出档位 / 旋转」左列对齐）
constexpr int HelpIconSize = 16;
constexpr int PillHeight = 28;
constexpr int PillPaddingH = 12;
constexpr int PillPaddingV = 6;

constexpr int RadiusCard = 20;
constexpr int RadiusButton = 14;
constexpr int RadiusInput = 12;
constexpr int RadiusSegment = 10;   // 分段控件选中胶囊（容器 r_input 12 - 2px 内边距）
constexpr int RadiusCode = 16;
constexpr int RadiusDialog = 20;
constexpr int ButtonPaddingH = 20;
constexpr int SwitchWidth = 32;
constexpr int SwitchHeight = 20;
constexpr int SwitchThumb = 16;
constexpr int SegmentHeight = 44;
constexpr int SegmentItemHeight = 40;
constexpr int StepperButtonSize = 44;
constexpr int StepperValueWidth = 96;

constexpr int DialogWidthConsent = 520;
constexpr int DialogWidthDanger = 480;
constexpr int DialogMinHeightConsent = 360;
constexpr int DialogMinHeightDanger = 240;
constexpr int DialogPadding = 24;

constexpr int CodeBlockPadding = 24;
constexpr int FingerprintSize = 13;

constexpr int EmptyIllustrationW = 200;
constexpr int EmptyIllustrationH = 160;
constexpr int EmptyHintMaxWidth = 520;
constexpr int EmptyTitleGap = 16;
constexpr int EmptyHintGap = 8;
constexpr int EmptyActionGap = 24;

constexpr int DiagnosticsTextMinHeight = 150;
constexpr int LogTextMinHeight = 110;

constexpr int MotionQuick = 150;      // 按压 / 悬停 / 开关
constexpr int MotionStandard = 250;   // 页面 / 弹窗

constexpr int IconSize = 24;
constexpr int IconSizeSmall = 20;
constexpr int DeviceAvatar = 40;
constexpr int CodeBarHeight = 4;
constexpr int ScrollBarWidth = 10;
}  // namespace Metrics

}  // namespace Theme
}  // namespace lsc
