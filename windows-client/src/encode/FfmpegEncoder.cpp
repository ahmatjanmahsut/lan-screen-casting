#include "FfmpegEncoder.h"
#include "encode/AnnexB.h"

#include <d3d11.h>
#include <dxgi.h>

#include <QDebug>
#include <QLoggingCategory>

#include <algorithm>
#include <cstring>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/error.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_d3d11va.h>
#include <libavutil/imgutils.h>
#include <libavutil/opt.h>
}

Q_LOGGING_CATEGORY(lcFfmpeg, "lsc.encode.ffmpeg")

namespace lsc {
namespace {

// AVCDecoderConfigurationRecord（extradata）→ Annex-B
QByteArray avccRecordToAnnexB(const QByteArray& extradata) {
    if (extradata.size() < 7 || quint8(extradata.at(0)) != 1) return {};
    const uchar* p = reinterpret_cast<const uchar*>(extradata.constData());
    const int numSps = p[5] & 0x1F;
    int offset = 6;
    QByteArray out;
    auto appendNal = [&out](const uchar* data, int len) {
        out.append(char(0));
        out.append(char(0));
        out.append(char(0));
        out.append(char(1));
        out.append(reinterpret_cast<const char*>(data), len);
    };
    for (int i = 0; i < numSps; ++i) {
        if (offset + 2 > extradata.size()) return {};
        const int len = (p[offset] << 8) | p[offset + 1];
        offset += 2;
        if (offset + len > extradata.size()) return {};
        appendNal(p + offset, len);
        offset += len;
    }
    if (offset >= extradata.size()) return out;
    const int numPps = p[offset++];
    for (int i = 0; i < numPps; ++i) {
        if (offset + 2 > extradata.size()) return {};
        const int len = (p[offset] << 8) | p[offset + 1];
        offset += 2;
        if (offset + len > extradata.size()) return {};
        appendNal(p + offset, len);
        offset += len;
    }
    return out;
}

}  // namespace

QStringList FfmpegEncoder::candidateNames(Codec codec, const QString& vendorHint) {
    QStringList names;
    const bool hevc = codec == Codec::H265;
    const QString v = vendorHint.toUpper();
    if (v == QLatin1String("NVIDIA")) {
        names << (hevc ? QStringLiteral("hevc_nvenc") : QStringLiteral("h264_nvenc"));
    } else if (v == QLatin1String("AMD")) {
        names << (hevc ? QStringLiteral("hevc_amf") : QStringLiteral("h264_amf"));
    } else if (v == QLatin1String("INTEL")) {
        names << (hevc ? QStringLiteral("hevc_qsv") : QStringLiteral("h264_qsv"));
    } else {
        names << (hevc ? QStringLiteral("hevc_nvenc") : QStringLiteral("h264_nvenc"));
        names << (hevc ? QStringLiteral("hevc_amf") : QStringLiteral("h264_amf"));
        names << (hevc ? QStringLiteral("hevc_qsv") : QStringLiteral("h264_qsv"));
    }
    // 软件兜底：分发版允许的 LGPL 编码器
    if (!hevc) {
        names << QStringLiteral("libopenh264");
        names << QStringLiteral("h264_mf");
    }
    return names;
}

bool FfmpegEncoder::isBuilt() { return true; }

QString FfmpegEncoder::presetForEncoder(const QString& encoderName, quint8 quality) {
    // 预设必须按编码器分支设置，不能把 NVENC 的 p1..p7 套到 AMF/QSV 上：
    //   - NVENC：p1（最快）…p7（最慢）；
    //   - AMF（h264_amf/hevc_amf）：只接受 speed / balanced / quality；
    //   - QSV（h264_qsv/hevc_qsv）：veryfast/faster/fast/medium/slow/slower/veryslow；
    //   - 软件编码器（libopenh264、h264_mf 等）没有 preset 选项。
    if (encoderName.contains(QLatin1String("nvenc"))) {
        return QStringLiteral("p1");  // 低延迟串流固定用最快预设（与既有行为一致）
    }
    if (encoderName.contains(QLatin1String("amf"))) {
        if (quality >= 4) return QStringLiteral("quality");
        if (quality >= 2) return QStringLiteral("balanced");
        return QStringLiteral("speed");
    }
    if (encoderName.contains(QLatin1String("qsv"))) {
        return QStringLiteral("veryfast");
    }
    return {};
}

FfmpegEncoder::FfmpegEncoder() = default;
FfmpegEncoder::~FfmpegEncoder() { close(); }

bool FfmpegEncoder::open(const EncoderConfig& config, ID3D11Device* device) {
    close();
    m_config = config;
    m_config.codec = config.codec == Codec::Auto ? Codec::H264 : config.codec;

    QString vendorHint;
    if (device) {
        m_device = device;
        device->AddRef();
        device->GetImmediateContext(&m_context);
        IDXGIDevice* dxgiDev = nullptr;
        if (SUCCEEDED(device->QueryInterface(__uuidof(IDXGIDevice),
                                              reinterpret_cast<void**>(&dxgiDev))) &&
            dxgiDev) {
            IDXGIAdapter* adapter = nullptr;
            if (SUCCEEDED(dxgiDev->GetAdapter(&adapter)) && adapter) {
                DXGI_ADAPTER_DESC desc{};
                if (SUCCEEDED(adapter->GetDesc(&desc))) {
                    const QString vendor = QString::fromWCharArray(desc.Description);
                    if (desc.VendorId == 0x10DE) vendorHint = QStringLiteral("NVIDIA");
                    else if (desc.VendorId == 0x1002 || desc.VendorId == 0x1022)
                        vendorHint = QStringLiteral("AMD");
                    else if (desc.VendorId == 0x8086) vendorHint = QStringLiteral("Intel");
                    qCInfo(lcFfmpeg) << "FFmpeg 后端选择，GPU:" << vendor;
                }
                adapter->Release();
            }
            dxgiDev->Release();
        }
    }

    QStringList tried;
    for (const QString& name : candidateNames(m_config.codec, vendorHint)) {
        tried << name;
        if (openCodec(name, device)) {
            m_info.backend = QStringLiteral("FFmpeg/") + name;
            m_info.name = name;
            m_info.hardware = name.contains(QStringLiteral("nvenc")) ||
                              name.contains(QStringLiteral("amf")) ||
                              name.contains(QStringLiteral("qsv"));
            m_info.codec = m_config.codec;
            m_capacity.backend = m_info.backend;
            m_capacity.hardware = m_info.hardware;
            m_capacity.maxSessions = m_info.hardware ? 2 : 1;
            m_capacity.maxWidth = m_config.width;
            m_capacity.maxHeight = m_config.height;
            m_capacity.maxFps = m_config.fps;
            m_capacity.hevc = m_config.codec == Codec::H265;
            m_open = true;
            qCInfo(lcFfmpeg) << "打开 FFmpeg 编码器" << name << m_config.width << "x"
                             << m_config.height;
            return true;
        }
    }
    m_error = QStringLiteral("FFmpeg 编码器不可用：%1").arg(tried.join(QStringLiteral(", ")));
    close();
    return false;
}

bool FfmpegEncoder::openCodec(const QString& name, ID3D11Device* device) {
    const AVCodec* codec = avcodec_find_encoder_by_name(name.toLatin1().constData());
    if (!codec) return false;

    m_ctx = avcodec_alloc_context3(codec);
    if (!m_ctx) return false;
    m_codec = codec;

    m_ctx->width = m_config.width;
    m_ctx->height = m_config.height;
    m_ctx->time_base = AVRational{1, m_config.fps};
    m_ctx->framerate = AVRational{m_config.fps, 1};
    m_ctx->bit_rate = m_config.bitrateKbps * 1000;
    m_ctx->rc_max_rate = m_ctx->bit_rate;
    m_ctx->rc_buffer_size = int(m_ctx->bit_rate / 2);
    m_ctx->gop_size = m_config.gopFrames();
    m_ctx->max_b_frames = 0;
    m_ctx->flags |= AV_CODEC_FLAG_LOW_DELAY;
    m_ctx->thread_count = 1;

    // 低延迟/码控参数（不同后端接受不同键名，失败不致命）
    const QString preset = presetForEncoder(name, m_config.quality);
    if (!preset.isEmpty()) {
        const QByteArray presetUtf8 = preset.toLatin1();
        if (av_opt_set(m_ctx->priv_data, "preset", presetUtf8.constData(), 0) < 0) {
            qCDebug(lcFfmpeg) << "编码器" << name << "不接受 preset" << preset;
        }
    }
    av_opt_set(m_ctx->priv_data, "rc", m_config.rc == RateControl::CBR ? "cbr" : "vbr", 0);
    av_opt_set(m_ctx->priv_data, "zerolatency", "1", 0);
    av_opt_set(m_ctx->priv_data, "delay", "0", 0);
    // 强制 IDR：硬件编码器的“强制 I 帧”默认往往只是非 IDR 的 I 帧
    // （AMF forced_idr=0、NVENC forced-idr=0），没有 SPS/PPS 的前导 IDR，TV 无法从该帧起解码，
    // 表现为 KEYFRAME_REQ 之后依然黑屏。按后端打开 forced IDR；未知键名忽略，不影响软件编码器。
    for (const char* key : {"forced_idr", "forced-idr"}) {
        if (av_opt_set(m_ctx->priv_data, key, "1", 0) >= 0) {
            qCDebug(lcFfmpeg) << "编码器" << name << "启用强制 IDR 选项" << key;
        }
    }

    if (device && setupHardwareFrames(device)) {
        m_useHwFrames = true;
    } else {
        m_ctx->pix_fmt = AV_PIX_FMT_NV12;
        m_useHwFrames = false;
    }

    int ret = avcodec_open2(m_ctx, codec, nullptr);
    if (ret < 0) {
        char err[AV_ERROR_MAX_STRING_SIZE] = {0};
        av_strerror(ret, err, sizeof(err));
        qCWarning(lcFfmpeg) << "avcodec_open2 失败" << name << err;
        avcodec_free_context(&m_ctx);
        av_buffer_unref(&m_hwFrames);
        av_buffer_unref(&m_hwDevice);
        m_codec = nullptr;
        return false;
    }

    m_frame = av_frame_alloc();
    m_packet = av_packet_alloc();
    if (!m_frame || !m_packet) return false;

    if (m_ctx->extradata && m_ctx->extradata_size > 0) {
        const QByteArray ext(reinterpret_cast<const char*>(m_ctx->extradata), m_ctx->extradata_size);
        m_configData = codec::isAnnexB(ext) ? ext : avccRecordToAnnexB(ext);
    }
    return true;
}

bool FfmpegEncoder::setupHardwareFrames(ID3D11Device* device) {
    m_hwDevice = av_hwdevice_ctx_alloc(AV_HWDEVICE_TYPE_D3D11VA);
    if (!m_hwDevice) return false;
    auto* devCtx = reinterpret_cast<AVHWDeviceContext*>(m_hwDevice->data);
    auto* d3d11Ctx = reinterpret_cast<AVD3D11VADeviceContext*>(devCtx->hwctx);
    d3d11Ctx->device = device;
    device->AddRef();
    if (av_hwdevice_ctx_init(m_hwDevice) < 0) {
        av_buffer_unref(&m_hwDevice);
        return false;
    }
    m_ctx->hw_device_ctx = av_buffer_ref(m_hwDevice);

    m_hwFrames = av_hwframe_ctx_alloc(m_hwDevice);
    if (!m_hwFrames) return false;
    auto* framesCtx = reinterpret_cast<AVHWFramesContext*>(m_hwFrames->data);
    framesCtx->format = AV_PIX_FMT_D3D11;
    framesCtx->sw_format = AV_PIX_FMT_NV12;
    framesCtx->width = m_config.width;
    framesCtx->height = m_config.height;
    framesCtx->initial_pool_size = 4;
    if (av_hwframe_ctx_init(m_hwFrames) < 0) {
        av_buffer_unref(&m_hwFrames);
        return false;
    }
    m_ctx->hw_frames_ctx = av_buffer_ref(m_hwFrames);
    m_ctx->pix_fmt = AV_PIX_FMT_D3D11;
    return true;
}

bool FfmpegEncoder::uploadCpuFrame(ID3D11Texture2D* texture, AVFrame* frame) {
    if (!m_context) return false;
    if (!m_staging) {
        D3D11_TEXTURE2D_DESC desc{};
        texture->GetDesc(&desc);
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        desc.MiscFlags = 0;
        if (FAILED(m_device->CreateTexture2D(&desc, nullptr, &m_staging))) return false;
    }
    m_context->CopyResource(m_staging, texture);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(m_context->Map(m_staging, 0, D3D11_MAP_READ, 0, &mapped))) return false;
    const int w = m_config.width;
    const int h = m_config.height;
    const uchar* src = reinterpret_cast<const uchar*>(mapped.pData);
    for (int y = 0; y < h; ++y) {
        std::memcpy(frame->data[0] + y * frame->linesize[0], src + y * mapped.RowPitch, size_t(w));
    }
    const uchar* uvSrc = src + size_t(mapped.RowPitch) * h;
    for (int y = 0; y < h / 2; ++y) {
        std::memcpy(frame->data[1] + y * frame->linesize[1], uvSrc + y * mapped.RowPitch, size_t(w));
    }
    m_context->Unmap(m_staging, 0);
    return true;
}

