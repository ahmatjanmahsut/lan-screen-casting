#include "CaptureEngine.h"

#include <d3d11.h>
#include <dxgi1_2.h>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <QDateTime>
#include <QDebug>
#include <QLoggingCategory>
#include <QMetaObject>
#include <QThread>
#include <QTimer>

#include <atomic>
#include <memory>

Q_LOGGING_CATEGORY(lcCapture, "lsc.capture")

namespace lsc {
namespace {

template <typename T>
void safeRelease(T*& p) {
    if (p) {
        p->Release();
        p = nullptr;
    }
}

GdiDisplaySource::Config toGdiConfig(const DxgiDisplaySource::Config& cfg) {
    GdiDisplaySource::Config gdi;
    gdi.displayId = cfg.displayId;
    gdi.monitorPath = cfg.monitorPath;
    gdi.sourceKey = cfg.sourceKey;
    gdi.sourceRect = cfg.sourceRect;
    gdi.outWidth = cfg.outWidth;
    gdi.outHeight = cfg.outHeight;
    gdi.fps = cfg.fps;
    gdi.drawCursor = cfg.drawCursor;
    return gdi;
}

// 轻量探测：只做「枚举输出 → 建 D3D11 设备 → DuplicateOutput」，不取帧、不建流水线。
quint32 probeDuplication(const DxgiDisplaySource::Config& cfg) {
    IDXGIFactory1* factory = nullptr;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1),
                                  reinterpret_cast<void**>(&factory))) ||
        !factory) {
        return quint32(E_FAIL);
    }

    IDXGIAdapter1* adapter = nullptr;
    IDXGIOutput1* output1 = nullptr;
    quint32 globalIndex = 0;
    bool found = false;
    for (UINT a = 0; !found; ++a) {
        IDXGIAdapter1* candidate = nullptr;
        if (factory->EnumAdapters1(a, &candidate) == DXGI_ERROR_NOT_FOUND || !candidate) break;
        for (UINT o = 0; !found; ++o) {
            IDXGIOutput* output = nullptr;
            if (candidate->EnumOutputs(o, &output) == DXGI_ERROR_NOT_FOUND || !output) break;
            DXGI_OUTPUT_DESC desc{};
            if (SUCCEEDED(output->GetDesc(&desc))) {
                const QString name = QString::fromWCharArray(desc.DeviceName);
                const bool byName = !cfg.monitorPath.isEmpty() &&
                                    name.compare(cfg.monitorPath, Qt::CaseInsensitive) == 0;
                const bool byIndex = cfg.monitorPath.isEmpty() && globalIndex == cfg.displayId;
                if ((byName || byIndex) &&
                    SUCCEEDED(output->QueryInterface(__uuidof(IDXGIOutput1),
                                                     reinterpret_cast<void**>(&output1)))) {
                    adapter = candidate;
                    adapter->AddRef();
                    found = true;
                }
            }
            output->Release();
            ++globalIndex;
        }
        candidate->Release();
    }
    factory->Release();

    quint32 result = quint32(DXGI_ERROR_NOT_FOUND);
    if (output1 && adapter) {
        ID3D11Device* device = nullptr;
        ID3D11DeviceContext* context = nullptr;
        D3D_FEATURE_LEVEL got{};
        const HRESULT devHr =
            D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                              D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
                              &device, &got, &context);
        if (SUCCEEDED(devHr) && device) {
            IDXGIOutputDuplication* duplication = nullptr;
            const HRESULT dupHr = output1->DuplicateOutput(device, &duplication);
            if (duplication) duplication->Release();
            result = quint32(dupHr);
        } else {
            result = quint32(devHr);
        }
        safeRelease(context);
        safeRelease(device);
    }
    safeRelease(output1);
    safeRelease(adapter);
    return result;
}

}  // namespace

// ============================================================================
// DXGI 恢复探测线程：每 10 秒一次，不阻塞 UI/采集线程
class DxgiProbeThread : public QThread {
public:
    DxgiProbeThread(const DxgiDisplaySource::Config& cfg, QString key, QObject* parent)
        : QThread(parent), m_cfg(cfg), m_key(std::move(key)) {}
    quint32 result() const { return m_result; }
    QString sourceKey() const { return m_key; }

protected:
    void run() override { m_result = probeDuplication(m_cfg); }

private:
    DxgiDisplaySource::Config m_cfg;
    QString m_key;
    quint32 m_result = quint32(E_FAIL);
};

