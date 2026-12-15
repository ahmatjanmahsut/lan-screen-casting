#include "audio/AudioPcm.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace lsc::audio {
namespace {

constexpr quint32 kSpeakerFrontLeft = 0x1;
constexpr quint32 kSpeakerFrontRight = 0x2;

inline float readSample(const quint8* p, int bits, bool isFloat) {
    if (isFloat) {
        if (bits == 32) {
            float v;
            std::memcpy(&v, p, sizeof(v));
            return v;
        }
        if (bits == 64) {
            double v;
            std::memcpy(&v, p, sizeof(v));
            return float(v);
        }
        return 0.0f;
    }
    switch (bits) {
        case 8:
            return (float(int(*reinterpret_cast<const qint8*>(p))) ) / 128.0f;
        case 16: {
            qint16 v;
            std::memcpy(&v, p, sizeof(v));
            return float(v) / 32768.0f;
        }
        case 24: {
            qint32 v = qint32(p[0]) | (qint32(p[1]) << 8) | (qint32(qint8(p[2])) << 16);
            return float(v) / 8388608.0f;
        }
        case 32: {
            qint32 v;
            std::memcpy(&v, p, sizeof(v));
            return float(v) / 2147483648.0f;
        }
        default:
            return 0.0f;
    }
}

// channelMask 中第 index 个置位对应交织数据的第几个通道（标准 WAVEFORMATEXTENSIBLE 顺序）
int channelIndexForMaskBit(quint32 mask, quint32 bit) {
    if ((mask & bit) == 0) return -1;
    int idx = 0;
    for (quint32 b = 1; b != 0 && b < bit; b <<= 1) {
        if (mask & b) ++idx;
    }
    return idx;
}

}  // namespace

void convertToStereoFloat(const void* data, int frames, const PcmFormat& fmt,
                          std::vector<float>* out) {
    if (!data || !out || frames <= 0 || fmt.channels <= 0 || fmt.bitsPerSample <= 0) return;
    const int bytesPerSample = fmt.bitsPerSample / 8;
    if (bytesPerSample <= 0) return;
    const quint8* base = static_cast<const quint8*>(data);
    const int ch = fmt.channels;

    auto sampleAt = [&](int frame, int channel) -> float {
        const size_t off = (size_t(frame) * size_t(ch) + size_t(channel)) * size_t(bytesPerSample);
        return readSample(base + off, fmt.bitsPerSample, fmt.isFloat);
    };

    out->reserve(out->size() + size_t(frames) * 2);
    if (ch == 1) {
        for (int i = 0; i < frames; ++i) {
            const float v = sampleAt(i, 0);
            out->push_back(v);
            out->push_back(v);
        }
        return;
    }
    if (ch == 2) {
        for (int i = 0; i < frames; ++i) {
            out->push_back(sampleAt(i, 0));
            out->push_back(sampleAt(i, 1));
        }
        return;
    }
    int leftIdx = channelIndexForMaskBit(fmt.channelMask, kSpeakerFrontLeft);
    int rightIdx = channelIndexForMaskBit(fmt.channelMask, kSpeakerFrontRight);
    if (leftIdx < 0 || leftIdx >= ch) leftIdx = 0;
    if (rightIdx < 0 || rightIdx >= ch) rightIdx = 1;
    for (int i = 0; i < frames; ++i) {
        out->push_back(sampleAt(i, leftIdx));
        out->push_back(sampleAt(i, rightIdx));
    }
}

StereoResampler::StereoResampler(int inRate, int outRate)
    : m_inRate(inRate > 0 ? inRate : 48000), m_outRate(outRate > 0 ? outRate : 48000) {}

void StereoResampler::reset() {
    m_t = 0.0;
    m_lastL = 0.0f;
    m_lastR = 0.0f;
    m_hasLast = false;
}

int StereoResampler::process(const float* in, int inFrames, std::vector<float>* out) {
    if (!in || !out || inFrames <= 0) return 0;
    const int producedBefore = int(out->size() / 2);
    if (m_inRate == m_outRate) {
        out->insert(out->end(), in, in + size_t(inFrames) * 2);
        m_lastL = in[(size_t(inFrames) - 1) * 2];
        m_lastR = in[(size_t(inFrames) - 1) * 2 + 1];
        m_hasLast = true;
        return int(out->size() / 2) - producedBefore;
    }

    if (!m_hasLast) {
        m_lastL = in[0];
        m_lastR = in[1];
        m_t = 0.0;  // 从上一帧（= 首帧）开始输出
        m_hasLast = true;
    }

    // 扩展缓冲：下标 0 = 上一块最后样本，下标 1..inFrames = 当前块
    auto sample = [&](int extIndex, int channel) -> float {
        if (extIndex <= 0) return channel == 0 ? m_lastL : m_lastR;
        const float* p = &in[size_t(std::min(extIndex, inFrames) - 1) * 2];
        return p[channel];
    };

    const double step = double(m_inRate) / double(m_outRate);
    while (m_t < double(inFrames)) {
        const int i0 = int(std::floor(m_t));
        const double frac = m_t - double(i0);
        // 扩展缓冲位置 i0 与 i0+1 对应扩展下标 i0 与 i0+1
        const float l0 = sample(i0, 0);
        const float r0 = sample(i0, 1);
        const float l1 = sample(i0 + 1, 0);
        const float r1 = sample(i0 + 1, 1);
        out->push_back(float(l0 + (l1 - l0) * frac));
        out->push_back(float(r0 + (r1 - r0) * frac));
        m_t += step;
    }
    m_t -= double(inFrames);
    m_lastL = in[(size_t(inFrames) - 1) * 2];
    m_lastR = in[(size_t(inFrames) - 1) * 2 + 1];
    return int(out->size() / 2) - producedBefore;
}

}  // namespace lsc::audio
