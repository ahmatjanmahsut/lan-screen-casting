#pragma once
// 编码器管理：后端探测、容量探测（缓存）、编码器创建与厂商过滤。
//
// 架构 §12 要求：
//   - 按 DXGI VendorId 只探测对应后端；
//   - 顺序开小会话直到失败（200ms 超时），缓存结果；
//   - 容量不足拒绝 0x2007；
//   - 无硬件时快速回退软件编码（MF-SW / OpenH264）。

#include "encode/IEncoder.h"

#include <QHash>
#include <QMutex>
#include <QObject>
#include <QString>
#include <QVector>

#include <memory>

namespace lsc {

class EncoderManager : public QObject {
    Q_OBJECT
public:
    struct BackendReport {
        QString vendor;                    // NVIDIA / AMD / Intel / Unknown
        quint32 vendorId = 0;
        Codec codec = Codec::H264;
        QVector<EncoderInfo> hardware;     // MF 硬件 MFT
        QVector<EncoderInfo> software;     // MF 软件 MFT / FFmpeg 软件编码器
        QVector<QString> ffmpegCandidates; // 本机 FFmpeg 可用编码器名
        EncoderCapacity capacity;          // 容量探测结果
        QString error;
        bool valid = false;
    };

    explicit EncoderManager(QObject* parent = nullptr);

    static quint32 vendorIdFromDevice(ID3D11Device* device);
    static QString vendorName(quint32 vendorId);

    // 探测（带缓存）。codec=Auto 按 H.264 探测，HEVC 单独探测一次。
    BackendReport probe(ID3D11Device* device, Codec codec);
    EncoderCapacity capacityFor(const QString& cacheKey) const;

    // 创建编码器：选择顺序 硬件 MF → 软件 MF（MfEncoder::open 内部完成）→
    // FFmpeg 硬编 → openh264（FfmpegEncoder::open 内部完成）；preferred 显式指定时
    // 相应后端优先（MediaFoundation 不再用 FFmpeg）。全部失败返回 nullptr
    // （调用方映射 0x2002/0x2007）。
    std::unique_ptr<IEncoder> createEncoder(const EncoderConfig& config, ID3D11Device* device,
                                            EncoderBackend preferred = EncoderBackend::Auto);

    QString lastError() const { return m_lastError; }

    // 供 UI/诊断使用：列出可用后端，不打开会话
    QVector<EncoderInfo> listAvailableBackends(ID3D11Device* device, Codec codec);

private:
    QString cacheKey(ID3D11Device* device, Codec codec) const;
    EncoderCapacity runCapacityProbe(ID3D11Device* device, Codec codec, const QString& vendor,
                                     int* openedSessions);

    QHash<QString, BackendReport> m_cache;
    mutable QMutex m_mutex;
    QString m_lastError;
};

}  // namespace lsc
