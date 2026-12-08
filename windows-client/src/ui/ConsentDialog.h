#pragma once
// C22 配对确认弹窗（Windows）：Apple 风格遮罩弹窗。
// 设备信息 4 行、FP-FULL 指纹（2 行）、40sp 等宽配对码、倒计时进度条、
// 三个按钮（拒绝 / 仅本次 / 始终允许），默认按钮 = 拒绝。

#include "core/Types.h"
#include "ui/OverlayDialog.h"

#include <QString>

class QCheckBox;
class QLabel;
class QPushButton;
class QTimer;

namespace lsc {

class ProgressStrip;

class ConsentDialog : public OverlayDialog {
    Q_OBJECT
public:
    ConsentDialog(const DeviceInfo& device, const QString& pcFingerprint,
                  const QString& sixDigitCode, int timeoutMs, QWidget* parent = nullptr);

    ConsentDecision decision() const { return m_decision; }

protected:
    void reject() override;

private:
    void updateCountdown();
    void acceptOnce(bool always);

    DeviceInfo m_device;
    ConsentDecision m_decision;
    QLabel* m_countdown = nullptr;
    QCheckBox* m_inputCheck = nullptr;
    QCheckBox* m_clipboardCheck = nullptr;
    QPushButton* m_allowOnce = nullptr;
    QPushButton* m_allowAlways = nullptr;
    QPushButton* m_deny = nullptr;
    ProgressStrip* m_progress = nullptr;
    QTimer* m_timer = nullptr;
    int m_remainingMs = 60000;
    int m_totalMs = 60000;
};

}  // namespace lsc
