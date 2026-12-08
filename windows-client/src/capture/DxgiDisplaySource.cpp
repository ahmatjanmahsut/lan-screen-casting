#include "DxgiDisplaySource.h"
#include "FramePipeline.h"
#include "protocol/Protocol.h"

#include <d3d11_1.h>
#include <d3d11_4.h>
#include <dxgi1_2.h>

#include <QDebug>
#include <QElapsedTimer>
#include <QLoggingCategory>
#include <QMutex>
#include <QMutexLocker>
#include <QThread>

#include <chrono>

Q_LOGGING_CATEGORY(lcDxgi, "lsc.capture.dxgi")

namespace lsc {
namespace {

template <typename T>
void safeRelease(T*& p) {
    if (p) {
        p->Release();
        p = nullptr;
    }
}

quint32 g_displayCounter = 0;

}  // namespace

// ============================================================================
class DxgiWorker : public QThread {
    Q_OBJECT
public:
    DxgiWorker(const DxgiDisplaySource::Config& cfg,
               std::function<void(const CapturedFrame&)> frameCb);
    ~DxgiWorker() override { requestStop(); wait(3000); }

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
        m_pendingFps = std::max(1, std::min(120, fps));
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
    void frameReady(const lsc::CapturedFrame& frame);
    void stateChanged(lsc::SourceState state, const QString& reason);
    void captureError(quint16 code, const QString& text);
    void statsUpdated(quint32 captureUs, quint32 processUs);

protected:
    void run() override;

private:
    bool resolveOutput();
    bool createDevice();
    bool createDuplication();
    void teardown();
    void applyPending();

    DxgiDisplaySource::Config m_cfg;
    std::function<void(const CapturedFrame&)> m_frameCb;

    mutable QMutex m_mutex;
    bool m_running = true;
    bool m_sourceRectDirty = false;
    bool m_sizeDirty = false;
    bool m_cursorDirty = false;
    QRect m_pendingSourceRect;
    int m_pendingWidth = 1920;
    int m_pendingHeight = 1080;
    int m_pendingFps = 60;
    bool m_pendingCursor = true;

    // COM 资源（仅采集线程访问）
    IDXGIFactory1* m_factory = nullptr;
    IDXGIAdapter1* m_adapter = nullptr;
    IDXGIOutput* m_output = nullptr;
    IDXGIOutput1* m_output1 = nullptr;
    IDXGIOutputDuplication* m_duplication = nullptr;
    ID3D11Device* m_device = nullptr;
    ID3D11DeviceContext* m_context = nullptr;
    ID3D11Multithread* m_multithread = nullptr;
    QScopedPointer<FramePipeline> m_pipeline;
    DevicePtr m_devicePtr;

    MonitorInfo m_monitor;
    SourceState m_state = SourceState::Starting;
    bool m_cursorVisible = false;
    QPoint m_cursorPos;
    DXGI_OUTDUPL_POINTER_SHAPE_INFO m_cursorShape{};
    QByteArray m_cursorShapeData;
    bool m_initialized = false;
};

DxgiWorker::DxgiWorker(const DxgiDisplaySource::Config& cfg,
                       std::function<void(const CapturedFrame&)> frameCb)
    : m_cfg(cfg), m_frameCb(std::move(frameCb)) {
    m_pendingWidth = cfg.outWidth;
    m_pendingHeight = cfg.outHeight;
    m_pendingFps = cfg.fps;
    m_pendingCursor = cfg.drawCursor;
    m_pendingSourceRect = cfg.sourceRect;
}

bool DxgiWorker::resolveOutput() {
    safeRelease(m_output1);
    safeRelease(m_output);
    safeRelease(m_adapter);

    if (!m_factory && FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1),
                                                reinterpret_cast<void**>(&m_factory)))) {
        return false;
    }

    quint32 globalIndex = 0;
    m_monitor = MonitorInfo{};
    for (UINT a = 0;; ++a) {
        IDXGIAdapter1* adapter = nullptr;
        if (m_factory->EnumAdapters1(a, &adapter) == DXGI_ERROR_NOT_FOUND) break;
        if (!adapter) break;
        DXGI_ADAPTER_DESC1 adesc{};
        adapter->GetDesc1(&adesc);

        bool adapterChosen = false;
        for (UINT o = 0;; ++o) {
            IDXGIOutput* output = nullptr;
            if (adapter->EnumOutputs(o, &output) == DXGI_ERROR_NOT_FOUND) break;
            if (!output) break;
            DXGI_OUTPUT_DESC odesc{};
            output->GetDesc(&odesc);
            const QString deviceName = QString::fromWCharArray(odesc.DeviceName);
            const bool byName = !m_cfg.monitorPath.isEmpty() && deviceName == m_cfg.monitorPath;
            const bool byIndex = m_cfg.monitorPath.isEmpty() && globalIndex == m_cfg.displayId;
            if (byName || byIndex) {
                m_adapter = adapter;
                m_output = output;
                adapterChosen = true;
                m_output->QueryInterface(__uuidof(IDXGIOutput1), reinterpret_cast<void**>(&m_output1));

                m_monitor.id = globalIndex;
                m_monitor.deviceName = deviceName;
                m_monitor.friendlyName = QString::fromWCharArray(adesc.Description);
                m_monitor.adapterLuidLow = quint32(adesc.AdapterLuid.LowPart);
                m_monitor.adapterLuidHigh = quint32(adesc.AdapterLuid.HighPart);
                m_monitor.adapterName = QString::fromWCharArray(adesc.Description);
                m_monitor.geometry = QRect(odesc.DesktopCoordinates.left,
                                           odesc.DesktopCoordinates.top,
                                           int(odesc.DesktopCoordinates.right - odesc.DesktopCoordinates.left),
                                           int(odesc.DesktopCoordinates.bottom - odesc.DesktopCoordinates.top));
                m_monitor.primary = m_monitor.geometry.contains(QPoint(0, 0));
                switch (odesc.Rotation) {
                    case DXGI_MODE_ROTATION_ROTATE90: m_monitor.rotation = 90; break;
                    case DXGI_MODE_ROTATION_ROTATE180: m_monitor.rotation = 180; break;
                    case DXGI_MODE_ROTATION_ROTATE270: m_monitor.rotation = 270; break;
                    default: m_monitor.rotation = 0; break;
                }
                break;
            }
            safeRelease(output);
            ++globalIndex;
        }
        if (adapterChosen) break;
        safeRelease(adapter);
    }
    return m_output1 != nullptr && m_adapter != nullptr;
}

