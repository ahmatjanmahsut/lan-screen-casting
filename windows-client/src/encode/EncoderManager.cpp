#include "EncoderManager.h"
#include "MfEncoder.h"

#if LSC_WITH_FFMPEG
#include "FfmpegEncoder.h"
extern "C" {
#include <libavcodec/avcodec.h>
}
#endif

#include <d3d11.h>
#include <dxgi.h>

#include <QDebug>
#include <QElapsedTimer>
#include <QLoggingCategory>
#include <QMutexLocker>

#include <algorithm>
#include <vector>

Q_LOGGING_CATEGORY(lcEncoder, "lsc.encode")

namespace lsc {

EncoderManager::EncoderManager(QObject* parent) : QObject(parent) {}

quint32 EncoderManager::vendorIdFromDevice(ID3D11Device* device) {
    if (!device) return 0;
    IDXGIDevice* dxgiDevice = nullptr;
    if (FAILED(device->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void**>(&dxgiDevice))) ||
        !dxgiDevice) {
        return 0;
    }
    IDXGIAdapter* adapter = nullptr;
    quint32 vendor = 0;
    if (SUCCEEDED(dxgiDevice->GetAdapter(&adapter)) && adapter) {
        DXGI_ADAPTER_DESC desc{};
        if (SUCCEEDED(adapter->GetDesc(&desc))) vendor = desc.VendorId;
        adapter->Release();
    }
    dxgiDevice->Release();
    return vendor;
}

QString EncoderManager::vendorName(quint32 vendorId) {
    switch (vendorId) {
        case 0x10DE: return QStringLiteral("NVIDIA");
        case 0x1002:
        case 0x1022: return QStringLiteral("AMD");
        case 0x8086: return QStringLiteral("Intel");
        default: return QStringLiteral("Unknown");
    }
}

QString EncoderManager::cacheKey(ID3D11Device* device, Codec codec) const {
    return QStringLiteral("%1|%2").arg(vendorIdFromDevice(device), 0, 16).arg(int(codec));
}

EncoderCapacity EncoderManager::capacityFor(const QString& cacheKey) const {
    QMutexLocker lock(&m_mutex);
    auto it = m_cache.constFind(cacheKey);
    return it == m_cache.constEnd() ? EncoderCapacity{} : it.value().capacity;
}

EncoderManager::BackendReport EncoderManager::probe(ID3D11Device* device, Codec codec) {
    BackendReport report;
    report.codec = codec == Codec::Auto ? Codec::H264 : codec;
    report.vendorId = vendorIdFromDevice(device);
    report.vendor = vendorName(report.vendorId);

    if (!device) {
        report.error = QStringLiteral("没有可用的 D3D11 设备");
        return report;
    }

    const QString key = QStringLiteral("%1|%2").arg(report.vendorId, 0, 16).arg(int(report.codec));
    {
        QMutexLocker lock(&m_mutex);
        auto it = m_cache.constFind(key);
        if (it != m_cache.constEnd() && it.value().valid) return it.value();
    }

    // 只探测本机 GPU 厂商对应的后端（架构 §12）
    const QString vendorHint = report.vendor == QLatin1String("Unknown") ? QString() : report.vendor;
    const QVector<MfEncoderCandidate> hwCandidates =
        vendorHint.isEmpty() ? MfEncoder::enumerate(report.codec, true)
                             : MfEncoder::enumerateForVendor(report.codec, vendorHint, true);
    for (const auto& c : hwCandidates) {
        EncoderInfo info;
        info.backend = QStringLiteral("MF/") + c.backend;
        info.name = c.name;
        info.hardware = true;
        info.codec = report.codec;
        report.hardware.append(info);
    }
    const QVector<MfEncoderCandidate> swCandidates = MfEncoder::enumerate(report.codec, false);
    for (const auto& c : swCandidates) {
        EncoderInfo info;
        info.backend = QStringLiteral("MF/") + c.backend;
        info.name = c.name;
        info.hardware = false;
        info.codec = report.codec;
        report.software.append(info);
    }

#if LSC_WITH_FFMPEG
    {
        const QStringList names = FfmpegEncoder::candidateNames(report.codec, vendorHint);
        for (const QString& n : names) {
            if (avcodec_find_encoder_by_name(n.toLatin1().constData())) {
                report.ffmpegCandidates.append(n);
                EncoderInfo info;
                info.backend = QStringLiteral("FFmpeg/") + n;
                info.name = n;
                info.hardware = !(n.startsWith(QStringLiteral("libopenh264")) ||
                                  n.startsWith(QStringLiteral("h264_mf")));
                info.codec = report.codec;
                (info.hardware ? report.hardware : report.software).append(info);
            }
        }
    }
#endif

    int opened = 0;
    if (!report.hardware.isEmpty() || !report.software.isEmpty()) {
        report.capacity = runCapacityProbe(device, report.codec, report.vendor, &opened);
    }
    if (report.capacity.maxSessions == 0) {
        report.error = QStringLiteral("未探测到可用的编码会话");
    }
    report.valid = true;

    qCInfo(lcEncoder) << "编码后端探测:" << report.vendor
                      << "硬件:" << report.hardware.size() << "软件:" << report.software.size()
                      << "可用会话:" << report.capacity.maxSessions;

    {
        QMutexLocker lock(&m_mutex);
        m_cache.insert(key, report);
    }
    return report;
}

