#include "GdiDisplaySource.h"
#include "protocol/Protocol.h"

#include <d3d11.h>
#include <d3d11_1.h>
#include <d3d11_4.h>
#include <dxgi.h>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <QDebug>
#include <QLoggingCategory>
#include <QMutex>
#include <QMutexLocker>
#include <QThread>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <vector>

Q_LOGGING_CATEGORY(lcGdi, "lsc.capture.gdi")

namespace lsc {
namespace {

template <typename T>
void safeRelease(T*& p) {
    if (p) {
        p->Release();
        p = nullptr;
    }
}

// 采集线程固定为 Per-Monitor V2 DPI 感知：GetDC(NULL)/BitBlt 使用物理像素坐标，
// 与 DXGI DesktopCoordinates 一致，避免 125%/150% 缩放下区域偏移。
void ensureThreadDpiAwareness() {
    using SetThreadDpiAwarenessContextFn = HANDLE(WINAPI*)(HANDLE);
    static auto fn = reinterpret_cast<SetThreadDpiAwarenessContextFn>(
        GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetThreadDpiAwarenessContext"));
    if (fn) fn(reinterpret_cast<HANDLE>(static_cast<INT_PTR>(-4)));  // PER_MONITOR_AWARE_V2
}

struct MonitorSearch {
    QString path;
    quint32 displayId = 0;
    quint32 index = 0;
    bool found = false;
    MonitorInfo result;
};

BOOL CALLBACK monitorProc(HMONITOR handle, HDC, LPRECT, LPARAM param) {
    auto* search = reinterpret_cast<MonitorSearch*>(param);
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(handle, &mi)) return TRUE;

    const QString device = QString::fromWCharArray(mi.szDevice);
    const bool primary = (mi.dwFlags & MONITORINFOF_PRIMARY) != 0;
    const bool byName = !search->path.isEmpty() &&
                        device.compare(search->path, Qt::CaseInsensitive) == 0;
    // monitorPath 为空时：displayId 0 → 主屏；否则按枚举序号（与 DXGI 全局序号近似）
    const bool byIndex = search->path.isEmpty() &&
                         (search->displayId == 0 ? primary
                                                 : quint32(search->index) == search->displayId);

    if (byName || byIndex) {
        MonitorInfo info;
        info.id = search->index;
        info.deviceName = device;
        info.geometry = QRect(mi.rcMonitor.left, mi.rcMonitor.top,
                              int(mi.rcMonitor.right - mi.rcMonitor.left),
                              int(mi.rcMonitor.bottom - mi.rcMonitor.top));
        info.primary = primary;
        info.rotation = 0;  // GDI 采到的是已旋转的合成桌面
        DISPLAY_DEVICEW dd{};
        dd.cb = sizeof(dd);
        if (EnumDisplayDevicesW(mi.szDevice, 0, &dd, 0)) {
            info.adapterName = QString::fromWCharArray(dd.DeviceString);
        }
        info.friendlyName = info.adapterName.isEmpty() ? device : info.adapterName;
        search->result = info;
        search->found = true;
        return FALSE;  // 找到即停止枚举
    }
    ++search->index;
    return TRUE;
}

IDXGIAdapter1* findAdapterForOutput(const QString& monitorPath) {
    IDXGIFactory1* factory = nullptr;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1),
                                  reinterpret_cast<void**>(&factory))) ||
        !factory) {
        return nullptr;
    }
    IDXGIAdapter1* result = nullptr;
    for (UINT a = 0; !result; ++a) {
        IDXGIAdapter1* adapter = nullptr;
        if (factory->EnumAdapters1(a, &adapter) == DXGI_ERROR_NOT_FOUND || !adapter) break;
        bool matched = false;
        for (UINT o = 0;; ++o) {
            IDXGIOutput* output = nullptr;
            if (adapter->EnumOutputs(o, &output) == DXGI_ERROR_NOT_FOUND || !output) break;
            DXGI_OUTPUT_DESC odesc{};
            if (SUCCEEDED(output->GetDesc(&odesc))) {
                const QString name = QString::fromWCharArray(odesc.DeviceName);
                if (monitorPath.isEmpty() || name.compare(monitorPath, Qt::CaseInsensitive) == 0) {
                    matched = true;
                }
            }
            output->Release();
            if (matched) break;
        }
        if (matched) {
            result = adapter;  // 转移所有权（AddRef 由调用方 Release）
        } else {
            adapter->Release();
        }
    }
    factory->Release();
    return result;
}

}  // namespace

