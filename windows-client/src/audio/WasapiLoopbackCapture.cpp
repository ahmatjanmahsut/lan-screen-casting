#include "audio/WasapiLoopbackCapture.h"

#include <QDebug>
#include <QLoggingCategory>

#include <objbase.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <mmreg.h>

#include <chrono>

Q_LOGGING_CATEGORY(lcAudioCapture, "lsc.audio.capture")

namespace lsc::audio {
namespace {

// 避免链接 ksguid：直接给出标准子格式 GUID（PCM=1 / IEEE_FLOAT=3）
const GUID kSubtypePcm = {0x00000001, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
const GUID kSubtypeIeeeFloat = {0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
const GUID kSubtypeExtensible = {0x00000061, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};

void sleepMs(int ms) {
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

}  // namespace

WasapiLoopbackCapture::WasapiLoopbackCapture(Sink sink) : m_sink(std::move(sink)) {}

WasapiLoopbackCapture::~WasapiLoopbackCapture() { stop(); }

QString WasapiLoopbackCapture::deviceName() const {
    std::lock_guard<std::mutex> lock(m_nameMutex);
    return m_deviceName;
}

bool WasapiLoopbackCapture::start() {
    if (m_running.exchange(true)) return true;
    m_loggedFailure = false;
    m_thread = std::thread([this] { threadLoop(); });
    return true;
}

void WasapiLoopbackCapture::stop() {
    if (!m_running.exchange(false)) return;
    if (m_thread.joinable()) m_thread.join();
}

QString WasapiLoopbackCapture::formatError(long hrValue) {
    const HRESULT hr = HRESULT(hrValue);
    return QStringLiteral("0x%1").arg(quint32(hr), 8, 16, QLatin1Char('0'));
}

void WasapiLoopbackCapture::threadLoop() {
    const HRESULT coHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool needUninit = SUCCEEDED(coHr);

    auto nextDeviceCheck = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    while (m_running.load()) {
        if (!m_client) {
            QString err;
            if (!openDevice(&err)) {
                if (!m_loggedFailure) {
                    m_loggedFailure = true;
                    qCWarning(lcAudioCapture).noquote()
                        << QStringLiteral("音频环回采集不可用：%1（持续重试）").arg(err);
                }
                for (int i = 0; i < 10 && m_running.load(); ++i) sleepMs(50);
                continue;
            }
            m_loggedFailure = false;
            nextDeviceCheck = std::chrono::steady_clock::now() + std::chrono::seconds(1);
            qCInfo(lcAudioCapture).noquote()
                << QStringLiteral("音频环回采集已启动 device=%1 rate=%2 ch=%3 bits=%4 float=%5")
                       .arg(m_deviceId)
                       .arg(m_format.sampleRate)
                       .arg(m_format.channels)
                       .arg(m_format.bitsPerSample)
                       .arg(m_format.isFloat ? "1" : "0");
        }

        drainPackets();
        if (!m_client) continue;  // drainPackets 检测到失效已关闭

        if (std::chrono::steady_clock::now() >= nextDeviceCheck) {
            nextDeviceCheck = std::chrono::steady_clock::now() + std::chrono::seconds(1);
            const QString current = defaultRenderDeviceId();
            if (!current.isEmpty() && !m_deviceId.isEmpty() && current != m_deviceId) {
                qCInfo(lcAudioCapture).noquote()
                    << QStringLiteral("默认输出设备已切换 → 重建音频采集");
                closeDevice();
                continue;
            }
        }
        sleepMs(10);
    }

    closeDevice();
    if (m_enumerator) {
        m_enumerator->Release();
        m_enumerator = nullptr;
    }
    if (needUninit) CoUninitialize();
}

QString WasapiLoopbackCapture::defaultRenderDeviceId() const {
    IMMDeviceEnumerator* enumerator = nullptr;
    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                  __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(&enumerator));
    if (FAILED(hr) || !enumerator) return QString();
    IMMDevice* device = nullptr;
    hr = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device);
    enumerator->Release();
    if (FAILED(hr) || !device) return QString();
    LPWSTR id = nullptr;
    QString out;
    if (SUCCEEDED(device->GetId(&id)) && id) {
        out = QString::fromWCharArray(id);
        CoTaskMemFree(id);
    }
    device->Release();
    return out;
}

bool WasapiLoopbackCapture::openDevice(QString* error) {
    closeDevice();
    if (!m_enumerator) {
        const HRESULT hr = CoCreateInstance(
            __uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
            reinterpret_cast<void**>(&m_enumerator));
        if (FAILED(hr) || !m_enumerator) {
            if (error) *error = QStringLiteral("MMDeviceEnumerator 创建失败 ") + formatError(hr);
            return false;
        }
    }

    HRESULT hr = m_enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &m_device);
    if (FAILED(hr) || !m_device) {
        if (error) *error = QStringLiteral("无默认输出设备 ") + formatError(hr);
        return false;
    }

    m_deviceId.clear();
    LPWSTR id = nullptr;
    if (SUCCEEDED(m_device->GetId(&id)) && id) {
        m_deviceId = QString::fromWCharArray(id);
        CoTaskMemFree(id);
    }