EncoderCapacity EncoderManager::runCapacityProbe(ID3D11Device* device, Codec codec,
                                                 const QString& vendor, int* openedSessions) {
    EncoderCapacity capacity;
    capacity.backend = QStringLiteral("MF/") + vendor;
    capacity.hardware = vendor != QLatin1String("Unknown");
    capacity.maxWidth = 1920;
    capacity.maxHeight = 1080;
    capacity.maxFps = 60;
    capacity.hevc = codec == Codec::H265;

    EncoderConfig cfg;
    cfg.codec = codec;
    cfg.width = 640;
    cfg.height = 360;
    cfg.fps = 30;
    cfg.bitrateKbps = 2000;
    cfg.gopMs = 1000;

    // 小尺寸 NV12 测试纹理（容量探测只关心会话能否建立）
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = 640;
    desc.Height = 360;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_NV12;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    ID3D11Texture2D* texture = nullptr;
    if (FAILED(device->CreateTexture2D(&desc, nullptr, &texture))) {
        capacity.maxSessions = 1;  // 无法建纹理时不阻塞主流程，允许 1 路
        capacity.backend = QStringLiteral("未知");
        return capacity;
    }

    CapturedFrame frame;
    frame.texture = makeTexturePtr(texture);
    frame.device = makeDevicePtr(device);
    device->AddRef();
    frame.width = 640;
    frame.height = 360;
    frame.frameId = 1;

    QElapsedTimer timer;
    timer.start();
    std::vector<std::unique_ptr<IEncoder>> sessions;
    sessions.reserve(8);
    const int kMaxProbe = 8;
    for (int i = 0; i < kMaxProbe; ++i) {
        auto encoder = std::make_unique<MfEncoder>();
        encoder->setVendorHint(vendor == QLatin1String("Unknown") ? QString() : vendor);
        if (!encoder->open(cfg, device)) break;
        // 提交一帧促使驱动真正建立编码会话
        encoder->submit(frame, true);
        sessions.push_back(std::move(encoder));
        if (timer.elapsed() > 200 && i >= 1) break;  // 单次探测预算
        if (timer.elapsed() > 2000) break;           // 总预算保护
    }
    capacity.maxSessions = int(sessions.size());
    if (capacity.maxSessions > 0) {
        const EncoderInfo info = sessions.front()->info();
        capacity.backend = info.backend;
        capacity.hardware = info.hardware;
        capacity.hevc = codec == Codec::H265;
    }
    if (openedSessions) *openedSessions = int(sessions.size());

    sessions.clear();  // 关闭所有探测会话
    return capacity;
}

std::unique_ptr<IEncoder> EncoderManager::createEncoder(const EncoderConfig& config,
                                                        ID3D11Device* device,
                                                        EncoderBackend preferred) {
    const quint32 vendorId = vendorIdFromDevice(device);
    const QString vendor = vendorName(vendorId);
    const QString hint = vendor == QLatin1String("Unknown") ? QString() : vendor;

    if (preferred != EncoderBackend::MediaFoundation) {
#if LSC_WITH_FFMPEG
        auto ff = std::make_unique<FfmpegEncoder>();
        if (ff->open(config, device)) return ff;
        qCWarning(lcEncoder) << "FFmpeg 编码器打开失败:" << ff->lastError();
#endif
    }
    if (preferred != EncoderBackend::Ffmpeg) {
        auto mf = std::make_unique<MfEncoder>();
        mf->setVendorHint(hint);
        if (mf->open(config, device)) return mf;
        m_lastError = mf->lastError();
        qCWarning(lcEncoder) << "MF 编码器打开失败:" << mf->lastError();
    }
    return nullptr;
}

QVector<EncoderInfo> EncoderManager::listAvailableBackends(ID3D11Device* device, Codec codec) {
    BackendReport report = probe(device, codec);
    QVector<EncoderInfo> all = report.hardware;
    all += report.software;
    return all;
}

}  // namespace lsc