// ============================================================================
class GdiWorker : public QThread {
    Q_OBJECT
public:
    GdiWorker(const GdiDisplaySource::Config& cfg,
              std::function<void(const CapturedFrame&)> frameCb);
    ~GdiWorker() override {
        requestStop();
        wait(3000);
    }

    void requestStop() {
        QMutexLocker lock(&m_mutex);
        m_running = false;
    }
    void setSourceRect(const QRect& r) {
        QMutexLocker lock(&m_mutex);
        m_pendingSourceRect = r;
        m_sourceRectDirty = true;
    }
    void setOutputSize(int w, int h) {
        QMutexLocker lock(&m_mutex);
        m_pendingWidth = std::max(2, (w / 2) * 2);  // NV12 需偶数尺寸
        m_pendingHeight = std::max(2, (h / 2) * 2);
        m_sizeDirty = true;
    }
    void setFps(int fps) {
        QMutexLocker lock(&m_mutex);
        m_pendingFps = std::max(1, std::min(60, fps));
    }
    void setCursorEnabled(bool enabled) {
        QMutexLocker lock(&m_mutex);
        m_pendingCursor = enabled;
        m_cursorDirty = true;
    }

    DevicePtr device() const { return m_devicePtr; }
    MonitorInfo monitor() const { return m_monitor; }
    SourceState state() const { return m_state; }

signals:
    void stateChanged(lsc::SourceState state, const QString& reason);
    void captureError(quint16 code, const QString& text);
    void statsUpdated(quint32 captureUs, quint32 processUs);

protected:
    void run() override;

private:
    bool resolveMonitor();
    bool createDevice();
    bool createSurfaces();
    void releaseSurfaces();
    void applyPending();
    void setState(SourceState state, const QString& reason);
    bool stopRequested();
    bool captureToBitmap();
    // BGRA(顶朝下 DIB) → CPU NV12：Y 平面最近邻缩放 + 2x2 平均下采样 UV。
    // 输出 stride == outWidth，尺寸为 outW x outH（调用方保证偶数）。
    bool convertToNv12(int outW, int outH, QByteArray* out);
    void drawCursorIntoBitmap(int originX, int originY);

    GdiDisplaySource::Config m_cfg;
    std::function<void(const CapturedFrame&)> m_frameCb;

    mutable QMutex m_mutex;
    bool m_running = true;
    bool m_sourceRectDirty = false;
    bool m_sizeDirty = false;
    bool m_cursorDirty = false;
    QRect m_pendingSourceRect;
    int m_pendingWidth = 1920;
    int m_pendingHeight = 1080;
    int m_pendingFps = 30;
    bool m_pendingCursor = true;

    MonitorInfo m_monitor;
    SourceState m_state = SourceState::Starting;

    ID3D11Device* m_device = nullptr;
    ID3D11DeviceContext* m_context = nullptr;
    ID3D11Multithread* m_multithread = nullptr;
    DevicePtr m_devicePtr;

    HDC m_screenDc = nullptr;
    HDC m_memDc = nullptr;
    HBITMAP m_dib = nullptr;
    HGDIOBJ m_oldBitmap = nullptr;
    uchar* m_bits = nullptr;
    int m_regionX = 0;  // 桌面坐标（显示器左上角 + 区域偏移）
    int m_regionY = 0;
    int m_regionW = 0;
    int m_regionH = 0;
    DWORD m_lastGdiError = 0;

    // 最近邻映射表：目标像素 → 源像素（输出尺寸变化时重建）
    std::vector<int> m_xmap;
    std::vector<int> m_ymap;
    int m_xmapW = 0;
    int m_ymapH = 0;
};