// GDI 采集直出的 CPU NV12（Y 平面 w*h + 交织 UV 平面 w*h/2，行 stride == width）直接
// 包装成 AVFrame 交给编码器：不做 sws_scale，不经 D3D 往返，也不另拷一份。Y/UV 指针
// 指向 frame.nv12 内部，有效期覆盖到 avcodec_send_frame 返回（同一调用内同步消费）。
bool FfmpegEncoder::wrapCpuNv12Frame(const QByteArray& nv12) {
    const int w = m_config.width;
    const int h = m_config.height;
    if (w <= 0 || h <= 0 || nv12.size() < qsizetype(w) * h * 3 / 2) {
        m_error = QStringLiteral("CPU NV12 帧数据不完整");
        return false;
    }
    uint8_t* base = const_cast<uint8_t*>(reinterpret_cast<const uint8_t*>(nv12.constData()));
    m_frame->format = AV_PIX_FMT_NV12;
    m_frame->width = w;
    m_frame->height = h;
    m_frame->data[0] = base;                    // Y 平面
    m_frame->data[1] = base + size_t(w) * h;    // UV 交织平面
    m_frame->data[2] = nullptr;
    m_frame->data[3] = nullptr;
    m_frame->linesize[0] = w;                   // Y 行 stride == width（采集直出无填充）
    m_frame->linesize[1] = w;                   // UV 交织行 stride == width
    m_frame->linesize[2] = 0;
    m_frame->linesize[3] = 0;
    m_frame->buf[0] = nullptr;                  // 无人持有引用：send_frame 同步消费后即失效
    m_frame->buf[1] = nullptr;
    m_frame->extended_data = m_frame->data;
    return true;
}

