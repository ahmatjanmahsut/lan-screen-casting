#pragma once
// 音频 PCM 纯函数：WASAPI 混合格式 → 48 kHz 立体声 float，降混/线性重采样。
//
// 不依赖 COM / FFmpeg，便于 lsc_selftest 直接覆盖。

#include <QtGlobal>

#include <vector>

namespace lsc::audio {

struct PcmFormat {
    int sampleRate = 48000;
    int channels = 2;
    int bitsPerSample = 32;
    bool isFloat = true;       // true: IEEE float；false: 有符号 PCM
    quint32 channelMask = 0x3;  // KSDATAFORMAT_SUBTYPE / dwChannelMask
};

// 把一帧交织数据（frames 个采样帧，格式 fmt）转换为交织立体声 float。
// 多声道按 channelMask 取 FL/FR，缺失时退回通道 0/1；单声道复制到左右。
void convertToStereoFloat(const void* data, int frames, const PcmFormat& fmt,
                          std::vector<float>* outInterleaved);

// 流式线性重采样（立体声交织）；inRate == 48000 时直接拷贝。
class StereoResampler {
public:
    StereoResampler(int inRate, int outRate = 48000);

    // 追加输入帧，产生的输出交织 float 追加到 out；返回输出帧数。
    int process(const float* in, int inFrames, std::vector<float>* out);
    void reset();

    bool passthrough() const { return m_inRate == m_outRate || m_inRate <= 0; }
    int inputRate() const { return m_inRate; }

private:
    int m_inRate = 48000;
    int m_outRate = 48000;
    double m_t = 0.0;  // 下一输出在扩展缓冲（prev || in）中的位置
    float m_lastL = 0.0f;
    float m_lastR = 0.0f;
    bool m_hasLast = false;
};

}  // namespace lsc::audio
