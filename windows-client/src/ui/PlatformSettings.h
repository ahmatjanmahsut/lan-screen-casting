#pragma once
// 开机自启（HKCU Run）读写：托盘菜单与设置页共用同一实现。

namespace lsc {
namespace platform {

bool autoStartEnabled();
void setAutoStart(bool enabled);

}  // namespace platform
}  // namespace lsc
