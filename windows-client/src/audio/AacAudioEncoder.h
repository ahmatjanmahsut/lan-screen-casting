#pragma once
// AAC 音频编码（FFmpeg 原生 aac 编码器，48 kHz / 立体声 / FLTP，输出 ADTS 帧）。
//
// 仅 LSC_WITH_FFMPEG 下实现；未启用 FFmpeg 或编码器不可用时 isSupported()=false，
// open() 返回 false，encode() 安全失败不崩溃。buildAdtsHeader() 是纯函数，两种构建均可用。
//
// 输入缓冲：调用方按 20ms（960 帧 @48k）送交织立体声，内部拼成编码器帧长
// （通常 1024 帧）后编码；输出为 7 字节 ADTS 头（AAC-LC、采样率索引 3、双声道、
// frame_length 13bit、buffer_fullness 0x7FF、无 CRC）+ raw AAC。

#include <QByteArray>
#include <QString>
#include <QVector>
#include <QtGlobal>

struct AVCodecContext;
struct AVFrame;
struct AVPacket;

namespace lsc::audio {

class AacAudioEncoder {
public:
    static bool isSupported();
    /** 构造 7 字节 ADTS 头；参数非法或 frame_length 超过 13bit 时返回空 */
    static QByteArray buildAdtsHeader(int payloadLen, int sampleRateIndex, int channels);
    /** 采样率 → ADTS sampling_frequency_index；不支持的采样率返回 -1 */
    static int sampleRateIndexFor(int sampleRate);
    /** 样本数 → 微秒（向下取整） */
    static qint64 samplesToUs(qint64 samples, int sampleRate = 48000);

    AacAudioEncoder();
    ~AacAudioEncoder();

    AacAudioEncoder(const AacAudioEncoder&) = delete;
    AacAudioEncoder& operator=(const AacAudioEncoder&) = delete;

    /** bitrateKbps 钳制到 128–192；sampleRate 需为 ADTS 标准采样率（48k 等） */
    bool open(int bitrateKbps = 160, int sampleRate = 48000, int channels = 2);
    void close();
    bool isOpen() const { return m_opened; }
    int frameSize() const { return m_frameSize; }
    int sampleRate() const { return m_sampleRate; }
    int channels() const { return m_channels; }
    QString lastError() const { return m_error; }

    /** 输入任意长度交织立体声（典型 20ms=960 帧）；输出 0..N 个 ADTS 帧 */
    bool encode(const float* interleavedStereo, int frames, QVector<QByteArray>* adtsFrames);
    /** 同上，额外输出每个 ADTS 帧的 PTS（微秒，从 open()/resetPts() 起累加） */
    bool encode(const float* interleavedStereo, int frames, QVector<QByteArray>* adtsFrames,
                QVector<qint64>* ptsUsOut);
    /** 下一输出帧的 PTS（微秒） */
    qint64 nextPtsUs() const;
    qint64 lastPtsUs() const { return m_lastPtsUs; }
    /** 清空内部缓冲与 PTS 计数（新流/重连） */
    void resetPts();

private:
    AVCodecContext* m_ctx = nullptr;
    AVFrame* m_frame = nullptr;
    AVPacket* m_packet = nullptr;
    int m_frameSize = 0;
    int m_sampleRate = 48000;
    int m_sampleRateIndex = 3;
    int m_channels = 2;
    bool m_opened = false;
    QVector<float> m_buffer;      // 交织立体声残留（未凑满一帧）
    qint64 m_inputPts = 0;        // 已送入编码器的样本数
    qint64 m_outputSamples = 0;   // 已输出帧的样本起点
    qint64 m_lastPtsUs = 0;
    QString m_error;
};

}  // namespace lsc::audio
