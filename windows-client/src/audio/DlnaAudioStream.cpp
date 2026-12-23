#include "audio/DlnaAudioStream.h"

#include <QDebug>
#include <QLoggingCategory>
#include <QMutexLocker>

#include <algorithm>
#include <chrono>
#include <cstring>

Q_LOGGING_CATEGORY(lcDlnaAudio, "lsc.audio.dlna")

namespace lsc::audio {
namespace {

constexpr int kSampleRate = 48000;
constexpr int kPumpFrames = 960;              // 20 ms @ 48 kHz
constexpr int kMaxPumpFrames = 4800;          // 单 tick 最多消费 100 ms 实际采集数据
constexpr int kRingMaxFrames = kSampleRate;   // 1 s 上限（仅在极端卡顿时丢最旧）
constexpr qint64 kIdlePadMs = 80;             // 采集空闲判定：超过该时长无数据才补静音

qint64 steadyNowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

int configuredBitrateKbps() {
    bool ok = false;
    const int v = qEnvironmentVariableIntValue("LSC_AUDIO_KBPS", &ok);
    // 与 Opus 路径（AudioEngine）一致：接受 24–256 区间；AAC 编码器内部再钳制到 128–192。
    if (ok && v >= 24 && v <= 256) {
        const int clamped = std::clamp(v, 128, 192);
        if (clamped != v) {
            qCWarning(lcDlnaAudio) << "LSC_AUDIO_KBPS" << v << "超出 AAC 支持范围，已钳制到"
                                   << clamped;
        }
        return clamped;
    }
    return 160;
}

}  // namespace

bool DlnaAudioStream::isSupported() { return AacAudioEncoder::isSupported(); }

DlnaAudioStream::DlnaAudioStream() = default;

DlnaAudioStream::~DlnaAudioStream() { stop(); }

void DlnaAudioStream::setOutput(Output cb) { m_output = std::move(cb); }

bool DlnaAudioStream::start(QString* error) {
    if (m_running.load()) return true;
    // 清理上次异常停止（例如编码失败）后残留的采集/泵线程，保证重复 start 安全
    stop();
    if (!AacAudioEncoder::isSupported()) {
        if (error) *error = QStringLiteral("AAC 音频不可用：未启用 FFmpeg 或缺少 aac 编码器");
        return false;
    }
    const int kbps = configuredBitrateKbps();
    if (!m_encoder.open(kbps, kSampleRate, 2)) {
        if (error) *error = QStringLiteral("AAC 编码器打开失败：%1").arg(m_encoder.lastError());
        qCWarning(lcDlnaAudio).noquote() << *error;
        return false;
    }
    {
        QMutexLocker lock(&m_ringMutex);
        m_ring.clear();
        m_head = 0;
        m_lastCaptureMs = 0;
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
    qCInfo(lcDlnaAudio) << "DLNA 音频链路启动 bitrateKbps=" << kbps;
    return true;
}

void DlnaAudioStream::stop() {
    m_running.store(false);
    if (m_capture) m_capture->stop();
    if (m_pump.joinable()) m_pump.join();
    m_capture.reset();
    m_encoder.close();
    m_captureActive.store(false);
    QMutexLocker lock(&m_ringMutex);
    m_ring.clear();
    m_head = 0;
}

DlnaAudioStream::Stats DlnaAudioStream::stats() const {
    QMutexLocker lock(&m_ringMutex);
    return m_stats;
}

QString DlnaAudioStream::statusSummary() const {
    if (!AacAudioEncoder::isSupported()) {
        return QStringLiteral("不可用（未启用 FFmpeg 或缺少 aac 编码器）");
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

void DlnaAudioStream::onCaptured(const void* data, int frames, const PcmFormat& fmt) {
    if (!m_running.load() || !data || frames <= 0) return;
    m_captureActive.store(true);
    std::vector<float> stereo;
    convertToStereoFloat(data, frames, fmt, &stereo);
    if (stereo.empty()) return;

    if (fmt.sampleRate != kSampleRate) {
        if (!m_resampler || m_resamplerRate != fmt.sampleRate) {
            m_resampler = std::make_unique<StereoResampler>(fmt.sampleRate, kSampleRate);
            m_resamplerRate = fmt.sampleRate;
        }
        std::vector<float> resampled;
        const int outFrames =
            m_resampler->process(stereo.data(), int(stereo.size() / 2), &resampled);
        if (outFrames <= 0) return;
        pushStereo(resampled.data(), outFrames);
    } else {
        if (m_resampler) {
            m_resampler.reset();
            m_resamplerRate = 0;
        }
        pushStereo(stereo.data(), int(stereo.size() / 2));
    }
}

void DlnaAudioStream::pushStereo(const float* interleaved, int frames) {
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
    m_lastCaptureMs = steadyNowMs();
    m_stats.captureFrames += quint64(frames);
}

void DlnaAudioStream::pumpLoop() {
    using clock = std::chrono::steady_clock;
    const std::chrono::milliseconds period(20);
    auto next = clock::now();

    // 按实际采集数据驱动编码：每个 tick 取走当前可用帧（最多 100ms），
    // 平均消费速率跟随 WASAPI 设备时钟，避免固定 20ms 节拍累积偏差后整批丢帧。
    // 只有设备空闲（>80ms 无新采集）才补 960 帧静音维持时间线。
    std::vector<float> pcm(size_t(kMaxPumpFrames) * 2, 0.0f);
    quint64 bytesAccum = 0;
    auto bytesWindowStart = clock::now();

    while (m_running.load()) {
        next += period;
        const auto now = clock::now();
        if (next + period * 5 < now) next = now + period / 2;  // 系统休眠后重新对齐
        if (next > now) std::this_thread::sleep_until(next);
        if (!m_running.load()) break;

        int framesToEncode = 0;
        int silence = 0;
        {
            QMutexLocker lock(&m_ringMutex);
            const size_t avail = (m_ring.size() - m_head) / 2;
            if (avail > 0) {
                const int take = int(std::min<size_t>(avail, size_t(kMaxPumpFrames)));
                std::memcpy(pcm.data(), &m_ring[m_head], size_t(take) * 2 * sizeof(float));
                m_head += size_t(take) * 2;
                if (m_ring.size() == m_head) {
                    m_ring.clear();
                    m_head = 0;
                } else if (m_head > size_t(kSampleRate) * 2) {
                    m_ring.erase(m_ring.begin(), m_ring.begin() + std::ptrdiff_t(m_head));
                    m_head = 0;
                }
                framesToEncode = take;
            } else if (m_lastCaptureMs == 0 || steadyNowMs() - m_lastCaptureMs >= kIdlePadMs) {
                framesToEncode = kPumpFrames;
                silence = kPumpFrames;
            } else {
                // 采集中但本 tick 暂时无数据（设备批量投递抖动）：跳过，下 tick 取实际数据
                continue;
            }
        }
        if (framesToEncode <= 0) continue;
        if (silence > 0) {
            std::fill_n(pcm.data(), size_t(framesToEncode) * 2, 0.0f);
        }

        QVector<QByteArray> frames;
        QVector<qint64> ptsList;
        if (!m_encoder.encode(pcm.data(), framesToEncode, &frames, &ptsList)) {
            const QString err = m_encoder.lastError();
            {
                QMutexLocker lock(&m_ringMutex);
                m_stats.errors++;
                m_stats.silenceFrames += quint64(silence);
                m_stats.encodedFrames += quint64(framesToEncode);
                m_lastError = err;
            }
            qCWarning(lcDlnaAudio).noquote() << "DLNA 音频编码失败，停止音频：" << err;
            m_running.store(false);
            m_captureActive.store(false);
            // 同步回收 WASAPI 采集线程与 COM 套间（否则采集线程会一直存活到会话结束）
            if (m_capture) m_capture->stop();
            break;
        }

        quint64 producedBytes = 0;
        for (const QByteArray& f : frames) producedBytes += quint64(f.size());
        bytesAccum += producedBytes;
        {
            QMutexLocker lock(&m_ringMutex);
            m_stats.silenceFrames += quint64(silence);
            m_stats.encodedFrames += quint64(framesToEncode);
            m_stats.encodedPackets += quint64(frames.size());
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
        for (int i = 0; i < frames.size(); ++i) {
            if (frames.at(i).isEmpty()) continue;
            const qint64 pts = ptsList.value(i, m_encoder.lastPtsUs());
            m_output(frames.at(i), pts);
        }
    }
}

}  // namespace lsc::audio
