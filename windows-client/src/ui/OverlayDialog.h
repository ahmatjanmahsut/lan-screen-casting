#pragma once
// C22/C17 共用底座：遮罩 + 居中圆角卡片。
// 弹窗窗口覆盖父窗口矩形，paintEvent 绘制 scrim；卡片为 QFrame#DialogCard。

#include <QDialog>

class QFrame;
class QVBoxLayout;

namespace lsc {

class OverlayDialog : public QDialog {
public:
    OverlayDialog(QWidget* parent, int cardWidth, int cardMinHeight);

protected:
    QVBoxLayout* cardLayout() const { return m_cardLayout; }
    int cardWidth() const { return m_cardWidth; }
    int cardMinHeight() const { return m_cardMinHeight; }

    void showEvent(QShowEvent* event) override;
    void paintEvent(QPaintEvent* event) override;

private:
    QFrame* m_card = nullptr;
    QVBoxLayout* m_cardLayout = nullptr;
    int m_cardWidth = 480;
    int m_cardMinHeight = 240;
};

}  // namespace lsc
