#pragma once
// DLNA 实时流投送会话：虚拟副屏采集 → H.264 编码 → MPEG-TS 封装 → HTTP /live.ts，
// 同时把系统音频（WASAPI 环回 → AAC/ADTS）封装进同一 TS 流，并通过 UPnP
// AVTransport（SetAVTransportURI + Play）让 DLNA MediaRenderer 主动拉流。
//
// 生命周期由 SessionOrchestrator 管理；采集帧经 SessionOrchestrator::routeFrame
// 按 captureKey 分发给 onCapturedFrame()（与 TV StreamGroup 共享采集源互不抢占）。

#include "audio/DlnaAudioStream.h"
#include "capture/CaptureTypes.h"
#include "core/Types.h"
#include "dlna/DlnaControl.h"
#include "dlna/HttpLiveServer.h"
#include "dlna/MpegTsMuxer.h"

#include <QMutex>
#include <QObject>
#include <QString>

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>

namespace lsc {

class CaptureEngine;
class EncoderManager;
class EncoderWorker;
struct EncodedPacket;

class DlnaCastSession : public QObject {
    Q_OBJECT
public:
    struct StartParams {
        MonitorInfo monitor;      // 已启用的虚拟副屏
        StreamConfig config;      // 宽/高/帧率/码率/GOP/码控/质量
        DlnaDeviceInfo device;    // 目标 DLNA 设备的 AVTransport 信息
        QString title;            // DIDL-Lite 标题
        QString pcHost;           // 到达 DLNA 设备的本机 IPv4
        std::function<bool(const QString&)> captureInUseElsewhere;  // 是否有其它 StreamGroup 用同一采集键
    };

    DlnaCastSession(CaptureEngine* capture, EncoderManager* encoderManager,
                    QObject* parent = nullptr);
    ~DlnaCastSession() override;

    bool start(const StartParams& params, QString* error = nullptr);
    /** 幂等停止：尽力 AVTransport Stop → 停音频/编码器/HTTP/采集 → 复位状态。
     *  start() 的嵌套事件循环期间调用会延迟到 start() 返回路径收尾，避免销毁在途
     *  DlnaControl/QNetworkReply 造成 UAF。 */
    void stop();
    bool isActive() const { return m_active.load(); }
    /** start() 是否仍在执行（含 AVTransport 嵌套事件循环窗口） */
    bool isStarting() const { return m_starting.load(); }
    QString status() const;
    QString captureKey() const;
    /** 采集线程入口（线程安全）：匹配 captureKey 的帧送入编码器 */
    void onCapturedFrame(const CapturedFrame& frame);
    quint16 httpPort() const;
    bool audioActive() const;

signals:
    void logMessage(const QString& text);
    /** 运行期不可恢复失败（编码器打开失败等）：由 SessionOrchestrator 负责收尾并通知 UI */
    void failed(const QString& reason);

private:
    void stopInternal();
    void onEncoded(const EncodedPacket& packet);
    void onAudioFrame(const QByteArray& adtsFrame, qint64 ptsUs);
    void setStatus(const QString& text);
    /** 会话公共时钟（微秒）：视频/音频 PTS 与 PCR 共用同一纪元 */
    qint64 elapsedPtsUs() const;
    /** 把编码器/采集侧时间戳映射到会话纪元（锚点 + 增量，避免同批帧 PTS 塌缩） */
    qint64 videoPtsFor(qint64 srcPtsUs);
    qint64 audioPtsFor(qint64 srcPtsUs);

    CaptureEngine* m_capture = nullptr;
    EncoderManager* m_encoderManager = nullptr;
    EncoderWorker* m_encoder = nullptr;
    std::unique_ptr<HttpLiveServer> m_http;
    std::unique_ptr<audio::DlnaAudioStream> m_audio;
    std::unique_ptr<DlnaControl> m_control;
    MpegTsMuxer m_muxer;

    mutable QMutex m_muxMutex;     // 串行化 mux + publish（保证 TS 封装/发布顺序）
    mutable QMutex m_frameMutex;   // 保护 m_encoder 生命周期与 enqueue 竞争
    mutable QMutex m_statusMutex;
    mutable QMutex m_captureKeyMutex;

    std::atomic<bool> m_active{false};
    std::atomic<bool> m_stopping{false};
    std::atomic<bool> m_starting{false};
    std::atomic<bool> m_cancelRequested{false};
    std::atomic<bool> m_encoderOpenFailed{false};
    std::atomic<qint64> m_ptsEpochUs{0};
    std::atomic<bool> m_audioStarted{false};
    bool m_captureStarted = false;
    bool m_controlStarted = false;
    QString m_captureKey;
    QString m_controlUrl;
    QString m_serviceType;
    QString m_status;
    QString m_encoderError;   // 受 m_statusMutex 保护
    QByteArray m_lastConfig;
    // 视频 PTS 锚点（onEncoded 仅编码线程访问）
    bool m_videoPtsHasAnchor = false;
    qint64 m_videoPtsLastSrc = 0;
    qint64 m_videoPtsLastSession = 0;
    // 音频内容时间轴起点对应的会话时刻（微秒，启动音频时记录）
    std::atomic<qint64> m_audioEpochUs{0};
    std::function<bool(const QString&)> m_captureInUseElsewhere;
};

}  // namespace lsc