// CPU NV12 → 硬件帧上下文（pix_fmt=D3D11 时 avcodec_send_frame 只收硬件帧）：
// 取一个硬件池帧，整帧单次上传（av_hwframe_transfer_data 内部走 DXGI 拷贝，
// 不经过 CPU 像素着色）。
bool FfmpegEncoder::uploadCpuNv12ToHardware(const QByteArray& nv12) {
    const int w = m_config.width;
    const int h = m_config.height;
    if (w <= 0 || h <= 0 || nv12.size() < qsizetype(w) * h * 3 / 2) {
        m_error = QStringLiteral("CPU NV12 帧数据不完整");
        return false;
    }
    if (!m_swFrame) {
        m_swFrame = av_frame_alloc();
        if (!m_swFrame) return false;
    }
    av_frame_unref(m_swFrame);
    m_swFrame->format = AV_PIX_FMT_NV12;
    m_swFrame->width = w;
    m_swFrame->height = h;
    // 采集侧 stride == width，紧密排列；拷入中转帧（FFmpeg 需要可引用的 buffer）
    if (av_frame_get_buffer(m_swFrame, 32) < 0) {
        m_error = QStringLiteral("分配 NV12 帧缓冲失败");
        return false;
    }
    const uchar* src = reinterpret_cast<const uchar*>(nv12.constData());
    for (int y = 0; y < h; ++y) {
        std::memcpy(m_swFrame->data[0] + size_t(y) * m_swFrame->linesize[0],
                    src + size_t(y) * w, size_t(w));
    }
    const uchar* uvSrc = src + size_t(w) * h;
    for (int y = 0; y < h / 2; ++y) {
        std::memcpy(m_swFrame->data[1] + size_t(y) * m_swFrame->linesize[1],
                    uvSrc + size_t(y) * w, size_t(w));
    }
    if (av_hwframe_get_buffer(m_hwFrames, m_frame, 0) < 0) {
        m_error = QStringLiteral("获取硬件帧失败");
        return false;
    }
    if (av_hwframe_transfer_data(m_frame, m_swFrame, 0) < 0) {
        m_error = QStringLiteral("CPU NV12 → 硬件帧上传失败");
        return false;
    }
    return true;
}

