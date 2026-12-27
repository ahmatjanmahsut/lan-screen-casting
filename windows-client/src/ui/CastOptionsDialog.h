#pragma once
// 投送参数对话框（首页点击扫描到的客户端后弹出）：
// 投送源（主屏 / 副屏）、分辨率、码率、帧率、是否推送系统音频。
// 副屏只由首页的「副屏」开关启用——这里选「副屏」但副屏未开启时由调用方给出提示。

#include "OverlayDialog.h"

#include <QString>

class QLabel;

namespace lsc {

class SegmentedControl;
class ToggleSwitch;

/** 用户在对话框里选定的投送参数 */
struct CastOptions {
    bool secondary = false;    // true = 投送副屏（虚拟显示器），false = 投送主屏
    int width = 1920;
    int height = 1080;
    quint32 bitrateKbps = 12000;
    int fps = 30;
    bool audio = true;
};

class CastOptionsDialog : public OverlayDialog {
public:
    /**
     * @param deviceName    设备名（标题用）
     * @param deviceDetail  设备类型/地址说明（副标题）
     * @param secondaryAvailable 副屏当前是否已开启（仅用于提示，不阻止选择）
     */
    CastOptionsDialog(QWidget* parent, const QString& deviceName, const QString& deviceDetail,
                      bool secondaryAvailable);

    CastOptions options() const;

private:
    SegmentedControl* m_sourceSeg = nullptr;
    SegmentedControl* m_resolutionSeg = nullptr;
    SegmentedControl* m_bitrateSeg = nullptr;
    SegmentedControl* m_fpsSeg = nullptr;
    ToggleSwitch* m_audioSwitch = nullptr;
    QLabel* m_sourceHint = nullptr;
};

}  // namespace lsc
