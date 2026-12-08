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

}  // namespace lsc