bool FfmpegEncoder::submit(const CapturedFrame& frame, bool forceKeyframe) {
    if (!m_open || !m_ctx) return false;
    if (forceKeyframe) m_needKeyframe = true;

    av_frame_unref(m_frame);
    if (frame.cpuNv12) {
        // CPU NV12 内存输入：软件路径（pix_fmt=NV12）直接包装采集缓冲送入
        // avcodec_send_frame（无 sws_scale、无 staging 纹理往返、无整帧拷贝）。
        // 硬件帧上下文路径（pix_fmt=D3D11）需要单次 GPU 上传。
        if (m_useHwFrames) {
            if (!uploadCpuNv12ToHardware(frame.nv12)) return false;
        } else if (!wrapCpuNv12Frame(frame.nv12)) {
            return false;
        }
    } else if (m_useHwFrames) {
        if (!frame.texture) return false;
        m_frame->format = AV_PIX_FMT_D3D11;
        m_frame->width = m_config.width;
        m_frame->height = m_config.height;
        m_frame->hw_frames_ctx = av_buffer_ref(m_hwFrames);
        m_frame->data[0] = reinterpret_cast<uint8_t*>(frame.texture.get());
        m_frame->data[1] = nullptr;
    } else {
        if (!frame.texture) return false;
        m_frame->format = AV_PIX_FMT_NV12;
        m_frame->width = m_config.width;
        m_frame->height = m_config.height;
        if (av_frame_get_buffer(m_frame, 32) < 0) return false;
        if (!uploadCpuFrame(frame.texture.get(), m_frame)) return false;
    }
    m_frame->pts = m_ptsCounter++;

    if (m_needKeyframe) {
        m_frame->pict_type = AV_PICTURE_TYPE_I;
        m_needKeyframe = false;
    }

    int ret = avcodec_send_frame(m_ctx, m_frame);
    if (ret < 0) {
        char err[AV_ERROR_MAX_STRING_SIZE] = {0};
        av_strerror(ret, err, sizeof(err));
        m_error = QStringLiteral("avcodec_send_frame: %1").arg(QString::fromLatin1(err));
        return false;
    }
    return receivePackets();
}

