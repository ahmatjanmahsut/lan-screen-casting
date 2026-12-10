#include "Dialogs.h"

#include "Icons.h"
#include "Widgets.h"

#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QVBoxLayout>

namespace lsc {

DangerConfirmDialog::DangerConfirmDialog(QWidget* parent, const QString& title,
                                         const QString& body, const QString& confirmText)
    : OverlayDialog(parent, Theme::Metrics::DialogWidthDanger,
                    Theme::Metrics::DialogMinHeightDanger) {
    auto* titleLabel = new QLabel(title, this);
    titleLabel->setObjectName(QStringLiteral("SectionTitle"));
    titleLabel->setFont(Theme::font(TypeToken::Section, 600));
    titleLabel->setWordWrap(true);
    cardLayout()->addWidget(titleLabel);

    auto* bodyLabel = new QLabel(body, this);
    bodyLabel->setObjectName(QStringLiteral("Caption"));
    bodyLabel->setFont(Theme::font(TypeToken::Caption));
    bodyLabel->setWordWrap(true);
    {
        const int textWidth =
            Theme::Metrics::DialogWidthDanger - 2 * Theme::Metrics::DialogPadding;
        const int wrapped = bodyLabel->heightForWidth(textWidth);
        if (wrapped > 0) bodyLabel->setMinimumHeight(wrapped);
    }
    cardLayout()->addWidget(bodyLabel);
    cardLayout()->addStretch(1);

    auto* cancel = new QPushButton(QStringLiteral("取消"), this);
    cancel->setObjectName(QStringLiteral("Text"));
    cancel->setFont(Theme::font(TypeToken::Button, 600));
    cancel->setMinimumHeight(Theme::Metrics::ButtonHeight);
    cancel->setCursor(Qt::PointingHandCursor);

    auto* confirm = new QPushButton(confirmText, this);
    confirm->setObjectName(QStringLiteral("Danger"));
    confirm->setFont(Theme::font(TypeToken::Button, 600));
    confirm->setMinimumHeight(Theme::Metrics::ButtonHeight);
    confirm->setCursor(Qt::PointingHandCursor);

    auto* buttons = new QHBoxLayout();
    buttons->setContentsMargins(0, 0, 0, 0);
    buttons->setSpacing(Theme::Metrics::InlineGap);
    buttons->addWidget(cancel);
    buttons->addStretch(1);
    buttons->addWidget(confirm);
    cardLayout()->addLayout(buttons);

    QObject::connect(cancel, &QPushButton::clicked, this, [this]() { reject(); });
    QObject::connect(confirm, &QPushButton::clicked, this, [this]() { accept(); });

    // 默认焦点 = 取消（§6.17）；Esc = 取消（QDialog 内建）。
    cancel->setDefault(true);
    cancel->setAutoDefault(true);
    confirm->setAutoDefault(false);
    confirm->setDefault(false);
    cancel->setFocus();
}

MessageDialog::MessageDialog(QWidget* parent, const QString& title, const QString& body,
                             Token accent)
    : OverlayDialog(parent, Theme::Metrics::DialogWidthDanger,
                    Theme::Metrics::DialogMinHeightDanger) {
    const QString iconName = accent == Token::Warn
                                 ? QStringLiteral("warn")
                                 : (accent == Token::Error ? QStringLiteral("error")
                                                           : QStringLiteral("info"));
    auto* head = new QHBoxLayout();
    head->setContentsMargins(0, 0, 0, 0);
    head->setSpacing(Theme::Metrics::InlineGap);
    head->addWidget(new IconView(iconName, 28, accent, this), 0, Qt::AlignTop);
    auto* titleLabel = new QLabel(title, this);
    titleLabel->setObjectName(QStringLiteral("SectionTitle"));
    titleLabel->setFont(Theme::font(TypeToken::Section, 600));
    titleLabel->setWordWrap(true);
    head->addWidget(titleLabel, 1);
    cardLayout()->addLayout(head);

    auto* bodyLabel = new QLabel(body, this);
    bodyLabel->setObjectName(QStringLiteral("Caption"));
    bodyLabel->setFont(Theme::font(TypeToken::Caption));
    bodyLabel->setWordWrap(true);
    {
        const int textWidth =
            Theme::Metrics::DialogWidthDanger - 2 * Theme::Metrics::DialogPadding;
        const int wrapped = bodyLabel->heightForWidth(textWidth);
        if (wrapped > 0) bodyLabel->setMinimumHeight(wrapped);
    }
    cardLayout()->addWidget(bodyLabel);
    cardLayout()->addStretch(1);

    auto* ok = new QPushButton(QStringLiteral("知道了"), this);
    ok->setObjectName(QStringLiteral("Primary"));
    ok->setFont(Theme::font(TypeToken::Button, 600));
    ok->setMinimumHeight(Theme::Metrics::ButtonHeight);
    ok->setCursor(Qt::PointingHandCursor);
    auto* buttons = new QHBoxLayout();
    buttons->addStretch(1);
    buttons->addWidget(ok);
    cardLayout()->addLayout(buttons);

    QObject::connect(ok, &QPushButton::clicked, this, [this]() { accept(); });
    ok->setDefault(true);
    ok->setFocus();
}

void MessageDialog::present(QWidget* parent, const QString& title, const QString& body,
                            Token accent) {
    MessageDialog dialog(parent, title, body, accent);
    dialog.exec();
}

QuestionDialog::QuestionDialog(QWidget* parent, const QString& title, const QString& body,
                               const QString& confirmText, const QString& cancelText)
    : OverlayDialog(parent, Theme::Metrics::DialogWidthDanger,
                    Theme::Metrics::DialogMinHeightDanger) {
    auto* titleLabel = new QLabel(title, this);
    titleLabel->setObjectName(QStringLiteral("SectionTitle"));
    titleLabel->setFont(Theme::font(TypeToken::Section, 600));
    titleLabel->setWordWrap(true);
    cardLayout()->addWidget(titleLabel);

    auto* bodyLabel = new QLabel(body, this);
    bodyLabel->setObjectName(QStringLiteral("Caption"));
    bodyLabel->setFont(Theme::font(TypeToken::Caption));
    bodyLabel->setWordWrap(true);
    {
        const int textWidth =
            Theme::Metrics::DialogWidthDanger - 2 * Theme::Metrics::DialogPadding;
        const int wrapped = bodyLabel->heightForWidth(textWidth);
        if (wrapped > 0) bodyLabel->setMinimumHeight(wrapped);
    }
    cardLayout()->addWidget(bodyLabel);
    cardLayout()->addStretch(1);

    auto* cancel = new QPushButton(cancelText, this);
    cancel->setObjectName(QStringLiteral("Text"));
    cancel->setFont(Theme::font(TypeToken::Button, 600));
    cancel->setMinimumHeight(Theme::Metrics::ButtonHeight);
    cancel->setCursor(Qt::PointingHandCursor);

    auto* confirm = new QPushButton(confirmText, this);
    confirm->setObjectName(QStringLiteral("Primary"));
    confirm->setFont(Theme::font(TypeToken::Button, 600));
    confirm->setMinimumHeight(Theme::Metrics::ButtonHeight);
    confirm->setCursor(Qt::PointingHandCursor);

    auto* buttons = new QHBoxLayout();
    buttons->setContentsMargins(0, 0, 0, 0);
    buttons->setSpacing(Theme::Metrics::InlineGap);
    buttons->addWidget(cancel);
    buttons->addStretch(1);
    buttons->addWidget(confirm);
    cardLayout()->addLayout(buttons);

    QObject::connect(cancel, &QPushButton::clicked, this, [this]() { reject(); });
    QObject::connect(confirm, &QPushButton::clicked, this, [this]() { accept(); });

    // 与 DangerConfirmDialog 一致：默认焦点 = 取消（误触不会直接开始下载/安装）。
    cancel->setDefault(true);
    cancel->setAutoDefault(true);
    confirm->setAutoDefault(false);
    confirm->setDefault(false);
    cancel->setFocus();
}

bool QuestionDialog::ask(QWidget* parent, const QString& title, const QString& body,
                         const QString& confirmText) {
    QuestionDialog dialog(parent, title, body, confirmText);
    return dialog.exec() == QDialog::Accepted;
}

}  // namespace lsc
