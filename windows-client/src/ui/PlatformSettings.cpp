#include "PlatformSettings.h"

#include <QCoreApplication>
#include <QDir>
#include <QSettings>
#include <QString>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace lsc {
namespace platform {
namespace {
constexpr const wchar_t* kRunKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr const wchar_t* kRunValue = L"LanScreen";
}  // namespace

bool autoStartEnabled() {
    QSettings run(QString::fromWCharArray(kRunKey), QSettings::NativeFormat);
    return !run.value(QString::fromWCharArray(kRunValue)).toString().isEmpty();
}

void setAutoStart(bool enabled) {
    QSettings run(QString::fromWCharArray(kRunKey), QSettings::NativeFormat);
    if (enabled) {
        const QString exe = QCoreApplication::applicationFilePath();
        run.setValue(QString::fromWCharArray(kRunValue),
                     QStringLiteral("\"%1\" --tray").arg(QDir::toNativeSeparators(exe)));
    } else {
        run.remove(QString::fromWCharArray(kRunValue));
    }
    run.sync();
}

}  // namespace platform
}  // namespace lsc
