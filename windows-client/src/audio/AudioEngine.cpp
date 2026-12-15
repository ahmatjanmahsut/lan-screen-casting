#include "audio/AudioEngine.h"

#include <QDebug>
#include <QLoggingCategory>
#include <QMutexLocker>

#include <algorithm>
#include <chrono>
#include <cstring>

Q_LOGGING_CATEGORY(lcAudioEngine, "lsc.audio.engine")

namespace lsc::audio {
namespace {

constexpr int kSampleRate = 48000;
constexpr int kFrameSamples = 960;           // 20 ms @ 48 kHz
constexpr int kRingMaxFrames = kSampleRate;  // 1 s 上限
constexpr int kBacklogMaxFrames = 24000;     // 500 ms 以上视为积压
constexpr int kBacklogKeepFrames = 4800;     // 积压时保留最新 100 ms
constexpr int kMaxOpusPacketBytes = 1400;    // 单 UDP 载荷上限（24B 头 + 16B tag 后仍 ≤1440）

int configuredBitrateKbps() {
    bool ok = false;
    const int v = qEnvironmentVariableIntValue("LSC_AUDIO_KBPS", &ok);
    if (ok && v >= 24 && v <= 256) return v;
    return 128;
}

}  // namespace

bool AudioEngine::isSupported() { return OpusAudioEncoder::isSupported(); }

AudioEngine::AudioEngine() = default;

AudioEngine::~AudioEngine() { stop(); }

void AudioEngine::setOutput(std::function<void(const QByteArray&)> cb) {
    m_output = std::move(cb);
}

bool AudioEngine::start(QString* error) {
    if (m_running.load()) return true;
    if (!OpusAudioEncoder::isSupported()) {
        if (error) *error = QStringLiteral("音频不可用：未启用 FFmpeg 或缺少 opus 编码器");
        return false;
    }
    const int kbps = configuredBitrateKbps();
    if (!m_encoder.open(kbps, kSampleRate, 2)) {
        if (error) *error = QStringLiteral("Opus 编码器打开失败：%1").arg(m_encoder.lastError());
        qCWarning(lcAudioEngine).noquote() << *error;
        return false;
    }
    {
        QMutexLocker lock(&m_ringMutex);
        m_ring.clear();
        m_head = 0;
        m_stats = Stats();
        m_lastError.clear();
    }
    m_resampler.reset();
    m_resamplerRate = 0;
    m_captureActive.store(false);
    m_running.store(true);
    m_capture = std::make_unique<WasapiLoopbackCapture>(
        [this](const void* data, int frames, const PcmFormat& fmt) {
            onCaptured(data, frames, fmt);
        });
    m_capture->start();
    m_pump = std::thread([this] { pumpLoop(); });
    qCInfo(lcAudioEngine) << "音频引擎启动 bitrateKbps=" << kbps;
    return true;
}

void AudioEngine::stop() {
    if (!m_running.exchange(false)) {
        // 即便已停也确保线程/设备释放干净
    }
    if (m_capture) m_capture->stop();
    if (m_pump.joinable()) m_pump.join();
    m_capture.reset();
    m_encoder.close();
    m_captureActive.store(false);
    {
        QMutexLocker lock(&m_ringMutex);
        m_ring.clear();
        m_head = 0;
    }
}

AudioEngine::Stats AudioEngine::stats() const {
    QMutexLocker lock(&m_ringMutex);
    return m_stats;
}

QString AudioEngine::statusSummary() const {
    if (!OpusAudioEncoder::isSupported()) {
        return QStringLiteral("不可用（未启用 FFmpeg 或缺少 opus 编码器）");
    }
    const Stats s = stats();
    const QString dev = m_capture ? m_capture->deviceName() : QString();
    QString text = QStringLiteral("%1 · 设备 %2 · %3 包 · %4 kbps")
                       .arg(isRunning() ? QStringLiteral("运行中") : QStringLiteral("停止"))
                       .arg(dev.isEmpty() ? QStringLiteral("—") : dev)
                       .arg(s.encodedPackets)
                       .arg(s.kbps);
    if (s.errors > 0) text += QStringLiteral(" · 错误 %1").arg(s.errors);
    return text;
}

void AudioEngine::onCaptured(const void* data, int frames, const PcmFormat& fmt) {
    if (!m_running.load() || !data || frames <= 0) return;
    m_captureActive.store(true);
    std::vector<float> stereo;
    convertToStereoFloat(data, frames, fmt, &stereo);
    if (stereo.empty()) return;

    const float* src = stereo.data();
    int srcFrames = int(stereo.size() / 2);
    if (fmt.sampleRate != kSampleRate) {
        if (!m_resampler || m_resamplerRate != fmt.sampleRate) {
            m_resampler = std::make_unique<StereoResampler>(fmt.sampleRate, kSampleRate);
            m_resamplerRate = fmt.sampleRate;
        }
        std::vector<float> resampled;
        srcFrames = m_resampler->process(stereo.data(), int(stereo.size() / 2), &resampled);
        if (srcFrames <= 0) return;
        pushStereo(resampled.data(), srcFrames);
    } else {
        if (m_resampler) {
            m_resampler.reset();
            m_resamplerRate = 0;
        }
        pushStereo(src, srcFrames);
    }
}

void AudioEngine::pushStereo(const float* interleaved, int frames) {
    if (!interleaved || frames <= 0) return;
    QMutexLocker lock(&m_ringMutex);
    const size_t avail = (m_ring.size() - m_head) / 2;
    if (avail + size_t(frames) > size_t(kRingMaxFrames)) {
        const size_t drop = avail + size_t(frames) - size_t(kRingMaxFrames);
        m_head += drop * 2;
        m_stats.droppedFrames += drop;
    }
    m_ring.insert(m_ring.end(), interleaved, interleaved + size_t(frames) * 2);
    if (m_head > size_t(kSampleRate) * 2) {
        m_ring.erase(m_ring.begin(), m_ring.begin() + std::ptrdiff_t(m_head));
        m_head = 0;
    }
    m_stats.captureFrames += quint64(frames);
}

int AudioEngine::takeStereo(float* out, int frames) {
    QMutexLocker lock(&m_ringMutex);
    size_t avail = (m_ring.size() - m_head) / 2;
    if (avail > size_t(kBacklogMaxFrames)) {
        const size_t drop = avail - size_t(kBacklogKeepFrames);
        m_head += drop * 2;
        m_stats.droppedFrames += drop;
        avail -= drop;
    }
    const size_t take = std::min<size_t>(avail, size_t(frames));
    if (take > 0) {
        std::memcpy(out, &m_ring[m_head], take * 2 * sizeof(float));
        m_head += take * 2;
    }
    if (m_ring.size() == m_head) {
        m_ring.clear();
        m_head = 0;
    } else if (m_head > size_t(kSampleRate) * 2) {
        m_ring.erase(m_ring.begin(), m_ring.begin() + std::ptrdiff_t(m_head));
        m_head = 0;
    }
    return int(take);
}

void AudioEngine::pumpLoop() {
    using clock = std::chrono::steady_clock;
    const std::chrono::milliseconds period(20);
    auto next = clock::now();
    const int fs = m_encoder.frameSize();
    if (fs <= 0) {
        m_running.store(false);
        return;
    }

    std::vector<float> interleaved(size_t(fs) * 2, 0.0f);
    quint64 bytesAccum = 0;
    auto bytesWindowStart = clock::now();

    while (m_running.load()) {
        next += period;
        const auto now = clock::now();
        if (next + period * 5 < now) next = now + period / 2;  // 系统休眠后重新对齐
        if (next > now) std::this_thread::sleep_until(next);
        if (!m_running.load()) break;

        // 每帧正式重置缓冲长度（fs 固定）
        std::fill(interleaved.begin(), interleaved.end(), 0.0f);
        const int got = takeStereo(interleaved.data(), fs);
        const int silence = fs - got;

        QVector<QByteArray> packets;
        if (!m_encoder.encode(interleaved.data(), fs, &packets)) {
            const QString err = m_encoder.lastError();
            {
                QMutexLocker lock(&m_ringMutex);
                m_stats.errors++;
                m_stats.silenceFrames += quint64(silence);
                m_stats.encodedFrames += quint64(fs);
                m_lastError = err;
            }
            qCWarning(lcAudioEngine).noquote() << "音频编码失败，停止引擎：" << err;
            m_running.store(false);
            break;
        }

        quint64 producedBytes = 0;
        for (const QByteArray& pkt : packets) {
            if (pkt.isEmpty() || pkt.size() > kMaxOpusPacketBytes) {
                QMutexLocker lock(&m_ringMutex);
                m_stats.errors++;
                continue;
            }
            producedBytes += quint64(pkt.size());
        }
        bytesAccum += producedBytes;

        {
            QMutexLocker lock(&m_ringMutex);
            m_stats.silenceFrames += quint64(silence);
            m_stats.encodedFrames += quint64(fs);
            m_stats.encodedPackets += quint64(packets.size());
            m_stats.encodedBytes += producedBytes;
            const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                       clock::now() - bytesWindowStart)
                                       .count();
            if (elapsedMs >= 2000) {
                m_stats.kbps = quint32(bytesAccum * 8 / quint64(std::max<qint64>(1, elapsedMs)));
                bytesAccum = 0;
                bytesWindowStart = clock::now();
            }
        }

        if (!m_output) continue;
        for (const QByteArray& pkt : packets) {
            if (pkt.isEmpty() || pkt.size() > kMaxOpusPacketBytes) continue;
            m_output(pkt);
        }
    }
}

}  // namespace lsc::audio
