#include "GdiDisplaySource.h"
#include "FramePipeline.h"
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
        m_pendingWidth = w;
        m_pendingHeight = h;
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
    bool uploadToTexture();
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
    QScopedPointer<FramePipeline> m_pipeline;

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
    ID3D11Texture2D* m_bgra = nullptr;
};

GdiWorker::GdiWorker(const GdiDisplaySource::Config& cfg,
                     std::function<void(const CapturedFrame&)> frameCb)
    : m_cfg(cfg), m_frameCb(std::move(frameCb)) {
    m_pendingWidth = cfg.outWidth;
    m_pendingHeight = cfg.outHeight;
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

    m_pipeline.reset(new FramePipeline());
    if (!m_pipeline->initialize(m_device, m_context, m_pendingWidth, m_pendingHeight)) {
        qCWarning(lcGdi) << "GDI 采集：FramePipeline 初始化失败" << m_pipeline->lastError();
        return false;
    }
    m_pipeline->setCursorEnabled(false);  // 光标已由 DrawIconEx 合成进 DIB
    return true;
}

bool GdiWorker::createSurfaces() {
    QRect region;
    int outW = 0, outH = 0;
    {
        QMutexLocker lock(&m_mutex);
        region = m_pendingSourceRect;
        outW = m_pendingWidth;
        outH = m_pendingHeight;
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

    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = UINT(m_regionW);
    desc.Height = UINT(m_regionH);
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DYNAMIC;
    // DYNAMIC 纹理必须至少有一个 bind flag：BindFlags=0 时 D3D11 返回 E_INVALIDARG
    // （本机 AMD 驱动实测 0x80070057），GDI 回退后端会一帧都出不来（电视黑屏）。
    // 用 SHADER_RESOURCE 而不是 0，上传/复制语义（Map WRITE_DISCARD + CopySubresourceRegion）不变。
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    const HRESULT texHr = m_device->CreateTexture2D(&desc, nullptr, &m_bgra);
    if (FAILED(texHr) || !m_bgra) {
        qCWarning(lcGdi) << "GDI 采集：创建 BGRA 上传纹理失败" << Qt::hex << quint32(texHr)
                         << Qt::dec << m_regionW << "x" << m_regionH;
        releaseSurfaces();
        return false;
    }

    if (m_pipeline) {
        m_pipeline->setSourceRect(QRect(0, 0, m_regionW, m_regionH));
        m_pipeline->setOutputSize(outW, outH);
    }
    qCInfo(lcGdi) << "GDI 采集区域" << m_regionW << "x" << m_regionH << "@(" << m_regionX << ","
                  << m_regionY << ")";
    return true;
}

void GdiWorker::releaseSurfaces() {
    if (m_bgra) {
        m_bgra->Release();
        m_bgra = nullptr;
    }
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

bool GdiWorker::uploadToTexture() {
    if (!m_context || !m_bgra || !m_bits) return false;
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(m_context->Map(m_bgra, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) return false;
    const size_t rowBytes = size_t(m_regionW) * 4;
    for (int y = 0; y < m_regionH; ++y) {
        std::memcpy(static_cast<uchar*>(mapped.pData) + size_t(y) * mapped.RowPitch,
                    m_bits + size_t(y) * rowBytes, rowBytes);
    }
    m_context->Unmap(m_bgra, 0);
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
        if (m_pipeline) m_pipeline->setOutputSize(newW, newH);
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
        if (!m_bits || !m_bgra) {
            // 区域重建失败：保持重试，避免空转
            QThread::msleep(100);
            continue;
        }

        int fps = 30;
        {
            QMutexLocker lock(&m_mutex);
            fps = m_pendingFps;
        }
        const qint64 periodUs = 1000000 / std::max(1, fps);

        const qint64 captureStart = nowUs();
        const bool captured = captureToBitmap() && uploadToTexture();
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

        const qint64 processStart = nowUs();
        TexturePtr nv12 =
            m_pipeline ? m_pipeline->process(m_bgra, m_regionW, m_regionH, ++frameId, nowUs())
                       : TexturePtr();
        const qint64 processUs = nowUs() - processStart;
        if (!nv12) {
            const qint64 now = nowUs();
            if (now - lastErrorLogUs > 5000000) {
                lastErrorLogUs = now;
                emit captureError(proto::ErrCaptureFailed,
                                  m_pipeline ? m_pipeline->lastError()
                                             : QStringLiteral("GDI 帧处理失败"));
            }
            QThread::msleep(20);
            nextDueUs = nowUs() + periodUs;
            continue;
        }

        CapturedFrame frame;
        frame.texture = nv12;
        frame.device = m_devicePtr;
        frame.width = m_pipeline->outputWidth();
        frame.height = m_pipeline->outputHeight();
        frame.ptsUs = nowUs();
        frame.frameId = frameId;
        frame.displayId = m_monitor.id;
        frame.monitorPath = m_monitor.deviceName;
        frame.sourceKey = m_cfg.sourceKey.isEmpty() ? m_monitor.deviceName : m_cfg.sourceKey;
        frame.cursorOnly = false;
        if (m_frameCb) {
            m_frameCb(frame);
        }
        emit statsUpdated(quint32(captureUs), quint32(processUs));
        // 每 2 秒输出一次采集/处理耗时，用于定位 RDP(WARP) 下的瓶颈
        {
            static qint64 lastStatLogUs = 0;
            const qint64 n = nowUs();
            if (n - lastStatLogUs > 2000000) {
                lastStatLogUs = n;
                qCInfo(lcGdi).noquote()
                    << QStringLiteral("lsc.cap: capture=%1ms process=%2ms out=%3x%4")
                           .arg(captureUs / 1000)
                           .arg(processUs / 1000)
                           .arg(m_pipeline->outputWidth())
                           .arg(m_pipeline->outputHeight());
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
    if (m_pipeline) m_pipeline->shutdown();
    m_pipeline.reset();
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
