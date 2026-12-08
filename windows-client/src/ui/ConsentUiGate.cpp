#include "ConsentUiGate.h"
#include "ConsentDialog.h"

#include <QApplication>
#include <QMetaObject>
#include <QThread>

namespace lsc {

ConsentUiGate::ConsentUiGate(QObject* parent) : QObject(parent) {}

ConsentDecision ConsentUiGate::request(const DeviceInfo& device, const QString& pcFingerprint,
                                       const QString& sixDigitCode, int timeoutMs) {
    auto run = [&]() -> ConsentDecision {
        ConsentDialog dialog(device, pcFingerprint, sixDigitCode, timeoutMs, m_parent);
        // 锁屏/UAC 下窗口不可见 → exec 会在超时后返回拒绝
        dialog.exec();
        return dialog.decision();
    };

    if (QThread::currentThread() == QApplication::instance()->thread()) {
        return run();
    }

    ConsentDecision result;
    QMetaObject::invokeMethod(
        QApplication::instance(),
        [&]() { result = run(); },
        Qt::BlockingQueuedConnection);
    return result;
}

}  // namespace lsc
