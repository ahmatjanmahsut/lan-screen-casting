#include "audio/OpusAudioEncoder.h"

#include <QDebug>
#include <QLoggingCategory>

#include <cstring>

#if LSC_WITH_FFMPEG
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
#include <libavutil/dict.h>
#include <libavutil/error.h>
#include <libavutil/frame.h>
#include <libavutil/mem.h>
}
#endif

Q_LOGGING_CATEGORY(lcOpusEnc, "lsc.audio.encoder")

namespace lsc::audio {

#if LSC_WITH_FFMPEG

bool OpusAudioEncoder::isSupported() {
    return avcodec_find_encoder(AV_CODEC_ID_OPUS) != nullptr;
}

OpusAudioEncoder::OpusAudioEncoder() = default;
OpusAudioEncoder::~OpusAudioEncoder() { close(); }

bool OpusAudioEncoder::open(int bitrateKbps, int sampleRate, int channels) {
    close();
    m_error.clear();
    if (sampleRate != 48000 || (channels != 1 && channels != 2)) {
        m_error = QStringLiteral("Opus 编码器仅支持 48kHz 单/双声道");
        return false;
    }
    const AVCodec* codec = avcodec_find_encoder(AV_CODEC_ID_OPUS);
    if (!codec) {
        m_error = QStringLiteral("FFmpeg 无 opus 编码器");
        return false;
    }
    AVCodecContext* ctx = avcodec_alloc_context3(codec);
    if (!ctx) {
        m_error = QStringLiteral("avcodec_alloc_context3 失败");
        return false;
    }
    ctx->sample_rate = 48000;
    ctx->sample_fmt = AV_SAMPLE_FMT_FLTP;
    av_channel_layout_default(&ctx->ch_layout, channels);
    if (ctx->ch_layout.nb_channels != channels) {
        avcodec_free_context(&ctx);
        m_error = QStringLiteral("声道布局初始化失败");
        return false;
    }
    ctx->bit_rate = qint64(bitrateKbps) * 1000;
    ctx->time_base = AVRational{1, 48000};
    // 原生 opus 编码器标记为 experimental：必须显式放行（否则 avcodec_open2 拒绝）
    ctx->strict_std_compliance = FF_COMPLIANCE_EXPERIMENTAL;
    // 低延迟：默认 lookahead 360ms（OPUS_MAX_LOOKAHEAD）会把音频延迟 0.3s+ 对不上口型。
    // opus_delay=20ms 使 psy 只保留 1 个 20ms 步进（帧长仍为 960）。
    AVDictionary* opts = nullptr;
    av_dict_set(&opts, "opus_delay", "20", 0);
    const int ret = avcodec_open2(ctx, codec, &opts);
    av_dict_free(&opts);
    if (ret < 0) {
        char buf[AV_ERROR_MAX_STRING_SIZE] = {0};
        av_strerror(ret, buf, sizeof(buf));
        m_error = QStringLiteral("avcodec_open2 失败: %1").arg(QString::fromUtf8(buf));
        avcodec_free_context(&ctx);
        return false;
    }
    if (ctx->sample_fmt != AV_SAMPLE_FMT_FLTP || ctx->frame_size <= 0) {
        m_error = QStringLiteral("Opus 编码器输出格式异常 fmt=%1 frame=%2")
                      .arg(int(ctx->sample_fmt))
                      .arg(ctx->frame_size);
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
    m_channels = channels;
    m_nextPts = 0;
    m_opened = true;
    qCInfo(lcOpusEnc) << "Opus 编码器就绪" << codec->name << "frameSize=" << m_frameSize
                      << "bitrateKbps=" << bitrateKbps << "channels=" << channels;
    return true;
}

void OpusAudioEncoder::close() {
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
    m_nextPts = 0;
}

bool OpusAudioEncoder::encode(const float* interleaved, int frames, QVector<QByteArray>* packets) {
    if (!m_opened || !interleaved || !packets) return false;
    if (frames != m_frameSize) {
        m_error = QStringLiteral("音频帧长度不匹配 %1 != %2").arg(frames).arg(m_frameSize);
        return false;
    }
    if (av_frame_make_writable(m_frame) < 0) {
        m_error = QStringLiteral("AVFrame 不可写");
        return false;
    }
    // FLTP：data[0]=左（或单声道），data[1]=右
    float* left = reinterpret_cast<float*>(m_frame->data[0]);
    if (m_channels == 1) {
        for (int i = 0; i < frames; ++i) left[i] = interleaved[i];
    } else {
        float* right = reinterpret_cast<float*>(m_frame->data[1]);
        for (int i = 0; i < frames; ++i) {
            left[i] = interleaved[i * 2];
            right[i] = interleaved[i * 2 + 1];
        }
    }
    m_frame->pts = m_nextPts;
    m_nextPts += frames;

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
            m_error = QStringLiteral("avcodec_receive_packet 失败: %1").arg(QString::fromUtf8(buf));
            return false;
        }
        packets->append(QByteArray(reinterpret_cast<const char*>(m_packet->data), m_packet->size));
        av_packet_unref(m_packet);
    }
    return true;
}

#else  // !LSC_WITH_FFMPEG

bool OpusAudioEncoder::isSupported() { return false; }
OpusAudioEncoder::OpusAudioEncoder() = default;
OpusAudioEncoder::~OpusAudioEncoder() = default;
bool OpusAudioEncoder::open(int, int, int) {
    m_error = QStringLiteral("未启用 FFmpeg（LSC_WITH_FFMPEG=0）");
    return false;
}
void OpusAudioEncoder::close() {}
bool OpusAudioEncoder::encode(const float*, int, QVector<QByteArray>*) { return false; }

#endif

}  // namespace lsc::audio
