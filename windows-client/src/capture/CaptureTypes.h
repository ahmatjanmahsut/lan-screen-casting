#pragma once
// 采集层数据类型（含 D3D11 纹理句柄）
//
// 帧在采集线程产出于 NV12 纹理，通过 std::shared_ptr 传递到编码线程；
// 纹理始终属于采集设备的 D3D11 device，编码器必须使用同一 device（零拷贝）。

#include <d3d11.h>

#include <QMetaType>
#include <QPoint>
#include <QRect>
#include <QString>

#include <memory>

namespace lsc {

struct TextureDeleter {
    void operator()(ID3D11Texture2D* p) const {
        if (p) p->Release();
    }
};
struct DeviceDeleter {
    void operator()(ID3D11Device* p) const {
        if (p) p->Release();
    }
};

using TexturePtr = std::shared_ptr<ID3D11Texture2D>;
using DevicePtr = std::shared_ptr<ID3D11Device>;

inline TexturePtr makeTexturePtr(ID3D11Texture2D* p) { return TexturePtr(p, TextureDeleter{}); }
inline DevicePtr makeDevicePtr(ID3D11Device* p) { return DevicePtr(p, DeviceDeleter{}); }

struct CapturedFrame {
    TexturePtr texture;      // NV12
    DevicePtr device;        // 采集设备（编码器需要同一 device）
    int width = 0;
    int height = 0;
    qint64 ptsUs = 0;
    quint64 frameId = 0;
    quint32 displayId = 0;
    QString monitorPath;
    QString sourceKey;       // 采集键（monitorPath|尺寸|区域），用于帧路由
    bool cursorOnly = false;  // 仅光标变化（桌面内容未变）
};

struct MonitorInfo {
    quint32 id = 0;              // DXGI 枚举序号（架构中的 displayId）
    QString deviceName;          // \\.\DISPLAY1 —— 拓扑变化时用于重绑（monitorPath）
    QString friendlyName;
    QRect geometry;              // 桌面坐标
    bool primary = false;
    quint32 adapterLuidLow = 0;
    quint32 adapterLuidHigh = 0;
    QString adapterName;
    int rotation = 0;            // 0/90/180/270
};

}  // namespace lsc

Q_DECLARE_METATYPE(lsc::CapturedFrame)
Q_DECLARE_METATYPE(lsc::MonitorInfo)
