#include "ConsentUiGate.h"
#include "ConsentDialog.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QLoggingCategory>
#include <QMetaObject>
#include <QThread>

Q_LOGGING_CATEGORY(lcConsentGate, "lsc.ui.consentgate")

namespace lsc {

ConsentUiGate::ConsentUiGate(QObject* parent) : QObject(parent) {}

ConsentDecision ConsentUiGate::request(const DeviceInfo& device, const QString& pcFingerprint,
                                       const QString& sixDigitCode, int timeoutMs) {
    auto run = [&]() -> ConsentDecision {
        ConsentDialog dialog(device, pcFingerprint, sixDigitCode, timeoutMs, m_parent);
        // 锁屏/UAC 下窗口不可见 → exec 会在超时后返回拒绝
        QElapsedTimer elapsed;
        elapsed.start();
        dialog.exec();
        const ConsentDecision d = dialog.decision();
        // 真机曾出现"HELLO 等待确认与拒绝同一毫秒"：弹窗路径瞬时返回却无用户操作。
        // 记录耗时与可见性，下次发生时能区分「未弹出」「秒拒」「正常拒绝/超时」。
        qCInfo(lcConsentGate)
            << "确认弹窗结束 allow=" << d.allow << "耗时" << elapsed.elapsed()
            << "ms dialogVisibleAtClose=" << dialog.isVisible()
            << "parentVisible=" << (m_parent ? m_parent->isVisible() : false);
        return d;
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
