#include "Theme.h"

#include <QApplication>
#include <QCoreApplication>
#include <QDebug>
#include <QFontDatabase>
#include <QHash>
#include <QPointer>
#include <QStyleHints>
#include <QVector>
#include <QWidget>

#include <algorithm>
#include <array>

namespace lsc {
namespace {

// ---- 调色板（唯一允许出现字面色值的位置，G11 豁免） ----
using Palette = std::array<QColor, 21>;

constexpr int ti(Token token) { return static_cast<int>(token); }

// 品牌主色沿用 Android Daylight v3：浅色 #2563EB / 深色 #5B8DEF（沉稳科技蓝，
// 取代此前 Apple 蓝 #0071E3）。Windows 额外分层：内容区 BgBase / 外壳 BgRail /
// 卡片 BgElevated / 卡内嵌块 BgElevated2；BgRail 取 Android bg_base 同值。
Palette makeLightPalette() {
    Palette p{};
    p[ti(Token::BgBase)] = QColor(0xFF, 0xFF, 0xFF);        // 内容区纯白
    p[ti(Token::BgRail)] = QColor(0xF3, 0xF5, 0xF9);        // 侧栏 / 标题栏 / 工具栏浅灰
    p[ti(Token::BgElevated)] = QColor(0xFF, 0xFF, 0xFF);    // 卡片
    p[ti(Token::BgElevated2)] = QColor(0xE9, 0xED, 0xF4);   // 次按钮 / 分段条 / 卡内嵌块
    p[ti(Token::BgGlass)] = QColor(255, 255, 255, 184);
    p[ti(Token::BgGlassSolid)] = QColor(0xFB, 0xFC, 0xFE);
    p[ti(Token::TextPrimary)] = QColor(0x12, 0x19, 0x26);
    p[ti(Token::TextSecondary)] = QColor(0x4A, 0x55, 0x68);
    p[ti(Token::TextTertiary)] = QColor(0x8B, 0x96, 0xA8);
    p[ti(Token::Separator)] = QColor(0x4A, 0x55, 0x68, 0x24);
    p[ti(Token::Outline)] = QColor(0x12, 0x19, 0x26, 0x14);
    p[ti(Token::Accent)] = QColor(0x25, 0x63, 0xEB);
    p[ti(Token::AccentPressed)] = QColor(0x1D, 0x4E, 0xD8);
    p[ti(Token::AccentText)] = QColor(0x1D, 0x4E, 0xD8);
    p[ti(Token::FocusRing)] = QColor(0x25, 0x63, 0xEB);
    p[ti(Token::Ok)] = QColor(0x15, 0x80, 0x3D);
    p[ti(Token::Warn)] = QColor(0xB4, 0x53, 0x09);
    p[ti(Token::Error)] = QColor(0xB9, 0x1C, 0x1C);
    p[ti(Token::Scrim)] = QColor(0x12, 0x19, 0x26, 0x66);
    p[ti(Token::Shadow)] = QColor(0x12, 0x19, 0x26, 0x29);
    p[ti(Token::AccentSoft)] = QColor(0xE4, 0xEC, 0xFD);    // tonal 容器：选中项 / 禁用选中
    return p;
}

Palette makeDarkPalette() {
    Palette p{};
    p[ti(Token::BgBase)] = QColor(0x0B, 0x10, 0x18);        // 内容区最暗
    p[ti(Token::BgRail)] = QColor(0x0F, 0x15, 0x20);        // 侧栏略亮一层（= Android bg_base）
    p[ti(Token::BgElevated)] = QColor(0x17, 0x1F, 0x2D);    // 卡片
    p[ti(Token::BgElevated2)] = QColor(0x22, 0x2D, 0x3F);
    p[ti(Token::BgGlass)] = QColor(23, 31, 45, 184);
    p[ti(Token::BgGlassSolid)] = QColor(0x13, 0x1A, 0x26);
    p[ti(Token::TextPrimary)] = QColor(0xF2, 0xF5, 0xFA);
    p[ti(Token::TextSecondary)] = QColor(0xA7, 0xB2, 0xC4);
    p[ti(Token::TextTertiary)] = QColor(0x7C, 0x8A, 0xA0);
    p[ti(Token::Separator)] = QColor(0xA7, 0xB2, 0xC4, 0x2E);
    p[ti(Token::Outline)] = QColor(0xF2, 0xF5, 0xFA, 0x1F);
    p[ti(Token::Accent)] = QColor(0x5B, 0x8D, 0xEF);
    p[ti(Token::AccentPressed)] = QColor(0x7F, 0xA6, 0xF5);
    p[ti(Token::AccentText)] = QColor(0x9D, 0xBD, 0xF7);
    p[ti(Token::FocusRing)] = QColor(0x7F, 0xA6, 0xF5);
    p[ti(Token::Ok)] = QColor(0x4A, 0xDE, 0x80);
    p[ti(Token::Warn)] = QColor(0xFB, 0xBF, 0x24);
    p[ti(Token::Error)] = QColor(0xF8, 0x71, 0x71);
    p[ti(Token::Scrim)] = QColor(0, 0, 0, 153);
    p[ti(Token::Shadow)] = QColor(0, 0, 0, 153);
    p[ti(Token::AccentSoft)] = QColor(0x1E, 0x3A, 0x5F);
    return p;
}

const Palette kLight = makeLightPalette();
const Palette kDark = makeDarkPalette();

bool g_dark = true;                       // 深色为默认（§2.6）
ThemeMode g_mode = ThemeMode::Dark;
bool g_watcherInstalled = false;
QVector<QPointer<QWidget>> g_roots;

QString cssColor(const QColor& c) {
    return c.alpha() == 255 ? c.name() : c.name(QColor::HexArgb);
}

bool systemPrefersDark() {
    if (!QCoreApplication::instance()) return true;
    const Qt::ColorScheme scheme = QGuiApplication::styleHints()->colorScheme();
    return scheme == Qt::ColorScheme::Dark || scheme == Qt::ColorScheme::Unknown;
}

void ensureSystemWatcher() {
    if (g_watcherInstalled || !QCoreApplication::instance()) return;
    QStyleHints* hints = QGuiApplication::styleHints();
    if (!hints) return;
    QObject::connect(hints, &QStyleHints::colorSchemeChanged, hints, [](Qt::ColorScheme) {
        if (g_mode == ThemeMode::FollowSystem) {
            g_dark = systemPrefersDark();
            Theme::refresh();
        }
    });
    g_watcherInstalled = true;
}

qreal spValue(TypeToken token) {
    switch (token) {
        case TypeToken::PageTitle: return 28.0;
        case TypeToken::Section: return 20.0;
        case TypeToken::Body: return 16.0;
        case TypeToken::Caption: return 12.0;
        case TypeToken::Button: return 16.0;
        case TypeToken::Pill: return 12.0;
        case TypeToken::Stat: return 12.0;
        case TypeToken::Code: return 40.0;
        case TypeToken::Fingerprint: return 13.0;
        case TypeToken::Tab: return 11.0;
    }
    return 16.0;
}

QFont::Weight weightOf(int weight) {
    if (weight >= 700) return QFont::Bold;
    if (weight >= 600) return QFont::DemiBold;
    if (weight >= 500) return QFont::Medium;
    return QFont::Normal;
}

QString uiFamily() {
    if (auto* app = qobject_cast<QApplication*>(QCoreApplication::instance())) {
        return app->font().family();
    }
    return QStringLiteral("Segoe UI");
}

QString monospaceFamily() {
    QFont fixed = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    const QString family = fixed.family();
    const bool looksMono = family.contains(QStringLiteral("mono"), Qt::CaseInsensitive) ||
                           family.contains(QStringLiteral("Consolas"), Qt::CaseInsensitive) ||
                           family.contains(QStringLiteral("Cascadia"), Qt::CaseInsensitive);
    if (looksMono && !family.isEmpty()) return family;
    const QStringList families = QFontDatabase::families();
    const QStringList preferred{
        QStringLiteral("Cascadia Mono"),
        QStringLiteral("Consolas"),
        QStringLiteral("Courier New"),
    };
    for (const QString& candidate : preferred) {
        if (families.contains(candidate)) return candidate;
    }
    return family;
}

}  // namespace

// ---------------------------------------------------------------- ThemeSignals
ThemeSignals::ThemeSignals(QObject* parent) : QObject(parent) {}

ThemeSignals* ThemeSignals::instance() {
    static ThemeSignals themeSignals;
    return &themeSignals;
}

void ThemeSignals::notify() { emit changed(); }

namespace Theme {

const QColor& color(Token token) {
    return (g_dark ? kDark : kLight)[ti(token)];
}

QColor withAlpha(Token token, qreal alpha) {
    QColor c = color(token);
    c.setAlphaF(alpha);
    return c;
}

QColor onAccent() {
    return QColor(0xFF, 0xFF, 0xFF);
}

QString modeKey(ThemeMode mode) {
    switch (mode) {
        case ThemeMode::Light: return QStringLiteral("light");
        case ThemeMode::FollowSystem: return QStringLiteral("system");
        case ThemeMode::Dark: return QStringLiteral("dark");
    }
    return QStringLiteral("dark");
}

ThemeMode modeFromKey(const QString& key) {
    if (key.compare(QStringLiteral("light"), Qt::CaseInsensitive) == 0) return ThemeMode::Light;
    if (key.compare(QStringLiteral("system"), Qt::CaseInsensitive) == 0) return ThemeMode::FollowSystem;
    return ThemeMode::Dark;
}

void setMode(ThemeMode mode) {
    g_mode = mode;
    g_dark = (mode == ThemeMode::Dark) ||
             (mode == ThemeMode::FollowSystem && systemPrefersDark());
    ensureSystemWatcher();
    refresh();
}

ThemeMode mode() { return g_mode; }

bool isDark() { return g_dark; }

QString qss() {
    QHash<QString, QString> tokens;
    auto addColor = [&tokens](const char* name, const QColor& c) {
        tokens.insert(QString::fromLatin1(name), cssColor(c));
    };
    addColor("bg_base", color(Token::BgBase));
    addColor("bg_rail", color(Token::BgRail));
    addColor("bg_elevated", color(Token::BgElevated));
    addColor("bg_elevated_2", color(Token::BgElevated2));
    addColor("bg_glass", color(Token::BgGlass));
    addColor("bg_glass_solid", color(Token::BgGlassSolid));
    addColor("text_primary", color(Token::TextPrimary));
    addColor("text_secondary", color(Token::TextSecondary));
    addColor("text_tertiary", color(Token::TextTertiary));
    addColor("separator", color(Token::Separator));
    addColor("outline", color(Token::Outline));
    addColor("accent", color(Token::Accent));
    addColor("accent_pressed", color(Token::AccentPressed));
    addColor("accent_text", color(Token::AccentText));
    addColor("accent_soft", color(Token::AccentSoft));
    addColor("focus_ring", color(Token::FocusRing));
    addColor("ok", color(Token::Ok));
    addColor("warn", color(Token::Warn));
    addColor("error", color(Token::Error));
    addColor("scrim", color(Token::Scrim));
    addColor("shadow", color(Token::Shadow));
    addColor("on_accent", onAccent());

    // 派生色：胶囊底色、危险按钮描边、悬停提亮（§1.3 / §2.2）。
    addColor("error_10", withAlpha(Token::Error, 0.10));
    addColor("error_15", withAlpha(Token::Error, 0.15));
    addColor("error_22", withAlpha(Token::Error, 0.22));
    addColor("error_30", withAlpha(Token::Error, 0.30));
    addColor("ok_15", withAlpha(Token::Ok, 0.15));
    addColor("warn_15", withAlpha(Token::Warn, 0.15));
    addColor("accent_15", withAlpha(Token::Accent, 0.15));
    addColor("neutral_12", withAlpha(Token::TextTertiary, 0.12));
    addColor("bg_elevated_hover", g_dark ? color(Token::BgElevated).lighter(106)
                                         : color(Token::BgElevated).darker(104));
    addColor("bg_elevated_2_hover", g_dark ? color(Token::BgElevated2).lighter(108)
                                           : color(Token::BgElevated2).darker(104));
    addColor("accent_hover", color(Token::Accent).lighter(g_dark ? 106 : 104));

    auto addInt = [&tokens](const char* name, int value) {
        tokens.insert(QString::fromLatin1(name), QString::number(value));
    };
    addInt("r_window", Metrics::WindowRadius);
    addInt("r_card", Metrics::RadiusCard);
    addInt("r_button", Metrics::RadiusButton);
    addInt("r_input", Metrics::RadiusInput);
    addInt("r_segment", Metrics::RadiusSegment);
    addInt("r_code", Metrics::RadiusCode);
    addInt("r_dialog", Metrics::RadiusDialog);
    addInt("r_pill", Metrics::PillHeight / 2);
    addInt("btn_h", Metrics::ButtonHeight);
    addInt("btn_pad", Metrics::ButtonPaddingH);
    addInt("card_pad", Metrics::CardPadding);
    addInt("row_h", Metrics::RowHeight);
    addInt("rail_w", Metrics::RailWidth);
    addInt("toolbar_h", Metrics::ToolbarHeight);
    addInt("scroll_w", Metrics::ScrollBarWidth);

    const QString sheet = QStringLiteral(R"QSS(
QWidget {
    color: %text_primary%;
}
QDialog {
    background: transparent;
}
QWidget#DialogRoot {
    background: transparent;
}
QWidget#Toolbar {
    background: %bg_rail%;
    border-bottom: 1px solid %separator%;
}
QLabel {
    background: transparent;
}
QLabel#PageTitle {
    color: %text_primary%;
}
QLabel#PageSubtitle {
    color: %text_secondary%;
}
QLabel#SectionTitle {
    color: %text_primary%;
}
QLabel#SettingTitle {
    color: %text_primary%;
}
QLabel#StepperValue {
    color: %text_primary%;
}
QLabel#Caption {
    color: %text_secondary%;
}
QLabel#Muted {
    color: %text_tertiary%;
}
QLabel#Danger {
    color: %error%;
}
QLabel#WarnText {
    color: %warn%;
}
QFrame#Card {
    background: %bg_elevated%;
    border: 1px solid %separator%;
    border-radius: %r_card%px;
}
QFrame#DialogCard {
    background: %bg_elevated%;
    border: 1px solid %outline%;
    border-radius: %r_dialog%px;
}
QFrame#Divider {
    background: %separator%;
    border: none;
}
QFrame#CodeBlock {
    background: %bg_elevated_2%;
    border: none;
    border-radius: %r_code%px;
}
QWidget#SegmentBar {
    background: %bg_elevated_2%;
    border-radius: %r_input%px;
}
QPushButton {
    background: transparent;
    border: none;
    color: %text_primary%;
}
QPushButton#Primary {
    background: %accent%;
    color: %on_accent%;
    border-radius: %r_button%px;
    min-height: %btn_h%px;
    padding-left: %btn_pad%px;
    padding-right: %btn_pad%px;
}
QPushButton#Primary:hover {
    background: %accent_hover%;
}
QPushButton#Primary:pressed {
    background: %accent_pressed%;
}
QPushButton#Primary:disabled {
    background: %bg_elevated_2%;
    color: %text_tertiary%;
}
QPushButton#Primary:focus {
    border: 1px solid %focus_ring%;
}
QPushButton#Secondary {
    background: %bg_elevated_2%;
    color: %accent_text%;
    border: 1px solid %outline%;
    border-radius: %r_button%px;
    min-height: %btn_h%px;
    padding-left: %btn_pad%px;
    padding-right: %btn_pad%px;
}
QPushButton#Secondary:hover {
    background: %bg_elevated_2_hover%;
}
QPushButton#Secondary:pressed {
    background: %bg_elevated_2%;
}
QPushButton#Secondary:disabled {
    color: %text_tertiary%;
}
QPushButton#Secondary:focus {
    border: 1px solid %focus_ring%;
}
QPushButton#Danger {
    background: %error_15%;
    color: %error%;
    border: 1px solid %error_30%;
    border-radius: %r_button%px;
    min-height: %btn_h%px;
    padding-left: %btn_pad%px;
    padding-right: %btn_pad%px;
}
QPushButton#Danger:hover {
    background: %error_22%;
}
QPushButton#Danger:pressed {
    background: %error_30%;
}
QPushButton#Danger:disabled {
    background: %bg_elevated_2%;
    color: %text_tertiary%;
    border: 1px solid %outline%;
}
QPushButton#Danger:focus {
    border: 1px solid %focus_ring%;
}
QPushButton#Text {
    background: transparent;
    color: %accent_text%;
    border: none;
    border-radius: %r_input%px;
    min-height: 32px;
    padding-left: 12px;
    padding-right: 12px;
}
QPushButton#Text:hover {
    background: %bg_elevated_2%;
}
QPushButton#Text:pressed {
    background: %bg_elevated_2_hover%;
}
QPushButton#Text:disabled {
    color: %text_tertiary%;
}
QPushButton#Text:focus {
    border: 1px solid %focus_ring%;
}
QPushButton#Segment {
    background: transparent;
    color: %text_secondary%;
    border: none;
    border-radius: %r_segment%px;
    padding-left: 12px;
    padding-right: 12px;
}
QPushButton#Segment:hover:!checked {
    background: %bg_elevated_2_hover%;
    color: %text_primary%;
}
QPushButton#Segment:pressed:!checked {
    background: %bg_elevated_2%;
    color: %text_primary%;
}
/* 选中段：主色实心填充 + 主色前景（分段控制器规范：选中一眼可辨，不再靠描边）。
   SegmentBar 容器是 bg_elevated_2，未选中项即"浅灰底 + 次要文字"。 */