// ============================================================================
struct CaptureEngine::SourceEntry {
    DxgiDisplaySource::Config cfg;
    std::atomic<Backend> backend{Backend::None};
    std::unique_ptr<DxgiDisplaySource> dxgi;
    std::unique_ptr<GdiDisplaySource> gdi;
    // 帧闸门：切换后端时先关门，避免旧后端线程的残余帧混入新链路
    std::shared_ptr<std::atomic_bool> dxgiGate = std::make_shared<std::atomic_bool>(false);
    std::shared_ptr<std::atomic_bool> gdiGate = std::make_shared<std::atomic_bool>(false);
    QTimer* probeTimer = nullptr;
    qint64 lastProbeLogMs = 0;
    quint32 fallbackCode = 0;
    QString fallbackReason;
};

// ============================================================================
CaptureEngine::CaptureEngine(QObject* parent) : QObject(parent) {}

CaptureEngine::~CaptureEngine() { stopAll(); }

QVector<MonitorInfo> CaptureEngine::enumerateMonitors(QString* error) {
    QVector<MonitorInfo> result;
    IDXGIFactory1* factory = nullptr;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory)))) {
        if (error) *error = QStringLiteral("创建 DXGI 工厂失败");
        return result;
    }
    quint32 globalIndex = 0;
    for (UINT a = 0;; ++a) {
        IDXGIAdapter1* adapter = nullptr;
        if (factory->EnumAdapters1(a, &adapter) == DXGI_ERROR_NOT_FOUND) break;
        if (!adapter) break;
        DXGI_ADAPTER_DESC1 adesc{};
        adapter->GetDesc1(&adesc);
        for (UINT o = 0;; ++o) {
            IDXGIOutput* output = nullptr;
            if (adapter->EnumOutputs(o, &output) == DXGI_ERROR_NOT_FOUND) break;
            if (!output) break;
            DXGI_OUTPUT_DESC odesc{};
            if (SUCCEEDED(output->GetDesc(&odesc))) {
                MonitorInfo info;
                info.id = globalIndex;
                info.deviceName = QString::fromWCharArray(odesc.DeviceName);
                info.friendlyName = QString::fromWCharArray(adesc.Description);
                info.geometry = QRect(odesc.DesktopCoordinates.left, odesc.DesktopCoordinates.top,
                                      int(odesc.DesktopCoordinates.right - odesc.DesktopCoordinates.left),
                                      int(odesc.DesktopCoordinates.bottom - odesc.DesktopCoordinates.top));
                info.primary = info.geometry.contains(QPoint(0, 0));
                info.adapterLuidLow = quint32(adesc.AdapterLuid.LowPart);
                info.adapterLuidHigh = quint32(adesc.AdapterLuid.HighPart);
                info.adapterName = QString::fromWCharArray(adesc.Description);
                switch (odesc.Rotation) {
                    case DXGI_MODE_ROTATION_ROTATE90: info.rotation = 90; break;
                    case DXGI_MODE_ROTATION_ROTATE180: info.rotation = 180; break;
                    case DXGI_MODE_ROTATION_ROTATE270: info.rotation = 270; break;
                    default: info.rotation = 0; break;
                }
                result.append(info);
            }
            output->Release();
            ++globalIndex;
        }
        adapter->Release();
    }
    factory->Release();
    if (result.isEmpty() && error) *error = QStringLiteral("未发现任何显示器输出");
    return result;
}

QString CaptureEngine::sourceKeyFor(const DxgiDisplaySource::Config& cfg) {
    if (!cfg.sourceKey.isEmpty()) return cfg.sourceKey;
    return cfg.monitorPath.isEmpty() ? QString::number(cfg.displayId) : cfg.monitorPath;
}

bool CaptureEngine::isRemoteSession() { return GetSystemMetrics(SM_REMOTESESSION) != 0; }

QString CaptureEngine::currentBackend() const {
    bool any = false;
    bool gdi = false;
    for (const SourceEntry* entry : m_entries) {
        if (!entry) continue;
        const Backend backend = entry->backend.load();
        if (backend == Backend::None) continue;
        any = true;
        if (backend == Backend::Gdi) gdi = true;
    }
    if (!any) return QStringLiteral("NONE");
    return gdi ? QStringLiteral("GDI") : QStringLiteral("DXGI");
}

