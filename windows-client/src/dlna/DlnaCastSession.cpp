#include "dlna/DlnaCastSession.h"

#include "capture/CaptureEngine.h"
#include "core/ScreenTargetManager.h"
#include "encode/AnnexB.h"
#include "encode/EncoderManager.h"
#include "encode/EncoderWorker.h"

#include <QDebug>
#include <QLoggingCategory>
#include <QMutexLocker>
#include <QThread>

#include <algorithm>

Q_LOGGING_CATEGORY(lcDlnaSession, "lsc.dlna.session")

namespace lsc {

DlnaCastSession::DlnaCastSession(CaptureEngine* capture, EncoderManager* encoderManager,
                                 QObject* parent)
    : QObject(parent), m_capture(capture), m_encoderManager(encoderManager) {}

DlnaCastSession::~DlnaCastSession() {
    m_cancelRequested.store(true);
    m_active.store(false);
    stopInternal();
}

void DlnaCastSession::setStatus(const QString& text) {
    QMutexLocker lock(&m_statusMutex);
    m_status = text;
}

QString DlnaCastSession::status() const {
    QMutexLocker lock(&m_statusMutex);
    return m_status;
}

QString DlnaCastSession::captureKey() const {
    QMutexLocker lock(&m_captureKeyMutex);
    return m_captureKey;
}

qint64 DlnaCastSession::elapsedPtsUs() const {
    const auto us = std::chrono::duration_cast<std::chrono::microseconds>(
                        std::chrono::steady_clock::now() - m_ptsEpoch)
                        .count();
    return us > 0 ? qint64(us) : 0;
}

quint16 DlnaCastSession::httpPort() const { return m_http ? m_http->port() : 0; }

bool DlnaCastSession::audioActive() const { return m_audio && m_audio->isRunning(); }

bool DlnaCastSession::start(const StartParams& params, QString* error) {
    auto failDirect = [this, error](const QString& text) {
        setStatus(text);
        if (error) *error = text;
        emit logMessage(text);
        return false;
    };
    if (m_active.load() || m_encoder || m_http) {
        return failDirect(QStringLiteral("已有 DLNA 投送会话运行中"));
    }
    if (!m_capture || !m_encoderManager) {
        return failDirect(QStringLiteral("采集/编码管理器未初始化"));
    }
    if (params.monitor.deviceName.isEmpty()) {
        return failDirect(QStringLiteral("虚拟副屏不存在（请先启用副屏）"));
    }
    if (params.config.width < 16 || params.config.height < 16) {
        return failDirect(QStringLiteral("DLNA 流配置尺寸非法"));
    }
    if (params.device.controlUrl.isEmpty()) {
        return failDirect(QStringLiteral("DLNA 控制地址为空"));
    }
    if (params.pcHost.isEmpty()) {
        return failDirect(QStringLiteral("无法确定本机 IP 地址"));
    }

    // start() 期间的 AVTransport SOAP 请求会跑嵌套 QEventLoop；用 m_starting 标记
    // 让 stop() 延迟到 start() 返回路径统一收尾，避免销毁在途 DlnaControl/QNAM/reply。
    m_starting.store(true);
    m_cancelRequested.store(false);
    struct StartingGuard {
        std::atomic<bool>& flag;
        ~StartingGuard() { flag.store(false); }
    } startingGuard{m_starting};

    const int outW = std::max(16, int(params.config.width) & ~1);
    const int outH = std::max(16, int(params.config.height) & ~1);
    const int fps = std::clamp(int(params.config.fps), 1, 120);
    const quint32 bitrateKbps = std::max<quint32>(500, params.config.bitrateKbps);
    const quint16 gopMs = params.config.gopMs >= 500 ? params.config.gopMs : quint16(2000);
    const QString serviceType = params.device.serviceType.isEmpty()
                                    ? DlnaControl::defaultServiceType()
                                    : params.device.serviceType;

    DxgiDisplaySource::Config captureCfg;
    captureCfg.displayId = params.monitor.id;
    captureCfg.monitorPath = params.monitor.deviceName;
    captureCfg.sourceRect = QRect();
    captureCfg.outWidth = outW;
    captureCfg.outHeight = outH;
    captureCfg.fps = fps;
    captureCfg.drawCursor = true;
    captureCfg.sourceKey = ScreenTargetManager::captureKey(
        captureCfg.sourceRect, captureCfg.monitorPath, outW, outH, fps, captureCfg.displayId);

    {
        QMutexLocker lock(&m_captureKeyMutex);
        m_captureKey = captureCfg.sourceKey;
    }
    m_controlUrl = params.device.controlUrl;
    m_serviceType = serviceType;
    m_captureInUseElsewhere = params.captureInUseElsewhere;
    m_captureStarted = false;
    m_controlStarted = false;
    m_audioStarted = false;
    m_stopping.store(false);
    m_lastConfig.clear();
    m_ptsEpoch = std::chrono::steady_clock::now();
    {
        QMutexLocker lock(&m_muxMutex);
        m_muxer.reset();
    }
    setStatus(QStringLiteral("正在启动 DLNA 投送…"));

    auto cancelled = [this]() { return m_cancelRequested.load(); };
    auto abortStart = [this, error](const QString& text) {
        stopInternal();
        setStatus(text);
        if (error) *error = text;
        emit logMessage(text);
        return false;
    };
    auto abortIfCancelled = [&]() -> bool {
        if (!cancelled()) return false;
        abortStart(QStringLiteral("DLNA 投送已取消"));
        return true;
    };

    if (!m_capture->startMonitor(captureCfg)) {
        return abortStart(QStringLiteral("虚拟副屏采集启动失败"));
    }
    m_captureStarted = true;
    if (abortIfCancelled()) return false;

    m_http = std::make_unique<HttpLiveServer>();
    connect(m_http.get(), &HttpLiveServer::logMessage, this,
            [this](const QString& text) { emit logMessage(text); });
    QString httpErr;
    if (!m_http->start(HttpLiveServer::kDefaultPort, &httpErr)) {
        return abortStart(QStringLiteral("DLNA HTTP 服务启动失败：%1").arg(httpErr));
    }
    if (abortIfCancelled()) return false;

    EncoderConfig encCfg;
    encCfg.codec = Codec::H264;
    encCfg.width = outW;
    encCfg.height = outH;
    encCfg.fps = fps;
    encCfg.bitrateKbps = bitrateKbps;
    encCfg.gopMs = gopMs;
    encCfg.rc = params.config.rc;
    encCfg.quality = params.config.quality;
    encCfg.keyframeIntervalMs = 1000;
    m_encoder = new EncoderWorker(encCfg, EncoderBackend::Auto, m_encoderManager, this);
    connect(m_encoder, &EncoderWorker::encoded, this,
            [this](const EncodedPacket& packet) { onEncoded(packet); }, Qt::DirectConnection);
    connect(m_encoder, &EncoderWorker::opened, this,
            [this](const EncoderInfo& info, const EncoderCapacity&) {
                emit logMessage(QStringLiteral("DLNA 编码器就绪：%1（%2）")
                                    .arg(info.backend, info.name));
            },
            Qt::QueuedConnection);
    connect(m_encoder, &EncoderWorker::openFailed, this,
            [this](quint16 code, const QString& text) {
                emit logMessage(QStringLiteral("DLNA 编码器打开失败 0x%1：%2")
                                    .arg(code, 4, 16, QLatin1Char('0'))
                                    .arg(text));
            },
            Qt::QueuedConnection);
    m_encoder->start();
    if (abortIfCancelled()) return false;
    // 编码器就绪后才对采集线程开放路由（避免 m_encoder 指针与 onCapturedFrame 竞争）；
    // 之后的 AVTransport SetURI/Play 期间采集帧即可进入编码器/HTTP 流。
    m_active.store(true);

    m_audio = std::make_unique<audio::DlnaAudioStream>();
    m_audio->setOutput(
        [this](const QByteArray& adts, qint64 ptsUs) { onAudioFrame(adts, ptsUs); });
    QString audioErr;
    if (audio::DlnaAudioStream::isSupported() && m_audio->start(&audioErr)) {
        m_audioStarted = true;
        emit logMessage(QStringLiteral("DLNA 系统音频已启动（AAC/ADTS）"));
    } else {
        if (audioErr.isEmpty()) audioErr = QStringLiteral("AAC 编码器不可用");
        emit logMessage(QStringLiteral("DLNA 音频不可用，仅推送视频：%1").arg(audioErr));
    }
    if (abortIfCancelled()) return false;

    if (!m_http) {
        return abortStart(QStringLiteral("DLNA HTTP 服务不可用"));
    }
    m_control = std::make_unique<DlnaControl>();
    const QString uri = DlnaControl::liveUri(params.pcHost, m_http->port());
    const QString title =
        params.title.trimmed().isEmpty() ? QStringLiteral("LanScreen") : params.title;
    const QByteArray didl =
        DlnaControl::buildDidlMetadata(title, QStringLiteral("http-get:*:video/mp2t:*"), uri);
    QString ctlErr;
    const bool setOk = m_control &&
                       m_control->setAvTransportUri(m_controlUrl, m_serviceType, uri,
                                                    QString::fromUtf8(didl), &ctlErr);
    // 嵌套事件循环期间可能已被用户 stopDlnaCast()：必须复查取消/活跃状态，
    // 且绝不能在这里解引用已被 stopInternal() 置空的 m_control。
    if (abortIfCancelled()) return false;
    if (!setOk) {
        return abortStart(QStringLiteral("DLNA SetAVTransportURI 失败：%1")
                              .arg(ctlErr.isEmpty() ? QStringLiteral("请求失败") : ctlErr));
    }
    const bool playOk = m_control && m_control->play(m_controlUrl, m_serviceType,
                                                      QStringLiteral("1"), &ctlErr);
    if (abortIfCancelled()) return false;
    if (!playOk) {
        return abortStart(QStringLiteral("DLNA Play 失败：%1")
                              .arg(ctlErr.isEmpty() ? QStringLiteral("请求失败") : ctlErr));
    }
    m_controlStarted = true;

    QString deviceName = params.device.friendlyName;
    if (deviceName.isEmpty()) deviceName = params.device.modelName;
    if (deviceName.isEmpty()) deviceName = params.device.udn;
    const QString statusText =
        QStringLiteral("DLNA 投送中：%1 → %2（%3x%4@%5，%6 kbps，音频%7）")
            .arg(deviceName, uri)
            .arg(outW)
            .arg(outH)
            .arg(fps)
            .arg(bitrateKbps)
            .arg(m_audioStarted ? QStringLiteral("开") : QStringLiteral("关"));
    setStatus(statusText);
    emit logMessage(statusText);
    if (abortIfCancelled()) return false;
    if (error) error->clear();
    return true;
}

void DlnaCastSession::stop() {
    if (m_starting.load()) {
        // start() 正处在嵌套事件循环（DlnaControl::postSoap）中：只标记取消并
        // 中止在途请求，由 start() 返回路径调用 stopInternal() 统一清理。
        m_cancelRequested.store(true);
        m_active.store(false);
        if (m_control) {
            if (QThread::currentThread() == thread()) {
                m_control->cancelPending();
            } else {
                QMetaObject::invokeMethod(
                    this, [this]() { if (m_control) m_control->cancelPending(); },
                    Qt::QueuedConnection);
            }
        }
        setStatus(QStringLiteral("DLNA 投送已取消"));
        return;
    }
    stopInternal();
}

void DlnaCastSession::stopInternal() {
    if (m_stopping.exchange(true)) return;
    const bool hadState = m_active.load() || m_encoder || m_http || m_audio || m_control ||
                          m_captureStarted;
    m_active.store(false);
    if (!hadState) {
        m_stopping.store(false);
        return;
    }

    // 1) 尽力通知渲染器停止播放（短超时；取消/失败路径不阻塞清理）
    if (m_control && m_controlStarted && !m_controlUrl.isEmpty() && !m_cancelRequested.load()) {
        QString err;
        if (!m_control->stop(m_controlUrl, m_serviceType, &err)) {
            emit logMessage(QStringLiteral("DLNA Stop 失败（忽略）：%1").arg(err));
        }
    }
    m_controlStarted = false;
    if (m_control) m_control->cancelPending();
    m_control.reset();

    // 2) 停音频（join 泵线程；回调看到 m_active=false 直接返回）
    if (m_audio) {
        m_audio->stop();
        m_audio.reset();
    }
    m_audioStarted = false;

    // 3) 停编码器（先 disconnect 再 join；持 m_frameMutex 防止采集线程并发 enqueue）
    {
        QMutexLocker lock(&m_frameMutex);
        if (m_encoder) {
            disconnect(m_encoder, nullptr, this, nullptr);
            m_encoder->stopWorker();
            m_encoder->deleteLater();
            m_encoder = nullptr;
        }
    }

    // 4) 停 HTTP（客户端连接清理）
    if (m_http) {
        m_http->stop();
        m_http.reset();
    }

    // 5) 停采集：仅当没有其它 StreamGroup 复用同一 captureKey 时才 stopMonitor
    const QString key = captureKey();
    if (m_capture && m_captureStarted && !key.isEmpty()) {
        const bool inUse = m_captureInUseElsewhere && m_captureInUseElsewhere(key);
        if (!inUse) m_capture->stopMonitor(key);
        m_captureStarted = false;
    }

    {
        QMutexLocker lock(&m_muxMutex);
        m_muxer.reset();
    }
    m_lastConfig.clear();
    m_captureInUseElsewhere = nullptr;
    setStatus(QStringLiteral("DLNA 投送已停止"));
    m_cancelRequested.store(false);
    m_stopping.store(false);
}

void DlnaCastSession::onCapturedFrame(const CapturedFrame& frame) {
    if (!m_active.load()) return;
    if (frame.sourceKey != captureKey()) return;
    QMutexLocker lock(&m_frameMutex);
    if (!m_active.load() || !m_encoder) return;
    m_encoder->enqueue(frame);
}

void DlnaCastSession::onEncoded(const EncodedPacket& packet) {
    if (!m_active.load()) return;
    if (packet.configPacket) {
        const QByteArray cfg = packet.config.isEmpty() ? packet.data : packet.config;
        if (!cfg.isEmpty()) {
            QMutexLocker lock(&m_muxMutex);
            m_lastConfig = cfg;
        }
        return;
    }
    if (packet.data.isEmpty()) return;

    QByteArray au = packet.data;
    QMutexLocker lock(&m_muxMutex);
    if (!m_active.load() || !m_http) return;
    if (packet.keyframe && !m_lastConfig.isEmpty()) {
        const QVector<QByteArray> nals = codec::splitNalUnits(au);
        bool hasSps = false;
        bool hasPps = false;
        for (const QByteArray& nal : nals) {
            if (nal.isEmpty()) continue;
            const int type = quint8(nal.at(0)) & 0x1F;  // H.264 NAL unit type
            if (type == 7) hasSps = true;
            else if (type == 8) hasPps = true;
        }
        if (!hasSps || !hasPps) {
            QByteArray combined = m_lastConfig;
            combined.append(au);
            au = combined;
        }
    }
    // 视频/音频 PTS 与 PCR 统一用会话公共 steady_clock 纪元（微秒），
    // 避免 MF/FFmpeg 视频帧计数时钟与 AAC 样本计数时钟纪元无关。
    const QByteArray ts = m_muxer.writeVideo(au, elapsedPtsUs(), packet.keyframe);
    if (!ts.isEmpty()) m_http->publish(ts);
}

void DlnaCastSession::onAudioFrame(const QByteArray& adtsFrame, qint64 ptsUs) {
    Q_UNUSED(ptsUs)
    if (!m_active.load() || adtsFrame.isEmpty()) return;
    QMutexLocker lock(&m_muxMutex);
    if (!m_active.load() || !m_http) return;
    const QByteArray ts = m_muxer.writeAudio(adtsFrame, elapsedPtsUs());
    if (!ts.isEmpty()) m_http->publish(ts);
}

}  // namespace lsc