QPushButton#Segment:checked {
    background: %accent%;
    color: %on_accent%;
    border: none;
}
QPushButton#Segment:checked:hover {
    background: %accent_hover%;
}
QPushButton#Segment:checked:pressed {
    background: %accent_pressed%;
}
/* 渐进式披露：不可用时整体置灰，选中段降为主色浅底，避免看起来仍然可点。 */
QPushButton#Segment:disabled {
    background: transparent;
    color: %text_tertiary%;
}
QPushButton#Segment:checked:disabled {
    background: %accent_soft%;
    color: %text_tertiary%;
}
QPushButton#StepperButton {
    background: %bg_elevated_2%;
    color: %accent_text%;
    border: 1px solid %outline%;
    border-radius: %r_input%px;
}
QPushButton#StepperButton:hover {
    background: %bg_elevated_2_hover%;
}
QPushButton#StepperButton:pressed {
    background: %bg_elevated_2%;
}
QPushButton#StepperButton:disabled {
    color: %text_tertiary%;
}
QCheckBox {
    background: transparent;
    color: %text_primary%;
    spacing: 8px;
}
QCheckBox::indicator {
    width: 18px;
    height: 18px;
    border-radius: 6px;
    border: 1px solid %outline%;
    background: %bg_elevated_2%;
}
QCheckBox::indicator:hover {
    border: 1px solid %accent_text%;
}
QCheckBox::indicator:checked {
    background: %accent%;
    border: 1px solid %accent%;
}
QCheckBox::indicator:disabled {
    background: %bg_elevated_2%;
    border: 1px solid %outline%;
}
QListView#CardList {
    background: transparent;
    border: none;
    outline: 0;
}
QListView#CardList::item {
    background: transparent;
    border: none;
}
QScrollArea {
    background: transparent;
    border: none;
}
QScrollArea > QWidget > QWidget {
    background: transparent;
}
QAbstractScrollArea::corner {
    background: transparent;
}
QScrollBar:vertical {
    background: transparent;
    width: %scroll_w%px;
    margin: 2px 2px 2px 0;
}
QScrollBar::handle:vertical {
    background: %separator%;
    border-radius: 5px;
    min-height: 32px;
}
QScrollBar::handle:vertical:hover {
    background: %text_tertiary%;
}
QScrollBar::add-line:vertical {
    height: 0;
}
QScrollBar::sub-line:vertical {
    height: 0;
}
QScrollBar::add-page:vertical {
    background: transparent;
}
QScrollBar::sub-page:vertical {
    background: transparent;
}
QPlainTextEdit#Mono {
    background: %bg_elevated_2%;
    color: %text_primary%;
    border: 1px solid %outline%;
    border-radius: %r_input%px;
    padding: 12px;
    selection-background-color: %accent%;
    selection-color: %on_accent%;
}
QPlainTextEdit#Mono:focus {
    border: 1px solid %accent%;
}
QToolTip {
    background: %bg_elevated%;
    color: %text_primary%;
    border: 1px solid %outline%;
    padding: 6px;
}
/* 托盘菜单：此前无任何 QSS，勾选态与悬停高亮全靠系统原生绘制（审计缺口 1）。
   补齐后 3 个 checkable 项的选中态与悬停态跟随主题色。 */