GdiWorker::GdiWorker(const GdiDisplaySource::Config& cfg,
                     std::function<void(const CapturedFrame&)> frameCb)
    : m_cfg(cfg), m_frameCb(std::move(frameCb)) {
    m_pendingWidth = std::max(2, (cfg.outWidth / 2) * 2);
    m_pendingHeight = std::max(2, (cfg.outHeight / 2) * 2);
    m_pendingFps = std::max(1, std::min(60, cfg.fps));
    m_pendingCursor = cfg.drawCursor;
    m_pendingSourceRect = cfg.sourceRect;
}

bool GdiWorker::stopRequested() {
    QMutexLocker lock(&m_mutex);
    return !m_running;
}

void GdiWorker::setState(SourceState state, const QString& reason) {
    if (m_state == state) return;
    m_state = state;
    emit stateChanged(state, reason);
}

bool GdiWorker::resolveMonitor() {
    MonitorSearch search;
    search.path = m_cfg.monitorPath;
    search.displayId = m_cfg.displayId;
    EnumDisplayMonitors(nullptr, nullptr, monitorProc, reinterpret_cast<LPARAM>(&search));
    if (!search.found) return false;
    m_monitor = search.result;
    return m_monitor.geometry.isValid() && m_monitor.geometry.width() > 0 &&
           m_monitor.geometry.height() > 0;
}

bool GdiWorker::createDevice() {
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
    D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0,
                                  D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
    D3D_FEATURE_LEVEL got{};

    // 优先与目标显示器同适配器（编码器零拷贝/同厂商检测需要）；失败再退默认硬件/WARP。
    IDXGIAdapter1* adapter = findAdapterForOutput(m_cfg.monitorPath);
    HRESULT hr = E_FAIL;
    if (adapter) {
        hr = D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, flags, levels,
                               ARRAYSIZE(levels), D3D11_SDK_VERSION, &m_device, &got, &m_context);
        adapter->Release();
    }
    if (FAILED(hr) || !m_device) {
        safeRelease(m_context);
        safeRelease(m_device);
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, levels,
                               ARRAYSIZE(levels), D3D11_SDK_VERSION, &m_device, &got, &m_context);
    }
    if (FAILED(hr) || !m_device) {
        safeRelease(m_context);
        safeRelease(m_device);
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags, levels,
                               ARRAYSIZE(levels), D3D11_SDK_VERSION, &m_device, &got, &m_context);
    }
    if (FAILED(hr) || !m_device) {
        qCWarning(lcGdi) << "GDI 采集：D3D11CreateDevice 失败" << Qt::hex << quint32(hr);
        return false;
    }
    // 采集线程与编码器共享同一 device（与 DxgiWorker 一致）
    if (SUCCEEDED(m_device->QueryInterface(__uuidof(ID3D11Multithread),
                                           reinterpret_cast<void**>(&m_multithread)))) {
        m_multithread->SetMultithreadProtected(TRUE);
    }
    m_devicePtr = makeDevicePtr(m_device);
    m_device->AddRef();
    // GDI 后端不做 GPU 转换：BGRA→NV12 在采集线程内用标量完成，
    // 保留 device 仅供编码器硬件路径（同设备/厂商检测）。
    return true;
}

