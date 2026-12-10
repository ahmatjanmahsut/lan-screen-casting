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
class UpdateChecker;
class UpdateDownloader;
struct UpdateRelease;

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
    // 启动后的一次性在线更新检查（AppShell 延迟 5s 调用；失败静默）。
    void autoCheckForUpdates();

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
    void refreshDisplayMode();
    void updateDeviceActions();
    void updateCaptureBackend();

    // 动作
    void addMirrorTarget();
    void rotateSelectedTarget();
    void deleteSelectedTarget();
    void applyQuality();
    void applyDisplayMode(int index);
    void clearAllPairings();
    void copyPcFingerprint();
    void openLicense();
    void setStatusText(const QString& text);

    // 在线更新（设置页「检查更新」+ 启动自动检查）
    void checkForUpdates(bool silent);
    void onUpdateChecked(const UpdateRelease& release);
    void beginUpdateDownload(const UpdateRelease& release);
    void onUpdateDownloaded(const QString& path);
    void setUpdateStatus(const QString& text);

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
    SegmentedControl* m_modeSeg = nullptr;      // 显示模式：复制 / 扩展
    QLabel* m_modeHint = nullptr;               // 模式说明 + 切换进度/异常提示
    bool m_switchingMode = false;               // 切换进行中（禁用按钮防抖）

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

    // 在线更新
    QPushButton* m_updateBtn = nullptr;
    QLabel* m_updateStatus = nullptr;
    UpdateChecker* m_updateChecker = nullptr;
    UpdateDownloader* m_updateDownloader = nullptr;
    bool m_updateBusy = false;    // 检查/下载进行中，防重复触发
    bool m_updateSilent = false;  // 启动自动检查：失败不弹窗

    StreamConfig m_defaultConfig;
};

}  // namespace lsc
