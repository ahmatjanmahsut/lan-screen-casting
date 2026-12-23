#include "audio/AacAudioEncoder.h"

#include <QDebug>
#include <QLoggingCategory>

#include <algorithm>
#include <cstring>

#if LSC_WITH_FFMPEG
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavcodec/defs.h>
#include <libavutil/channel_layout.h>
#include <libavutil/error.h>
#include <libavutil/frame.h>
#include <libavutil/mem.h>
}
#endif

Q_LOGGING_CATEGORY(lcAacEnc, "lsc.audio.aac")

namespace lsc::audio {

int AacAudioEncoder::sampleRateIndexFor(int sampleRate) {
    switch (sampleRate) {
        case 96000: return 0;
        case 88200: return 1;
        case 64000: return 2;
        case 48000: return 3;
        case 44100: return 4;
        case 32000: return 5;
        case 24000: return 6;
        case 22050: return 7;
        case 16000: return 8;
        case 12000: return 9;
        case 11025: return 10;
        case 8000: return 11;
        case 7350: return 12;
        default: return -1;
    }
}

qint64 AacAudioEncoder::samplesToUs(qint64 samples, int sampleRate) {
    if (sampleRate <= 0) return 0;
    return samples * 1000000LL / sampleRate;
}

QByteArray AacAudioEncoder::buildAdtsHeader(int payloadLen, int sampleRateIndex, int channels) {
    if (payloadLen < 0 || sampleRateIndex < 0 || sampleRateIndex > 12 || channels < 1 ||
        channels > 7) {
        return {};
    }
    const int frameLength = 7 + payloadLen;
    if (frameLength > 0x1FFF) return {};
    const int profile = 1;  // AAC-LC（audioObjectType 2 → profile 1）
    QByteArray h(7, Qt::Uninitialized);
    h[0] = char(0xFF);
    // sync low 4 bits (1111) | ID=0 (MPEG-4) | layer=00 | protection_absent=1 (无 CRC)
    h[1] = char(0xF1);
    h[2] = char(((profile & 0x3) << 6) | ((sampleRateIndex & 0xF) << 2) |
                ((channels >> 2) & 0x1));
    h[3] = char(((channels & 0x3) << 6) | ((frameLength >> 11) & 0x3));
    h[4] = char((frameLength >> 3) & 0xFF);
    h[5] = char(((frameLength & 0x7) << 5) | ((0x7FF >> 6) & 0x1F));
    h[6] = char(((0x7FF & 0x3F) << 2));
    return h;
}

#if LSC_WITH_FFMPEG

bool AacAudioEncoder::isSupported() {
    return avcodec_find_encoder(AV_CODEC_ID_AAC) != nullptr;
}

AacAudioEncoder::AacAudioEncoder() = default;
AacAudioEncoder::~AacAudioEncoder() { close(); }

bool AacAudioEncoder::open(int bitrateKbps, int sampleRate, int channels) {
    close();
    m_error.clear();
    const int rateIdx = sampleRateIndexFor(sampleRate);
    if (rateIdx < 0 || (channels != 1 && channels != 2)) {
        m_error = QStringLiteral("AAC 编码器仅支持标准采样率与单/双声道");
        return false;
    }
    bitrateKbps = std::clamp(bitrateKbps, 128, 192);
    const AVCodec* codec = avcodec_find_encoder(AV_CODEC_ID_AAC);
    if (!codec) {
        m_error = QStringLiteral("FFmpeg 无 aac 编码器");
        return false;
    }
    AVCodecContext* ctx = avcodec_alloc_context3(codec);
    if (!ctx) {
        m_error = QStringLiteral("avcodec_alloc_context3 失败");
        return false;
    }
    ctx->sample_rate = sampleRate;
    ctx->sample_fmt = AV_SAMPLE_FMT_FLTP;
    av_channel_layout_default(&ctx->ch_layout, channels);
    if (ctx->ch_layout.nb_channels != channels) {
        avcodec_free_context(&ctx);
        m_error = QStringLiteral("声道布局初始化失败");
        return false;
    }
    ctx->bit_rate = qint64(bitrateKbps) * 1000;
    ctx->time_base = AVRational{1, sampleRate};
    const int ret = avcodec_open2(ctx, codec, nullptr);
    if (ret < 0) {
        char buf[AV_ERROR_MAX_STRING_SIZE] = {0};
        av_strerror(ret, buf, sizeof(buf));
        m_error = QStringLiteral("avcodec_open2 失败: %1").arg(QString::fromUtf8(buf));
        avcodec_free_context(&ctx);
        return false;
    }
    if (ctx->sample_fmt != AV_SAMPLE_FMT_FLTP || ctx->frame_size <= 0) {
        m_error = QStringLiteral("AAC 编码器输出格式异常 fmt=%1 frame=%2")
                      .arg(int(ctx->sample_fmt))
                      .arg(ctx->frame_size);
        avcodec_free_context(&ctx);
        return false;
    }
    if (ctx->sample_rate != sampleRate || ctx->ch_layout.nb_channels != channels ||
        (ctx->profile != AV_PROFILE_UNKNOWN && ctx->profile != AV_PROFILE_AAC_LOW)) {
        m_error = QStringLiteral("AAC 编码器协商参数不符 sr=%1 ch=%2 profile=%3")
                      .arg(ctx->sample_rate)
                      .arg(ctx->ch_layout.nb_channels)
                      .arg(ctx->profile);
        avcodec_free_context(&ctx);
        return false;
    }
    AVFrame* frame = av_frame_alloc();
    AVPacket* packet = av_packet_alloc();
    if (!frame || !packet) {
        if (frame) av_frame_free(&frame);
        if (packet) av_packet_free(&packet);
        avcodec_free_context(&ctx);
        m_error = QStringLiteral("AVFrame/AVPacket 分配失败");
        return false;
    }
    frame->format = ctx->sample_fmt;
    frame->sample_rate = ctx->sample_rate;
    frame->nb_samples = ctx->frame_size;
    if (av_channel_layout_copy(&frame->ch_layout, &ctx->ch_layout) < 0 ||
        av_frame_get_buffer(frame, 0) < 0) {
        av_frame_free(&frame);
        av_packet_free(&packet);
        avcodec_free_context(&ctx);
        m_error = QStringLiteral("AVFrame 缓冲分配失败");
        return false;
    }
    m_ctx = ctx;
    m_frame = frame;
    m_packet = packet;
    m_frameSize = ctx->frame_size;
    m_sampleRate = sampleRate;
    m_sampleRateIndex = rateIdx;
    m_channels = channels;
    m_opened = true;
    resetPts();
    qCInfo(lcAacEnc) << "AAC 编码器就绪" << codec->name << "frameSize=" << m_frameSize
                     << "bitrateKbps=" << bitrateKbps << "sampleRate=" << sampleRate
                     << "channels=" << channels;
    return true;
}

void AacAudioEncoder::close() {
    if (m_frame) {
        av_frame_free(&m_frame);
        m_frame = nullptr;
    }
    if (m_packet) {
        av_packet_free(&m_packet);
        m_packet = nullptr;
    }
    if (m_ctx) {
        avcodec_free_context(&m_ctx);
        m_ctx = nullptr;
    }
    m_frameSize = 0;
    m_opened = false;
    m_buffer.clear();
    m_inputPts = 0;
    m_outputSamples = 0;
    m_lastPtsUs = 0;
}

bool AacAudioEncoder::encode(const float* interleavedStereo, int frames,
                             QVector<QByteArray>* adtsFrames) {
    return encode(interleavedStereo, frames, adtsFrames, nullptr);
}

bool AacAudioEncoder::encode(const float* interleavedStereo, int frames,
                             QVector<QByteArray>* adtsFrames, QVector<qint64>* ptsUsOut) {
    if (!m_opened) {
        m_error = QStringLiteral("AAC 编码器未打开");
        return false;
    }
    if (!adtsFrames) return false;
    if (frames <= 0) return true;
    if (!interleavedStereo) {
        m_error = QStringLiteral("AAC 输入指针为空");
        return false;
    }
    const int addSamples = frames * 2;
    const int oldSize = int(m_buffer.size());
    m_buffer.resize(oldSize + addSamples);
    std::memcpy(m_buffer.data() + oldSize, interleavedStereo, size_t(addSamples) * sizeof(float));

    const int totalFrames = int(m_buffer.size() / 2);
    int offset = 0;
    while (totalFrames - offset >= m_frameSize) {
        if (av_frame_make_writable(m_frame) < 0) {
            m_error = QStringLiteral("AVFrame 不可写");
            return false;
        }
        float* left = reinterpret_cast<float*>(m_frame->data[0]);
        float* right =
            (m_channels == 1) ? nullptr : reinterpret_cast<float*>(m_frame->data[1]);
        const float* src = m_buffer.constData() + size_t(offset) * 2;
        if (m_channels == 1) {
            for (int i = 0; i < m_frameSize; ++i) {
                left[i] = (src[i * 2] + src[i * 2 + 1]) * 0.5f;
            }
        } else {
            for (int i = 0; i < m_frameSize; ++i) {
                left[i] = src[i * 2];
                right[i] = src[i * 2 + 1];
            }
        }
        m_frame->pts = m_inputPts;
        m_inputPts += m_frameSize;

        int ret = avcodec_send_frame(m_ctx, m_frame);
        if (ret < 0) {
            char buf[AV_ERROR_MAX_STRING_SIZE] = {0};
            av_strerror(ret, buf, sizeof(buf));
            m_error = QStringLiteral("avcodec_send_frame 失败: %1").arg(QString::fromUtf8(buf));
            return false;
        }
        for (;;) {
            ret = avcodec_receive_packet(m_ctx, m_packet);
            if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) break;
            if (ret < 0) {
                char buf[AV_ERROR_MAX_STRING_SIZE] = {0};
                av_strerror(ret, buf, sizeof(buf));
                m_error =
                    QStringLiteral("avcodec_receive_packet 失败: %1").arg(QString::fromUtf8(buf));
                return false;
            }
            // FFmpeg 会把输出包 pts 调成含 priming 的内容时间轴（首包 = -initial_padding），
            // 直接采用即可补偿编码器延迟；counter 无论是否成功拼头都推进，避免错位。
            const qint64 baseSamples =
                (m_packet->pts != AV_NOPTS_VALUE) ? qint64(m_packet->pts) : m_outputSamples;
            const qint64 pts = samplesToUs(baseSamples, m_sampleRate);
            m_outputSamples = baseSamples + m_frameSize;
            m_lastPtsUs = pts;
            const QByteArray header = buildAdtsHeader(m_packet->size, m_sampleRateIndex, m_channels);
            if (!header.isEmpty()) {
                QByteArray adts = header;
                adts.append(reinterpret_cast<const char*>(m_packet->data), m_packet->size);
                adtsFrames->append(adts);
                if (ptsUsOut) ptsUsOut->append(pts);
            }
            av_packet_unref(m_packet);
        }
        offset += m_frameSize;
    }
    if (offset > 0) m_buffer.remove(0, offset * 2);
    return true;
}