QString CaptureEngine::backendSummary() const {
    const QString backend = currentBackend();
    if (backend == QLatin1String("NONE")) return QStringLiteral("采集：—");
    if (backend == QLatin1String("GDI")) {
        return isRemoteSession() ? QStringLiteral("采集：GDI（RDP 会话）")
                                 : QStringLiteral("采集：GDI（DXGI 回退）");
    }
    return QStringLiteral("采集：DXGI");
}

CaptureEngine::Backend CaptureEngine::backendFor(const QString& sourceKey) const {
    auto it = m_entries.constFind(sourceKey);
    return it == m_entries.constEnd() ? Backend::None : (*it)->backend.load();
}

void CaptureEngine::emitBackendChanged() {
    const QString backend = currentBackend();
    const QString summary = backendSummary();
    if (backend == m_lastBackend && summary == m_lastSummary) return;
    m_lastBackend = backend;
    m_lastSummary = summary;
    qCInfo(lcCapture) << summary;
    emit backendChanged(backend, summary);
}

void CaptureEngine::startDxgi(SourceEntry* entry) {
    if (!entry) return;
    const QString key = entry->cfg.sourceKey;
    entry->dxgiGate->store(true);
    auto source = std::make_unique<DxgiDisplaySource>(entry->cfg);
    auto gate = entry->dxgiGate;
    source->setFrameCallback([this, gate](const CapturedFrame& frame) {
        if (!gate->load()) return;
        if (m_sink) m_sink(frame);
    });
    connect(source.get(), &DxgiDisplaySource::stateChanged, this,
            [this, key](SourceState state, const QString& reason) {
                auto it = m_entries.constFind(key);
                if (it == m_entries.constEnd()) return;
                if ((*it)->backend.load() != Backend::Dxgi) return;
                emit monitorStateChanged(key, state, reason);
            });
    connect(source.get(), &DxgiDisplaySource::captureError, this,
            [this, key](quint16 code, const QString& text) {
                auto it = m_entries.constFind(key);
                if (it == m_entries.constEnd()) return;
                if ((*it)->backend.load() != Backend::Dxgi) return;
                emit captureError(key, code, text);
            });
    connect(source.get(), &DxgiDisplaySource::fallbackRequired, this,
            [this, key](quint32 code, const QString& reason) {
                // 延后到事件循环：避免在发送者的信号栈内销毁 DxgiDisplaySource
                QMetaObject::invokeMethod(
                    this,
                    [this, key, code, reason]() {
                        auto it = m_entries.constFind(key);
                        if (it == m_entries.constEnd()) return;
                        if ((*it)->backend.load() != Backend::Dxgi) return;
                        switchToGdi(*it, code, reason);
                    },
                    Qt::QueuedConnection);
            });
    entry->dxgi = std::move(source);
    entry->backend.store(Backend::Dxgi);
    entry->dxgi->start();
}

void CaptureEngine::switchToGdi(SourceEntry* entry, quint32 reasonCode, const QString& reason) {
    if (!entry) return;
    if (entry->backend.load() == Backend::Gdi) return;
    const QString key = entry->cfg.sourceKey;

    qCInfo(lcCapture) << QStringLiteral("采集后端回退 DXGI→GDI：原因码 0x%1（%2）")
                             .arg(reasonCode, 8, 16, QLatin1Char('0'))
                             .arg(reason.isEmpty()
                                      ? QStringLiteral("DXGI 不可用")
                                      : reason);
    entry->fallbackCode = reasonCode;
    entry->fallbackReason = reason;

    // 先关门再停旧后端，保证切换期间不会混入旧帧
    entry->dxgiGate->store(false);
    if (entry->dxgi) {
        entry->dxgi->stop();
        entry->dxgi.reset();
    }

    entry->gdiGate->store(true);
    auto gdi = std::make_unique<GdiDisplaySource>(toGdiConfig(entry->cfg));
    auto gate = entry->gdiGate;
    gdi->setFrameCallback([this, gate](const CapturedFrame& frame) {
        if (!gate->load()) return;
        if (m_sink) m_sink(frame);
    });
    connect(gdi.get(), &GdiDisplaySource::stateChanged, this,
            [this, key](SourceState state, const QString& reason) {
                auto it = m_entries.constFind(key);
                if (it == m_entries.constEnd()) return;
                if ((*it)->backend.load() != Backend::Gdi) return;
                emit monitorStateChanged(key, state, reason);
            });
    connect(gdi.get(), &GdiDisplaySource::captureError, this,
            [this, key](quint16 code, const QString& text) {
                auto it = m_entries.constFind(key);
                if (it == m_entries.constEnd()) return;
                if ((*it)->backend.load() != Backend::Gdi) return;
                emit captureError(key, code, text);
            });
    entry->gdi = std::move(gdi);
    entry->backend.store(Backend::Gdi);
    entry->gdi->start();

    emitBackendChanged();
    scheduleDxgiProbe(key);
}