QMenu {
    background: %bg_elevated%;
    color: %text_primary%;
    border: 1px solid %outline%;
    border-radius: %r_input%px;
    padding: 6px;
}
QMenu::item {
    background: transparent;
    border-radius: 6px;
    padding: 6px 24px 6px 12px;
    min-height: 24px;
}
QMenu::item:selected {
    background: %bg_elevated_2%;
    color: %text_primary%;
}
QMenu::item:disabled {
    color: %text_tertiary%;
}
QMenu::separator {
    height: 1px;
    background: %separator%;
    margin: 6px 8px;
}
)QSS");

    QString out = sheet;
    for (auto it = tokens.constBegin(); it != tokens.constEnd(); ++it) {
        out.replace(QString::fromLatin1("%") + it.key() + QString::fromLatin1("%"), it.value());
    }
    const int stray = out.indexOf(QLatin1Char('%'));
    if (stray >= 0) {
        qWarning() << "Theme::qss 存在未替换的占位符:" << out.mid(stray, 24);
    }
    return out;
}

void apply(QWidget* root) {
    if (!root) return;
    root->setStyleSheet(qss());
    if (!g_roots.contains(root)) g_roots.append(root);
}

void refresh() {
    const QString sheet = qss();
    QVector<QPointer<QWidget>> alive;
    alive.reserve(g_roots.size());
    for (const QPointer<QWidget>& widget : g_roots) {
        if (!widget) continue;
        widget->setStyleSheet(sheet);
        alive.append(widget);
    }
    g_roots = alive;
    ThemeSignals::instance()->notify();
}

QFont font(TypeToken token, int weight) {
    QFont f(uiFamily());
    f.setPointSizeF(spValue(token) * 0.75);
    f.setWeight(weightOf(weight));
    return f;
}

QFont monoFont(TypeToken token) {
    QFont f(monospaceFamily());
    f.setPointSizeF(spValue(token) * 0.75);
    f.setWeight(token == TypeToken::Code ? QFont::Bold : QFont::Normal);
    f.setLetterSpacing(QFont::PercentageSpacing, token == TypeToken::Code ? 120.0 : 105.0);
    return f;
}

int space(int n) {
    static const int values[10] = {0, 4, 8, 12, 16, 20, 24, 32, 48, 56};
    if (n < 1 || n > 9) return 0;
    return values[n];
}

qreal sp(TypeToken token) { return spValue(token); }

int type(TypeToken token) {
    return qRound(spValue(token) * 0.75);
}

}  // namespace Theme
}  // namespace lsc
