#include "CaptureEngine.h"

#include <d3d11.h>
#include <dxgi1_2.h>

#include <QDebug>
#include <QLoggingCategory>

Q_LOGGING_CATEGORY(lcCapture, "lsc.capture")

namespace lsc {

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

bool CaptureEngine::startMonitor(const DxgiDisplaySource::Config& cfg) {
    const QString key = sourceKeyFor(cfg);
    if (m_sources.contains(key)) return true;

    // 采集前先刷新一次拓扑，保证 displayId / monitorPath 有效
    m_monitors = enumerateMonitors();

    auto source = std::make_shared<DxgiDisplaySource>(cfg);
    source->setFrameCallback([this](const CapturedFrame& frame) {
        if (m_sink) m_sink(frame);
    });
    connect(source.get(), &DxgiDisplaySource::stateChanged, this,
            [this, key](SourceState s, const QString& reason) {
                emit monitorStateChanged(key, s, reason);
            });
    connect(source.get(), &DxgiDisplaySource::captureError, this,
            [this, key](quint16 code, const QString& text) {
                emit captureError(key, code, text);
            });
    m_sources.insert(key, source);
    source->start();
    qCInfo(lcCapture) << "启动采集" << key << cfg.outWidth << "x" << cfg.outHeight << "@"
                      << cfg.fps;
    return true;
}

void CaptureEngine::stopMonitor(const QString& sourceKey) {
    auto it = m_sources.find(sourceKey);
    if (it == m_sources.end()) return;
    it.value()->stop();
    m_sources.erase(it);
}

void CaptureEngine::stopMonitorPath(const QString& monitorPath) {
    const auto keys = m_sources.keys();
    for (const QString& key : keys) {
        const QString pathPart = key.section(QLatin1Char('|'), 0, 0);
        if (pathPart == monitorPath || key == monitorPath) stopMonitor(key);
    }
}

void CaptureEngine::stopAll() {
    for (auto& source : m_sources) {
        if (source) source->stop();
    }
    m_sources.clear();
}

bool CaptureEngine::isRunning(const QString& sourceKey) const {
    auto it = m_sources.constFind(sourceKey);
    return it != m_sources.constEnd() && it.value() && it.value()->isRunning();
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
    const auto keys = m_sources.keys();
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
    auto it = m_sources.constFind(monitorPath);
    return it == m_sources.constEnd() ? nullptr : it.value().get();
}

}  // namespace lsc
