#pragma once
// 采集层数据类型（含 D3D11 纹理句柄）
//
// 帧在采集线程产出：DXGI 后端为 NV12 纹理，GDI 后端为 CPU NV12（QByteArray），
// 通过 std::shared_ptr/QByteArray 隐式共享传递到编码线程；
// 纹理始终属于采集设备的 D3D11 device，编码器必须使用同一 device（零拷贝）。

#include <d3d11.h>

#include <QByteArray>
#include <QMetaType>
#include <QPoint>
#include <QRect>
#include <QString>

#include <memory>

namespace lsc {

// 采集后端回退原因码（CaptureEngine 日志/诊断使用）。
// 高位置位（>= 0x80000000）时即 HRESULT；否则为本项目自定义原因。
namespace capture_reason {
constexpr quint32 AccessDenied = 0x80070005u;   // E_ACCESSDENIED：RDP/受保护桌面
constexpr quint32 Unsupported = 0x887A0004u;    // DXGI_ERROR_UNSUPPORTED
constexpr quint32 DeviceLost = 0x887A0005u;     // DXGI_ERROR_DEVICE_REMOVED
constexpr quint32 FrameTimeout = 0x4C534331u;   // 'LSC1'：连续帧超时（非 HRESULT）
}  // namespace capture_reason

inline bool isHresultReason(quint32 code) { return (code & 0x80000000u) != 0; }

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
    TexturePtr texture;      // NV12（GPU 路径；CPU 路径为空）
    DevicePtr device;        // 采集设备（编码器需要同一 device）
    // CPU 侧 NV12（GDI 采集直出）：Y 平面 width*height + 交织 UV 平面 width*height/2，
    // 行 stride == width，无填充。cpuNv12=true 时 texture 为空，编码器直接消费本缓冲。
    QByteArray nv12;
    bool cpuNv12 = false;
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
