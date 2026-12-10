#pragma once
// Media Foundation 硬件编码 MFT 封装
//
// 覆盖 NVIDIA NVENC / AMD AMF / Intel QSV：这三家在 Windows 上都会注册
// MFT_CATEGORY_VIDEO_ENCODER 的 H.264/HEVC 编码器（MF_TRANSFORM_ASYNC / D3D11 aware），
// 因此无需分别链接三家 SDK。微软自带的 "Microsoft H264 Video Encoder MFT" 作为软件兜底。
//
// 零拷贝路径：MFCreateDXGISurfaceBuffer 包装采集线程的 NV12 纹理 → IMFSample → ProcessInput。

#include "encode/IEncoder.h"

#include <QByteArray>
#include <QQueue>
#include <QString>
#include <QVector>

struct IMFActivate;
struct IMFTransform;
struct IMFMediaEventGenerator;
struct IMFSample;

namespace lsc {

struct MfEncoderCandidate {
    QString name;
    QString backend;    // NVENC / AMF / QSV / SW
    bool hardware = false;
    bool async = false;
    bool d3d11Aware = false;
};

class MfEncoder : public IEncoder {
public:
    MfEncoder();
    ~MfEncoder() override;

    // 枚举本机可用的 H.264/HEVC 编码 MFT（hardwareOnly=false 包含软件 MFT）。
    static QVector<MfEncoderCandidate> enumerate(Codec codec, bool hardwareOnly);
    // 按厂商名过滤（NVIDIA/AMD/Intel），vendorHint 为空则不过滤。
    static QVector<MfEncoderCandidate> enumerateForVendor(Codec codec, const QString& vendorHint,
                                                          bool hardwareOnly);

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

    // 指定候选序号（-1 表示自动选择符合厂商的第一个）
    void setCandidateIndex(int index) { m_candidateIndex = index; }
    // 厂商偏好（NVIDIA/AMD/Intel），空表示不限制
    void setVendorHint(const QString& vendor) { m_vendorHint = vendor; }
    QString vendorHint() const { return m_vendorHint; }
    // 硬约束：true 时只尝试硬件候选，绝不回退软件 MFT（H.265 专用，D2）
    void setRequireHardware(bool on) { m_requireHardware = on; }
    bool requireHardware() const { return m_requireHardware; }

private:
    // 单个候选的完整初始化（ActivateObject → 事件/属性 → D3D 设备管理器 →
    // configureTransform → applyCodecApi）。函数体内用 SEH 把厂商运行库的访问冲突
    // 降级为失败返回值；MSVC 禁止在含 C++ 析构对象的函数里用 __try，故只用裸指针/POD。
    // exceptionCode 非 0 表示发生 SEH 异常；failStage 带回失败阶段；
    // d3dManagerRejected 表示 SET_D3D_MANAGER 被驱动拒绝；resetDeviceHr 带回 ResetDevice 错误。
    // cpuFallback=true：跳过 D3D 设备管理器，输入按系统内存 NV12 协商
    // （SET_D3D_MANAGER 访问冲突后同候选重试用，"H264 Encoder MFT" 可接受）。
    __declspec(noinline) HRESULT tryInitCandidate(IMFActivate* activate, ID3D11Device* device,
                                                 bool async, bool d3d11Aware, bool cpuFallback,
                                                 DWORD* exceptionCode, int* failStage,
                                                 bool* d3dManagerRejected, DWORD* resetDeviceHr);
    bool configureTransform();
    bool applyCodecApi();
    bool pumpOnce(int waitMs);
    bool deliverSample(void* sample);
    void handleStreamChange();
    // 读输出媒体类型的 MF_MT_MPEG_SEQUENCE_HEADER 并转 Annex-B（微软 HEVC/H.264 MFT
    // 只把 VPS/SPS/PPS 放这里，样本里没有）；不可用时返回空。
    QByteArray readOutputSequenceHeader();
    bool ensureInputSample(ID3D11Texture2D* texture, qint64 ptsUs, quint64 frameId);
    // 采集直出的 CPU NV12（stride == width）→ IMFSample 系统内存 buffer（无 D3D 往返）。
    bool ensureCpuNv12Sample(const QByteArray& nv12, qint64 ptsUs, quint64 frameId);

    IMFTransform* m_mft = nullptr;
    IMFMediaEventGenerator* m_events = nullptr;
    IMFSample* m_inputSample = nullptr;
    QQueue<quint64> m_pendingFrames;
    QQueue<qint64> m_pendingPts;
    QString m_error;
    EncoderInfo m_info;
    EncoderCapacity m_capacity;
    std::function<void(const EncodedPacket&)> m_output;

    EncoderConfig m_config;
    int m_candidateIndex = -1;
    QString m_vendorHint;
    bool m_requireHardware = false;
    bool m_useD3DSurface = true;
    // true：输入走系统内存 NV12 buffer（SET_D3D_MANAGER/DXGISurface 被拒后的回退），
    // 输入媒体类型需带 MF_MT_DEFAULT_STRIDE=width；false：DXGI surface 零拷贝。
    bool m_cpuFallback = false;
    ID3D11Device* m_device = nullptr;
    ID3D11DeviceContext* m_context = nullptr;
    ID3D11Texture2D* m_staging = nullptr;
    UINT m_stagingW = 0;
    UINT m_stagingH = 0;
    bool m_async = false;
    bool m_needKeyframe = false;
    quint32 m_mftToken = 0;
    bool m_started = false;
    QByteArray m_configData;
    // 输出媒体类型上的参数集（Annex-B；部分 MFT 只在这里给 VPS/SPS/PPS）。
    // 有些编码器要等首次 ProcessOutput 后才把属性补到输出类型上，因此允许少量重读。
    QByteArray m_outputSequenceHeader;
    int m_headerRefreshAttempts = 0;
    bool m_configSent = false;
    bool m_lastWasKey = false;
    Codec m_actualCodec = Codec::H264;
    qint64 m_frameIndex = 0;
    QByteArray m_nalScratch;
    // AMF/驱动运行库在特定进程状态下可能对 SET_D3D_MANAGER 抛访问冲突而非返回
    // 错误码；一旦发生就置位，跳过其余同厂候选，防止反复触发进程级崩溃。
    bool m_vendorCrashed = false;
};

}  // namespace lsc