bool DxgiWorker::createDevice() {
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
    D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0,
                                  D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
    D3D_FEATURE_LEVEL got{};
    HRESULT hr = D3D11CreateDevice(m_adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                                   flags, levels, ARRAYSIZE(levels), D3D11_SDK_VERSION, &m_device,
                                   &got, &m_context);
    if (FAILED(hr)) {
        qCWarning(lcDxgi) << "D3D11CreateDevice 失败" << Qt::hex << quint32(hr);
        return false;
    }
    // 多线程保护：采集线程与编码器共享同一 device
    if (SUCCEEDED(m_device->QueryInterface(__uuidof(ID3D11Multithread),
                                           reinterpret_cast<void**>(&m_multithread)))) {
        m_multithread->SetMultithreadProtected(TRUE);
    }
    m_devicePtr = makeDevicePtr(m_device);
    m_device->AddRef();

    m_pipeline.reset(new FramePipeline());
    if (!m_pipeline->initialize(m_device, m_context, m_pendingWidth, m_pendingHeight)) {
        qCWarning(lcDxgi) << "FramePipeline 初始化失败" << m_pipeline->lastError();
        return false;
    }
    m_pipeline->setSourceRect(m_pendingSourceRect);
    m_pipeline->setCursorEnabled(m_pendingCursor);
    return true;
}

bool DxgiWorker::createDuplication() {
    if (!m_output1 || !m_device) return false;
    HRESULT hr = m_output1->DuplicateOutput(m_device, &m_duplication);
    if (FAILED(hr)) {
        qCWarning(lcDxgi) << "DuplicateOutput 失败" << Qt::hex << quint32(hr);
        return false;
    }
    return true;
}

void DxgiWorker::teardown() {
    safeRelease(m_duplication);
    safeRelease(m_output1);
    safeRelease(m_output);
    safeRelease(m_adapter);
    if (m_pipeline) m_pipeline->shutdown();
    m_pipeline.reset();
    m_devicePtr.reset();
    safeRelease(m_multithread);
    safeRelease(m_context);
    safeRelease(m_device);
    m_initialized = false;
}

void DxgiWorker::applyPending() {
    QRect newRect;
    int newW = 0, newH = 0, newFps = 0;
    bool cursorEnabled = true;
    bool rectDirty = false, sizeDirty = false, cursorDirty = false;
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
        newFps = m_pendingFps;
        if (m_cursorDirty) {
            cursorEnabled = m_pendingCursor;
            cursorDirty = true;
            m_cursorDirty = false;
        }
        m_cfg.fps = newFps;
    }
    if (m_pipeline) {
        if (rectDirty) m_pipeline->setSourceRect(newRect);
        if (sizeDirty) m_pipeline->setOutputSize(newW, newH);
        if (cursorDirty) m_pipeline->setCursorEnabled(cursorEnabled);
    }
}