bool GdiWorker::createSurfaces() {
    QRect region;
    {
        QMutexLocker lock(&m_mutex);
        region = m_pendingSourceRect;
    }
    const QRect bounds(0, 0, m_monitor.geometry.width(), m_monitor.geometry.height());
    QRect src = region.isEmpty() ? bounds : (region.normalized() & bounds);
    if (src.isEmpty()) {
        qCWarning(lcGdi) << "GDI 采集：区域越界" << region;
        return false;
    }

    releaseSurfaces();
    m_regionX = m_monitor.geometry.x() + src.x();
    m_regionY = m_monitor.geometry.y() + src.y();
    m_regionW = src.width();
    m_regionH = src.height();
    m_xmapW = 0;  // 源区域变化：最近邻映射表需按新尺寸重建
    m_ymapH = 0;

    if (!m_screenDc) m_screenDc = GetDC(nullptr);
    if (!m_screenDc) {
        qCWarning(lcGdi) << "GDI 采集：GetDC(NULL) 失败";
        return false;
    }
    if (!m_memDc) m_memDc = CreateCompatibleDC(m_screenDc);
    if (!m_memDc) {
        qCWarning(lcGdi) << "GDI 采集：CreateCompatibleDC 失败";
        return false;
    }

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = m_regionW;
    bmi.bmiHeader.biHeight = -m_regionH;  // 顶朝下，与 BGRA 纹理行序一致
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    m_dib = CreateDIBSection(m_screenDc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!m_dib || !bits) {
        qCWarning(lcGdi) << "GDI 采集：CreateDIBSection 失败" << GetLastError();
        releaseSurfaces();
        return false;
    }
    m_bits = static_cast<uchar*>(bits);
    m_oldBitmap = SelectObject(m_memDc, m_dib);

    qCInfo(lcGdi) << "GDI 采集区域" << m_regionW << "x" << m_regionH << "@(" << m_regionX << ","
                  << m_regionY << ")";
    return true;
}

void GdiWorker::releaseSurfaces() {
    if (m_memDc && m_oldBitmap) {
        SelectObject(m_memDc, m_oldBitmap);
        m_oldBitmap = nullptr;
    }
    if (m_dib) {
        DeleteObject(m_dib);
        m_dib = nullptr;
    }
    m_bits = nullptr;
    m_regionW = m_regionH = 0;
}

void GdiWorker::drawCursorIntoBitmap(int originX, int originY) {
    bool enabled = true;
    {
        QMutexLocker lock(&m_mutex);
        enabled = m_pendingCursor;
    }
    if (!enabled || !m_memDc) return;

    CURSORINFO ci{};
    ci.cbSize = sizeof(ci);
    if (!GetCursorInfo(&ci) || !(ci.flags & CURSOR_SHOWING) || !ci.hCursor) return;
    // 光标位于采集区域外（含整个显示器外）时不绘制
    const int cx = ci.ptScreenPos.x - originX;
    const int cy = ci.ptScreenPos.y - originY;
    if (cx <= -64 || cy <= -64 || cx >= m_regionW + 64 || cy >= m_regionH + 64) return;
    DrawIconEx(m_memDc, cx, cy, ci.hCursor, 0, 0, 0, nullptr, DI_NORMAL);
}

bool GdiWorker::captureToBitmap() {
    if (!m_screenDc || !m_memDc || !m_bits) return false;
    // CAPTUREBLT：包含分层窗口（部分 RDP/远程桌面内容依赖此标志）
    if (!BitBlt(m_memDc, 0, 0, m_regionW, m_regionH, m_screenDc, m_regionX, m_regionY,
                SRCCOPY | CAPTUREBLT)) {
        m_lastGdiError = DWORD(GetLastError());
        return false;
    }
    drawCursorIntoBitmap(m_regionX, m_regionY);
    // DIB section 的位必须等 GDI 批处理落盘后才能读取，否则可能拷到旧内容/黑帧
    GdiFlush();
    return true;
}