    hr = m_device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                            reinterpret_cast<void**>(&m_client));
    if (FAILED(hr) || !m_client) {
        if (error) *error = QStringLiteral("IAudioClient 激活失败 ") + formatError(hr);
        closeDevice();
        return false;
    }

    WAVEFORMATEX* wfx = nullptr;
    hr = m_client->GetMixFormat(&wfx);
    if (FAILED(hr) || !wfx) {
        if (error) *error = QStringLiteral("GetMixFormat 失败 ") + formatError(hr);
        closeDevice();
        return false;
    }

    PcmFormat fmt;
    fmt.sampleRate = int(wfx->nSamplesPerSec);
    fmt.channels = int(wfx->nChannels);
    fmt.bitsPerSample = int(wfx->wBitsPerSample);
    fmt.isFloat = false;
    fmt.channelMask = 0;
    const GUID* sub = nullptr;
    if (wfx->wFormatTag == WAVE_FORMAT_IEEE_FLOAT || wfx->wFormatTag == WAVE_FORMAT_PCM) {
        fmt.isFloat = wfx->wFormatTag == WAVE_FORMAT_IEEE_FLOAT;
    } else if (wfx->wFormatTag == WAVE_FORMAT_EXTENSIBLE && wfx->cbSize >= 22) {
        const auto* ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(wfx);
        sub = &ext->SubFormat;
        if (IsEqualGUID(*sub, kSubtypeIeeeFloat)) {
            fmt.isFloat = true;
        } else if (IsEqualGUID(*sub, kSubtypePcm)) {
            fmt.isFloat = false;
        } else {
            if (error)
                *error = QStringLiteral("不支持的输出混音格式（非 PCM/IEEE_FLOAT） tag=%1")
                             .arg(wfx->wFormatTag, 0, 16);
            CoTaskMemFree(wfx);
            closeDevice();
            return false;
        }
        fmt.channelMask = ext->dwChannelMask;
    } else {
        if (error)
            *error = QStringLiteral("不支持的输出混音格式 tag=%1").arg(wfx->wFormatTag, 0, 16);
        CoTaskMemFree(wfx);
        closeDevice();
        return false;
    }
    if (fmt.channels <= 0 || fmt.sampleRate <= 0 ||
        (fmt.bitsPerSample != 16 && fmt.bitsPerSample != 24 && fmt.bitsPerSample != 32)) {
        if (error) *error = QStringLiteral("输出混音格式参数非法");
        CoTaskMemFree(wfx);
        closeDevice();
        return false;
    }

    // 100ms 缓冲；loopback 只要求非 0。轮询 10ms 取包。
    hr = m_client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK, 1000000, 0,
                              wfx, nullptr);
    CoTaskMemFree(wfx);
    if (FAILED(hr)) {
        if (error) *error = QStringLiteral("IAudioClient::Initialize 失败 ") + formatError(hr);
        closeDevice();
        return false;
    }

    hr = m_client->GetService(__uuidof(IAudioCaptureClient),
                               reinterpret_cast<void**>(&m_capture));
    if (FAILED(hr) || !m_capture) {
        if (error) *error = QStringLiteral("IAudioCaptureClient 获取失败 ") + formatError(hr);
        closeDevice();
        return false;
    }

    hr = m_client->Start();
    if (FAILED(hr)) {
        if (error) *error = QStringLiteral("IAudioClient::Start 失败 ") + formatError(hr);
        closeDevice();
        return false;
    }

    m_format = fmt;
    {
        std::lock_guard<std::mutex> lock(m_nameMutex);
        m_deviceName = m_deviceId.left(32);
    }
    return true;
}

void WasapiLoopbackCapture::drainPackets() {
    if (!m_capture) return;
    for (;;) {
        UINT32 packetFrames = 0;
        HRESULT hr = m_capture->GetNextPacketSize(&packetFrames);
        if (FAILED(hr)) {
            qCWarning(lcAudioCapture).noquote()
                << QStringLiteral("GetNextPacketSize 失败 %1 → 重建").arg(formatError(hr));
            closeDevice();
            return;
        }
        if (packetFrames == 0) return;

        BYTE* data = nullptr;
        UINT32 frames = 0;
        DWORD flags = 0;
        hr = m_capture->GetBuffer(&data, &frames, &flags, nullptr, nullptr);
        if (FAILED(hr)) {
            qCWarning(lcAudioCapture).noquote()
                << QStringLiteral("GetBuffer 失败 %1 → 重建").arg(formatError(hr));
            closeDevice();
            return;
        }
        if (frames > 0 && data && !(flags & AUDCLNT_BUFFERFLAGS_SILENT) && m_sink) {
            m_sink(data, int(frames), m_format);
        }
        hr = m_capture->ReleaseBuffer(frames);
        if (FAILED(hr)) {
            qCWarning(lcAudioCapture).noquote()
                << QStringLiteral("ReleaseBuffer 失败 %1 → 重建").arg(formatError(hr));
            closeDevice();
            return;
        }
    }
}

void WasapiLoopbackCapture::closeDevice() {
    if (m_client) {
        m_client->Stop();
    }
    if (m_capture) {
        m_capture->Release();
        m_capture = nullptr;
    }
    if (m_client) {
        m_client->Release();
        m_client = nullptr;
    }
    if (m_device) {
        m_device->Release();
        m_device = nullptr;
    }
}

}  // namespace lsc::audio
