#pragma once
// 编码器抽象（对应架构 §2 的 IEncoder 契约）
//
// 后端实现：
//   - MfEncoder：Media Foundation 硬件 MFT（NVIDIA NVENC / AMD AMF / Intel QSV 驱动注册的
//     H.264/HEVC 编码 MFT）+ 微软软件编码 MFT 兜底。零第三方依赖，Windows 原生。
//   - FfmpegEncoder：FFmpeg 的 h264_nvenc/h264_amf/h264_qsv 等后端（按架构首选方案，
//     仅当构建时检测到 FFmpeg 才编译）。
// 两者都接受采集线程的 NV12 纹理（同一 D3D11 device，零拷贝）。

#include "capture/CaptureTypes.h"
#include "core/Types.h"

#include <QByteArray>
#include <QString>

#include <functional>

namespace lsc {

enum class EncoderBackend : quint8 { Auto = 0, MediaFoundation = 1, Ffmpeg = 2 };

struct EncoderConfig {
    Codec codec = Codec::H264;
    int width = 1920;
    int height = 1080;
    int fps = 60;
    quint32 bitrateKbps = 16000;
    quint16 gopMs = 2000;
    RateControl rc = RateControl::CBR;
    quint8 quality = 3;
    bool lowLatency = true;
    // 时间驱动 IDR 间隔（墙钟，与 fps 无关）：桌面静止时 fps 会降到 2，
    // 帧数 GOP（gopFrames）会拉长到几十秒，丢一个 IDR 就长时间黑屏。
    // EncoderWorker 按此间隔强制 IDR；0 或未设置时取默认 1000ms。
    quint16 keyframeIntervalMs = 1000;

    int gopFrames() const { return std::max(1, int((quint64(fps) * gopMs) / 1000)); }
};

struct EncodedPacket {
    QByteArray data;      // Annex-B 访问单元（不含 config 参数集时也可含）
    QByteArray config;    // 仅 configPacket 携带：VPS/SPS/PPS（Annex-B）
    bool keyframe = false;
    bool configPacket = false;
    qint64 ptsUs = 0;
    quint64 frameId = 0;
    int width = 0;
    int height = 0;
    Codec codec = Codec::H264;
    quint32 encodeMs = 0;
};

struct EncoderInfo {
    QString backend;   // "MF/NVENC"、"MF/AMF"、"MF/QSV"、"MF-SW"、"FFmpeg/h264_nvenc"
    QString name;      // MFT friendly name 或 codec 名
    bool hardware = false;
    bool zeroCopy = true;
    Codec codec = Codec::H264;
};

class IEncoder {
public:
    virtual ~IEncoder() = default;

    virtual bool open(const EncoderConfig& config, ID3D11Device* device) = 0;
    virtual void close() = 0;

    // 提交一帧 NV12：DXGI 路径为 frame.texture（GPU 纹理）；
    // GDI 路径为 frame.nv12 + cpuNv12=true（CPU 缓冲，stride == width）。
    // forceKeyframe 用于 GOP 起点/恢复/重配。
    virtual bool submit(const CapturedFrame& frame, bool forceKeyframe) = 0;

    virtual bool setBitrate(quint32 kbps) = 0;
    virtual void requestKeyframe() = 0;

    /** 最近一次提取的参数集（Annex-B：H.265 VPS/SPS/PPS、H.264 SPS/PPS）；无则空。KEYFRAME_REQ 重发 CONFIG 用 */
    virtual QByteArray configData() const { return {}; }

    virtual EncoderInfo info() const = 0;
    virtual QString lastError() const = 0;
    virtual EncoderCapacity capacity() const = 0;

    virtual void setOutput(std::function<void(const EncodedPacket&)> cb) = 0;

    // 处理编码器内部事件/输出（异步 MFT 需要周期性调用；无输出时安全）
    virtual void pump() {}
};

}  // namespace lsc