void CaptureEngine::switchToDxgi(SourceEntry* entry) {
    if (!entry) return;
    const QString key = entry->cfg.sourceKey;
    entry->gdiGate->store(false);
    entry->backend.store(Backend::None);  // 先摘掉状态，丢弃停止瞬间的 Lost 回调
    if (entry->probeTimer) entry->probeTimer->stop();
    if (entry->gdi) {
        entry->gdi->stop();
        entry->gdi.reset();
    }
    qCInfo(lcCapture) << "DXGI 采集恢复，切回 DXGI：" << key;
    startDxgi(entry);
    emitBackendChanged();
}

void CaptureEngine::scheduleDxgiProbe(const QString& sourceKey) {
    auto it = m_entries.constFind(sourceKey);
    if (it == m_entries.constEnd()) return;
    SourceEntry* entry = *it;
    if (!entry->probeTimer) {
        entry->probeTimer = new QTimer(this);
        entry->probeTimer->setSingleShot(true);
        connect(entry->probeTimer, &QTimer::timeout, this,
                [this, sourceKey]() { probeDxgiAsync(sourceKey); });
    }
    entry->probeTimer->start(10000);
}

void CaptureEngine::probeDxgiAsync(const QString& sourceKey) {
    auto it = m_entries.constFind(sourceKey);
    if (it == m_entries.constEnd()) return;
    SourceEntry* entry = *it;
    if (entry->backend.load() != Backend::Gdi) return;
    if (m_probes.contains(sourceKey)) return;  // 上一次探测未结束

    auto* probe = new DxgiProbeThread(entry->cfg, sourceKey, this);
    m_probes.insert(sourceKey, probe);
    connect(probe, &QThread::finished, this, [this, probe]() {
        const QString key = probe->sourceKey();
        const quint32 hr = probe->result();
        m_probes.remove(key);
        probe->deleteLater();
        onProbeResult(key, hr);
    });
    probe->start();
}

void CaptureEngine::onProbeResult(const QString& sourceKey, quint32 hresult) {
    auto it = m_entries.constFind(sourceKey);
    if (it == m_entries.constEnd()) return;
    SourceEntry* entry = *it;
    if (entry->backend.load() != Backend::Gdi) return;

    if (SUCCEEDED(HRESULT(hresult))) {
        switchToDxgi(entry);
        return;
    }
    // 失败不刷屏：每 10 秒最多一行
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (now - entry->lastProbeLogMs >= 10000) {
        entry->lastProbeLogMs = now;
        qCInfo(lcCapture) << QStringLiteral("DXGI 探测仍不可用（0x%1），继续使用 GDI，10 秒后重试")
                                 .arg(hresult, 8, 16, QLatin1Char('0'));
    }
    if (entry->probeTimer) entry->probeTimer->start(10000);
}

void CaptureEngine::teardownEntry(SourceEntry* entry) {
    if (!entry) return;
    entry->dxgiGate->store(false);
    entry->gdiGate->store(false);
    entry->backend.store(Backend::None);  // 先摘掉状态，丢弃停止瞬间的 Lost 回调
    if (entry->probeTimer) {
        entry->probeTimer->stop();
        entry->probeTimer->deleteLater();
        entry->probeTimer = nullptr;
    }
    if (auto* probe = m_probes.take(entry->cfg.sourceKey)) {
        probe->wait(3000);
        probe->deleteLater();
    }
    if (entry->dxgi) {
        entry->dxgi->stop();
        entry->dxgi.reset();
    }
    if (entry->gdi) {
        entry->gdi->stop();
        entry->gdi.reset();
    }
    entry->backend.store(Backend::None);
}

