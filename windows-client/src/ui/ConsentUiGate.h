#pragma once
// ConsentGate 的 UI 实现：把 IConsentGate::request 转成置顶模态弹窗。
// 若在非 UI 线程调用，使用阻塞式 invokeMethod 回到主线程。

#include "security/ConsentGate.h"

#include <QObject>
#include <QString>

class QWidget;

namespace lsc {

class ConsentUiGate : public QObject, public IConsentGate {
    Q_OBJECT
public:
    explicit ConsentUiGate(QObject* parent = nullptr);
    void setParentWidget(QWidget* widget) { m_parent = widget; }

    ConsentDecision request(const DeviceInfo& device, const QString& pcFingerprint,
                            const QString& sixDigitCode, int timeoutMs) override;

private:
    QWidget* m_parent = nullptr;
};

}  // namespace lsc