qint64 AacAudioEncoder::nextPtsUs() const {
    return samplesToUs(m_outputSamples, m_sampleRate);
}

void AacAudioEncoder::resetPts() {
    m_buffer.clear();
    m_inputPts = 0;
    m_outputSamples = 0;
    m_lastPtsUs = 0;
}

#else  // !LSC_WITH_FFMPEG

bool AacAudioEncoder::isSupported() { return false; }

AacAudioEncoder::AacAudioEncoder() = default;
AacAudioEncoder::~AacAudioEncoder() = default;

bool AacAudioEncoder::open(int, int, int) {
    m_error = QStringLiteral("未启用 FFmpeg（LSC_WITH_FFMPEG=0）");
    return false;
}

void AacAudioEncoder::close() {
    m_frameSize = 0;
    m_opened = false;
    m_buffer.clear();
    m_inputPts = 0;
    m_outputSamples = 0;
    m_lastPtsUs = 0;
}

bool AacAudioEncoder::encode(const float*, int, QVector<QByteArray>*) {
    m_error = QStringLiteral("未启用 FFmpeg（LSC_WITH_FFMPEG=0）");
    return false;
}

bool AacAudioEncoder::encode(const float*, int, QVector<QByteArray>*, QVector<qint64>*) {
    m_error = QStringLiteral("未启用 FFmpeg（LSC_WITH_FFMPEG=0）");
    return false;
}

qint64 AacAudioEncoder::nextPtsUs() const { return 0; }
void AacAudioEncoder::resetPts() {
    m_buffer.clear();
    m_inputPts = 0;
    m_outputSamples = 0;
    m_lastPtsUs = 0;
}

#endif

}  // namespace lsc::audio
