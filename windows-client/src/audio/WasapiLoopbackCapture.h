#pragma once
// WASAPI 环回采集（系统默认输出设备）。
//
// 独立线程 + 轮询（10ms）：loopback 的事件回调在不同驱动上并不可靠，
// 轮询 GetNextPacketSize 简单稳定。设备失效/默认设备切换会重建客户端。
// 引擎空闲（没有声音播放）时 WASAPI 不再产出数据，由 AudioEngine 的泵补静音。

#include "audio/AudioPcm.h"

#include <QString>

#include <atomic>
#include <functional>
#include <mutex>
#include <thread>

struct IMMDeviceEnumerator;
struct IMMDevice;
struct IAudioClient;
struct IAudioCaptureClient;

namespace lsc::audio {

class WasapiLoopbackCapture {
public:
    using Sink = std::function<void(const void* data, int frames, const PcmFormat& fmt)>;

    explicit WasapiLoopbackCapture(Sink sink);
    ~WasapiLoopbackCapture();

    bool start();
    void stop();
    bool running() const { return m_running.load(); }
    QString deviceName() const;

private:
    void threadLoop();
    bool openDevice(QString* error);
    void closeDevice();
    void drainPackets();
    QString defaultRenderDeviceId() const;
    static QString formatError(long hr);

    Sink m_sink;
    std::atomic<bool> m_running{false};
    std::thread m_thread;

    // 仅采集线程访问
    IMMDeviceEnumerator* m_enumerator = nullptr;
    IMMDevice* m_device = nullptr;
    IAudioClient* m_client = nullptr;
    IAudioCaptureClient* m_capture = nullptr;
    PcmFormat m_format;
    QString m_deviceId;
    bool m_loggedFailure = false;

    mutable std::mutex m_nameMutex;
    QString m_deviceName;
};

}  // namespace lsc::audio
