#pragma once
// Opus 音频编码（FFmpeg 原生 opus 编码器，仅 48 kHz / 立体声 / FLTP）。
//
// 未启用 FFmpeg（LSC_WITH_FFMPEG=0）或找不到 opus 编码器时 isSupported()=false，
// 上层据此在 STREAM_CONFIG_ACK 回填 audio=0，不影响视频链路。

#include <QByteArray>
#include <QString>
#include <QVector>

#include <cstdint>

struct AVCodecContext;
struct AVFrame;
struct AVPacket;

namespace lsc::audio {

class OpusAudioEncoder {
public:
    static bool isSupported();

    OpusAudioEncoder();
    ~OpusAudioEncoder();

    OpusAudioEncoder(const OpusAudioEncoder&) = delete;
    OpusAudioEncoder& operator=(const OpusAudioEncoder&) = delete;

    // sampleRate 仅支持 48000，channels 仅支持 1/2（原生编码器约束）。
    bool open(int bitrateKbps = 128, int sampleRate = 48000, int channels = 2);
    void close();
    bool isOpen() const { return m_opened; }
    int frameSize() const { return m_frameSize; }
    int channels() const { return m_channels; }
    QString lastError() const { return m_error; }

    // interleaved 为 [L,R,L,R,...] 或单声道，frames 必须等于 frameSize()。
    // 编码结果（0 或 1+ 个裸 Opus 包，无 Ogg 容器）追加到 packets。
    bool encode(const float* interleaved, int frames, QVector<QByteArray>* packets);

private:
    AVCodecContext* m_ctx = nullptr;
    AVFrame* m_frame = nullptr;
    AVPacket* m_packet = nullptr;
    int m_frameSize = 0;
    int m_channels = 2;
    int64_t m_nextPts = 0;
    bool m_opened = false;
    QString m_error;
};

}  // namespace lsc::audio