bool FfmpegEncoder::receivePackets() {
    for (;;) {
        int ret = avcodec_receive_packet(m_ctx, m_packet);
        if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) return true;
        if (ret < 0) {
            char err[AV_ERROR_MAX_STRING_SIZE] = {0};
            av_strerror(ret, err, sizeof(err));
            m_error = QStringLiteral("avcodec_receive_packet: %1").arg(QString::fromLatin1(err));
            return false;
        }
        const QByteArray bitstream(reinterpret_cast<const char*>(m_packet->data), m_packet->size);
        const QVector<QByteArray> nals = codec::splitNalUnits(bitstream);
        const bool isKey = (m_packet->flags & AV_PKT_FLAG_KEY) != 0 ||
                           codec::accessUnitIsKeyframe(m_config.codec, nals);
        const QByteArray cfg = codec::extractConfig(m_config.codec, nals);
        if (!cfg.isEmpty() && (cfg != m_configData || !m_configSent)) {
            m_configData = cfg;
            m_configSent = true;
            if (m_output) {
                EncodedPacket p;
                p.config = cfg;
                p.configPacket = true;
                p.keyframe = true;
                p.codec = m_config.codec;
                p.width = m_config.width;
                p.height = m_config.height;
                m_output(p);
            }
        }
        EncodedPacket p;
        p.data = codec::joinAnnexB(nals);
        p.keyframe = isKey;
        p.codec = m_config.codec;
        p.width = m_config.width;
        p.height = m_config.height;
        p.ptsUs = m_packet->pts * 1000000LL / std::max(1, m_config.fps);
        p.frameId = quint64(m_packet->pts);
        if (m_output) m_output(p);
        av_packet_unref(m_packet);
    }
}

void FfmpegEncoder::emitConfigIfNeeded() {
    if (m_configSent || m_configData.isEmpty()) return;
    if (!m_output) return;
    EncodedPacket p;
    p.config = m_configData;
    p.configPacket = true;
    p.keyframe = true;
    p.codec = m_config.codec;
    p.width = m_config.width;
    p.height = m_config.height;
    m_configSent = true;
    m_output(p);
}

bool FfmpegEncoder::setBitrate(quint32 kbps) {
    if (!m_ctx) return false;
    m_ctx->bit_rate = kbps * 1000;
    m_ctx->rc_max_rate = m_ctx->bit_rate;
    return true;
}

void FfmpegEncoder::requestKeyframe() { m_needKeyframe = true; }

void FfmpegEncoder::pump() { if (m_open) receivePackets(); }

void FfmpegEncoder::close() {
    if (m_frame) av_frame_free(&m_frame);
    if (m_swFrame) av_frame_free(&m_swFrame);
    if (m_packet) av_packet_free(&m_packet);
    if (m_ctx) avcodec_free_context(&m_ctx);
    av_buffer_unref(&m_hwFrames);
    av_buffer_unref(&m_hwDevice);
    if (m_staging) {
        m_staging->Release();
        m_staging = nullptr;
    }
    if (m_context) {
        m_context->Release();
        m_context = nullptr;
    }
    if (m_device) {
        m_device->Release();
        m_device = nullptr;
    }
    m_codec = nullptr;
    m_open = false;
}

}  // namespace lsc
