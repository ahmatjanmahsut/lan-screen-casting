#include "app/AppShell.h"
#include "ui/Dialogs.h"

#include <QApplication>
#include <QGuiApplication>

int main(int argc, char* argv[]) {
    // 100/125/150/200% 缩放不做整数取整，避免 1px 模糊线（§8 DPI）。
    QGuiApplication::setHighDpiScaleFactorRoundingPolicy(
        Qt::HighDpiScaleFactorRoundingPolicy::PassThrough);
    QApplication app(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("LanScreen"));
    QCoreApplication::setOrganizationDomain(QStringLiteral("lanscreen.local"));
    QCoreApplication::setApplicationName(QStringLiteral("LanScreenWindows"));
    QApplication::setApplicationDisplayName(QStringLiteral("LanScreen"));
    app.setQuitOnLastWindowClosed(false);

    lsc::AppShell shell;
    QString error;
    if (!shell.initialize(&error)) {
        if (!error.isEmpty()) {
            lsc::MessageDialog::present(nullptr, QStringLiteral("LanScreen 启动失败"), error,
                                        lsc::Token::Error);
            return 1;
        }
        return 0;  // 已有实例
    }
    return app.exec();
}