void DxgiWorker::run() {
    // 线程内 COM 初始化（多线程套间）
    const HRESULT comHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    if (!resolveOutput() || !createDevice() || !createDuplication()) {
        m_state = SourceState::Lost;
        emit stateChanged(m_state, QStringLiteral("显示器不可用或采集初始化失败"));
        emit captureError(proto::ErrCaptureFailed, QStringLiteral("Desktop Duplication 初始化失败"));
        if (SUCCEEDED(comHr)) CoUninitialize();
        return;
    }
    m_initialized = true;
    m_state = SourceState::Active;
    emit stateChanged(m_state, QString());

    using clock = std::chrono::steady_clock;
    const auto startPoint = clock::now();
    auto nowUs = [&]() {
        return std::chrono::duration_cast<std::chrono::microseconds>(clock::now() - startPoint).count();
    };

    quint64 frameId = 0;
    qint64 lastEmitUs = 0;
    qint64 lastReconnectAttempt = 0;
    bool wasActive = true;

    while (true) {
        {
            QMutexLocker lock(&m_mutex);
            if (!m_running) break;
        }
        applyPending();

        if (!m_duplication) {
            const qint64 now = nowUs();
            if (now - lastReconnectAttempt < 500000) {
                QThread::msleep(50);
                continue;
            }
            lastReconnectAttempt = now;
            if (!m_output1) {
                teardown();
                if (!resolveOutput() || !createDevice()) {
                    m_state = SourceState::Lost;
                    emit stateChanged(m_state, QStringLiteral("重新枚举显示器失败"));
                    continue;
                }
            }
            if (createDuplication()) {
                m_state = SourceState::Active;
                wasActive = true;
                emit stateChanged(m_state, QString());
            } else {
                m_state = SourceState::Suspended;
                emit stateChanged(m_state, QStringLiteral("采集暂时不可用（锁屏或显卡模式切换）"));
            }
            continue;
        }

        DXGI_OUTDUPL_FRAME_INFO frameInfo{};
        IDXGIResource* resource = nullptr;
        const HRESULT hr = m_duplication->AcquireNextFrame(8, &frameInfo, &resource);

        if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
            continue;  // 静止画面：不产生新帧
        }
        if (hr == DXGI_ERROR_ACCESS_LOST || hr == DXGI_ERROR_INVALID_CALL) {
            safeRelease(m_duplication);
            m_state = SourceState::Suspended;
            if (wasActive) emit stateChanged(m_state, QStringLiteral("ACCESS_LOST，正在重建采集"));
            wasActive = false;
            continue;
        }
        if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) {
            qCWarning(lcDxgi) << "设备丢失，重建采集链";
            teardown();
            m_state = SourceState::Lost;
            emit stateChanged(m_state, QStringLiteral("D3D11 设备丢失"));
            continue;
        }
        if (FAILED(hr) || !resource) {
            if (resource) resource->Release();
            QThread::msleep(10);
            continue;
        }

        ID3D11Texture2D* desktop = nullptr;
        resource->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&desktop));
        resource->Release();
        if (!desktop) continue;

        bool cursorChanged = false;
        if (frameInfo.PointerShapeBufferSize > 0) {
            QByteArray shapeData(int(frameInfo.PointerShapeBufferSize), Qt::Uninitialized);
            UINT required = 0;
            DXGI_OUTDUPL_POINTER_SHAPE_INFO shape{};
            const HRESULT sh = m_duplication->GetFramePointerShape(
                UINT(shapeData.size()), shapeData.data(), &required, &shape);
            if (SUCCEEDED(sh)) {
                shapeData.resize(int(required));
                m_cursorShape = shape;
                m_cursorShapeData = shapeData;
                cursorChanged = true;
                if (m_pipeline) {
                    const POINT pt = frameInfo.PointerPosition.Position;
                    m_pipeline->updateCursor(shape, shapeData, QPoint(pt.x, pt.y),
                                             frameInfo.PointerPosition.Visible != FALSE);
                }
            }
        } else {
            const QPoint pos(frameInfo.PointerPosition.Position.x,
                             frameInfo.PointerPosition.Position.y);
            const bool visible = frameInfo.PointerPosition.Visible != FALSE;
            if (pos != m_cursorPos || visible != m_cursorVisible) {
                cursorChanged = true;
                m_cursorPos = pos;
                m_cursorVisible = visible;
                if (m_pipeline) m_pipeline->moveCursor(pos, visible);
            }
        }

        const qint64 now = nowUs();
        const int fps = std::max(1, m_cfg.fps);
        const qint64 minFrameGapUs = 1000000 / fps;
        const bool desktopUpdated = frameInfo.AccumulatedFrames > 0;

        if (!desktopUpdated && !cursorChanged) {
            m_duplication->ReleaseFrame();
            desktop->Release();
            continue;
        }
        if (desktopUpdated && (now - lastEmitUs) < minFrameGapUs) {
            m_duplication->ReleaseFrame();
            desktop->Release();
            continue;
        }

        D3D11_TEXTURE2D_DESC desc{};
        desktop->GetDesc(&desc);

        const qint64 processStart = nowUs();
        TexturePtr nv12;
        if (m_pipeline) {
            nv12 = m_pipeline->process(desktop, int(desc.Width), int(desc.Height), ++frameId, now);
        }
        desktop->Release();
        m_duplication->ReleaseFrame();
        if (!nv12) {
            emit captureError(proto::ErrCaptureFailed,
                              m_pipeline ? m_pipeline->lastError() : QStringLiteral("帧处理失败"));
            continue;
        }
        lastEmitUs = now;

        CapturedFrame frame;
        frame.texture = nv12;
        frame.device = m_devicePtr;
        frame.width = m_pipeline->outputWidth();
        frame.height = m_pipeline->outputHeight();
        frame.ptsUs = now;
        frame.frameId = frameId;
        frame.displayId = m_monitor.id;
        frame.monitorPath = m_monitor.deviceName;
        frame.sourceKey = m_cfg.sourceKey.isEmpty() ? m_monitor.deviceName : m_cfg.sourceKey;
        frame.cursorOnly = !desktopUpdated;
        if (m_frameCb) {
            m_frameCb(frame);
        } else {
            emit frameReady(frame);
        }
        emit statsUpdated(0, quint32(nowUs() - processStart));
    }

    teardown();
    safeRelease(m_factory);
    m_state = SourceState::Lost;
    emit stateChanged(m_state, QStringLiteral("采集已停止"));
    if (SUCCEEDED(comHr)) CoUninitialize();
}