// CPU BGRA → NV12（BT.601 有限范围，固定点实现）：
//   Y = 0.257R + 0.504G + 0.098B + 16
//   U = -0.148R - 0.291G + 0.439B + 128
//   V = 0.439R - 0.368G - 0.071B + 128
// Y 用最近邻采样；UV 在每个 2x2 目标块上对 4 个最近邻源像素取平均后下采样。
// 输出紧密排列：Y 平面 outW*outH，随后交织 UV 平面（行宽 outW），stride == outW。
bool GdiWorker::convertToNv12(int outW, int outH, QByteArray* out) {
    if (!m_bits || !out || m_regionW <= 0 || m_regionH <= 0) return false;
    outW &= ~1;  // NV12 色度按 2x2 采样，宽高必须为偶数
    outH &= ~1;
    if (outW <= 0 || outH <= 0) return false;

    if (m_xmapW != outW) {
        m_xmap.resize(size_t(outW));
        for (int x = 0; x < outW; ++x) {
            const int sx = int(qint64(x) * m_regionW / outW);
            m_xmap[size_t(x)] = std::min(sx, m_regionW - 1);
        }
        m_xmapW = outW;
    }
    if (m_ymapH != outH) {
        m_ymap.resize(size_t(outH));
        for (int y = 0; y < outH; ++y) {
            const int sy = int(qint64(y) * m_regionH / outH);
            m_ymap[size_t(y)] = std::min(sy, m_regionH - 1);
        }
        m_ymapH = outH;
    }

    const qsizetype ySize = qsizetype(outW) * outH;
    const qsizetype uvSize = qsizetype(outW) * (outH / 2);
    out->resize(ySize + uvSize);
    uchar* dstY = reinterpret_cast<uchar*>(out->data());
    uchar* dstUv = dstY + ySize;

    const size_t srcStride = size_t(m_regionW) * 4;
    const auto clampByte = [](int v) { return uchar(std::clamp(v, 0, 255)); };

    for (int y = 0; y < outH; ++y) {
        const uchar* srow = m_bits + size_t(m_ymap[size_t(y)]) * srcStride;
        uchar* drow = dstY + size_t(y) * outW;
        for (int x = 0; x < outW; ++x) {
            const uchar* p = srow + size_t(m_xmap[size_t(x)]) * 4;
            const int b = p[0], g = p[1], r = p[2];
            drow[x] = clampByte(((66 * r + 129 * g + 25 * b + 128) >> 8) + 16);
        }
    }

    const int cw = outW / 2;
    const int ch = outH / 2;
    for (int cy = 0; cy < ch; ++cy) {
        const uchar* r0 = m_bits + size_t(m_ymap[size_t(2 * cy)]) * srcStride;
        const uchar* r1 = m_bits + size_t(m_ymap[size_t(2 * cy + 1)]) * srcStride;
        uchar* drow = dstUv + size_t(cy) * outW;
        for (int cx = 0; cx < cw; ++cx) {
            const size_t x0 = size_t(m_xmap[size_t(2 * cx)]) * 4;
            const size_t x1 = size_t(m_xmap[size_t(2 * cx + 1)]) * 4;
            const uchar* p00 = r0 + x0;
            const uchar* p10 = r0 + x1;
            const uchar* p01 = r1 + x0;
            const uchar* p11 = r1 + x1;
            const int b = p00[0] + p10[0] + p01[0] + p11[0];
            const int g = p00[1] + p10[1] + p01[1] + p11[1];
            const int r = p00[2] + p10[2] + p01[2] + p11[2];
            // 4 像素求和后 >>10 等价于 (平均 >> 8)，+512 为四舍五入项
            drow[2 * cx] = clampByte(((-38 * r - 74 * g + 112 * b + 512) >> 10) + 128);
            drow[2 * cx + 1] = clampByte(((112 * r - 94 * g - 18 * b + 512) >> 10) + 128);
        }
    }
    return true;
}

void GdiWorker::applyPending() {
    QRect newRect;
    int newW = 0, newH = 0;
    bool rectDirty = false, sizeDirty = false;
    {
        QMutexLocker lock(&m_mutex);
        if (m_sourceRectDirty) {
            newRect = m_pendingSourceRect;
            rectDirty = true;
            m_sourceRectDirty = false;
        }
        if (m_sizeDirty) {
            newW = m_pendingWidth;
            newH = m_pendingHeight;
            sizeDirty = true;
            m_sizeDirty = false;
        }
        if (m_cursorDirty) m_cursorDirty = false;
    }
    if (rectDirty) createSurfaces();
    if (sizeDirty) {
        QMutexLocker lock(&m_mutex);
        m_pendingWidth = newW;
        m_pendingHeight = newH;
    }
}

