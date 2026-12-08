#pragma once
// C19：Windows 无边框窗口壳。
// 自绘圆角（12dp）+ 1dp 描边 + 44dp 标题栏 + 三键（最小化/最大化/关闭）
// + 8dp 外扩缩放命中区（WM_NCHITTEST）+ 标题栏拖拽/双击最大化。

#include <QWidget>

class QVBoxLayout;

namespace lsc {

class WindowTitleBar;

class WindowChrome : public QWidget {
public:
    explicit WindowChrome(QWidget* parent = nullptr);

    void setContentWidget(QWidget* content);
    QWidget* contentWidget() const { return m_content; }
    void toggleMaximize();
    bool chromeMaximized() const;

protected:
    bool nativeEvent(const QByteArray& eventType, void* message, qintptr* result) override;
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void changeEvent(QEvent* event) override;
    void showEvent(QShowEvent* event) override;

private:
    void updateChromeMask();
    void applySystemShadow();

    WindowTitleBar* m_titleBar = nullptr;
    QWidget* m_contentHost = nullptr;
    QWidget* m_content = nullptr;
    QVBoxLayout* m_rootLayout = nullptr;
    QVBoxLayout* m_contentLayout = nullptr;
    bool m_shadowApplied = false;
};

}  // namespace lsc
