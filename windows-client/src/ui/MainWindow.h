#pragma once
// 主窗口（W1–W5）：左侧 240dp 导航（设备/布局/画质/诊断/设置）+ 右侧 QStackedWidget。
// 无边框窗口壳（C19），顶部 C20 工具栏，C21 卡片式列表替代裸表格。

#include "core/Types.h"
#include "ui/WindowChrome.h"

#include <QString>
#include <QVector>

class QCheckBox;
class QLabel;
class QListWidget;
class QPlainTextEdit;
class QPushButton;
class QStackedWidget;

namespace lsc {

class SessionOrchestrator;
class DeviceRegistry;
class NavRail;
class CardListDelegate;
class SegmentedControl;
class Stepper;
class ToggleSwitch;
class EmptyState;

class MainWindow : public WindowChrome {
    Q_OBJECT
public:
    MainWindow(SessionOrchestrator* orchestrator, DeviceRegistry* registry,
               QWidget* parent = nullptr);

    void refreshAll();
    void appendLog(const QString& text);
    void setDiscoverableChecked(bool on);
    void setInputPausedChecked(bool on);
    QString pcFingerprint() const;

signals:
    void discoverableToggled(bool on);
    void inputPauseToggled(bool paused);

private:
    // 页面构建
    QWidget* buildToolbar(QWidget* parent);
    QWidget* buildPage(const QString& title, const QString& subtitle, QWidget* body,
                       QWidget* actions = nullptr);
    QWidget* buildDevicesPage();
    QWidget* buildLayoutPage();
    QWidget* buildQualityPage();
    QWidget* buildDiagnosticsPage();
    QWidget* buildSettingsPage();
    QWidget* buildSettingsGroup(const QString& title, const QVector<QWidget*>& rows,
                                QWidget* parent);

    // 刷新
    void refreshDevices();
    void refreshTargets();
    void refreshDiagnostics();
    void refreshSettingsState();
    void refreshQualityFromSelection();
    void updateDeviceActions();
    void updateCaptureBackend();

    // 动作
    void addMirrorTarget();
    void rotateSelectedTarget();
    void deleteSelectedTarget();
    void applyQuality();
    void clearAllPairings();
    void copyPcFingerprint();
    void openLicense();
    void setStatusText(const QString& text);

    QString selectedDeviceId() const;
    QString selectedTargetId() const;

    SessionOrchestrator* m_orchestrator = nullptr;
    DeviceRegistry* m_registry = nullptr;

    QStackedWidget* m_stack = nullptr;
    NavRail* m_rail = nullptr;

    QCheckBox* m_discoverable = nullptr;
    QCheckBox* m_pauseInput = nullptr;
    QLabel* m_statusText = nullptr;
    QLabel* m_backendLabel = nullptr;   // 采集后端（DXGI/GDI）状态标识

    QListWidget* m_deviceList = nullptr;
    CardListDelegate* m_deviceDelegate = nullptr;
    QStackedWidget* m_deviceStack = nullptr;
    EmptyState* m_deviceEmpty = nullptr;
    QPushButton* m_trustBtn = nullptr;
    QPushButton* m_blockBtn = nullptr;
    QPushButton* m_autoAllowBtn = nullptr;
    QPushButton* m_forgetBtn = nullptr;

    QListWidget* m_targetList = nullptr;
    CardListDelegate* m_targetDelegate = nullptr;
    QStackedWidget* m_targetStack = nullptr;
    EmptyState* m_targetEmpty = nullptr;
    QPushButton* m_rotateBtn = nullptr;
    QPushButton* m_deleteTargetBtn = nullptr;

    SegmentedControl* m_codecSeg = nullptr;
    SegmentedControl* m_resolutionSeg = nullptr;
    SegmentedControl* m_fpsSeg = nullptr;
    Stepper* m_bitrateStepper = nullptr;
    SegmentedControl* m_scopeSeg = nullptr;
    QLabel* m_qualityHint = nullptr;

    QPlainTextEdit* m_diagnostics = nullptr;
    QPlainTextEdit* m_log = nullptr;

    SegmentedControl* m_themeSeg = nullptr;
    ToggleSwitch* m_autoStartSwitch = nullptr;
    ToggleSwitch* m_startMinSwitch = nullptr;
    ToggleSwitch* m_discoverSwitch = nullptr;
    ToggleSwitch* m_pauseSwitch = nullptr;
    QLabel* m_portValue = nullptr;
    QLabel* m_pairedCount = nullptr;
    QLabel* m_pcFingerprintLabel = nullptr;

    StreamConfig m_defaultConfig;
};

}  // namespace lsc