// ============================================================================
DxgiDisplaySource::DxgiDisplaySource(const Config& config, QObject* parent)
    : QObject(parent), m_config(config) {}

DxgiDisplaySource::~DxgiDisplaySource() { stop(); }

void DxgiDisplaySource::start() {
    if (m_worker) return;
    auto cb = [this](const CapturedFrame& frame) {
        if (m_frameCallback) m_frameCallback(frame);
    };
    m_worker.reset(new DxgiWorker(m_config, cb));
    m_worker->setSourceRect(m_config.sourceRect);
    m_worker->setOutputSize(m_config.outWidth, m_config.outHeight);
    connect(m_worker.data(), &DxgiWorker::stateChanged, this,
            [this](SourceState s, const QString& reason) {
                emit stateChanged(s, reason);
            });
    connect(m_worker.data(), &DxgiWorker::captureError, this,
            [this](quint16 code, const QString& text) { emit captureError(code, text); });
    connect(m_worker.data(), &DxgiWorker::statsUpdated, this,
            [this](quint32 a, quint32 b) { emit statsUpdated(a, b); });
    m_worker->start();
}

void DxgiDisplaySource::stop() {
    if (!m_worker) return;
    m_worker->requestStop();
    m_worker->wait(3000);
    m_worker.reset();
}

bool DxgiDisplaySource::isRunning() const { return m_worker && m_worker->isRunning(); }

void DxgiDisplaySource::setSourceRect(const QRect& rect) {
    m_config.sourceRect = rect;
    if (m_worker) m_worker->setSourceRect(rect);
}

void DxgiDisplaySource::setOutputSize(int width, int height) {
    m_config.outWidth = width;
    m_config.outHeight = height;
    if (m_worker) m_worker->setOutputSize(width, height);
}

void DxgiDisplaySource::setFps(int fps) {
    m_config.fps = fps;
    if (m_worker) m_worker->setFps(fps);
}

void DxgiDisplaySource::setCursorEnabled(bool enabled) {
    m_config.drawCursor = enabled;
    if (m_worker) m_worker->setCursorEnabled(enabled);
}

DevicePtr DxgiDisplaySource::device() const { return m_worker ? m_worker->device() : DevicePtr(); }

MonitorInfo DxgiDisplaySource::monitor() const { return m_worker ? m_worker->monitor() : MonitorInfo(); }

SourceState DxgiDisplaySource::state() const {
    return m_worker ? m_worker->state() : SourceState::Starting;
}

DxgiDisplaySource::Config DxgiDisplaySource::config() const { return m_config; }

void DxgiDisplaySource::setFrameCallback(std::function<void(const CapturedFrame&)> cb) {
    m_frameCallback = std::move(cb);
}

}  // namespace lsc

#include "DxgiDisplaySource.moc"
