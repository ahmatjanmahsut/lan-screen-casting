#pragma once
// C17：危险确认对话框（默认焦点“取消”，确认按钮为 danger 变体）。
// 以及通用的信息/警告提示框（替换系统消息框）。

#include "OverlayDialog.h"
#include "Theme.h"

#include <QString>

namespace lsc {

class DangerConfirmDialog : public OverlayDialog {
public:
    DangerConfirmDialog(QWidget* parent, const QString& title, const QString& body,
                        const QString& confirmText);
};

class MessageDialog : public OverlayDialog {
public:
    MessageDialog(QWidget* parent, const QString& title, const QString& body,
                  Token accent = Token::AccentText);
    static void present(QWidget* parent, const QString& title, const QString& body,
                        Token accent = Token::AccentText);
};

// 是/否确认（非危险操作，如“下载并安装更新”）：默认焦点在「取消」，Esc 取消。
class QuestionDialog : public OverlayDialog {
public:
    QuestionDialog(QWidget* parent, const QString& title, const QString& body,
                   const QString& confirmText, const QString& cancelText = QStringLiteral("取消"));
    // 返回 true 表示用户点了确认。
    static bool ask(QWidget* parent, const QString& title, const QString& body,
                    const QString& confirmText);
};

}  // namespace lsc