void GdiWorker::run() {
    ensureThreadDpiAwareness();

    if (!resolveMonitor()) {
        setState(SourceState::Lost, QStringLiteral("未找到目标显示器（GDI）"));
        emit captureError(proto::ErrSourceLost, QStringLiteral("GDI 采集无法定位显示器"));
        return;
    }
    if (!createDevice()) {
        setState(SourceState::Lost, QStringLiteral("GDI 采集 D3D11 设备不可用"));
        emit captureError(proto::ErrCaptureFailed, QStringLiteral("GDI 采集初始化失败"));
        return;
    }
    if (!createSurfaces()) {
        setState(SourceState::Lost, QStringLiteral("GDI 采集表面创建失败"));
        emit captureError(proto::ErrCaptureFailed, QStringLiteral("GDI 采集初始化失败"));
        return;
    }

    setState(SourceState::Active, QStringLiteral("GDI 采集已启用"));

    using clock = std::chrono::steady_clock;
    const auto startPoint = clock::now();
    auto nowUs = [&]() {
        return std::chrono::duration_cast<std::chrono::microseconds>(clock::now() - startPoint)
            .count();
    };

    quint64 frameId = 0;
    qint64 nextDueUs = nowUs();
    qint64 lastErrorLogUs = 0;
    bool suspended = false;

    while (!stopRequested()) {
        applyPending();
        if (!m_bits) {
            // 区域重建失败：保持重试，避免空转
            QThread::msleep(100);
            continue;
        }

        int fps = 30;
        int outW = 1920;
        int outH = 1080;
        {
            QMutexLocker lock(&m_mutex);
            fps = m_pendingFps;
            outW = std::max(2, (m_pendingWidth / 2) * 2);
            outH = std::max(2, (m_pendingHeight / 2) * 2);
        }
        const qint64 periodUs = 1000000 / std::max(1, fps);

        const qint64 captureStart = nowUs();
        const bool captured = captureToBitmap();
        const qint64 captureUs = nowUs() - captureStart;
        if (!captured) {
            // 锁屏/安全桌面/桌面切换：保持重试，错误日志 5s 限流
            const qint64 now = nowUs();
            if (!suspended) {
                suspended = true;
                setState(SourceState::Suspended,
                         QStringLiteral("GDI 桌面不可访问（锁屏或安全桌面）"));
            }
            if (now - lastErrorLogUs > 5000000) {
                lastErrorLogUs = now;
                emit captureError(proto::ErrCaptureFailed,
                                  QStringLiteral("GDI BitBlt 失败，错误码 %1")
                                      .arg(quint32(m_lastGdiError)));
            }
            QThread::msleep(100);
            nextDueUs = nowUs() + periodUs;
            continue;
        }
        if (suspended) {
            suspended = false;
            setState(SourceState::Active, QString());
        }

        // CPU 转换（原 FramePipeline 的 GPU 上传/着色器/下载不再参与）。
        const qint64 convertStart = nowUs();
        QByteArray nv12;
        const bool converted = convertToNv12(outW, outH, &nv12);
        const qint64 convertUs = nowUs() - convertStart;
        if (!converted) {
            const qint64 now = nowUs();
            if (now - lastErrorLogUs > 5000000) {
                lastErrorLogUs = now;
                emit captureError(proto::ErrCaptureFailed,
                                  QStringLiteral("GDI BGRA→NV12 转换失败"));
            }
            QThread::msleep(20);
            nextDueUs = nowUs() + periodUs;
            continue;
        }
        ++frameId;

        CapturedFrame frame;
        frame.cpuNv12 = true;  // 无纹理：编码器直接消费 CPU NV12
        frame.nv12 = std::move(nv12);
        frame.device = m_devicePtr;
        frame.width = outW;
        frame.height = outH;
        frame.ptsUs = nowUs();
        frame.frameId = frameId;
        frame.displayId = m_monitor.id;
        frame.monitorPath = m_monitor.deviceName;
        frame.sourceKey = m_cfg.sourceKey.isEmpty() ? m_monitor.deviceName : m_cfg.sourceKey;
        frame.cursorOnly = false;
        if (m_frameCb) {
            m_frameCb(frame);
        }
        emit statsUpdated(quint32(captureUs), quint32(convertUs));
        // 每 2 秒输出一次采集/转换耗时，用于定位 RDP 下的瓶颈
        {
            static qint64 lastStatLogUs = 0;
            const qint64 n = nowUs();
            if (n - lastStatLogUs > 2000000) {
                lastStatLogUs = n;
                qCInfo(lcGdi).noquote()
                    << QStringLiteral("lsc.cap: capture=%1ms convert=%2ms out=%3x%4")
                           .arg(captureUs / 1000)
                           .arg(convertUs / 1000)
                           .arg(outW)
                           .arg(outH);
            }
        }

        // 固定帧率节流：落后时丢弃积压，不做补帧
        nextDueUs += periodUs;
        const qint64 now = nowUs();
        if (nextDueUs <= now) nextDueUs = now + periodUs;
        while (!stopRequested()) {
            const qint64 remainUs = nextDueUs - nowUs();
            if (remainUs <= 0) break;
            QThread::msleep(DWORD(std::min<qint64>(5, std::max<qint64>(1, remainUs / 1000))));
        }
    }

    releaseSurfaces();
    if (m_screenDc) {
        ReleaseDC(nullptr, m_screenDc);
        m_screenDc = nullptr;
    }
    if (m_memDc) {
        DeleteDC(m_memDc);
        m_memDc = nullptr;
    }
    m_devicePtr.reset();
    safeRelease(m_multithread);
    safeRelease(m_context);
    safeRelease(m_device);
    setState(SourceState::Lost, QStringLiteral("GDI 采集已停止"));
}