bool CaptureEngine::startMonitor(const DxgiDisplaySource::Config& cfg) {
    const QString key = sourceKeyFor(cfg);
    if (m_entries.contains(key)) return true;

    // 采集前先刷新一次拓扑，保证 displayId / monitorPath 有效
    m_monitors = enumerateMonitors();

    auto* entry = new SourceEntry();
    entry->cfg = cfg;
    entry->cfg.sourceKey = key;
    m_entries.insert(key, entry);
    startDxgi(entry);
    qCInfo(lcCapture) << "启动采集" << key << cfg.outWidth << "x" << cfg.outHeight << "@" << cfg.fps
                      << "（首选 DXGI，失败自动回退 GDI）";
    emitBackendChanged();
    return true;
}

bool CaptureEngine::updateSourceGeometry(const QString& sourceKey, int outWidth, int outHeight, int fps) {
    auto it = m_entries.find(sourceKey);
    if (it == m_entries.end() || !it.value()) return false;
    SourceEntry* entry = it.value();
    const int w = std::max(16, outWidth & ~1);
    const int h = std::max(16, outHeight & ~1);
    const int f = std::max(1, std::min(120, fps));
    entry->cfg.outWidth = w;
    entry->cfg.outHeight = h;
    entry->cfg.fps = f;
    if (entry->dxgi) {
        entry->dxgi->setOutputSize(w, h);
        entry->dxgi->setFps(f);
    }
    if (entry->gdi) {
        entry->gdi->setOutputSize(w, h);
        entry->gdi->setFps(f);
    }
    qCInfo(lcCapture) << "动态调整采集输出尺寸" << sourceKey << "→" << w << "x" << h << "@" << f;
    return true;
}

void CaptureEngine::stopMonitor(const QString& sourceKey) {
    auto it = m_entries.find(sourceKey);
    if (it == m_entries.end()) return;
    SourceEntry* entry = *it;
    m_entries.erase(it);
    teardownEntry(entry);
    delete entry;
    emitBackendChanged();
}

void CaptureEngine::stopMonitorPath(const QString& monitorPath) {
    const auto keys = m_entries.keys();
    for (const QString& key : keys) {
        const QString pathPart = key.section(QLatin1Char('|'), 0, 0);
        if (pathPart == monitorPath || key == monitorPath) stopMonitor(key);
    }
}

void CaptureEngine::stopAll() {
    const auto keys = m_entries.keys();
    for (const QString& key : keys) stopMonitor(key);
}

bool CaptureEngine::isRunning(const QString& sourceKey) const {
    auto it = m_entries.constFind(sourceKey);
    return it != m_entries.constEnd() && (*it)->backend.load() != Backend::None;
}

void CaptureEngine::setFrameSink(std::function<void(const CapturedFrame&)> sink) {
    m_sink = std::move(sink);
}

void CaptureEngine::refreshTopology() {
    QString err;
    const QVector<MonitorInfo> now = enumerateMonitors(&err);
    bool changed = now.size() != m_monitors.size();
    if (!changed) {
        for (int i = 0; i < now.size(); ++i) {
            if (now.at(i).deviceName != m_monitors.at(i).deviceName ||
                now.at(i).geometry != m_monitors.at(i).geometry ||
                now.at(i).rotation != m_monitors.at(i).rotation) {
                changed = true;
                break;
            }
        }
    }
    m_monitors = now;
    if (changed) emit topologyChanged(now);

    // 正在采集但已消失的显示器 → 标记 Lost，交由 SourceSupervisor 决定回退
    const auto keys = m_entries.keys();
    for (const QString& key : keys) {
        const QString pathPart = key.section(QLatin1Char('|'), 0, 0);
        bool found = false;
        for (const MonitorInfo& m : m_monitors) {
            if (m.deviceName == pathPart || QString::number(m.id) == pathPart) {
                found = true;
                break;
            }
        }
        if (!found) {
            emit monitorStateChanged(pathPart, SourceState::Lost, QStringLiteral("显示器已断开"));
            stopMonitor(key);
        }
    }
}

DxgiDisplaySource* CaptureEngine::source(const QString& monitorPath) const {
    auto it = m_entries.constFind(monitorPath);
    return it == m_entries.constEnd() ? nullptr : (*it)->dxgi.get();
}

}  // namespace lsc
