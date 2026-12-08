#pragma once
// 配对确认门：UI 层实现（ui/ConsentUiGate），网络层只依赖接口。
// 与架构 §2 的 IConsentGate 契约一致。

#include "core/Types.h"

#include <QString>

namespace lsc {

class IConsentGate {
public:
    virtual ~IConsentGate() = default;
    virtual ConsentDecision request(const DeviceInfo& device, const QString& pcFingerprint,
                                    const QString& sixDigitCode, int timeoutMs) = 0;
};

}  // namespace lsc