// ============================================================================
GdiDisplaySource::GdiDisplaySource(const Config& config, QObject* parent)
    : QObject(parent), m_config(config) {}

GdiDisplaySource::~GdiDisplaySource() { stop(); }

void GdiDisplaySource::start() {
    if (m_worker) return;
    auto cb = [this](const CapturedFrame& frame) {
        if (m_frameCallback) m_frameCallback(frame);
    };
    m_worker.reset(new GdiWorker(m_config, cb));
    m_worker->setSourceRect(m_config.sourceRect);
    m_worker->setOutputSize(m_config.outWidth, m_config.outHeight);
    m_worker->setFps(m_config.fps);
    m_worker->setCursorEnabled(m_config.drawCursor);
    connect(m_worker.data(), &GdiWorker::stateChanged, this,
            [this](SourceState s, const QString& reason) { emit stateChanged(s, reason); });
    connect(m_worker.data(), &GdiWorker::captureError, this,
            [this](quint16 code, const QString& text) { emit captureError(code, text); });
    connect(m_worker.data(), &GdiWorker::statsUpdated, this,
            [this](quint32 a, quint32 b) { emit statsUpdated(a, b); });
    m_worker->start();
}

void GdiDisplaySource::stop() {
    if (!m_worker) return;
    m_worker->requestStop();
    m_worker->wait(3000);
    m_worker.reset();
}

bool GdiDisplaySource::isRunning() const { return m_worker && m_worker->isRunning(); }

void GdiDisplaySource::setSourceRect(const QRect& rect) {
    m_config.sourceRect = rect;
    if (m_worker) m_worker->setSourceRect(rect);
}

void GdiDisplaySource::setOutputSize(int width, int height) {
    m_config.outWidth = width;
    m_config.outHeight = height;
    if (m_worker) m_worker->setOutputSize(width, height);
}

void GdiDisplaySource::setFps(int fps) {
    m_config.fps = fps;
    if (m_worker) m_worker->setFps(fps);
}

void GdiDisplaySource::setCursorEnabled(bool enabled) {
    m_config.drawCursor = enabled;
    if (m_worker) m_worker->setCursorEnabled(enabled);
}

DevicePtr GdiDisplaySource::device() const {
    return m_worker ? m_worker->device() : DevicePtr();
}

MonitorInfo GdiDisplaySource::monitor() const {
    return m_worker ? m_worker->monitor() : MonitorInfo();
}

SourceState GdiDisplaySource::state() const {
    return m_worker ? m_worker->state() : SourceState::Starting;
}

GdiDisplaySource::Config GdiDisplaySource::config() const { return m_config; }

void GdiDisplaySource::setFrameCallback(std::function<void(const CapturedFrame&)> cb) {
    m_frameCallback = std::move(cb);
}

}  // namespace lsc

#include "GdiDisplaySource.moc"
