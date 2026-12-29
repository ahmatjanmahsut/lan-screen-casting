#pragma once
// 通用控件（C05/C07/C08/C09/C10/C11/C16/C18 的 Windows 实现）。
// 所有颜色 / 圆角 / 字号来自 Theme；自绘控件在主题切换时自动重绘。

#include "Theme.h"

#include <QAbstractButton>
#include <QFrame>
#include <QString>
#include <QStringList>
#include <QVector>
#include <QWidget>

#include <functional>

class QLabel;
class QPushButton;
class QVariantAnimation;

namespace lsc {

// C01：页面根容器（bg_base）。
class PageWidget : public QWidget {
public:
    explicit PageWidget(QWidget* parent = nullptr);

protected:
    void paintEvent(QPaintEvent* event) override;
};

// C23：单个语义图标。
class IconView : public QWidget {
public:
    IconView(const QString& name, int size, Token token, QWidget* parent = nullptr);
    void setIcon(const QString& name);
    void setToken(Token token);

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    QString m_name;
    int m_size = Theme::Metrics::IconSize;
    Token m_token = Token::TextSecondary;
};

// C07：状态胶囊（7 状态枚举）。
class PillLabel : public QWidget {
public:
    enum class State {
        Connected,       // 已连接 —— ok
        PendingConfirm,  // 待确认 —— warn
        WaitingPc,       // 等待电脑确认 —— warn
        RepinRequired,   // 需重新配对 —— warn
        Failed,          // 失败 —— error
        Offline,         // 离线 —— 中性
        Scanning         // 扫描中 —— accent
    };

    explicit PillLabel(State state, QWidget* parent = nullptr);
    void setState(State state);
    State state() const { return m_state; }
    QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    State m_state = State::Offline;
};

// C09：开关（轨道 32×20，滑块 16，开 accent / 关 bg_elevated_2）。
class ToggleSwitch : public QAbstractButton {
public:
    explicit ToggleSwitch(QWidget* parent = nullptr);
    QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent* event) override;
    void enterEvent(QEnterEvent* event) override;
    void leaveEvent(QEvent* event) override;

private:
    void animateTo(bool on);

    qreal m_offset = 0.0;
    QVariantAnimation* m_animation = nullptr;
    bool m_hover = false;
};

// C10：分段选择（容器 bg_elevated_2，选中段 bg_elevated + outline）。
class SegmentedControl : public QWidget {
public:
    explicit SegmentedControl(const QStringList& options, QWidget* parent = nullptr);
    void setCurrent(int index);
    int current() const;
    std::function<void(int)> onChanged;

private:
    QVector<QPushButton*> m_buttons;
    int m_current = 0;
};

// C11：步进器（[−] 值 [+]）。
class Stepper : public QWidget {
public:
    Stepper(int minimum, int maximum, int step, int value, QWidget* parent = nullptr);
    int value() const { return m_value; }
    void setValue(int value);
    std::function<void(int)> onChanged;

private:
    void updateState();

    QPushButton* m_minus = nullptr;
    QPushButton* m_plus = nullptr;
    QLabel* m_valueLabel = nullptr;
    int m_minimum = 0;
    int m_maximum = 100;
    int m_step = 1;
    int m_value = 0;
};

// C16：空状态（自绘插画 + 标题 + 说明 + 可选按钮）。
class EmptyState : public QWidget {
public:
    EmptyState(const QString& title, const QString& hint, const QString& actionText = QString(),
               QWidget* parent = nullptr);
    std::function<void()> onAction;

private:
    QPushButton* m_action = nullptr;
};

// C09：设置行。
class SettingRow : public QWidget {
public:
    SettingRow(const QString& title, const QString& subtitle, QWidget* control,
               QWidget* parent = nullptr);
    void setDanger(bool danger);
    void setActivator(std::function<void()> activator);

protected:
    void paintEvent(QPaintEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void enterEvent(QEnterEvent* event) override;
    void leaveEvent(QEvent* event) override;

private:
    QLabel* m_title = nullptr;
    QLabel* m_subtitle = nullptr;
    QWidget* m_control = nullptr;
    std::function<void()> m_activate;
    bool m_danger = false;
    bool m_hover = false;
};

// 倒计时进度条（填充 accent，轨道 bg_elevated_2，高 4dp）。
class ProgressStrip : public QWidget {
public:
    explicit ProgressStrip(QWidget* parent = nullptr);
    void setFraction(qreal fraction);
    qreal fraction() const { return m_fraction; }

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    qreal m_fraction = 1.0;
};

// C02：卡片容器（自绘底色 + 1px 描边 + 圆角 + 柔和投影）。
// 四周预留 CardShadowMargin 给投影；布局边距由 makeCard / 调用方自行叠加。
class CardFrame : public QFrame {
public:
    explicit CardFrame(QWidget* parent = nullptr);

protected:
    void paintEvent(QPaintEvent* event) override;
};

// ---- 工厂 ----
CardFrame* makeCard(QWidget* parent = nullptr);
QFrame* makeDivider(QWidget* parent = nullptr);
QLabel* makeLabel(const QString& text, const QString& objectName, TypeToken token,
                  int weight = 400, QWidget* parent = nullptr);
// 「?」提示图标：详细说明收进 Tooltip，界面只留一行精简文案。
IconView* makeHelpIcon(const QString& tip, QWidget* parent = nullptr);

}  // namespace lsc
