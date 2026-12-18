#pragma once
// DLNA 实时流专用系统音频链路（独立于 AudioEngine）：
// WASAPI 环回采集 → 48 kHz 立体声 float → 20ms 泵 → AAC 编码 → ADTS 帧回调。
//
// 与 AudioEngine 的区别：
//   - 输出带 ADTS 头的 AAC 帧 + PTS（供 MpegTsMuxer::writeAudio）；
//   - 与 TV 会话的 Opus/UDP 音频互不影响，可同时运行；
//   - 采集/编码失败只停本音频并记录日志，不影响视频投送；
//   - start()/stop() 幂等，stop() 会 join 泵线程与采集线程。

#include "audio/AacAudioEncoder.h"
#include "audio/AudioPcm.h"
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

class DlnaAudioStream {
public:
    using Output = std::function<void(const QByteArray& adtsFrame, qint64 ptsUs)>;

    struct Stats {
        quint64 captureFrames = 0;
        quint64 silenceFrames = 0;
        quint64 droppedFrames = 0;
        quint64 encodedFrames = 0;
        quint64 encodedPackets = 0;
        quint64 encodedBytes = 0;
        quint64 errors = 0;
        quint32 kbps = 0;
    };

    static bool isSupported();

    DlnaAudioStream();
    ~DlnaAudioStream();

    DlnaAudioStream(const DlnaAudioStream&) = delete;
    DlnaAudioStream& operator=(const DlnaAudioStream&) = delete;

    void setOutput(Output cb);
    bool start(QString* error = nullptr);
    void stop();
    bool isRunning() const { return m_running.load(); }
    Stats stats() const;
    QString statusSummary() const;

private:
    void onCaptured(const void* data, int frames, const PcmFormat& fmt);
    void pushStereo(const float* interleaved, int frames);
    void pumpLoop();

    Output m_output;
    AacAudioEncoder m_encoder;
    std::unique_ptr<WasapiLoopbackCapture> m_capture;
    std::thread m_pump;
    std::atomic<bool> m_running{false};
    std::atomic<bool> m_captureActive{false};

    mutable QMutex m_ringMutex;
    std::vector<float> m_ring;
    size_t m_head = 0;
    qint64 m_lastCaptureMs = 0;  // 最近一次采集入队时刻（steady_clock ms，受 m_ringMutex 保护）
    Stats m_stats;
    QString m_lastError;

    // 仅采集线程访问
    std::unique_ptr<StereoResampler> m_resampler;
    int m_resamplerRate = 0;
};

}  // namespace lsc::audio
