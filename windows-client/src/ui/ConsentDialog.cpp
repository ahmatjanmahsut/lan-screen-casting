#include "ConsentDialog.h"

#include "Fingerprint.h"
#include "Theme.h"
#include "Widgets.h"

#include <QCheckBox>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>

namespace lsc {
namespace {

QString formattedPairingCode(const QString& code) {
    if (code.size() == 6) {
        return code.left(3) + QLatin1Char(' ') + code.mid(3);
    }
    return code;
}

}  // namespace

ConsentDialog::ConsentDialog(const DeviceInfo& device, const QString& pcFingerprint,
                             const QString& sixDigitCode, int timeoutMs, QWidget* parent)
    : OverlayDialog(parent, Theme::Metrics::DialogWidthConsent,
                    Theme::Metrics::DialogMinHeightConsent),
      m_device(device),
      m_remainingMs(timeoutMs > 0 ? timeoutMs : 60000),
      m_totalMs(timeoutMs > 0 ? timeoutMs : 60000) {
    setWindowTitle(QStringLiteral("LanScreen — 配对确认"));
    setWindowFlag(Qt::WindowStaysOnTopHint, true);

    auto* title = new QLabel(QStringLiteral("有新的电视请求连接这台电脑"), this);
    title->setObjectName(QStringLiteral("SectionTitle"));
    title->setFont(Theme::font(TypeToken::Section, 700));
    title->setWordWrap(true);
    cardLayout()->addWidget(title);

    // ---- 设备信息（4 行键值；指纹为 FP-FULL，固定 2 行）----
    auto* details = new QWidget(this);
    auto* grid = new QGridLayout(details);
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setHorizontalSpacing(Theme::space(4));
    grid->setVerticalSpacing(Theme::space(2));

    int row = 0;
    auto addRow = [&](const QString& key, const QString& value, bool mono) {
        auto* keyLabel = new QLabel(key, details);
        keyLabel->setObjectName(QStringLiteral("Caption"));
        keyLabel->setFont(Theme::font(TypeToken::Caption));
        keyLabel->setAlignment(Qt::AlignTop | Qt::AlignLeft);

        auto* valueLabel = new QLabel(value, details);
        valueLabel->setFont(mono ? Theme::monoFont(TypeToken::Fingerprint)
                                 : Theme::font(TypeToken::Body));
        valueLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
        valueLabel->setWordWrap(false);
        if (mono) valueLabel->setObjectName(QStringLiteral("MonoValue"));

        grid->addWidget(keyLabel, row, 0, Qt::AlignTop);
        grid->addWidget(valueLabel, row, 1);
        ++row;
    };

    addRow(QStringLiteral("设备名称"),
           m_device.name.isEmpty() ? QStringLiteral("(未命名)") : m_device.name, false);
    addRow(QStringLiteral("IP 地址"), m_device.ip, false);
    if (!m_device.model.isEmpty()) addRow(QStringLiteral("型号"), m_device.model, false);
    addRow(QStringLiteral("电脑指纹"), Fingerprint::twoLines(pcFingerprint), true);
    grid->setColumnStretch(1, 1);
    cardLayout()->addWidget(details);

    auto* codeHint = new QLabel(QStringLiteral("请比对两端显示的 6 位码"), this);
    codeHint->setObjectName(QStringLiteral("Caption"));
    codeHint->setFont(Theme::font(TypeToken::Caption));
    cardLayout()->addWidget(codeHint);

    // ---- C12 配对码块（40sp 等宽，3+3 分组）----
    auto* codeBlock = new QFrame(this);
    codeBlock->setObjectName(QStringLiteral("CodeBlock"));
    auto* codeLayout = new QVBoxLayout(codeBlock);
    codeLayout->setContentsMargins(Theme::Metrics::CodeBlockPadding,
                                   Theme::Metrics::CodeBlockPadding,
                                   Theme::Metrics::CodeBlockPadding,
                                   Theme::Metrics::CodeBlockPadding);
    codeLayout->setSpacing(0);
    auto* codeLabel = new QLabel(formattedPairingCode(sixDigitCode), codeBlock);
    codeLabel->setFont(Theme::monoFont(TypeToken::Code));
    codeLabel->setAlignment(Qt::AlignCenter);
    codeLabel->setTextInteractionFlags(Qt::NoTextInteraction);
    codeLayout->addWidget(codeLabel);
    cardLayout()->addWidget(codeBlock);

    auto* explanation = new QLabel(
        QStringLiteral("请与电视上显示的 6 位码核对；不一致说明存在中间人攻击，请点“拒绝”。"),
        this);
    explanation->setObjectName(QStringLiteral("Caption"));
    explanation->setFont(Theme::font(TypeToken::Caption));
    explanation->setWordWrap(true);
    {
        const int textWidth =
            Theme::Metrics::DialogWidthConsent - 2 * Theme::Metrics::DialogPadding;
        const int wrapped = explanation->heightForWidth(textWidth);
        if (wrapped > 0) explanation->setMinimumHeight(wrapped);
    }
    cardLayout()->addWidget(explanation);

    // ---- 复选框 ----
    m_inputCheck = new QCheckBox(QStringLiteral("允许输入控制（默认允许）"), this);
    m_inputCheck->setFont(Theme::font(TypeToken::Body));
    m_inputCheck->setChecked(true);
    m_clipboardCheck = new QCheckBox(QStringLiteral("允许剪贴板同步（默认关闭）"), this);
    m_clipboardCheck->setFont(Theme::font(TypeToken::Body));
    m_clipboardCheck->setChecked(false);
    cardLayout()->addWidget(m_inputCheck);
    cardLayout()->addWidget(m_clipboardCheck);

    // ---- 倒计时 + 进度条（4dp，填充 accent）----
    auto* countdownRow = new QWidget(this);
    auto* countdownLayout = new QHBoxLayout(countdownRow);
    countdownLayout->setContentsMargins(0, 0, 0, 0);
    countdownLayout->setSpacing(0);
    countdownLayout->addStretch(1);
    m_countdown = new QLabel(countdownRow);
    m_countdown->setObjectName(QStringLiteral("WarnText"));
    m_countdown->setFont(Theme::font(TypeToken::Caption));
    countdownLayout->addWidget(m_countdown);
    cardLayout()->addWidget(countdownRow);

    m_progress = new ProgressStrip(this);
    cardLayout()->addWidget(m_progress);

    // ---- 按钮：拒绝（text）/ 仅本次（secondary）/ 始终允许（primary）----
    m_deny = new QPushButton(QStringLiteral("拒绝"), this);
    m_deny->setObjectName(QStringLiteral("Text"));
    m_deny->setFont(Theme::font(TypeToken::Button, 600));
    m_deny->setMinimumHeight(Theme::Metrics::ButtonHeight);
    m_deny->setCursor(Qt::PointingHandCursor);

    m_allowOnce = new QPushButton(QStringLiteral("仅本次"), this);
    m_allowOnce->setObjectName(QStringLiteral("Secondary"));
    m_allowOnce->setFont(Theme::font(TypeToken::Button, 600));
    m_allowOnce->setMinimumHeight(Theme::Metrics::ButtonHeight);
    m_allowOnce->setCursor(Qt::PointingHandCursor);

    m_allowAlways = new QPushButton(QStringLiteral("始终允许"), this);
    m_allowAlways->setObjectName(QStringLiteral("Primary"));
    m_allowAlways->setFont(Theme::font(TypeToken::Button, 600));
    m_allowAlways->setMinimumHeight(Theme::Metrics::ButtonHeight);
    m_allowAlways->setCursor(Qt::PointingHandCursor);

    auto* buttons = new QHBoxLayout();
    buttons->setContentsMargins(0, 0, 0, 0);
    buttons->setSpacing(Theme::Metrics::InlineGap);
    buttons->addWidget(m_deny);
    buttons->addStretch(1);
    buttons->addWidget(m_allowOnce);
    buttons->addWidget(m_allowAlways);
    cardLayout()->addLayout(buttons);

    QObject::connect(m_deny, &QPushButton::clicked, this, [this]() { reject(); });
    QObject::connect(m_allowOnce, &QPushButton::clicked, this, [this]() { acceptOnce(false); });
    QObject::connect(m_allowAlways, &QPushButton::clicked, this, [this]() { acceptOnce(true); });

    // 默认按钮 = 拒绝（回车 = 拒绝）；其余按钮需点击或 Tab 后空格。
    m_deny->setDefault(true);
    m_deny->setAutoDefault(true);
    m_allowOnce->setAutoDefault(false);
    m_allowAlways->setAutoDefault(false);
    m_allowOnce->setDefault(false);
    m_allowAlways->setDefault(false);

    setTabOrder(m_inputCheck, m_clipboardCheck);
    setTabOrder(m_clipboardCheck, m_deny);
    setTabOrder(m_deny, m_allowOnce);
    setTabOrder(m_allowOnce, m_allowAlways);

    m_timer = new QTimer(this);
    m_timer->setInterval(100);  // 倒计时刷新节奏（状态指示，非转场动效）
    QObject::connect(m_timer, &QTimer::timeout, this, &ConsentDialog::updateCountdown);
    m_timer->start();
    updateCountdown();

    QTimer::singleShot(0, this, [this]() { m_deny->setFocus(); });
}

void ConsentDialog::updateCountdown() {
    m_remainingMs -= 100;
    if (m_remainingMs <= 0) {
        m_timer->stop();
        m_progress->setFraction(0.0);
        m_countdown->setText(QStringLiteral("已超时，拒绝连接"));
        m_decision = ConsentDecision{};
        QDialog::reject();
        return;
    }
    m_progress->setFraction(m_totalMs > 0
                                ? qreal(m_remainingMs) / qreal(m_totalMs)
                                : 0.0);
    m_countdown->setText(
        QStringLiteral("剩余 %1 秒").arg((m_remainingMs + 999) / 1000));
}

void ConsentDialog::acceptOnce(bool always) {
    m_decision.allow = true;
    m_decision.always = always;
    m_decision.allowInput = m_inputCheck->isChecked();
    m_decision.clipboard = m_clipboardCheck->isChecked();
    m_decision.sixDigitCode = QString();
    if (m_timer) m_timer->stop();
    QDialog::accept();
}

void ConsentDialog::reject() {
    m_decision.allow = false;
    if (m_timer) m_timer->stop();
    QDialog::reject();
}

}  // namespace lsc
