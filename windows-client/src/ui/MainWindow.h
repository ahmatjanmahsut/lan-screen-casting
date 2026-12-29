#pragma once
// 主窗口（W1–W5）：左侧 240dp 导航（设备/副屏/画质/诊断/设置）+ 右侧 QStackedWidget。
// 无边框窗口壳（C19），顶部 C20 工具栏，C21 卡片式列表替代裸表格。
// 「副屏」页（UU 风格）：虚拟副屏（OS 级虚拟显示器）+ 投送到电视（TV App / DLNA）。

#include "core/Types.h"
#include "net/CastDiscovery.h"
#include "ui/CastOptionsDialog.h"
#include "ui/WindowChrome.h"

#include <QSize>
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
class IconView;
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
    QString pcFingerprint() const;
    // 启动后的一次性在线更新检查（AppShell 延迟 5s 调用；失败静默）。
    void autoCheckForUpdates();

signals:
    void discoverableToggled(bool on);

private:
    // 页面构建
    QWidget* buildToolbar(QWidget* parent);
    QWidget* buildPage(const QString& title, const QString& subtitle, QWidget* body,
                       QWidget* actions = nullptr);
    QWidget* buildDevicesPage();
    QWidget* buildSecondaryPage();
    QWidget* buildQualityPage();
    QWidget* buildDiagnosticsPage();
    QWidget* buildSettingsPage();
    QWidget* buildSettingsGroup(const QString& title, const QVector<QWidget*>& rows,
                                QWidget* parent);

    // 刷新
    void refreshDevices();
    void refreshSecondary();   // 副屏状态文本（secondaryDisplayStatus）
    void refreshCastList();    // 投送设备列表（CastDiscovery devices）
    void refreshDiagnostics();
    void refreshSettingsState();
    void refreshQuality();
    void refreshDisplayMode();
    void updateDeviceActions();
    void updateCaptureBackend();
    void updateSecondaryActions();  // 副屏页按钮可用性（防抖 + 选中态）

    // 动作
    void applySecondaryDisplay();
    void releaseSecondaryDisplay();
    void openSystemDisplaySettings();
    void scanCastDevices();
    /** 首页点击「已配对/已连接」设备：弹设备二级菜单（投屏开关/显示模式/音频/画质/设备管理） */
    void openDevicePanel();
    /** 首页点击设备/「投送参数…」：弹投送参数对话框（主屏/副屏、分辨率、码率、帧率、音频） */
    void openCastOptions();
    /** 按对话框选定的参数发起投送（DLNA 直接用参数；TV App 记为偏好，TV 回连时钳制） */
    void castWithOptions(const CastDevice& device, const CastOptions& options);
    void stopDlnaCast();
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
    QString selectedCastId() const;
    CastDevice selectedCastDevice() const;
    QSize selectedVddSize() const;
    quint16 selectedVddRotation() const;

    SessionOrchestrator* m_orchestrator = nullptr;
    DeviceRegistry* m_registry = nullptr;

    QStackedWidget* m_stack = nullptr;
    NavRail* m_rail = nullptr;

    QCheckBox* m_discoverable = nullptr;
    QLabel* m_statusText = nullptr;
    IconView* m_backendIcon = nullptr;  // 采集后端（DXGI/GDI）状态图标，详情走 Tooltip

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

    // ---- 副屏页 ----
    QLabel* m_secondaryStatusLabel = nullptr;   // 虚拟副屏状态（orchestrator->secondaryDisplayStatus）
    ToggleSwitch* m_vddSwitch = nullptr;        // 虚拟屏幕开关（默认关闭；扩展时自动开启）
    bool m_syncingVddSwitch = false;            // 程序同步开关状态中（忽略 toggled 回调）
    SegmentedControl* m_vddResolutionSeg = nullptr;  // 虚拟副屏分辨率
    SegmentedControl* m_vddRotationSeg = nullptr;    // 虚拟副屏旋转
    QLabel* m_secondaryHint = nullptr;                // 副屏未开启时的置灰提示（渐进式披露）
    QStackedWidget* m_castStack = nullptr;
    QListWidget* m_castList = nullptr;          // 投送设备列表
    CardListDelegate* m_castDelegate = nullptr;
    EmptyState* m_castEmpty = nullptr;
    QLabel* m_castHint = nullptr;               // 扫描/投送提示行
    QPushButton* m_scanCastBtn = nullptr;       // 扫描设备
    QPushButton* m_castBtn = nullptr;           // 投送到选中设备
    QPushButton* m_stopDlnaBtn = nullptr;       // 停止 DLNA 投送
    bool m_secondaryBusy = false;               // 副屏/投送操作进行中（防抖）
    QString m_dlnaCastingDeviceId;              // 正在 DLNA 投送的设备 id（列表状态标记）

    SegmentedControl* m_codecSeg = nullptr;
    SegmentedControl* m_resolutionSeg = nullptr;
    SegmentedControl* m_fpsSeg = nullptr;
    Stepper* m_bitrateStepper = nullptr;
    QLabel* m_qualityHint = nullptr;

    QPlainTextEdit* m_diagnostics = nullptr;
    QPlainTextEdit* m_log = nullptr;

    SegmentedControl* m_themeSeg = nullptr;
    ToggleSwitch* m_autoStartSwitch = nullptr;
    ToggleSwitch* m_startMinSwitch = nullptr;
    ToggleSwitch* m_discoverSwitch = nullptr;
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
