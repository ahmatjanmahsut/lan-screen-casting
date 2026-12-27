#pragma once
// 设备二级菜单：首页点击「已配对/已连接」的设备后弹出。
// 逐项提供：投屏开关、显示模式（复制/扩展）、音频开关、画质（下次起播生效）、
// 设备管理（信任 / 阻止 / 始终允许 / 断开连接 / 移除并忘记）。
// 每个动作直接作用于 SessionOrchestrator / DeviceRegistry，动作后整面板重新读取状态。

#include "OverlayDialog.h"

#include <QString>

class QLabel;
class QPushButton;

namespace lsc {

class SessionOrchestrator;
class DeviceRegistry;
class SegmentedControl;
class ToggleSwitch;

class DevicePanelDialog : public OverlayDialog {
public:
    DevicePanelDialog(QWidget* parent, SessionOrchestrator* orchestrator, DeviceRegistry* registry,
                      const QString& deviceId);

private:
    void refresh();
    void onCastToggled(bool on);
    void onModeChanged(int index);
    void onAudioToggled(bool on);
    void applyQuality();
    void onTrust();
    void onBlock();
    void onAutoAllow();
    void onDisconnect();
    void onForget();

    SessionOrchestrator* m_orchestrator = nullptr;
    DeviceRegistry* m_registry = nullptr;
    QString m_deviceId;

    QLabel* m_titleLabel = nullptr;
    QLabel* m_statusLabel = nullptr;
    QLabel* m_detailLabel = nullptr;
    QLabel* m_castHint = nullptr;
    QLabel* m_audioHint = nullptr;
    ToggleSwitch* m_castSwitch = nullptr;
    SegmentedControl* m_modeSeg = nullptr;
    ToggleSwitch* m_audioSwitch = nullptr;
    SegmentedControl* m_resolutionSeg = nullptr;
    SegmentedControl* m_bitrateSeg = nullptr;
    SegmentedControl* m_fpsSeg = nullptr;
    QPushButton* m_trustBtn = nullptr;
    QPushButton* m_blockBtn = nullptr;
    QPushButton* m_autoAllowBtn = nullptr;
    QPushButton* m_disconnectBtn = nullptr;

    bool m_syncing = false;  // 程序同步控件状态中（忽略回调）
};

}  // namespace lsc
