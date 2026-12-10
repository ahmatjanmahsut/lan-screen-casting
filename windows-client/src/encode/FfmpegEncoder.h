#pragma once
// FFmpeg 编码后端（架构首选方案：vcpkg ffmpeg[nvcodec,amf,qsv]）
//
// 仅当 CMake 检测到 FFmpeg 开发包时编译（LSC_WITH_FFMPEG）。
// 通过 avcodec_find_encoder_by_name 选择 h264_nvenc / h264_amf / h264_qsv / hevc_*，
// 优先 D3D11 零拷贝（AV_PIX_FMT_D3D11），失败回退 NV12 CPU 上传。
//
// 许可说明：分发版只启用 LGPL 特性 + OpenH264（libopenh264）；x264/x265 仅内部 GPL 构建。
// 本文件不直接引用 x264/x265。

#include "encode/IEncoder.h"

#include <QString>
#include <QStringList>
#include <QVector>

struct AVCodecContext;
struct AVFrame;
struct AVPacket;
struct AVBufferRef;
struct AVDictionary;
struct AVCodec;

namespace lsc {

class FfmpegEncoder : public IEncoder {
public:
    FfmpegEncoder();
    ~FfmpegEncoder() override;

    // 本机可用的 FFmpeg 编码器名（按厂商偏好排序）
    static QStringList candidateNames(Codec codec, const QString& vendorHint);
    static bool isBuilt();

    // 按编码器分支选择 preset 名（NVENC: p1/p3..；AMF: speed/balanced/quality；
    // QSV: veryfast…；软件编码器返回空，表示不设置）。
    static QString presetForEncoder(const QString& encoderName, quint8 quality);

    bool open(const EncoderConfig& config, ID3D11Device* device) override;
    void close() override;
    bool submit(const CapturedFrame& frame, bool forceKeyframe) override;
    bool setBitrate(quint32 kbps) override;
    void requestKeyframe() override;
    QByteArray configData() const override { return m_configData; }
    void pump() override;

    EncoderInfo info() const override { return m_info; }
    QString lastError() const override { return m_error; }
    EncoderCapacity capacity() const override { return m_capacity; }
    void setOutput(std::function<void(const EncodedPacket&)> cb) override { m_output = std::move(cb); }

private:
    bool openCodec(const QString& name, ID3D11Device* device);
    bool setupHardwareFrames(ID3D11Device* device);
    bool uploadCpuFrame(ID3D11Texture2D* texture, AVFrame* frame);
    // CPU NV12 零拷贝包装（软件路径）：不拷贝，直接把采集直出的 frame.nv12
    // （stride == width）包成 AVFrame 送入 send_frame（无 sws_scale、无 D3D 往返）。
    bool wrapCpuNv12Frame(const QByteArray& nv12);
    // CPU NV12 硬件路径：单次 av_hwframe_transfer_data 上传（无着色器往返）。
    bool uploadCpuNv12ToHardware(const QByteArray& nv12);
    bool receivePackets();
    void emitConfigIfNeeded();

    AVCodecContext* m_ctx = nullptr;
    const AVCodec* m_codec = nullptr;
    AVFrame* m_frame = nullptr;
    AVFrame* m_swFrame = nullptr;  // CPU NV12 中转帧（硬件帧上下文的单次上传源）
    AVPacket* m_packet = nullptr;
    AVBufferRef* m_hwDevice = nullptr;
    AVBufferRef* m_hwFrames = nullptr;
    ID3D11Device* m_device = nullptr;
    ID3D11DeviceContext* m_context = nullptr;
    ID3D11Texture2D* m_staging = nullptr;
    bool m_useHwFrames = false;

    EncoderConfig m_config;
    EncoderInfo m_info;
    EncoderCapacity m_capacity;
    QString m_error;
    std::function<void(const EncodedPacket&)> m_output;

    QByteArray m_configData;
    bool m_configSent = false;
    bool m_needKeyframe = false;
    qint64 m_ptsCounter = 0;
    bool m_open = false;
};

}  // namespace lsc
