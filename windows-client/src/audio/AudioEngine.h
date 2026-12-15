#pragma once
// 音频引擎：WASAPI 环回采集 → 48 kHz 立体声 → Opus 20 ms 帧 → 输出回调。
//
// 进程级单实例：所有开启音频的会话共享同一条编码流，由编排层扇出到各自的
// AudioStreamSender（各自 seq/密钥/UDP 端口）。泵线程固定 20 ms 节拍：
// 采集缺数据时补静音，保证 50 pps 连续时间线且不依赖“系统正在放声音”。

#include "audio/AudioPcm.h"
#include "audio/OpusAudioEncoder.h"
#include "audio/WasapiLoopbackCapture.h"

#include <QMutex>
#include <QString>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <thread>
#include <vector>

namespace lsc::audio {

class AudioEngine {
public:
    struct Stats {
        quint64 captureFrames = 0;   // 环回采集得到的 48k 立体声帧
        quint64 silenceFrames = 0;   // 欠载补的静音帧
        quint64 droppedFrames = 0;   // 环形缓冲溢出丢弃
        quint64 encodedFrames = 0;   // 送入编码器的 20ms 帧
        quint64 encodedPackets = 0;  // 编码输出包
        quint64 encodedBytes = 0;
        quint64 errors = 0;
        quint32 kbps = 0;            // 最近统计码率（kbps）
    };

    static bool isSupported();

    AudioEngine();
    ~AudioEngine();

    void setOutput(std::function<void(const QByteArray&)> cb);

    bool start(QString* error = nullptr);
    void stop();
    bool isRunning() const { return m_running.load(); }
    bool captureActive() const { return m_captureActive.load(); }

    Stats stats() const;
    QString statusSummary() const;

private:
    void onCaptured(const void* data, int frames, const PcmFormat& fmt);
    void pushStereo(const float* interleaved, int frames);
    int takeStereo(float* out, int frames);
    void pumpLoop();

    std::function<void(const QByteArray&)> m_output;

    OpusAudioEncoder m_encoder;
    std::unique_ptr<WasapiLoopbackCapture> m_capture;
    std::thread m_pump;
    std::atomic<bool> m_running{false};
    std::atomic<bool> m_captureActive{false};

    // 环形缓冲（48k 立体声 float 交织）
    mutable QMutex m_ringMutex;
    std::vector<float> m_ring;
    size_t m_head = 0;
    Stats m_stats;
    QString m_lastError;

    // 仅采集线程访问
    std::unique_ptr<StereoResampler> m_resampler;
    int m_resamplerRate = 0;
};

}  // namespace lsc::audio
