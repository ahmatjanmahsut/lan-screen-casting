#include "SessionOrchestrator.h"

#include "audio/AudioEngine.h"
#include "dlna/DlnaCastSession.h"
#include "encode/EncoderWorker.h"
#include "encode/MfEncoder.h"
#include "core/QosMath.h"
#include "core/WindowsVirtualDisplayProvider.h"
#include "net/AudioStreamSender.h"
#include "net/ControlServer.h"
#include "net/DiscoveryResponder.h"
#include "net/FeedbackReceiver.h"
#include "net/StreamSender.h"

#include <QDateTime>
#include <QDebug>
#include <QHostInfo>
#include <QLoggingCategory>
#include <QMutexLocker>
#include <QNetworkInterface>
#include <QPair>
#include <QRegularExpression>
#include <QUrl>

#include <algorithm>
#include <atomic>

Q_LOGGING_CATEGORY(lcOrchestrator, "lsc.core.orchestrator")

namespace lsc {
namespace {
proto::PayloadType payloadFor(Codec codec) {
    return codec == Codec::H265 ? proto::PayloadType::H265 : proto::PayloadType::H264;
}
}  // namespace

StreamConfig SessionOrchestrator::negotiateStreamConfig(const StreamConfig& requested,
                                                        quint32 maxBitrateKbps, quint64 tvCaps,
                                                        bool pcHasHardwareHevc, quint16* errorCode,
                                                        QString* errorText) {
    StreamConfig c = requested;
    // 4K 闸门：TV 必须声明 RES_2160P（硬解 3840x2160@30+）才允许超过 1440p；
    // 未声明 UHD_60 时 4K 只给 30fps。旧端 caps=0 → 维持 2560x1440 上限。
    const bool tv4k = (tvCaps & quint64(proto::caps::kRes2160p)) != 0;
    const bool tv4k60 = (tvCaps & quint64(proto::caps::kUhd60)) != 0;
    const int maxW = tv4k ? 3840 : 2560;
    const int maxH = tv4k ? 2160 : 1440;
    c.width = quint16(std::clamp<int>((int(c.width) & ~1), 640, maxW));
    c.height = quint16(std::clamp<int>((int(c.height) & ~1), 360, maxH));
    c.fps = quint8(std::clamp<int>(int(c.fps), 24, 60));
    if (c.height > 1440 && !tv4k60) c.fps = quint8(std::min<int>(int(c.fps), 30));
    c.bitrateKbps = std::clamp<quint32>(c.bitrateKbps, 1000, maxBitrateKbps);
    c.gopMs = quint16(std::clamp<int>(int(c.gopMs), 500, 5000));
    if (errorCode) *errorCode = 0;
    if (errorText) errorText->clear();

    const bool tvHevc = (tvCaps & quint64(proto::caps::kH265Dec)) != 0;
    switch (requested.codec) {
        case Codec::H265:
            if (!tvHevc) {
                c.codec = Codec::H264;
                if (errorCode) *errorCode = proto::ErrUnsupportedCodec;
                if (errorText)
                    *errorText = QStringLiteral("TV 未声明 H265_DEC，已回填 H264");
            } else if (!pcHasHardwareHevc) {
                c.codec = Codec::H264;
                if (errorCode) *errorCode = proto::ErrUnsupportedCodec;
                if (errorText)
                    *errorText = QStringLiteral("PC 无硬件 HEVC 编码器，已回填 H264");
            } else {
                c.codec = Codec::H265;
            }
            break;
        case Codec::H264:
            c.codec = Codec::H264;
            break;
        case Codec::Auto:
        default:
            // 默认链路：双端硬 H.265 才升级；TV 恒有硬 H264 解码器兜底（协议 §12）
            c.codec = (tvHevc && pcHasHardwareHevc) ? Codec::H265 : Codec::H264;
            break;
    }
    return c;
}

struct SessionOrchestrator::Group {
    QString key;
    QString captureKey;
    QString targetId;
    QString monitorPath;
    quint32 displayId = 0;
    StreamConfig config;
    // 用户协商的初始配置（降级阶梯的回升上限，契约 §6.4）
    StreamConfig userBaseConfig;
    EncoderWorker* encoder = nullptr;
    QHash<quint32, StreamSender*> senders;
    QVector<ControlSession*> members;
    QByteArray lastConfig;
    quint32 baseBitrate = 16000;
    // 当前 ABR 目标码率 / 已下发的时间驱动 IDR 间隔（受 mutex 保护）：
    // KEYFRAME_REQ 节流按它自适应（低码率时 IDR 更大、必须拉大间隔）。
    quint32 currentKbps = 16000;
    quint16 idrIntervalMs = 1000;
    // 降级阶梯（契约 §6.4）：0=无 1=已降 fps 2=已降分辨率；每次动作的时间戳
    int degradedLevel = 0;
    qint64 lastDegradeMs = 0;
    qint64 lastRecoverMs = 0;
    // 编码器实测输出统计（P0-1）：encoded 回调累计非 CONFIG 包字节，1s 桶更新
    std::atomic<quint32> measuredEncodeKbps{0};
    std::atomic<qint64> encodeSampleMs{0};
    std::atomic<quint64> encodeWindowBytes{0};
    // "码率不生效"恢复动作标记（applyQos 周期读取/写入，atomic 避免额外锁竞争）
    std::atomic<int> bitrateRestarts{0};       // 第 1 级 setBitrate 重置次数
    std::atomic<int> encoderRebuilds{0};       // 已重建次数（含 codec 切换）
    mutable QMutex mutex;
};

SessionOrchestrator::SessionOrchestrator(DeviceRegistry* registry, TrustStore* trust,
                                         QObject* parent)
    : QObject(parent), m_registry(registry), m_trust(trust) {}

SessionOrchestrator::~SessionOrchestrator() { shutdown(); }

bool SessionOrchestrator::init(const QString& layoutPath, QString* error) {
    if (m_initialized) return true;
    m_capture = std::make_unique<CaptureEngine>(this);
    m_encoderManager = std::make_unique<EncoderManager>(this);
    m_layout = std::make_unique<LayoutModel>(this);
    m_supervisor = std::make_unique<SourceSupervisor>(m_layout.get(), this);
    m_targets = std::make_unique<ScreenTargetManager>(m_capture.get(), m_layout.get(), this);
    // 虚拟显示驱动（IddCx）：装了就把 Provider 挂上，"扩展屏"模式才能用
    m_virtualDisplay = std::make_shared<WindowsVirtualDisplayProvider>();
    m_targets->setVirtualDisplayProvider(m_virtualDisplay);
    // 非扩展状态默认关闭虚拟屏幕：安装后/上次异常退出后残留的设备都在启动时关闭，
    // 只有用户在首页打开「副屏」开关时才启用。
    m_secondaryUserEnabled = false;
    m_castPrefs.clear();
    m_castDisabled.clear();
    m_audioDisabled.clear();
    if (m_virtualDisplay->isAvailable()) {
        QString vddOffError;
        if (!m_virtualDisplay->setEnabled(false, &vddOffError)) {
            qCWarning(lcOrchestrator).noquote()
                << QStringLiteral("启动时关闭虚拟屏幕失败：%1").arg(vddOffError);
        } else {
            qCInfo(lcOrchestrator) << "启动默认状态：虚拟屏幕已关闭";
        }
    }
    // 副屏接收端发现（LanScreen TV App / DLNA / AirPlay/多屏互动）
    if (m_castDiscovery) m_castDiscovery->stop();
    m_castDiscovery = std::make_unique<CastDiscovery>(this);
    connect(m_castDiscovery.get(), &CastDiscovery::logMessage, this,
            [this](const QString& text) { emit logMessage(text); });
    // 测试/无 UI 场景可用 LSC_EXTEND=1 让「未设置偏好」的设备默认走扩展模式；
    // 用户在设备页为设备显式选择「扩展/复制」后，以设备偏好为准。
    if (qEnvironmentVariableIsSet("LSC_EXTEND")) {
        m_extendModeDefault = qEnvironmentVariableIntValue("LSC_EXTEND") != 0;
    }
    qCInfo(lcOrchestrator) << "虚拟显示:" << m_targets->virtualDisplayStatus()
                           << "默认模式:" << (m_extendModeDefault ? "扩展" : "复制");
    m_feedback = std::make_unique<FeedbackReceiver>(this);

    // 音频引擎（进程级单实例）：系统默认输出设备环回 → Opus 20ms 帧 → 扇出到各音频会话。
    // 未启用 FFmpeg/无 opus 编码器时 m_audioSupported=false，协商一律回填 audio=0。
    m_audio = std::make_unique<audio::AudioEngine>();
    m_audioSupported = audio::AudioEngine::isSupported();
    m_audio->setOutput([this](const QByteArray& opus) {
        QMutexLocker lock(&m_audioMutex);
        for (AudioStreamSender* s : m_audioSenders) {
            if (s) s->enqueue(opus);
        }
    });
    qCInfo(lcOrchestrator) << "音频能力:" << (m_audioSupported ? "可用(Opus)" : "不可用");

    QString layoutError;
    if (!m_layout->load(layoutPath, &layoutError)) {
        qCWarning(lcOrchestrator) << "layout.json 读取失败:" << layoutError;
    }
    m_layout->save(nullptr);

    m_capture->setFrameSink([this](const CapturedFrame& frame) { routeFrame(frame); });
    connect(m_capture.get(), &CaptureEngine::monitorStateChanged, this,
            [this](const QString& monitorPath, SourceState state, const QString& reason) {
                m_supervisor->onCaptureState(monitorPath, state, reason);
            });
    connect(m_capture.get(), &CaptureEngine::captureError, this,
            [this](const QString& monitorPath, quint16 code, const QString& text) {
                emit logMessage(QStringLiteral("%1 采集错误 0x%2: %3")
                                    .arg(monitorPath)
                                    .arg(code, 0, 16)
                                    .arg(text));
            });
    connect(m_capture.get(), &CaptureEngine::topologyChanged, this,
            [this](const QVector<MonitorInfo>& monitors) {
                m_supervisor->onDisplayTopologyChanged(monitors);
                for (const ScreenTarget& t : m_layout->targets()) {
                    if (m_control) m_control->broadcastLayoutUpdate(t);
                }
            });
    connect(m_supervisor.get(), &SourceSupervisor::sourceStateChanged, this,
            [this](const QString& targetId, SourceState state, const QString& reason) {
                if (const ScreenTarget* t = m_layout->find(targetId)) {
                    if (m_control) m_control->broadcastLayoutUpdate(*t);
                }
                emit sourceStateChanged(targetId, state, reason);
            });

    QString feedbackError;
    if (!m_feedback->startReceiver(proto::kFeedbackPort, &feedbackError)) {
        qCWarning(lcOrchestrator) << feedbackError;
        emit logMessage(feedbackError + QStringLiteral("（NACK 将回退 TCP，视频仍可发送）"));
    } else {
        connect(m_feedback.get(), &FeedbackReceiver::nackReceived, this,
                [this](quint32 sessionTag, quint32 frameId, const QByteArray& bitmap) {
                    QMutexLocker lock(&m_groupsMutex);
                    for (Group* g : m_groups) {
                        auto it = g->senders.find(sessionTag);
                        if (it != g->senders.end()) {
                            it.value()->onNack(frameId, bitmap);
                            return;
                        }
                    }
                });
        connect(m_feedback.get(), &FeedbackReceiver::keyframeRequested, this,
                [this](quint32 sessionTag, quint8 reason) {
                    // TV 的 KEYFRAME_REQ（UDP 47824，100ms 重发 3 次 + TCP 回退）：
                    // 服务端必须回一个 IDR，否则丢一次 IDR 就要等下一个 GOP。
                    // 与 TCP 通道/ABR 共用 requestKeyframeForGroup() 的按码率自适应节流，
                    // 避免 UDP+TCP 各自 1s 合成 ~2 个 IDR/秒（fps 抖动推手）。
                    Group* group = nullptr;
                    {
                        QMutexLocker lock(&m_groupsMutex);
                        for (Group* g : m_groups) {
                            if (g->senders.contains(sessionTag)) {
                                group = g;
                                break;
                            }
                        }
                    }
                    if (!group || !group->encoder) {
                        // 未开始串流 / 会话已关闭：忽略但留痕（接收侧已做 1s 合并）
                        qCInfo(lcOrchestrator).noquote()
                            << QStringLiteral(
                                   "lsc.tx: 收到 KEYFRAME_REQ reason=%1 sessionTag=%2，"
                                   "当前没有编码器（未开始串流），忽略")
                                   .arg(reason)
                                   .arg(sessionTag);
                        return;
                    }
                    requestKeyframeForGroup(group, reason, "udp");
                });
        // V2 STATS_FAST 快反馈（18B payload）→ 快速 ABR（契约 §3/§6.4）：
        // 只允许降档，最小间隔 500ms，避免 100ms 抖动来回切。
        connect(m_feedback.get(), &FeedbackReceiver::statsFastReceived, this,
                [this](quint32 sessionTag, quint32 frameId, const QByteArray& payload) {
                    ControlSession* session = nullptr;
                    {
                        QMutexLocker lock(&m_groupsMutex);
                        for (Group* g : m_groups) {
                            if (g->senders.contains(sessionTag)) {
                                for (ControlSession* s : g->members) {
                                    if (s && s->sessionTag() == sessionTag) {
                                        session = s;
                                        break;
                                    }
                                }
                                break;
                            }
                        }
                    }
                    if (!session) return;
                    quint32 loss = 0;
                    qint32 trend = 0;
                    quint32 decodeMs = 0;
                    quint32 rttMs = 0;
                    if (!parseStatsFastPayload(payload, &loss, &trend, &decodeMs, &rttMs)) return;
                    applyFastQos(session, loss, trend);
                });
    }

    m_initialized = true;
    qCInfo(lcOrchestrator) << "编排器初始化完成，显示器数:" << m_capture->monitors().size();
    return true;
}

void SessionOrchestrator::shutdown() {
    if (!m_initialized) return;
    stopDlnaCast();
    if (m_castDiscovery) {
        m_castDiscovery->stop();
        m_castDiscovery.reset();
    }
    stopAllAudio();
    QVector<Group*> groups;
    {
        QMutexLocker lock(&m_groupsMutex);
        groups = m_groups.values();
    }
    for (Group* g : groups) destroyGroup(g);
    {
        QMutexLocker lock(&m_groupsMutex);
        m_groups.clear();
        m_groupsByCaptureKey.clear();
    }
    if (m_feedback) m_feedback->stopReceiver();
    if (m_discovery) m_discovery->stop();
    if (m_control) m_control->stop();
    if (m_capture) m_capture->stopAll();
    // 软件关闭时同步关闭虚拟屏幕：等待设备禁用完成再退出，避免留下一块幽灵显示器。
    m_secondaryUserEnabled = false;
    if (m_virtualDisplay && m_virtualDisplay->isAvailable()) {
        QString vddOffError;
        if (m_virtualDisplay->setEnabled(false, &vddOffError)) {
            qCInfo(lcOrchestrator) << "退出：虚拟屏幕已同步关闭";
        } else {
            qCWarning(lcOrchestrator).noquote()
                << QStringLiteral("退出：关闭虚拟屏幕失败：%1").arg(vddOffError);
        }
    }
    m_initialized = false;
}

bool SessionOrchestrator::startNetwork(const QString& alias, bool discoverable, QString* error) {
    m_alias = alias;
    crypto::EcdsaKey identity = crypto::EcdsaKey::fromPrivateBlob(m_trust->identityPrivateBlob());
    if (!identity.isValid()) {
        identity = crypto::EcdsaKey::generate();
        if (!identity.isValid()) {
            if (error) *error = QStringLiteral("身份密钥生成失败");
            return false;
        }
        m_trust->setIdentityPrivateBlob(identity.privateBlob());
    }
    QByteArray serverId = m_trust->serverId();
    if (serverId.size() != 16) {
        serverId = crypto::randomBytes(16);
        m_trust->setServerId(serverId);
    }

    m_control = std::make_unique<ControlServer>(this);
    m_control->setHost(this);
    m_control->setIdentity(serverId, identity);
    connect(m_control.get(), &ControlServer::logMessage, this,
            [this](const QString& text) { emit logMessage(text); });
    connect(m_control.get(), &ControlServer::peerBanned, this, [this](const QString& ip, int s) {
        emit logMessage(QStringLiteral("%1 认证失败过多，封禁 %2 秒").arg(ip).arg(s));
    });
    connect(m_control.get(), &ControlServer::sessionAuthenticated, this, [this](ControlSession* s) {
        emit sessionStateChanged(s->sessionId(), SessionState::Authenticated, s->deviceName());
    });

    ControlServerOptions options;
    options.serverId = serverId;
    options.alias = alias;
    if (!m_control->start(options, error)) return false;

    m_discovery = std::make_unique<DiscoveryResponder>(this);
    DiscoveryResponder::Config cfg;
    cfg.serverId = serverId;
    cfg.alias = alias;
    cfg.tcpPort = m_control->port();
    cfg.identityPub = identity.publicKey();
    cfg.consent = 1;
    cfg.discoverable = discoverable;
    cfg.enableMdns = true;
    QString discoveryError;
    if (!m_discovery->start(cfg, &discoveryError)) {
        // 架构 §8：47820 被占则 UI 报错并提示；控制端口仍保留，
        // 用户可用手动 IP 连接（发现关闭不等于服务不可用）。
        if (error) *error = discoveryError;
        m_discovery.reset();
        return false;
    }
    connect(m_discovery.get(), &DiscoveryResponder::probeReceived, this,
            [](const QHostAddress& from, quint32 requestId) {
                qCDebug(lcOrchestrator) << "发现探测" << from << requestId;
            });
    qCInfo(lcOrchestrator) << "网络已启动 控制端口" << m_control->port() << "别名" << alias;
    return true;
}

void SessionOrchestrator::setDiscoverable(bool on) {
    if (m_discovery) m_discovery->setDiscoverable(on);
}

bool SessionOrchestrator::isDiscoverable() const {
    return m_discovery && m_discovery->isDiscoverable();
}

void SessionOrchestrator::setInputPaused(bool paused) {
    m_inputPaused = paused;
    bool anyStreaming = false;
    QString deviceName;
    if (m_control) {
        for (ControlSession* s : m_control->sessions()) {
            s->setInputPaused(paused);
            if (s->isStreaming()) {
                anyStreaming = true;
                deviceName = s->deviceName();
            }
        }
    }
    emit streamingIndicatorChanged(!paused && anyStreaming, deviceName);
}

// ---------------------------------------------------------------- 显示模式
SessionOrchestrator::DisplayMode SessionOrchestrator::displayMode(const QString& deviceId) const {
    // 优先级：运行时覆盖（UI 刚切换、registry 已写入）→ registry 持久化偏好 → 全局默认
    const auto overrideIt = m_deviceModeOverride.constFind(deviceId);
    if (overrideIt != m_deviceModeOverride.constEnd()) return overrideIt.value();
    if (m_registry) {
        if (const DeviceRecord* rec = m_registry->find(deviceId)) {
            if (rec->extendMode.has_value()) {
                return *rec->extendMode ? DisplayMode::Extend : DisplayMode::Mirror;
            }
        }
    }
    return m_extendModeDefault ? DisplayMode::Extend : DisplayMode::Mirror;
}

bool SessionOrchestrator::setDeviceMode(const QString& deviceId, DisplayMode mode) {
    if (deviceId.isEmpty()) return false;
    m_deviceModeOverride.insert(deviceId, mode);
    if (m_registry) {
        m_registry->setExtendMode(deviceId, mode == DisplayMode::Extend);
    }
    qCInfo(lcOrchestrator) << "设备显示模式偏好" << deviceId << (mode == DisplayMode::Extend ? "扩展" : "复制");
    return true;
}

bool SessionOrchestrator::isDeviceStreaming(const QString& deviceId) const {
    if (!m_control) return false;
    for (ControlSession* s : m_control->sessions()) {
        if (s->deviceIdHex().compare(deviceId, Qt::CaseInsensitive) == 0 && s->isStreaming()) {
            return true;
        }
    }
    return false;
}

bool SessionOrchestrator::isDeviceOnline(const QString& deviceId) const {
    if (deviceId.isEmpty() || !m_control) return false;
    for (ControlSession* s : m_control->sessions()) {
        if (s->deviceIdHex().compare(deviceId, Qt::CaseInsensitive) != 0) continue;
        const auto phase = s->phase();
        if (phase == ControlSession::Phase::Authenticated ||
            phase == ControlSession::Phase::Streaming) {
            return true;
        }
    }
    return false;
}

bool SessionOrchestrator::deviceCastEnabled(const QString& deviceId) const {
    return !m_castDisabled.contains(deviceId);
}

bool SessionOrchestrator::setDeviceCastEnabled(const QString& deviceId, bool enabled,
                                              QString* error) {
    auto fail = [error](const QString& text) {
        if (error) *error = text;
        return false;
    };
    if (deviceId.isEmpty()) return fail(QStringLiteral("设备未选中"));
    if (!enabled) {
        m_castDisabled.insert(deviceId);
        // 停掉当前串流并断开控制会话：电视端不会停在"有连接没画面"的状态。
        // 重连后的 STREAM_CONFIG 会被 applyStreamConfig 的暂停闸门拒绝，直到用户重新打开开关。
        int closed = 0;
        if (m_control) {
            QVector<ControlSession*> targets;
            for (ControlSession* s : m_control->sessions()) {
                if (s->deviceIdHex().compare(deviceId, Qt::CaseInsensitive) == 0) targets.append(s);
            }
            for (ControlSession* s : targets) {
                if (s->isStreaming()) stopStream(s, 0);
                s->closeSession(0, QStringLiteral("电脑端已暂停投屏"));
                ++closed;
            }
        }
        qCInfo(lcOrchestrator).noquote()
            << QStringLiteral("设备 %1 投屏开关：关闭（断开 %2 个会话）")
                   .arg(deviceId.left(8))
                   .arg(closed);
        emit devicesChanged();
        if (error) error->clear();
        return true;
    }

    m_castDisabled.remove(deviceId);
    qCInfo(lcOrchestrator).noquote()
        << QStringLiteral("设备 %1 投屏开关：打开").arg(deviceId.left(8));
    emit devicesChanged();
    // 设备在线：电视下次 STREAM_CONFIG 就能正常起播，不需要额外触发。
    if (isDeviceOnline(deviceId)) {
        if (error) error->clear();
        return true;
    }
    // 设备不在线：尝试触发电视端回连（TV App 接收服务 UDP 47825）。触发失败不影响开关本身
    // （开关已经打开），只把原因写进 error 作为提示，调用方据此提示用户。
    QString note;
    if (!m_castDiscovery) {
        note = QStringLiteral("发现服务未初始化");
    } else if (!m_control || !m_control->isListening()) {
        note = QStringLiteral("控制服务未启动（请先启动网络）");
    } else {
        const DeviceRecord* record = m_registry ? m_registry->find(deviceId) : nullptr;
        if (!record || record->ip.isEmpty()) {
            note = QStringLiteral("设备当前不在线且没有可用地址");
        } else {
            CastDevice receiver;
            receiver.kind = CastKind::LanScreenTv;
            receiver.id = deviceId;
            receiver.name = record->name;
            receiver.host = record->ip;
            receiver.port = CastDiscovery::kCastReceiverPort;
            const QString localIp = CastDiscovery::localIpv4For(receiver.host);
            const QHostAddress addr(localIp);
            if (localIp.isEmpty() || addr.isLoopback() ||
                addr.protocol() != QAbstractSocket::IPv4Protocol) {
                note = QStringLiteral("无法确定本机局域网 IP 地址（%1）").arg(localIp);
            } else {
                QString pcName = m_alias;
                if (pcName.isEmpty()) pcName = QHostInfo::localHostName();
                if (pcName.isEmpty()) pcName = QStringLiteral("LanScreen-PC");
                QString triggerError;
                if (!m_castDiscovery->triggerLanScreenTv(receiver, localIp, m_control->port(),
                                                        pcName, m_control->serverIdHex(),
                                                        &triggerError)) {
                    note = triggerError.isEmpty() ? QStringLiteral("触发电视端投屏失败")
                                                  : triggerError;
                }
            }
        }
    }
    if (!note.isEmpty()) {
        if (error) *error = QStringLiteral("投屏开关已打开，但未能触发电视端：%1").arg(note);
        qCWarning(lcOrchestrator).noquote()
            << QStringLiteral("设备 %1 投屏开关已打开，但触发电视端失败：%2")
                   .arg(deviceId.left(8), note);
    } else if (error) {
        error->clear();
    }
    return true;
}

bool SessionOrchestrator::deviceAudioEnabled(const QString& deviceId) const {
    return !m_audioDisabled.contains(deviceId);
}

bool SessionOrchestrator::setDeviceAudioEnabled(const QString& deviceId, bool enabled,
                                                QString* error) {
    if (deviceId.isEmpty()) {
        if (error) *error = QStringLiteral("设备未选中");
        return false;
    }
    if (enabled) {
        m_audioDisabled.remove(deviceId);
    } else {
        m_audioDisabled.insert(deviceId);
    }
    // 在线会话即时生效：updateSessionAudio 会读 deviceAudioEnabled() 决定启停发送器。
    if (m_control) {
        for (ControlSession* s : m_control->sessions()) {
            if (s->deviceIdHex().compare(deviceId, Qt::CaseInsensitive) != 0) continue;
            updateSessionAudio(s);
        }
    }
    qCInfo(lcOrchestrator).noquote()
        << QStringLiteral("设备 %1 音频开关：%2").arg(deviceId.left(8),
                                                 enabled ? QStringLiteral("开") : QStringLiteral("关"));
    emit devicesChanged();
    if (error) error->clear();
    return true;
}

int SessionOrchestrator::disconnectDevice(const QString& deviceId) {
    if (deviceId.isEmpty() || !m_control) return 0;
    QVector<ControlSession*> targets;
    for (ControlSession* s : m_control->sessions()) {
        if (s->deviceIdHex().compare(deviceId, Qt::CaseInsensitive) == 0) targets.append(s);
    }
    for (ControlSession* s : targets) {
        if (s->isStreaming()) stopStream(s, 0);
        s->closeSession(0, QStringLiteral("电脑端已断开连接"));
    }
    if (!targets.isEmpty()) {
        qCInfo(lcOrchestrator).noquote()
            << QStringLiteral("设备 %1 已断开（%2 个会话）").arg(deviceId.left(8)).arg(targets.size());
        emit devicesChanged();
    }
    return targets.size();
}

bool SessionOrchestrator::applyDisplayMode(const QString& deviceId, DisplayMode mode,
                                           QString* error) {
    auto fail = [error](const QString& text) {
        if (error) *error = text;
        return false;
    };
    if (deviceId.isEmpty()) return fail(QStringLiteral("设备未选中"));

    const DisplayMode oldMode = displayMode(deviceId);
    if (oldMode == mode) return true;  // 幂等：同模式重复点击不做任何事

    const QString modeName = mode == DisplayMode::Extend ? QStringLiteral("扩展") : QStringLiteral("复制");
    qCInfo(lcOrchestrator).noquote()
        << QStringLiteral("切换设备 %1 显示模式：%2 → %3")
               .arg(deviceId.left(8), oldMode == DisplayMode::Extend ? QStringLiteral("扩展")
                                                                     : QStringLiteral("复制"),
                    modeName);

    // 编排器未初始化（无 targets）时无法执行任何重建，直接拒绝
    if (!m_targets) {
        return fail(QStringLiteral("编排器未初始化，无法切换显示模式"));
    }
    // 扩展模式需要虚拟显示驱动；未装驱动直接拒绝（不落入半切换状态）。
    // 副屏只由用户在首页的开关启用：这里不再替用户开屏，未开启就明确拒绝。
    if (mode == DisplayMode::Extend) {
        QString status;
        if (!m_targets->virtualDisplayAvailable(&status)) {
            return fail(status);
        }
        if (m_virtualDisplay && !m_virtualDisplay->isEnabled()) {
            return fail(QStringLiteral("虚拟副屏未开启：请先在首页打开「副屏」开关，再选择扩展模式。"));
        }
    }

    // 先记偏好，再重建会话；重建失败时回滚偏好
    m_deviceModeOverride.insert(deviceId, mode);
    if (m_registry) m_registry->setExtendMode(deviceId, mode == DisplayMode::Extend);

    QString lastError;
    bool allOk = true;
    // 模式切换必须重绑 target 的采集源：复制→镜像主屏，扩展→虚拟屏。
    // rebindIfStale 只救"显示器消失"，虚拟屏活着时切回复制会被它原样复用
    // （真机复现：切回复制后 target 仍绑 DISPLAY33，TV 无画面）。
    if (ScreenTarget* t = m_layout->findByDevice(deviceId)) {
        const QVector<MonitorInfo> monitors = CaptureEngine::enumerateMonitors();
        MonitorInfo primary;
        bool havePrimary = false;
        for (const MonitorInfo& m : monitors) {
            if (m.primary) { primary = m; havePrimary = true; break; }
        }
        if (!havePrimary && !monitors.isEmpty()) {
            primary = monitors.first();
            havePrimary = true;
        }
        if (mode == DisplayMode::Mirror) {
            if (!havePrimary) {
                lastError = QStringLiteral("没有可用显示器");
            } else {
                m_layout->setSourceMirror(t->id, primary.id, primary.deviceName);
                t->sourceKind = SourceKind::Mirror;
                t->sourceRect = QRect();
                qCInfo(lcOrchestrator).noquote()
                    << QStringLiteral("目标 %1 重绑主屏 %2（复制模式）")
                           .arg(t->id, primary.deviceName);
            }
        } else if (t->sourceKind != SourceKind::Virtual) {
            ScreenTarget vt;
            vt.alias = t->alias;
            vt.config = t->config;
            QString verr;
            if (m_targets->createVirtualDisplayTarget(&vt, &verr)) {
                m_layout->setSourceMirror(t->id, vt.displayId, vt.monitorPath);
                t->sourceKind = SourceKind::Virtual;
                t->sourceRect = QRect();
                qCInfo(lcOrchestrator).noquote()
                    << QStringLiteral("目标 %1 切到扩展屏 %2（扩展模式）")
                           .arg(t->id, vt.monitorPath);
            } else {
                lastError = verr;
            }
        }
    }

    // 对该设备的每个在线会话做无损切换：
    // stopStream 摘掉旧 StreamGroup（同源多会话共享时只摘本会话），
    // startStream 按 ensureTargetForSession 用新模式重建 target/采集/编码器，
    // 首帧冗余 IDR burst 保证 TV 端参考链立刻重建。
    if (m_control) {
        QVector<ControlSession*> targets;
        for (ControlSession* s : m_control->sessions()) {
            if (s->deviceIdHex().compare(deviceId, Qt::CaseInsensitive) == 0) targets.append(s);
        }
        for (ControlSession* s : targets) {
            if (!s->isStreaming()) {
                // 未串流的会话下次 startStream 时自然走新模式；清掉旧 target 绑定，
                // 否则 ensureTargetForSession 会复用旧模式的 monitorPath
                s->setLayoutTarget(QString());
                continue;
            }
            const StreamConfig config = m_sessionConfig.value(s->sessionId(), s->config());
            stopStream(s, 0);  // detach + destroy 旧组（若空）
            quint16 errCode = 0;
            QString errText;
            if (!startStream(s, &errCode, &errText)) {
                qCWarning(lcOrchestrator) << "模式切换后重开会话失败 0x" << QString::number(errCode, 16)
                                          << errText;
                lastError = errText;
                allOk = false;
            }
        }
    }

    if (!allOk) {
        // 回滚到旧模式并把会话救回来；救不回来只能如实报告
        m_deviceModeOverride.insert(deviceId, oldMode);
        if (m_registry) {
            m_registry->setExtendMode(deviceId, oldMode == DisplayMode::Extend);
        }
        if (m_control) {
            for (ControlSession* s : m_control->sessions()) {
                if (s->deviceIdHex().compare(deviceId, Qt::CaseInsensitive) == 0) {
                    s->setLayoutTarget(QString());
                    if (!s->isStreaming()) {
                        quint16 errCode = 0;
                        QString errText;
                        const StreamConfig config = m_sessionConfig.value(s->sessionId(), s->config());
                        if (!startStream(s, &errCode, &errText)) {
                            qCWarning(lcOrchestrator) << "回退旧模式后重开会话也失败:" << errText;
                            s->sendError(errCode, errText);
                        }
                    }
                }
            }
        }
        return fail(QStringLiteral("切换失败：%1").arg(lastError.isEmpty()
                                                          ? QStringLiteral("重建串流会话失败")
                                                          : lastError));
    }

    emit displayModeChanged(deviceId, mode == DisplayMode::Extend, true, QString());
    emit devicesChanged();
    if (mode == DisplayMode::Mirror) {
        // 切回非扩展：若没有其他设备仍处于扩展模式且虚拟屏空闲，同步关闭虚拟屏幕。
        autoReleaseSecondaryIfIdle();
    }
    return true;
}

// ---------------------------------------------------------------- 副屏 / DLNA
QString SessionOrchestrator::secondaryDisplayStatus() const {
    if (!m_virtualDisplay) return QStringLiteral("虚拟显示驱动未初始化");
    return m_virtualDisplay->statusSummary();
}

QSize SessionOrchestrator::secondaryDisplayDesktopSize() const {
    if (!m_virtualDisplay) return QSize();
    const MonitorInfo vdd = m_virtualDisplay->virtualMonitor();
    return vdd.deviceName.isEmpty() ? QSize() : vdd.geometry.size();
}

bool SessionOrchestrator::secondaryDisplayAvailable() const {
    return m_virtualDisplay && m_virtualDisplay->isAvailable();
}

bool SessionOrchestrator::secondaryDisplayEnabled() const {
    return m_virtualDisplay && m_virtualDisplay->isEnabled();
}

bool SessionOrchestrator::anyDeviceExtend() const {
    for (auto it = m_deviceModeOverride.constBegin(); it != m_deviceModeOverride.constEnd(); ++it) {
        if (it.value() == DisplayMode::Extend) return true;
    }
    if (m_registry) {
        for (const DeviceRecord& rec : m_registry->devices()) {
            if (m_deviceModeOverride.contains(rec.id)) continue;
            if (displayMode(rec.id) == DisplayMode::Extend) return true;
        }
    }
    return false;
}

bool SessionOrchestrator::autoReleaseSecondaryIfIdle(QString* error) {
    if (error) error->clear();
    if (!m_virtualDisplay || !m_virtualDisplay->isEnabled()) return true;
    // 用户主动打开了首页的「副屏」开关：这是用户的显式选择，自动回收不得替用户关屏。
    if (m_secondaryUserEnabled) return true;
    // 仍有设备处于扩展模式：虚拟屏幕是用户选择的结果，保持开启。
    if (anyDeviceExtend()) return true;
    {
        QMutexLocker lock(&m_groupsMutex);
        if (m_dlnaSession) return true;  // DLNA 投送占用中
    }
    // releaseSecondaryDisplay 自己还会校验是否有 StreamGroup 仍在使用虚拟屏；
    // 被占用时返回 false，虚拟屏保留（符合“正在投屏不能直接拆屏”的约束）。
    return releaseSecondaryDisplay(error);
}

bool SessionOrchestrator::setSecondaryDisplayEnabled(bool on, QString* error, const QSize& size,
                                                    quint16 rotationDegrees) {
    auto fail = [error](const QString& text) {
        if (error) *error = text;
        return false;
    };
    if (!m_virtualDisplay) return fail(QStringLiteral("虚拟显示驱动未初始化"));
    if (on) {
        if (!m_virtualDisplay->isAvailable()) return fail(m_virtualDisplay->unavailableReason());
        if (WindowsVirtualDisplayProvider::isRemoteSession()) {
            return fail(QStringLiteral("当前为远程桌面（RDP）会话：虚拟屏幕只在电脑本机控制台生效，"
                                      "请在电脑本地登录后再打开副屏开关。"));
        }
        // 调用方给了明确档位/旋转（副屏页的选择）就用它；否则按已连接/已配对 TV 上报的
        // 最高显示模式自动设置（4K 电视 → 3840x2160），都没有时沿用上次配置或 1080p/0°。
        QSize want = m_secondaryConfigured ? m_secondaryDesiredSize : QSize(1920, 1080);
        quint16 rot = m_secondaryConfigured ? m_secondaryDesiredRotation : 0;
        const QSize tvBest = bestTvDisplaySize();
        if (tvBest.isValid()) want = tvBest;
        if (size.isValid() && size.width() >= 16 && size.height() >= 16) {
            want = size;
            rot = rotationDegrees;
        }
        if (!ensureSecondaryDisplay(want, rot, error)) return false;
        m_secondaryUserEnabled = true;
        qCInfo(lcOrchestrator).noquote() << QStringLiteral("用户开启副屏：虚拟屏幕已启用");
        if (error) error->clear();
        return true;
    }
    if (!releaseSecondaryDisplay(error)) return false;
    m_secondaryUserEnabled = false;
    qCInfo(lcOrchestrator).noquote() << QStringLiteral("用户关闭副屏：虚拟屏幕已停用");
    if (error) error->clear();
    return true;
}

void SessionOrchestrator::setCastPreference(const QString& deviceId,
                                            const CastPreference& preference) {
    if (deviceId.isEmpty()) return;
    m_castPrefs.insert(deviceId, preference);
}

void SessionOrchestrator::clearCastPreference(const QString& deviceId) {
    m_castPrefs.remove(deviceId);
}

QSize SessionOrchestrator::bestTvDisplaySize() const {
    QSize best;
    auto consider = [&best](int w, int h) {
        if (w < 16 || h < 16) return;
        // 上限 4K：VDD option.txt 最高档位 3840x2160@60；超出时等比缩进 4K 框
        if (w > 3840 || h > 2160) {
            const double scale = std::min(3840.0 / w, 2160.0 / h);
            w = int(w * scale) & ~1;
            h = int(h * scale) & ~1;
        }
        if (qint64(w) * h > qint64(best.width()) * best.height()) best = QSize(w, h);
    };
    if (m_control) {
        for (ControlSession* s : m_control->sessions()) {
            if (s) consider(s->displayWidth(), s->displayHeight());
        }
    }
    if (m_registry) {
        for (const DeviceRecord& r : m_registry->devices()) {
            if (r.blocked()) continue;
            consider(r.displayWidth, r.displayHeight);
        }
    }
    return best;
}

void SessionOrchestrator::maybeUpgradeSecondaryForTv(const QSize& tvSize) {
    if (!m_secondaryUserEnabled || !m_virtualDisplay) return;
    if (tvSize.width() < 16 || tvSize.height() < 16) return;
    QSize want = tvSize;
    if (want.width() > 3840 || want.height() > 2160) {
        const double scale = std::min(3840.0 / want.width(), 2160.0 / want.height());
        want = QSize(int(want.width() * scale) & ~1, int(want.height() * scale) & ~1);
    }
    const MonitorInfo vdd = m_virtualDisplay->virtualMonitor();
    if (vdd.deviceName.isEmpty()) return;  // 副屏未启用：用户打开开关时再按 TV 档位设置
    QSize desktop = vdd.geometry.size();
    if (WindowsVirtualDisplayProvider::rotationSwapsAxes(
            WindowsVirtualDisplayProvider::currentRotation(vdd.deviceName))) {
        desktop.transpose();
    }
    // 只升不降：当前桌面已 ≥ TV 最高分辨率时不动
    if (desktop.width() >= want.width() && desktop.height() >= want.height()) return;
    // 串流占用虚拟屏期间不切模式（会打断采集）：等下次开关/重连再升级
    {
        QMutexLocker lock(&m_groupsMutex);
        for (Group* g : m_groups) {
            if (g && g->monitorPath.compare(vdd.deviceName, Qt::CaseInsensitive) == 0) return;
        }
    }
    QString err;
    if (ensureSecondaryDisplay(want, m_secondaryDesiredRotation, &err)) {
        qCInfo(lcOrchestrator).noquote()
            << QStringLiteral("副屏已按 TV 最高分辨率自动升级 %1x%2")
                   .arg(want.width()).arg(want.height());
    } else {
        qCWarning(lcOrchestrator).noquote()
            << QStringLiteral("副屏自动升级失败：%1").arg(err);
    }
}

bool SessionOrchestrator::ensureSecondaryDisplay(const QSize& size, quint16 rotationDegrees,
                                                 QString* error) {
    auto fail = [error](const QString& text) {
        if (error) *error = text;
        return false;
    };
    const QSize want(std::max(16, size.width()), std::max(16, size.height()));
    m_secondaryDesiredSize = want;
    m_secondaryDesiredRotation =
        WindowsVirtualDisplayProvider::normalizeRotationDegrees(rotationDegrees);
    m_secondaryConfigured = true;
    if (!m_virtualDisplay) return fail(QStringLiteral("虚拟显示驱动未初始化"));
    if (!m_virtualDisplay->isAvailable()) {
        return fail(m_virtualDisplay->unavailableReason());
    }
    m_virtualDisplay->setDesiredRotation(m_secondaryDesiredRotation);
    quint32 displayId = 0;
    QString createError;
    if (!m_virtualDisplay->create(QStringLiteral("LanScreen 副屏"), want, &displayId,
                                  &createError)) {
        return fail(createError.isEmpty() ? QStringLiteral("虚拟副屏创建失败") : createError);
    }
    qCInfo(lcOrchestrator) << "副屏已就绪" << want << "旋转" << m_secondaryDesiredRotation
                           << "° displayId" << displayId;
    emit secondaryDisplayChanged();
    if (error) error->clear();
    return true;
}

bool SessionOrchestrator::releaseSecondaryDisplay(QString* error) {
    auto fail = [error](const QString& text) {
        if (error) *error = text;
        return false;
    };
    if (!m_virtualDisplay) {
        if (error) error->clear();
        return true;
    }
    {
        QMutexLocker lock(&m_groupsMutex);
        if (m_dlnaSession &&
            (m_dlnaSession->isActive() || m_dlnaSession->isStarting())) {
            return fail(QStringLiteral("正在向 DLNA 设备投送，请先停止 DLNA 投送再释放副屏"));
        }
    }
    const MonitorInfo vdd = m_virtualDisplay->virtualMonitor();
    if (!vdd.deviceName.isEmpty()) {
        QMutexLocker lock(&m_groupsMutex);
        for (Group* g : m_groups) {
            if (g && g->monitorPath.compare(vdd.deviceName, Qt::CaseInsensitive) == 0) {
                return fail(QStringLiteral("有电视正在使用虚拟副屏串流（%1），请先停止投屏")
                                .arg(g->key));
            }
        }
    }
    m_virtualDisplay->destroy(0);
    qCInfo(lcOrchestrator) << "虚拟副屏已释放";
    emit secondaryDisplayChanged();
    if (error) error->clear();
    return true;
}

bool SessionOrchestrator::startLanScreenCast(const CastDevice& receiver, CastSource source,
                                            QString* error) {
    auto fail = [error](const QString& text) {
        if (error) *error = text;
        return false;
    };
    if (receiver.kind != CastKind::LanScreenTv) {
        return fail(QStringLiteral("仅支持 LanScreen TV App 接收端"));
    }
    if (receiver.id.isEmpty() || receiver.host.isEmpty()) {
        return fail(QStringLiteral("接收端信息不完整（缺少 deviceId 或地址）"));
    }
    if (!deviceCastEnabled(receiver.id)) {
        return fail(QStringLiteral("该设备投屏已暂停：请先在设备二级菜单里打开投屏开关"));
    }
    if (!m_castDiscovery) return fail(QStringLiteral("发现服务未初始化"));
    if (!m_control || !m_control->isListening()) {
        return fail(QStringLiteral("控制服务未启动（请先启动网络）"));
    }
    // 副屏只由用户开关启用：投送副屏要求虚拟屏已经开着（不再替用户开屏）；
    // 投送主屏完全不碰虚拟显示驱动。
    if (source == CastSource::Secondary) {
        if (!m_virtualDisplay) return fail(QStringLiteral("虚拟显示驱动未初始化"));
        if (!m_virtualDisplay->isEnabled() ||
            m_virtualDisplay->virtualMonitor().deviceName.isEmpty()) {
            return fail(QStringLiteral("虚拟副屏未开启：请先在首页打开「副屏」开关，再投送副屏。"));
        }
    }
    const QString localIp = CastDiscovery::localIpv4For(receiver.host);
    {
        const QHostAddress addr(localIp);
        if (localIp.isEmpty() || addr.isLoopback() ||
            addr.protocol() != QAbstractSocket::IPv4Protocol) {
            return fail(QStringLiteral("无法确定本机局域网 IP 地址（%1）").arg(localIp));
        }
    }
    // 投送源 → 设备显示模式：主屏=复制（镜像），副屏=扩展（虚拟屏）。
    const DisplayMode wantMode =
        source == CastSource::Secondary ? DisplayMode::Extend : DisplayMode::Mirror;
    const bool hadOverride = m_deviceModeOverride.contains(receiver.id);
    const DisplayMode oldMode = displayMode(receiver.id);
    setDeviceMode(receiver.id, wantMode);
    QString pcName = m_alias;
    if (pcName.isEmpty()) pcName = QHostInfo::localHostName();
    if (pcName.isEmpty()) pcName = QStringLiteral("LanScreen-PC");
    const QString pcIdHex = m_control->serverIdHex();
    if (error) error->clear();
    const bool triggered = m_castDiscovery->triggerLanScreenTv(
        receiver, localIp, m_control->port(), pcName, pcIdHex, error);
    if (!triggered) {
        // 触发失败：恢复之前的显示模式偏好，不留半状态（投送流程不再替用户开副屏，无需回收）。
        if (hadOverride) {
            m_deviceModeOverride.insert(receiver.id, oldMode);
        } else {
            m_deviceModeOverride.remove(receiver.id);
        }
        if (m_registry) m_registry->setExtendMode(receiver.id, oldMode == DisplayMode::Extend);
    }
    return triggered;
}

bool SessionOrchestrator::startDlnaCast(const CastDevice& device, const StreamConfig& config,
                                        CastSource source, QString* error) {
    auto fail = [error](const QString& text) {
        if (error) *error = text;
        return false;
    };
    if (device.kind != CastKind::DlnaRenderer) {
        return fail(QStringLiteral("目标不是 DLNA MediaRenderer"));
    }
    const QUrl controlUrl(device.controlUrl);
    if (device.controlUrl.isEmpty() || !controlUrl.isValid() ||
        (controlUrl.scheme() != QLatin1String("http") &&
         controlUrl.scheme() != QLatin1String("https"))) {
        return fail(QStringLiteral("DLNA 控制地址无效：%1").arg(device.controlUrl));
    }
    if (!m_capture || !m_encoderManager) return fail(QStringLiteral("编排器未初始化"));
    {
        QMutexLocker lock(&m_groupsMutex);
        if (m_dlnaSession) return fail(QStringLiteral("已有 DLNA 投送进行中"));
    }
    // 采集源：副屏 = 用户已开启的虚拟显示器；主屏 = 本机主显示器（完全不依赖虚拟显示驱动）。
    MonitorInfo sourceMonitor;
    if (source == CastSource::Secondary) {
        if (!m_virtualDisplay) return fail(QStringLiteral("虚拟显示驱动未初始化"));
        sourceMonitor = m_virtualDisplay->virtualMonitor();
        if (sourceMonitor.deviceName.isEmpty()) {
            return fail(QStringLiteral("虚拟副屏未开启：请先在首页打开「副屏」开关，再投送副屏。"));
        }
    } else {
        const QVector<MonitorInfo> monitors = CaptureEngine::enumerateMonitors();
        for (const MonitorInfo& m : monitors) {
            if (m.primary) {
                sourceMonitor = m;
                break;
            }
        }
        if (sourceMonitor.deviceName.isEmpty() && !monitors.isEmpty()) {
            sourceMonitor = monitors.first();
        }
        if (sourceMonitor.deviceName.isEmpty()) {
            return fail(QStringLiteral("没有可采集的主显示器"));
        }
    }
    const QString pcHost = CastDiscovery::localIpv4For(device.host);
    {
        const QHostAddress addr(pcHost);
        if (pcHost.isEmpty() || addr.isLoopback() ||
            addr.protocol() != QAbstractSocket::IPv4Protocol) {
            return fail(QStringLiteral("无法确定本机局域网 IP 地址（%1），DLNA 设备无法拉流")
                            .arg(pcHost));
        }
    }

    auto* session = new DlnaCastSession(m_capture.get(), m_encoderManager.get(), this);
    connect(session, &DlnaCastSession::logMessage, this,
            [this](const QString& text) { emit logMessage(text); });
    connect(session, &DlnaCastSession::failed, this, [this, session](const QString& reason) {
        qCWarning(lcOrchestrator).noquote() << QStringLiteral("DLNA 会话失败：%1").arg(reason);
        bool current = false;
        {
            QMutexLocker lock(&m_groupsMutex);
            current = (m_dlnaSession == session);
        }
        if (current) stopDlnaCast();
    });
    {
        // 先挂到路由表：start() 期间（含 AVTransport 嵌套事件循环）采集帧即可进入编码器
        QMutexLocker lock(&m_groupsMutex);
        if (m_dlnaSession) {
            session->deleteLater();
            return fail(QStringLiteral("已有 DLNA 投送进行中"));
        }
        m_dlnaSession = session;
    }
    DlnaCastSession::StartParams params;
    params.monitor = sourceMonitor;
    params.config = config;
    params.device.friendlyName = device.name;
    params.device.modelName = device.model;
    params.device.udn = device.id;
    params.device.controlUrl = device.controlUrl;
    params.device.serviceType = device.serviceType;
    params.title = device.name.isEmpty() ? QStringLiteral("LanScreen") : device.name;
    params.pcHost = pcHost;
    params.captureInUseElsewhere = [this](const QString& key) {
        QMutexLocker lock(&m_groupsMutex);
        return m_groupsByCaptureKey.contains(key);
    };
    QString startError;
    if (!session->start(params, &startError)) {
        {
            QMutexLocker lock(&m_groupsMutex);
            if (m_dlnaSession == session) m_dlnaSession = nullptr;
        }
        session->deleteLater();
        if (error) *error = startError.isEmpty() ? QStringLiteral("DLNA 投送启动失败") : startError;
        return false;
    }
    // start() 期间（AVTransport 嵌套事件循环）用户可能已点停止：stopDlnaCast 会摘掉
    // m_dlnaSession 并把销毁责任留给这里；若不检查，session 无人持有也无人删除，
    // HTTP/音频/采集会一直泄漏且 UI 显示已停止。
    bool stillCurrent = false;
    {
        QMutexLocker lock(&m_groupsMutex);
        stillCurrent = (m_dlnaSession == session);
    }
    if (!stillCurrent) {
        session->deleteLater();
        if (error) *error = QStringLiteral("DLNA 投送已取消");
        return false;
    }
    const QString status = session->status();
    {
        QMutexLocker lock(&m_groupsMutex);
        m_dlnaStatus = status;
    }
    qCInfo(lcOrchestrator).noquote() << QStringLiteral("lsc.dlna: %1").arg(status);
    emit dlnaCastStateChanged(true, status);
    if (error) error->clear();
    return true;
}

void SessionOrchestrator::stopDlnaCast() {
    DlnaCastSession* session = nullptr;
    bool wasStarting = false;
    {
        QMutexLocker lock(&m_groupsMutex);
        session = m_dlnaSession;
        wasStarting = session && session->isStarting();
    }
    if (!session) return;
    // 在 stop() 完成前保留 m_dlnaSession：期间如果有 StreamGroup 走 destroyGroup，
    // 共享采集源保护（按 captureKey 查 DLNA 占用）仍然能看到 DLNA，不会提前拆源。
    session->stop();
    const QString finalStatus = session->status();
    {
        QMutexLocker lock(&m_groupsMutex);
        if (m_dlnaSession == session) m_dlnaSession = nullptr;
        m_dlnaStatus = finalStatus;
    }
    // start() 正在嵌套事件循环中时不能 deleteLater（否则可能在 start 栈帧存活时析构），
    // 由 startDlnaCast() 在 start() 返回后负责销毁（失败/已取消路径）。
    if (!wasStarting) session->deleteLater();
    qCInfo(lcOrchestrator).noquote() << QStringLiteral("lsc.dlna: %1").arg(finalStatus);
    emit dlnaCastStateChanged(false, finalStatus);
    // DLNA 投送结束：非扩展状态且无其他会话占用时同步关闭虚拟屏幕。
    if (m_virtualDisplay && m_virtualDisplay->isEnabled()) {
        autoReleaseSecondaryIfIdle();
    }
}

bool SessionOrchestrator::isDlnaCasting() const {
    QMutexLocker lock(&m_groupsMutex);
    // 含 starting 态：启动期间（AVTransport 嵌套事件循环）UI 的停止按钮必须可用。
    return m_dlnaSession != nullptr;
}

QString SessionOrchestrator::dlnaCastStatus() const {
    QMutexLocker lock(&m_groupsMutex);
    if (m_dlnaSession) return m_dlnaSession->status();
    return m_dlnaStatus;
}

// ---------------------------------------------------------------- IControlHost
bool SessionOrchestrator::lookupDevice(const QByteArray& deviceId, bool* blocked, bool* autoAllow,
                                      QString* name, QByteArray* identityPub) {
    const QString id = QString::fromLatin1(deviceId.toHex());
    const DeviceRecord* rec = m_registry ? m_registry->find(id) : nullptr;
    if (!rec) {
        if (blocked) *blocked = false;
        if (autoAllow) *autoAllow = false;
        if (name) *name = QString();
        if (identityPub) *identityPub = QByteArray();
        return false;
    }
    if (blocked) *blocked = rec->blocked();
    if (autoAllow) *autoAllow = rec->autoAllow;
    if (name) *name = rec->name;
    if (identityPub) *identityPub = rec->identityPub();
    return true;
}

QByteArray SessionOrchestrator::storedPsk(const QByteArray& deviceId) {
    if (!m_trust) return {};
    return m_trust->psk(QString::fromLatin1(deviceId.toHex()));
}

void SessionOrchestrator::forgetPairing(const QByteArray& deviceId) {
    if (deviceId.isEmpty()) return;
    const QString hex = QString::fromLatin1(deviceId.toHex());
    if (m_trust) m_trust->removePsk(hex);
    if (m_registry) m_registry->forget(hex);
    // 自动 forget（密钥不一致 / 身份漂移）：
    //   - 撤销该设备的 resume token，堵住 30s 内旧 PSK 仍可 RESUME_REQ 的窗口；
    //   - 清掉"刚授权过"的复用缓存，身份变化后必须重新弹窗人工确认；
    //   - 不写 denied-consent 冷却（那是 UI 手动"移除设备"的语义，见 forgetDevice）。
    if (m_control) {
        m_control->revokeResumeTokens(deviceId);
        m_control->clearDecryptFailures(deviceId);
    }
    m_allowConsentUntil.remove(hex);
    qCWarning(lcOrchestrator) << "密钥/凭据不一致：已清除该设备配对信息，下次握手将重新人工确认 device="
                              << hex.left(8);
    emit devicesChanged();
}

bool SessionOrchestrator::storePairing(const DeviceInfo& device, const QByteArray& psk,
                                       const ConsentDecision& consent) {
    if (!m_registry || !m_trust) return false;
    m_registry->upsert(device, true, consent.always);
    const bool ok = m_trust->setPsk(device.id, psk);
    emit devicesChanged();
    return ok;
}

ConsentDecision SessionOrchestrator::requestConsent(const DeviceInfo& device,
                                                    const QString& pcFingerprint,
                                                    const QString& sixDigitCode, int timeoutMs) {
    // 测试钩子（默认关闭）：LSC_TEST_AUTO_ALLOW=1 时跳过人工确认，便于
    // 无人值守的端到端联调；生产环境不设置该环境变量。
    if (qEnvironmentVariable("LSC_TEST_AUTO_ALLOW") == QLatin1String("1")) {
        qCWarning(lcOrchestrator) << "LSC_TEST_AUTO_ALLOW=1：跳过人工确认（测试模式）设备"
                                  << device.name;
        ConsentDecision autoAllow;
        autoAllow.allow = true;
        autoAllow.always = true;
        autoAllow.allowInput = true;
        return autoAllow;
    }
    if (!m_consentGate) {
        qCWarning(lcOrchestrator) << "没有 UI 确认门，拒绝未知设备";
        return ConsentDecision{};
    }

    // 拒绝冷却：同一设备被拒绝后 10 分钟内静默拒绝，不再弹窗。
    // TV 端断线后每约 60s 自动重连一次；没有这层冷却时会把确认框刷成"弹窗风暴"
    // （用户反馈：移除已配对设备后仍反复提示旧电脑需要匹配）。
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (!device.id.isEmpty()) {
        const qint64 until = m_deniedConsentUntil.value(device.id, 0);
        if (until > now) {
            qCDebug(lcOrchestrator) << "确认冷却中，静默拒绝设备" << device.name;
            return ConsentDecision{};
        }
        // 授权缓存：TV 的配对页会新建一条控制会话，PC 上可能同时存在两条（一条被顶掉）。
        // 人工授权只覆盖了其中一条，另一条会永远停在 ConsentPending。
        // 短时间内同设备的后续请求直接复用"允许"，配对才能在同一轮里走完。
        const auto cached = m_allowConsentUntil.find(device.id);
        if (cached != m_allowConsentUntil.end() && cached.value() > now) {
            qCInfo(lcOrchestrator) << "复用刚完成的授权（120s 内同设备）" << device.name;
            ConsentDecision reuse;
            reuse.allow = true;
            reuse.always = true;
            reuse.allowInput = true;
            return reuse;
        }
    }

    ConsentDecision decision = m_consentGate->request(device, pcFingerprint, sixDigitCode,
                                                      timeoutMs);
    if (!decision.allow && !device.id.isEmpty()) {
        m_deniedConsentUntil.insert(device.id, now + 10 * 60 * 1000);
    } else if (decision.allow && !device.id.isEmpty()) {
        m_deniedConsentUntil.remove(device.id);
        m_allowConsentUntil.insert(device.id, now + 120 * 1000);
    }
    return decision;
}

void SessionOrchestrator::onSessionAuthenticated(ControlSession* session) {
    if (!session) return;
    // 同设备新会话接管：关闭旧会话，避免多路推流 + KEYFRAME_REQ 风暴
    if (session->server()) {
        session->server()->closeOtherSessionsForDevice(session->deviceIdHex(), session);
    }
    if (m_registry) m_registry->touch(session->deviceIdHex(), session->peerAddress().toString());
    // TV 上报的显示模式落盘（HELLO 0x002B）；用户已开副屏时按 TV 最高分辨率自动升级。
    if (session->displayWidth() > 0 && session->displayHeight() > 0) {
        if (m_registry) {
            m_registry->setDisplayMode(session->deviceIdHex(), session->displayWidth(),
                                       session->displayHeight(), session->displayHz());
        }
        maybeUpgradeSecondaryForTv(QSize(session->displayWidth(), session->displayHeight()));
    }
    // 预绑定 Target：同一设备复用上次的布局
    if (session->layoutTarget().isEmpty()) {
        if (ScreenTarget* t = m_layout->findByDevice(session->deviceIdHex())) {
            session->setLayoutTarget(t->id);
            session->sendLayoutUpdate(*t);
        }
    }
    emit sessionStateChanged(session->sessionId(), SessionState::Authenticated,
                             session->deviceName());
}

void SessionOrchestrator::onSessionClosed(ControlSession* session) {
    if (!session) return;
    detachSession(session);
    m_sessionConfig.remove(session->sessionId());
    m_sessionBitrate.remove(session->sessionId());
    m_lastQosMs.remove(session->sessionId());
    m_lastStatsCounters.remove(session->sessionId());
    m_lastSenderDroppedQueued.remove(session->sessionId());
    m_qosWindows.remove(session->sessionId());
    m_sessionQosState.remove(session->sessionId());
    m_lastSenderThroughput.remove(session->sessionId());
    emit sessionStateChanged(session->sessionId(), SessionState::Closed, QString());
}

void SessionOrchestrator::onSessionHeartbeat(ControlSession* session, int level) {
    Group* group = groupOfSession(session ? session->sessionId() : 0);
    if (!group) return;
    const quint32 cfgBitrate = m_sessionConfig.value(session->sessionId()).bitrateKbps;
    const quint32 reduced = level >= 2 ? std::max<quint32>(1000, cfgBitrate / 2)
                                       : std::max<quint32>(1000, quint32(cfgBitrate * 0.8));
    {
        QMutexLocker lock(&group->mutex);
        for (StreamSender* s : group->senders) s->updateBitrate(reduced);
    }
    group->encoder->setBitrate(reduced);
    emit sessionStateChanged(session->sessionId(),
                             level >= 2 ? SessionState::Suspended : SessionState::Degraded,
                             level >= 2 ? QStringLiteral("心跳 10s 未达") : QStringLiteral("心跳 6s 未达"));
}

StreamConfig SessionOrchestrator::applyStreamConfig(ControlSession* session,
                                                    const StreamConfig& requested,
                                                    quint16* errorCode, QString* errorText) {
    // 投屏开关已关闭：拒绝该设备的起播（ACK 带回错误码，ControlServer 不会进入串流）。
    if (session && m_castDisabled.contains(session->deviceIdHex())) {
        if (errorCode) *errorCode = proto::ErrInvalidState;
        if (errorText) *errorText = QStringLiteral("电脑端已暂停该设备的投屏");
        qCInfo(lcOrchestrator).noquote()
            << QStringLiteral("设备 %1 投屏已暂停：拒绝起播").arg(session->deviceIdHex().left(8));
        return requested;
    }
    // 能力协商（D1/D2）：AUTO 只在"TV 声明 H265_DEC 且 PC 有硬件 HEVC 编码器"时升级；
    // 显式 H265 但任一侧不满足 → 回填实际生效的 H264 + 0x1008（协议允许 ACK 回填实际值）。
    const quint64 tvCaps = session ? session->clientCaps() : 0;
    const bool pcHasHwHevc = m_encoderManager && m_encoderManager->hasHardwareEncoder(Codec::H265);
    quint16 negotiateErr = 0;
    QString negotiateText;
    StreamConfig actual = negotiateStreamConfig(requested, maxBitrateKbps(), tvCaps,
                                                pcHasHwHevc, &negotiateErr, &negotiateText);
    if (negotiateErr != 0) {
        qCWarning(lcOrchestrator) << "流配置协商回退: 请求" << toString(requested.codec)
                                  << "→" << toString(actual.codec) << "codec 0x"
                                  << QString::number(negotiateErr, 16) << negotiateText
                                  << "tv_caps=0x" << QString::number(tvCaps, 16)
                                  << "pc_hw_hevc=" << pcHasHwHevc;
    } else {
        qCInfo(lcOrchestrator) << "流配置 codec 协商: 请求" << toString(requested.codec) << "→"
                               << toString(actual.codec) << "tv_caps=0x"
                               << QString::number(tvCaps, 16) << "pc_hw_hevc=" << pcHasHwHevc;
    }
    // 测试用强制档位：LSC_FORCE_SPEC="1280x720@30/4000"（宽x高@fps/码率kbps）
    // 仅用于性能采样，未设置时完全不影响正常协商。
    const QString forced = qEnvironmentVariable("LSC_FORCE_SPEC");
    if (!forced.isEmpty()) {
        const QRegularExpression re(QStringLiteral("^(\\d+)x(\\d+)@(\\d+)/(\\d+)$"));
        const auto m = re.match(forced);
        if (m.hasMatch()) {
            actual.width = quint16(m.captured(1).toInt());
            actual.height = quint16(m.captured(2).toInt());
            actual.fps = quint8(m.captured(3).toInt());
            actual.bitrateKbps = quint32(m.captured(4).toInt());
            qCInfo(lcOrchestrator) << "LSC_FORCE_SPEC 生效：" << forced;
        }
    }
    // PC 侧投送参数偏好（首页投送对话框里选的分辨率/码率）：TV App 回连时按此钳制，
    // 放在 CPU 采集钳制之前，安全钳制仍然优先。
    if (session) {
        const auto prefIt = m_castPrefs.constFind(session->deviceIdHex());
        if (prefIt != m_castPrefs.constEnd() && prefIt->valid) {
            const CastPreference& pref = prefIt.value();
            if (pref.width >= 16 && pref.height >= 16) {
                actual.width = pref.width;
                actual.height = pref.height;
            }
            if (pref.maxBitrateKbps > 0) {
                actual.bitrateKbps = std::min<quint32>(actual.bitrateKbps, pref.maxBitrateKbps);
            }
            qCInfo(lcOrchestrator).noquote()
                << QStringLiteral("lsc.cast: 应用 PC 投送偏好 → %1x%2 ≤%3kbps")
                       .arg(actual.width)
                       .arg(actual.height)
                       .arg(actual.bitrateKbps);
        }
    }
    // GDI 回退后端是 CPU 采集（BitBlt + BGRA→NV12 + 缩放），1080p 实测只有 ~2fps。
    // 预览阶段对 GDI 会话钳制到 720p30 / 8Mbps，优先保证"跟手"而不是分辨率。
    // 注意：applyStreamConfig 早于采集启动，backend 尚未确定；RDP 会话必然走 GDI
    // （DXGI DuplicateOutput 返回 E_ACCESSDENIED），因此同时用会话类型判断。
    const QString backend = m_capture ? m_capture->currentBackend() : QString();
    const bool cpuCapture = backend.compare(QStringLiteral("GDI"), Qt::CaseInsensitive) == 0 ||
                            GetSystemMetrics(SM_REMOTESESSION) != 0;
    if (cpuCapture) {
        actual.width = quint16(std::min<int>(actual.width, 1280));
        actual.height = quint16(std::min<int>(actual.height, 720));
        actual.fps = quint8(std::min<int>(actual.fps, 30));
        actual.bitrateKbps = std::min<quint32>(actual.bitrateKbps, 8000);
        qCInfo(lcOrchestrator) << "CPU 采集后端：流配置钳制为"
                               << actual.width << "x" << actual.height << "@" << actual.fps
                               << actual.bitrateKbps << "kbps";
    }
    // ACK 携带实际生效值；若发生了 codec 回填，error_code/error_text 一并回传（0x1008）。
    // 音频：仅在“客户端请求 + TV 声明 AUDIO_OPUS + 本机编码器可用”时生效，否则回填 0。
    const bool tvAudioCap = (tvCaps & proto::caps::kCapAudioOpus) != 0;
    actual.audio = requested.audio && tvAudioCap && audioAvailable() &&
                   deviceAudioEnabled(session ? session->deviceIdHex() : QString());
    if (requested.audio && !actual.audio) {
        qCInfo(lcOrchestrator).noquote()
            << QStringLiteral("lsc.audio: 请求音频但不可用 → 回填 audio=0（tvCaps=0x%1 pcAudio=%2）")
                   .arg(tvCaps, 0, 16)
                   .arg(audioAvailable() ? 1 : 0);
    }
    if (errorCode) *errorCode = negotiateErr;
    if (errorText) *errorText = negotiateText;
    // PC 侧投送偏好里的音频开关：用户明确关掉音频时不发音频流。
    if (session && actual.audio) {
        const auto prefIt = m_castPrefs.constFind(session->deviceIdHex());
        if (prefIt != m_castPrefs.constEnd() && prefIt->valid && !prefIt->audio) {
            actual.audio = false;
            qCInfo(lcOrchestrator).noquote()
                << QStringLiteral("lsc.cast: PC 投送偏好关闭音频 → audio=0");
        }
    }
    if (session) {
        m_sessionConfig.insert(session->sessionId(), actual);
        if (session->isStreaming()) updateSessionAudio(session);
    }
    qCInfo(lcOrchestrator) << "流配置 session" << (session ? session->sessionId() : 0)
                           << actual.width << "x" << actual.height << "@" << actual.fps
                           << actual.bitrateKbps << "kbps" << toString(actual.codec);
    return actual;
}

ScreenTarget SessionOrchestrator::ensureTargetForSession(ControlSession* session,
                                                         const StreamConfig& config) {
    if (!session) return ScreenTarget{};
    const QString deviceId = session->deviceIdHex();
    const bool extend = displayMode(deviceId) == DisplayMode::Extend;

    // 持久化的 layout 里存的是 \\.\DISPLAYxx，重启/换会话后可能已经不存在（尤其 RDP 会话切换、
    // 虚拟显示驱动重建）。旧目标直接复用会让 resolveCaptureConfig 失败 → startStream 静默失败
    // → TV 端 rx=0 反复重连。这里做一次存在性校验，必要时重绑到主屏。
    auto monitorExists = [](const QString& path) {
        if (path.isEmpty()) return false;
        for (const MonitorInfo& m : CaptureEngine::enumerateMonitors()) {
            if (m.deviceName == path) return true;
        }
        return false;
    };
    auto rebindIfStale = [&](ScreenTarget* t) {
        if (!t) return;
        if (monitorExists(t->monitorPath) && !(extend && t->sourceKind != SourceKind::Virtual)) {
            return;
        }
        // 扩展模式：复用已有目标时也要把它切到虚拟屏，否则会一直镜像主屏
        if (extend) {
            ScreenTarget vt;
            vt.alias = t->alias;
            vt.config = config;
            QString verr;
            if (m_targets->createVirtualDisplayTarget(&vt, &verr)) {
                m_layout->setSourceMirror(t->id, vt.displayId, vt.monitorPath);
                t->sourceKind = SourceKind::Virtual;
                t->sourceRect = QRect();
                qCInfo(lcOrchestrator).noquote()
                    << QStringLiteral("目标 %1 切到扩展屏 %2").arg(t->id, vt.monitorPath);
                return;
            }
            qCWarning(lcOrchestrator) << "扩展屏不可用，保持镜像:" << verr;
        }
        if (monitorExists(t->monitorPath)) return;
        const QVector<MonitorInfo> ms = CaptureEngine::enumerateMonitors();
        if (ms.isEmpty()) return;
        MonitorInfo pick = ms.first();
        for (const MonitorInfo& m : ms) {
            if (m.primary) {
                pick = m;
                break;
            }
        }
        m_layout->setSourceMirror(t->id, pick.id, pick.deviceName);
        t->sourceKind = SourceKind::Mirror;
        t->sourceRect = QRect();
        qCWarning(lcOrchestrator).noquote()
            << QStringLiteral("目标 %1 的显示器 %2 已不存在，重绑到 %3")
                   .arg(t->id, t->monitorPath, pick.deviceName);
    };

    const QString existing = session->layoutTarget();
    if (!existing.isEmpty()) {
        if (ScreenTarget* t = m_layout->findMutable(existing)) {
            rebindIfStale(t);
            m_layout->setConfig(existing, config);
            return *t;
        }
    }
    if (ScreenTarget* t = m_layout->findByDevice(session->deviceIdHex())) {
        rebindIfStale(t);
        m_layout->setConfig(t->id, config);
        session->setLayoutTarget(t->id);
        return *t;
    }

    // 扩展模式：为会话创建一块 OS 级虚拟屏（IddCx），TV 即"第二显示器"。
    // 失败时回退到镜像主屏，保证仍能投屏。
    if (extend) {
        ScreenTarget vt;
        vt.alias = session->deviceName();
        vt.deviceId = session->deviceIdHex();
        vt.config = config;
        QString vErr;
        if (m_targets->createVirtualDisplayTarget(&vt, &vErr)) {
            const QVector<MonitorInfo> ms = CaptureEngine::enumerateMonitors();
            MonitorInfo mi;
            bool found = false;
            for (const MonitorInfo& m : ms) {
                if (m.deviceName == vt.monitorPath) {
                    mi = m;
                    found = true;
                    break;
                }
            }
            if (found) {
                DeviceInfo device;
                device.id = session->deviceIdHex();
                device.name = session->deviceName();
                const QString targetId = m_layout->addTarget(device, mi, config);
                session->setLayoutTarget(targetId);
                if (ScreenTarget* t = m_layout->findMutable(targetId)) {
                    t->sourceKind = SourceKind::Virtual;
                    t->monitorPath = vt.monitorPath;
                    t->displayId = vt.displayId;
                    qCInfo(lcOrchestrator).noquote()
                        << QStringLiteral("扩展模式：虚拟屏 %1 (id=%2) 已注册为 Target %3")
                               .arg(vt.monitorPath)
                               .arg(vt.displayId)
                               .arg(targetId);
                    return *t;
                }
            }
        } else {
            qCWarning(lcOrchestrator) << "扩展模式创建虚拟屏失败，回退镜像主屏:" << vErr;
        }
    }

    // 新建：默认镜像主屏
    const QVector<MonitorInfo> monitors = CaptureEngine::enumerateMonitors();
    if (monitors.isEmpty()) return ScreenTarget{};
    MonitorInfo primary = monitors.first();
    for (const MonitorInfo& m : monitors) {
        if (m.primary) {
            primary = m;
            break;
        }
    }
    DeviceInfo device;
    device.id = session->deviceIdHex();
    device.name = session->deviceName();
    const QString targetId = m_layout->addTarget(device, primary, config);
    session->setLayoutTarget(targetId);
    if (const ScreenTarget* t = m_layout->find(targetId)) return *t;
    return ScreenTarget{};
}

bool SessionOrchestrator::startStream(ControlSession* session, quint16* errorCode,
                                      QString* errorText) {
    if (!session) return false;
    auto fail = [&](quint16 code, const QString& text) {
        if (errorCode) *errorCode = code;
        if (errorText) *errorText = text;
        // 开始串流失败必须留下原因：否则客户端只表现为"连上又断开"，无从排查
        qCWarning(lcOrchestrator).noquote()
            << QStringLiteral("开始串流失败 0x%1: %2").arg(code, 4, 16, QLatin1Char('0')).arg(text);
        return false;
    };

    const StreamConfig config = m_sessionConfig.value(session->sessionId(), session->config());
    ScreenTarget target = ensureTargetForSession(session, config);
    if (target.id.isEmpty()) return fail(proto::ErrCaptureFailed, QStringLiteral("没有可用显示器"));

    DxgiDisplaySource::Config captureCfg;
    QString resolveError;
    if (!m_targets->resolveCaptureConfig(target, &captureCfg, &resolveError)) {
        return fail(proto::ErrSourceLost, resolveError);
    }

    // 容量准入（已知容量时）
    {
        QMutexLocker lock(&m_groupsMutex);
        if (m_capacity.maxSessions > 0 && !m_groups.contains(LayoutModel::groupKey(target)) &&
            m_groups.size() >= m_capacity.maxSessions) {
            return fail(proto::ErrCapacityExceeded,
                        QStringLiteral("GPU 编码会话已满（%1/%2），请关闭其他投屏")
                            .arg(m_groups.size())
                            .arg(m_capacity.maxSessions));
        }
    }

    const QString key = LayoutModel::groupKey(target);
    Group* group = findGroup(key);
    if (!group) {
        group = createGroup(target, captureCfg, &resolveError);
        if (!group) return fail(proto::ErrEncoderFailed, resolveError);
    }
    attachSession(group, session);
    session->setStreaming(true);
    updateSessionAudio(session);
    emit sessionStateChanged(session->sessionId(), SessionState::Streaming, target.alias);
    emit streamingIndicatorChanged(true, session->deviceName());
    qCInfo(lcOrchestrator) << "会话开始串流 session" << session->sessionId() << "target"
                           << target.id << "group" << key;
    return true;
}

void SessionOrchestrator::stopStream(ControlSession* session, quint8 reason) {
    Q_UNUSED(reason)
    if (!session) return;
    detachSession(session);
    session->setStreaming(false);
    emit streamingIndicatorChanged(false, session->deviceName());
    emit sessionStateChanged(session->sessionId(), SessionState::Authenticated, QString());
}

void SessionOrchestrator::onStats(ControlSession* session, const SessionStats& stats) {
    if (!session) return;
    applyQos(session, stats);
    emit statsUpdated(session->sessionId(), stats);
}

void SessionOrchestrator::applyQos(ControlSession* session, const SessionStats& stats) {
    const quint32 sid = session->sessionId();
    const StreamConfig cfg = m_sessionConfig.value(sid);
    if (cfg.bitrateKbps == 0) return;

    const qint64 now = QDateTime::currentMSecsSinceEpoch();

    // --- 0) V2：每次 STATS 同步 sender 的网络质量输入（FEC 比例 / NACK 死线）---
    {
        Group* qosGroup = groupOfSession(sid);
        if (qosGroup) {
            QMutexLocker lock(&qosGroup->mutex);
            if (StreamSender* s = qosGroup->senders.value(session->sessionTag(), nullptr)) {
                s->updateNetworkQuality(stats.lossPermille, qint64(stats.rttMs),
                                        stats.trendDelayMs);
            }
        }
    }

    // --- 1) 累计计数 → 本区间增量 ---
    quint64 dRecv = 0;
    quint64 dLostNet = 0;
    bool haveSample = false;
    // 2s 窗口内累计的发送端丢弃/发送量（降级阶梯与码率自愈的本地丢弃判据用窗口增量）
    quint64 senderDroppedThisWindow = 0;
    quint64 sentPacketsWindow = 0;
    if (stats.recvPackets + stats.lostPackets > 0) {
        const QPair<quint64, quint64> prev =
            m_lastStatsCounters.value(sid, qMakePair<quint64, quint64>(0, 0));
        dRecv = qosRecvDelta(prev.first, stats.recvPackets);
        // 关键修复（真机 991‰ 假丢包根因）：TV 的 lostPackets = expected - recv，
        // UDP 乱序到达时 recv 会 +1 而 expected 不变 → 累计 lost 偶尔**回退**。
        // 回退按 0 处理（旧代码把回退当"计数器重置"、取整个累计值，直接造成假丢包）。
        const quint64 dLost = qosLostDelta(prev.second, stats.lostPackets);
        m_lastStatsCounters.insert(sid, qMakePair(stats.recvPackets, stats.lostPackets));

        // 发送端主动丢弃的分片（队列裁剪/IDR 合并）分配了 packetSeq 却从未发出，
        // TV 按 seq 跨度会记成 lost —— 这不是网络丢包，必须扣除。
        quint64 senderDropped = 0;
        quint64 sentPackets = 0;
        if (Group* qosGroup = groupOfSession(sid)) {
            quint64 totalDropped = 0;
            quint64 totalPackets = 0;
            {
                QMutexLocker lock(&qosGroup->mutex);
                // 只取本会话的 sender（同 group 可能挂着多条会话，丢别人的账会算错）
                if (StreamSender* s = qosGroup->senders.value(session->sessionTag(), nullptr)) {
                    const StreamSender::Stats st = s->stats();
                    totalDropped = st.droppedQueued;
                    totalPackets = st.packets;
                }
            }
            const quint64 prevDropped = m_lastSenderDroppedQueued.value(sid, 0);
            senderDropped = totalDropped >= prevDropped ? totalDropped - prevDropped : totalDropped;
            m_lastSenderDroppedQueued.insert(sid, totalDropped);
            // 本窗口发送分片数（本地丢弃率分母，做差；计数回退按新值处理）
            const QPair<quint64, quint64> prevThroughput =
                m_lastSenderThroughput.value(sid, qMakePair<quint64, quint64>(0, 0));
            sentPackets = qosRecvDelta(prevThroughput.first, totalPackets);
            m_lastSenderThroughput.insert(sid, qMakePair(totalPackets, totalDropped));
        }
        senderDroppedThisWindow += senderDropped;
        sentPacketsWindow += sentPackets;
        dLostNet = dLost > senderDropped ? dLost - senderDropped : 0;
        haveSample = true;

        // (a) 网络丢包率与本地丢弃率取较大者参与阈值判断（契约 §6.4）
        const quint32 localDrop = qosLocalDropPermille(senderDropped, sentPackets);
        if (localDrop >= 150) {
            SessionQosState& st = m_sessionQosState[sid];
            if (now - st.lastLocalDropMs >= 500) {
                st.lastLocalDropMs = now;
                quint32 currentFast = m_sessionBitrate.value(sid, cfg.bitrateKbps);
                const quint32 floorKbps = bitrateFloorFor(cfg);
                const quint32 target = std::max<quint32>(floorKbps, quint32(currentFast * 0.75));
                if (target < currentFast) {
                    currentFast = target;
                    m_sessionBitrate.insert(sid, currentFast);
                    Group* fg = groupOfSession(sid);
                    if (fg) {
                        // P1-6：落地取组内活跃成员目标码率最小值（与慢窗一致）
                        const quint32 applyFast = groupTargetBitrate(fg, currentFast);
                        {
                            QMutexLocker lock(&fg->mutex);
                            for (StreamSender* s : fg->senders) s->updateBitrate(applyFast);
                            fg->currentKbps = applyFast;
                        }
                        if (fg->encoder) fg->encoder->setBitrate(applyFast);
                        qCInfo(lcOrchestrator).noquote()
                            << QStringLiteral("lsc.abr: 本地丢弃 %1‰ → 码率 %2 kbps")
                                   .arg(localDrop).arg(applyFast);
                    }
                }
            }
        }
    }

    // --- 2) 2s 评估窗：500ms 单样本不足以判定，临界点上会来回跳（真机 2000↔3000） ---
    QosWindow& win = m_qosWindows[sid];
    if (win.startMs == 0) win.startMs = now;
    win.recv += dRecv;
    win.lost += dLostNet;
    if (now - win.startMs < 2000) return;

    const quint64 total = win.recv + win.lost;
    quint32 lossPermille = stats.lossPermille;
    if (haveSample && total >= 20) {
        lossPermille = qosLossPermille(win.recv, win.lost);
    }
    win.recv = 0;
    win.lost = 0;
    win.startMs = now;

    // (d) 降级后的逐级回升：干净窗（窗口 loss<=10‰ 且本地无丢帧）持续 15s 才回一档
    Group* rg = groupOfSession(sid);
    if (rg) {
        if (maybeRecoverGroup(rg, lossPermille, senderDroppedThisWindow > 0, now)) {
            // 回升改了 g->config（分辨率/fps/码率）：同步 m_sessionConfig，
            // 否则后续窗口的地板/帧预算/上限仍按旧档位计算。
            syncSessionConfigFromGroup(rg);
        }
    }

    // (b) decodeMs 预算判别：解码持续超过帧间隔预算 1.2 倍时，降码率无益，
    //     优先走降级阶梯（降 fps/分辨率）而不是继续砍码率（契约 §6.4）。
    const double frameBudgetMs = 1000.0 / std::max(24.0, double(cfg.fps));
    const bool decodeOveruse = stats.decodeMs > 0 &&
                               double(stats.decodeMs) > frameBudgetMs * 1.2;

    quint32 current = m_sessionBitrate.value(sid, cfg.bitrateKbps);
    const quint32 before = current;
    bool down = false;
    if (lossPermille >= 500) {
        current = quint32(current * 0.5);       // 极端丢包：立即砍半（链路已不可用，优先恢复连通）
        down = true;
    } else if (lossPermille >= 150) {
        current = quint32(current * 0.6);       // 严重丢包：直接砍到 6 折（WiFi 拥塞时最有效）
        down = true;
    } else if (lossPermille >= 80) {
        current = quint32(current * 0.8);
        down = true;
    } else if (lossPermille >= 30) {
        current = quint32(current * 0.9);
        down = true;
    } else if (lossPermille <= 10 && current < cfg.bitrateKbps && total >= 20 && !decodeOveruse) {
        // 升档迟滞：连续 2 个干净窗口（≈4s）且距上次降档 ≥5s 才 ×1.5 回升，
        // 避免在阈值附近 2000↔3000 来回跳（真机 8 秒 4 次换挡）。
        win.cleanWindows++;
        if (win.cleanWindows >= 2 && now - win.lastDownMs >= 5000) {
            current = std::min<quint32>(cfg.bitrateKbps,
                                        current + std::max<quint32>(512, current / 2));
            win.cleanWindows = 0;
        }
    } else {
        win.cleanWindows = 0;
    }
    if (down) {
        win.cleanWindows = 0;
        win.lastDownMs = now;
    }

    // 地板按分辨率：1080p 的一个 IDR 约 150-180KB（≈1.4Mbit），码率低于约 2000kbps 时
    // 单帧就会超过 TV 的大帧超时（500-1200ms）→ 关键帧永远凑不齐 → 画面永久冻结。
    // 4K IDR 可达 1-3MB：地板必须同步抬高，否则重演 1080p 的死循环。
    const quint32 floorKbps = bitrateFloorFor(cfg);
    current = std::max<quint32>(floorKbps, current);

    Group* g = groupOfSession(sid);
    // (c) 到达地板仍持续丢包/本地丢帧 → 触发降级阶梯（fps → 分辨率，契约 §6.4）。
    //     降级失败（节流中/已到底）不早退：继续走本窗口正常的码率状态写入，
    //     否则节流的 5s 内 ABR 状态（m_sessionBitrate/win.lastDownMs/IDR 间隔）全部停摆。
    bool degradedNow = false;
    if (g && current <= floorKbps && (lossPermille >= 150 || decodeOveruse)) {
        degradedNow = degradeGroup(g, decodeOveruse ? 3 : 2, now);
    }
    if (degradedNow) {
        // 降级改了 g->config 与组内码率：同步会话配置与目标码率（地板随新档位抬高）
        syncSessionConfigFromGroup(g);
        m_sessionBitrate.insert(sid, g->config.bitrateKbps);
        win.lastDownMs = now;
        win.cleanWindows = 0;
        qCInfo(lcOrchestrator).noquote()
            << QStringLiteral("lsc.abr: 降级生效，会话目标码率同步为 %1 kbps（新档 %2x%3@%4）")
                   .arg(g->config.bitrateKbps)
                   .arg(g->config.width).arg(g->config.height).arg(g->config.fps);
        return;
    }

    // P0-1 编码器"码率不生效"自愈：实测输出 > 目标×1.35 且伴随丢弃/丢包时，
    // 连续 3 个周期 → 第 1 次重新 setBitrate；再持续 3s → 重建编码器（HEVC 缺陷 MFT
    // 忽略码率时切 H264）。注意这条检查只在有样本时进行，且降级阶梯优先。
    checkEncoderBitrateHealth(g, sid, current, lossPermille, senderDroppedThisWindow,
                              qosLocalDropPermille(senderDroppedThisWindow, sentPacketsWindow),
                              now);

    if (g) {
        // KEYFRAME_REQ 节流与自适应 IDR 间隔都读 group->currentKbps；码率没变也要同步。
        QMutexLocker lock(&g->mutex);
        g->currentKbps = current;
    }
    if (current == before) return;

    // 8%–15% 丢包：画面多半已花，补一个 IDR 重建参考链（统一入口，按当前码率节流）。
    if (lossPermille >= 80 && lossPermille < 150 && g) {
        requestKeyframeForGroup(g, 2, "abr");
    }

    m_sessionBitrate.insert(sid, current);
    m_lastQosMs.insert(sid, now);
    if (!g) return;
    // (P1-6) 多会话共享 Group：落地编码器与全部 sender 的码率取组内所有活跃成员
    // 目标码率的最小值（本次决策的 current 已插入，min() 自然包含它），
    // 避免不同质量会话互相覆盖（低质量降到 4Mbps 后不能被另一条拉回 16Mbps）。
    const quint32 applyKbps = groupTargetBitrate(g, current);
    {
        QMutexLocker lock(&g->mutex);
        for (StreamSender* s : g->senders) s->updateBitrate(applyKbps);
    }
    if (g->encoder) g->encoder->setBitrate(applyKbps);

    // 低码率下 IDR 相对带宽更贵（150KB 在 2Mbps 下要 0.6s）：拉长时间驱动 IDR，
    // 把带宽还给 P 帧；恢复高码率后再放回 1s，保证丢关键帧后的恢复速度。
    const quint16 wantIdrMs = current < 2500 ? 3000 : (current < 4500 ? 2000 : 1000);
    {
        QMutexLocker lock(&g->mutex);
        if (g->idrIntervalMs != wantIdrMs) {
            g->idrIntervalMs = wantIdrMs;
            if (g->encoder) g->encoder->setKeyframeIntervalMs(wantIdrMs);
        }
    }
    qCInfo(lcOrchestrator).noquote()
        << QStringLiteral("lsc.abr: 丢包 %1‰(2s窗) → 码率 %2 → %3 kbps"
                          "（配置上限 %4，时间驱动 IDR %5ms）")
               .arg(lossPermille)
               .arg(before)
               .arg(current)
               .arg(cfg.bitrateKbps)
               .arg(wantIdrMs);
}

// ---------------------------------------------------------------- ABR V2 辅助
/** 按分辨率地板码率（契约 §6.4 沿用现有档位；1080p=2000 / 1440p=4000 / 4K=8000）。 */
quint32 SessionOrchestrator::bitrateFloorFor(const StreamConfig& cfg) {
    return cfg.height >= 2160 ? 8000u
         : cfg.height >= 1440 ? 4000u
         : cfg.height >= 1080 ? 2000u
         : (cfg.height >= 720 ? 1200u : 800u);
}

/** STATS_FAST 18B payload（小端，契约 §3）：loss u16 | lost u32 | recv u32 |
 *  jitter u16 | trend i16 | decode u16 | buffer u16。rttMs 用 decodeMs 同字段近似无——
 *  payload 不含 rtt，返回 rttMs=0（调用方以 sender 内部默认 10ms 兜底）。 */
bool SessionOrchestrator::parseStatsFastPayload(const QByteArray& payload, quint32* lossPermille,
                                                qint32* trendDelayMs, quint32* decodeMs,
                                                quint32* rttMs) {
    if (lossPermille) *lossPermille = 0;
    if (trendDelayMs) *trendDelayMs = 0;
    if (decodeMs) *decodeMs = 0;
    if (rttMs) *rttMs = 0;
    if (payload.size() < 18) return false;  // V1 空载荷 / 不足 18B 忽略
    auto rd16 = [&payload](int off) {
        return quint16(quint8(payload.at(off)) | (quint8(payload.at(off + 1)) << 8));
    };
    auto rd32 = [&payload](int off) {
        return quint32(quint8(payload.at(off))) |
               (quint32(quint8(payload.at(off + 1))) << 8) |
               (quint32(quint8(payload.at(off + 2))) << 16) |
               (quint32(quint8(payload.at(off + 3))) << 24);
    };
    if (lossPermille) *lossPermille = rd16(0);
    Q_UNUSED(rd32)  // interval_lost/recv(2..10) 诊断用，快速 ABR 只看 lossPermille/trend
    {
        const qint16 trend = qint16(rd16(12));
        if (trendDelayMs) *trendDelayMs = trend;
    }
    if (decodeMs) *decodeMs = rd16(14);
    return true;
}

void SessionOrchestrator::applyFastQos(ControlSession* session, quint32 lossPermille,
                                       qint32 trendDelayMs) {
    if (!session) return;
    const quint32 sid = session->sessionId();
    const StreamConfig cfg = m_sessionConfig.value(sid);
    if (cfg.bitrateKbps == 0) return;
    // 只对 STREAMING/DEGRADED 且协商为 V2 的会话生效（V1 线上行为不变）。
    // Phase 枚举 Streaming=5 之后还有 Closing/Closed（6/7），不能用 `<` 比较：
    // Closing 的会话不再接受快速降档（复核：phase() < Streaming 漏掉 6/7 的反向问题
    // 不存在，但显式列白名单更不易错）。
    const ControlSession::Phase phase = session->phase();
    if (phase != ControlSession::Phase::Streaming) return;
    if (session->protoVersion() < proto::kProtocolVersionV2) return;

    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    SessionQosState& st = m_sessionQosState[sid];
    // 阈值（契约 §6.4）：loss >= 150‰ 或 trend >= 40ms
    if (lossPermille < 150 && !qosIsDelayOveruse(trendDelayMs, 40)) return;
    if (now - st.lastFastDownMs < 500) return;  // 最小间隔 500ms
    st.lastFastDownMs = now;

    quint32 current = m_sessionBitrate.value(sid, cfg.bitrateKbps);
    const quint32 floorKbps = bitrateFloorFor(cfg);
    const quint32 target = std::max<quint32>(floorKbps, quint32(current * 0.75));
    if (target >= current) return;
    current = target;
    m_sessionBitrate.insert(sid, current);
    m_lastQosMs.insert(sid, now);

    Group* g = groupOfSession(sid);
    if (!g) return;
    // P1-6：落地取组内活跃成员目标码率的最小值（与慢窗一致），避免一条会话的
    // 快速降档覆盖另一条更高/更低的目标。
    const quint32 applyKbps = groupTargetBitrate(g, current);
    {
        QMutexLocker lock(&g->mutex);
        g->currentKbps = applyKbps;
        for (StreamSender* s : g->senders) {
            s->updateBitrate(applyKbps);
            s->updateNetworkQuality(lossPermille, 0, trendDelayMs);
        }
    }
    if (g->encoder) g->encoder->setBitrate(applyKbps);
    qCInfo(lcOrchestrator).noquote()
        << QStringLiteral("lsc.abr: STATS_FAST 快速降档 loss=%1‰ trend=%2ms → 码率 %3 kbps")
               .arg(lossPermille).arg(trendDelayMs).arg(applyKbps);
}

/** 降级阶梯（契约 §6.4）：qosAction=2 降 fps（60→30 / 30→24，最低 24）；
 *  qosAction=3 降一档分辨率 3840→2560→1920→1280（高度同比例，16 对齐）。
 *  fps 档：60→30→24（每触发一次降一档，允许连续降档直到 24），随后进分辨率档。
 *  返回是否发生了降级（调用方据此同步 m_sessionConfig 等 ABR 状态）。 */
bool SessionOrchestrator::degradeGroup(Group* g, quint8 qosAction, qint64 nowMs) {
    if (!g) return false;
    StreamConfig newCfg;
    bool changed = false;
    int newLevel = 0;
    quint32 newBase = 0;
    {
        QMutexLocker lock(&g->mutex);
        if (g->lastDegradeMs != 0 && nowMs - g->lastDegradeMs < 5000) return false;  // 降档节流 5s
        newCfg = g->config;
        if (qosAction == 2 && newCfg.fps > 24) {
            // fps 档：60→30→24（每档减半/到 24 停），不受 degradedLevel 限制
            newCfg.fps = quint8(std::max<int>(24, newCfg.fps >= 60 ? 30 : 24));
            changed = true;
        } else if (qosAction == 3 || newCfg.fps <= 24) {
            // 分辨率档（fps 已最低或显式要求降分辨率）
            static const QSize ladder[] = {{3840, 2160}, {2560, 1440}, {1920, 1080}, {1280, 720}};
            int idx = 3;
            for (int i = 0; i < 4; ++i) {
                if (newCfg.width >= ladder[i].width() && newCfg.height >= ladder[i].height()) {
                    idx = i;
                    break;
                }
            }
            if (idx + 1 < 4) {
                newCfg.width = quint16(int(ladder[idx + 1].width()) & ~15);   // 16 对齐
                newCfg.height = quint16(int(ladder[idx + 1].height()) & ~15);
                changed = true;
            }
        }
        if (!changed) return false;
        newCfg.qosAction = qosAction == 2 ? 2 : 3;
        // 重建/广播用降下来的目标码率（当前 ABR 值），不是用户原始码率（契约 §6.4）
        const quint32 currentTarget = g->currentKbps;
        newCfg.bitrateKbps = std::max<quint32>(bitrateFloorFor(newCfg),
                                               std::min<quint32>(currentTarget, newCfg.bitrateKbps));
        newLevel = qosAction == 2 ? std::max(g->degradedLevel, 1) : 2;
        newBase = std::max<quint32>(bitrateFloorFor(newCfg),
                                    std::min<quint32>(g->baseBitrate, newCfg.bitrateKbps));
        g->degradedLevel = newLevel;
        g->lastDegradeMs = nowMs;
        g->lastRecoverMs = 0;  // 降档后干净窗重新计时
        g->config = newCfg;
        g->baseBitrate = newBase;
    }
    qCInfo(lcOrchestrator).noquote()
        << QStringLiteral("lsc.abr: 降级阶梯 qosAction=%1 → %2x%3@%4 %5kbps")
               .arg(qosAction)
               .arg(newCfg.width).arg(newCfg.height).arg(newCfg.fps)
               .arg(newCfg.bitrateKbps);
    restartGroupEncoder(g, newCfg, qosAction == 2 ? "degrade_fps" : "degrade_resolution");
    return true;
}

/** 逐级回升（契约 §6.4）：连续 ≥15s 干净（窗口 loss<=10‰ 且本地无丢帧）先回分辨率
 *  再回 fps（严格按 3840→2560→1920→1280 阶梯回一档 / fps×2 回一档），每次回升
 *  间隔 ≥15s，不超过 userBaseConfig。返回是否发生了回升。 */
bool SessionOrchestrator::maybeRecoverGroup(Group* g, quint32 windowLossPermille,
                                            bool localDropThisWindow, qint64 nowMs) {
    if (!g) return false;
    StreamConfig newCfg;
    quint8 qosAction = 0;
    {
        QMutexLocker lock(&g->mutex);
        if (g->degradedLevel == 0) return false;
        // 判据：本 2s 窗的 loss 与本地丢弃都要干净（单样本 loss 与窗口可能矛盾）
        const bool clean = windowLossPermille <= 10 && !localDropThisWindow;
        if (!clean) {
            g->lastRecoverMs = 0;  // 干净窗重新计时
            return false;
        }
        if (g->lastRecoverMs == 0) {
            g->lastRecoverMs = nowMs;
            return false;
        }
        if (nowMs - g->lastRecoverMs < 15000) return false;
        if (nowMs - g->lastDegradeMs < 15000) return false;  // 每次回升间隔 ≥15s

        newCfg = g->config;
        // 先回分辨率（严格按阶梯上一档，向 userBaseConfig 方向），再回 fps
        if (newCfg.width < g->userBaseConfig.width || newCfg.height < g->userBaseConfig.height) {
            static const QSize ladder[] = {{3840, 2160}, {2560, 1440}, {1920, 1080}, {1280, 720}};
            int idx = 3;
            for (int i = 0; i < 4; ++i) {
                if (newCfg.width >= ladder[i].width() && newCfg.height >= ladder[i].height()) {
                    idx = i;
                    break;
                }
            }
            // 目标档：阶梯上一档，但不超过用户基准档
            int targetIdx = idx - 1;
            while (targetIdx > 0 &&
                   (ladder[targetIdx].width() > g->userBaseConfig.width ||
                    ladder[targetIdx].height() > g->userBaseConfig.height)) {
                --targetIdx;
            }
            if (targetIdx >= 0 && targetIdx < idx) {
                newCfg.width = quint16(int(ladder[targetIdx].width()) & ~15);
                newCfg.height = quint16(int(ladder[targetIdx].height()) & ~15);
                qosAction = 3;
            }
        }
        if (qosAction == 0 && newCfg.fps < g->userBaseConfig.fps) {
            newCfg.fps = quint8(std::min<int>(g->userBaseConfig.fps,
                                              std::max<int>(24, int(newCfg.fps) * 2)));
            qosAction = 2;
        }
        if (qosAction == 0) {
            // 已完全回到用户配置：清降级状态（码率继续按原 ABR 上限回升）
            g->degradedLevel = 0;
            g->lastRecoverMs = 0;
            return false;
        }
        newCfg.qosAction = qosAction;
        newCfg.bitrateKbps = std::max<quint32>(
            bitrateFloorFor(newCfg), std::min<quint32>(g->currentKbps, newCfg.bitrateKbps));
        g->lastRecoverMs = nowMs;
        g->config = newCfg;
        if (qosAction == 3) {
            // 分辨率已回一档；fps 可能仍是降的（保持降级态直到 fps 也回满）
            g->degradedLevel = newCfg.fps < g->userBaseConfig.fps ? 1 : 0;
        } else {
            g->degradedLevel = 0;
        }
        // 码率上限随新档位放宽（地板抬高），后续 ABR 可按新上限回升
        g->baseBitrate = std::max<quint32>(
            g->baseBitrate, std::min<quint32>(g->userBaseConfig.bitrateKbps, newCfg.bitrateKbps * 2));
        g->lastDegradeMs = nowMs;  // 复用节流：回升后 5s 内不再降
    }
    qCInfo(lcOrchestrator).noquote()
        << QStringLiteral("lsc.abr: 链路干净 15s，回升 qosAction=%1 → %2x%3@%4 %5kbps")
               .arg(qosAction).arg(newCfg.width).arg(newCfg.height).arg(newCfg.fps)
               .arg(newCfg.bitrateKbps);
    restartGroupEncoder(g, newCfg, "recover");
    return true;
}

/** P0-1 "码率不生效"自愈（契约 §6.4）：实测输出 > 目标×1.35 且伴随丢包/本地丢弃，
 *  连续 3 个 2s 周期 → 第 1 次重新 setBitrate；再持续 3s → 重建编码器
 *  （HEVC 且**全部**成员支持 H264 时切 H264 绕开有缺陷的 HEVC MFT）。
 *  重建上限：累计 2 次重建后不再触发（避免无限重建循环）。 */
void SessionOrchestrator::checkEncoderBitrateHealth(Group* g, quint32 sid, quint32 targetKbps,
                                                    quint32 lossPermille, quint64 windowDropped,
                                                    quint32 localDropPermille, qint64 nowMs) {
    if (!g || !g->encoder || targetKbps == 0) return;
    if (g->encoderRebuilds.load(std::memory_order_relaxed) >= 2) return;  // 重建上限 2 次
    const quint32 measured = g->measuredEncodeKbps.load(std::memory_order_relaxed);
    if (measured == 0) return;
    // 只有伴随拥塞证据时才判定"码率没生效"：静止桌面低输出不是故障。
    // 本地丢弃用**本窗口增量**（localDropPermille 由调用方按增量计算），
    // 累计值 >0 会把历史上的一次丢弃永久当成证据。
    const bool congestion = lossPermille >= 80;
    const bool localDrop = windowDropped > 0 || localDropPermille >= 80;
    if (!(measured > targetKbps * 135 / 100 && (congestion || localDrop))) return;
    SessionQosState& st = m_sessionQosState[sid];
    ++st.encodeOveruseCycles;
    if (st.encodeOveruseCycles < 3) return;
    st.encodeOveruseCycles = 0;
    if (st.encoderBitrateResetMs == 0 || nowMs - st.encoderBitrateResetMs > 30000) {
        // 第 1 级：重新 setBitrate（希望编码器 MFT 只是丢了一次设置）
        st.encoderBitrateResetMs = nowMs;
        g->encoder->setBitrate(targetKbps);
        const quint32 restarts = quint32(g->bitrateRestarts.fetch_add(1) + 1);
        qCWarning(lcOrchestrator).noquote()
            << QStringLiteral("lsc.abr: 编码器实测 %1kbps > 目标 %2kbps ×1.35，"
                              "第 %3 次重新 setBitrate")
                   .arg(measured).arg(targetKbps).arg(restarts);
        return;
    }
    // 第 2 级：3s 后仍不生效 → 重建编码器（HEVC 缺陷 MFT 时切 H264）
    const qint64 lastReset = st.encoderBitrateResetMs;
    if (nowMs - lastReset < 3000) return;
    st.encoderBitrateResetMs = 0;
    StreamConfig newCfg;
    bool switchCodec = false;
    {
        QMutexLocker lock(&g->mutex);
        newCfg = g->config;
        newCfg.bitrateKbps = std::max(bitrateFloorFor(newCfg), quint32(targetKbps));
        // caps 读取不能在锁内再调 sessionSupportsH264（它也加 g->mutex）→ 自死锁；
        // 这里复制成员列表后在锁外判断。
        const QVector<ControlSession*> members = g->members;
        lock.unlock();
        switchCodec = newCfg.codec == Codec::H265 && allMembersSupportH264(members);
        if (switchCodec) newCfg.codec = Codec::H264;
    }
    const quint32 rebuilds = quint32(g->encoderRebuilds.fetch_add(1) + 1);
    qCWarning(lcOrchestrator).noquote()
        << QStringLiteral("lsc.abr: 码率不生效（实测 %1 ≫ 目标 %2）第 %3 级恢复 → "
                          "重建编码器%4")
               .arg(measured).arg(targetKbps).arg(rebuilds)
               .arg(switchCodec ? QStringLiteral(" 并切 H264") : QString());
    restartGroupEncoder(g, newCfg, switchCodec ? "bitrate_hevc_fallback" : "bitrate_rebuild");
}

/** 全部成员支持 H264 解码（切 codec 前置检查；旧端 caps=0 视为支持）。
 *  注意：调用方不得持有 g->mutex（本函数不加锁，members 为已复制的快照）。 */
bool SessionOrchestrator::allMembersSupportH264(const QVector<ControlSession*>& members) const {
    if (members.isEmpty()) return false;
    for (ControlSession* s : members) {
        if (!s) continue;
        const quint64 caps = s->clientCaps();
        if (caps == 0) continue;  // 旧端默认 H264（协议 §12：TV 恒有硬 H264）
        if ((caps & quint64(proto::caps::kH264Dec)) == 0) return false;
    }
    return true;
}

/** 把 Group 的当前配置同步进组内每个成员的 m_sessionConfig（降级/回升重建后调用），
 *  让 applyQos 的地板/帧预算/码率上限按新档位计算。码率用 g->currentKbps（降下来的目标值）。 */
void SessionOrchestrator::syncSessionConfigFromGroup(Group* group) {
    if (!group) return;
    StreamConfig cfg;
    quint32 kbps = 0;
    {
        QMutexLocker lock(&group->mutex);
        cfg = group->config;
        kbps = group->currentKbps;
    }
    cfg.bitrateKbps = kbps > 0 ? kbps : cfg.bitrateKbps;
    cfg.qosAction = 0;  // 会话配置本身不带降级标志（0x0079 只在下发的 ACK/START 里）
    const QVector<ControlSession*> members = [group]() {
        QMutexLocker lock(&group->mutex);
        return group->members;
    }();
    for (ControlSession* s : members) {
        if (s) m_sessionConfig.insert(s->sessionId(), cfg);
    }
}

/** Group 编码器重建（降级阶梯 / 码率不生效自愈共用）。
 *  线程安全要点（契约 §6.4）：
 *  - stopWorker 是阻塞 join（最坏 3s），绝不能在持 group->mutex 时调用；
 *  - group->encoder 指针的更换必须在 m_groupsMutex 下进行：采集线程 routeFrame
 *    在 m_groupsMutex 下读该指针并 enqueue，锁外换指针会与它竞态（读 nullptr
 *    后解引用或对 deleteLater 对象 enqueue）；旧 destroyGroup 因先从 m_groups
 *    摘除而安全，重建必须保持同一不变量；
 *  - stopWorker 超时（返回时线程仍在跑）时不能 deleteLater 析构运行中的 QThread，
 *    改为让其自然退出后自删（deleteLater 在线程 finished 后通过 finished 信号触发）。 */
void SessionOrchestrator::restartGroupEncoder(Group* group, const StreamConfig& newCfg,
                                              const char* reason) {
    if (!group) return;

    // 0) 同步 Group 当前配置并清空旧编码器 CONFIG 参数集缓存（防止切 HEVC→H264 后
    //    首个 IDR 拼上旧 HEVC 的 VPS/SPS/PPS 导致接收端按错 mime 解码黑屏）。
    {
        QMutexLocker lock(&group->mutex);
        group->config = newCfg;
        group->lastConfig.clear();
        group->baseBitrate = newCfg.bitrateKbps;
        group->currentKbps = newCfg.bitrateKbps;
    }

    // 1) 先把采集源输出尺寸/fps 切到 newCfg（MfEncoder 输入按 m_config.width/height 读取，
    //    采集仍输出旧尺寸会花屏/失败）。内部加锁设置 pending 参数，在采集线程安全生效，
    //    无需停采集（避免持锁 join 采集线程的死锁）。
    if (m_capture) {
        m_capture->updateSourceGeometry(group->captureKey, int(newCfg.width), int(newCfg.height),
                                        int(newCfg.fps));
    }

    EncoderWorker* oldEncoder = nullptr;
    {
        QMutexLocker lock(&m_groupsMutex);
        oldEncoder = group->encoder;
        group->encoder = nullptr;  // 采集线程立刻看不到旧指针（routeFrame 早退）
    }
    if (oldEncoder) {
        disconnect(oldEncoder, nullptr, this, nullptr);
        oldEncoder->stopWorker();
        if (oldEncoder->isRunning()) {
            // 3s 内未退出：不能析构运行中的 QThread（Qt 告警/崩溃风险）。
            // 挂 QThread::finished → deleteLater，线程自然退出后在事件循环里自删；
            // 期间它已不再被 routeFrame/enqueue 引用（指针已换）。
            QObject::connect(oldEncoder, &QThread::finished, oldEncoder,
                             &QObject::deleteLater);
        } else {
            oldEncoder->deleteLater();
        }
    }

    // 2) 用新配置新建 EncoderWorker；码率用 newCfg（degradeGroup 已写入降下来的目标值）
    EncoderConfig encCfg;
    encCfg.codec = newCfg.codec == Codec::Auto ? Codec::H264 : newCfg.codec;
    // 采集分辨率跟随 target 配置（resolveCaptureConfig 按 config 宽高缩放），直接沿用 newCfg
    encCfg.width = newCfg.width;
    encCfg.height = newCfg.height;
    encCfg.fps = newCfg.fps;
    encCfg.bitrateKbps = newCfg.bitrateKbps;
    encCfg.gopMs = newCfg.gopMs;
    encCfg.rc = newCfg.rc;
    encCfg.quality = newCfg.quality;
    {
        bool ok = false;
        const int overrideMs = qEnvironmentVariableIntValue("LSC_KEYFRAME_INTERVAL_MS", &ok);
        if (ok && overrideMs >= 100 && overrideMs <= 10000) {
            encCfg.keyframeIntervalMs = quint16(overrideMs);
        }
    }
    auto* encoder = new EncoderWorker(encCfg, EncoderBackend::Auto, m_encoderManager.get(), this);
    {
        QMutexLocker lock(&m_groupsMutex);
        group->encoder = encoder;  // routeFrame 从此刻起路由到新编码器
    }
    // 编码器复位 P0-1 采样：旧样本会在下个周期立刻再次触发（复核 M9）
    group->encodeSampleMs.store(0, std::memory_order_relaxed);
    group->encodeWindowBytes.store(0, std::memory_order_relaxed);
    group->measuredEncodeKbps.store(0, std::memory_order_relaxed);
    connectEncoderSignals(group, encoder, reason);
    // 现有 senders 的 keyframeRequested 直接连的是旧 encoder 对象，换新编码器后必须重连
    // （复核 M11），否则重建后 TV 的 KEYFRAME_REQ 不再触发 IDR。
    {
        QMutexLocker lock(&group->mutex);
        for (auto it = group->senders.begin(); it != group->senders.end(); ++it) {
            // sender 的旧连接指向旧 encoder（已断开），先按 receiver 断开保险再连到新 encoder，
            // 避免旧 encoder 已退出但信号仍在时重复触发 requestKeyframe
            QObject::disconnect(it.value(), &StreamSender::keyframeRequested, nullptr, nullptr);
            QObject::connect(it.value(), &StreamSender::keyframeRequested, encoder,
                             &EncoderWorker::requestKeyframe, Qt::DirectConnection);
        }
    }
    encoder->start();

    // 3) 广播新配置 + 请求 IDR（TV 收到新 width/height/fps/qos_action 时重建解码器）
    broadcastStreamConfigToGroup(group, newCfg, newCfg.qosAction);
    {
        QMutexLocker lock(&group->mutex);
        group->idrIntervalMs =
            newCfg.bitrateKbps < 2500 ? quint16(3000) : (newCfg.bitrateKbps < 4500 ? quint16(2000) : quint16(1000));
    }
    requestKeyframeBurstForGroup(group);
    qCInfo(lcOrchestrator).noquote()
        << QStringLiteral("lsc.abr: 编码器已按 %1x%2@%3 %4kbps %5 重建（原因 %6）")
               .arg(newCfg.width).arg(newCfg.height).arg(newCfg.fps)
               .arg(newCfg.bitrateKbps).arg(toString(newCfg.codec)).arg(QString::fromLatin1(reason));
}

/** 信号连接独立出来：createGroup 与 restartGroupEncoder 共用（保持原有全部语义）。 */
void SessionOrchestrator::connectEncoderSignals(Group* group, EncoderWorker* encoder,
                                                const char* reason) {
    const QString groupKey = group->key;
    connect(encoder, &EncoderWorker::encoded, this,
            [group](const EncodedPacket& packet) {
                // 在编码线程直接 fan-out（StreamSender::enqueue 线程安全）
                QMutexLocker lock(&group->mutex);
                if (packet.configPacket) group->lastConfig = packet.config;
                EncodedPacket cfg;
                const bool withConfig = !packet.configPacket && packet.keyframe &&
                                        !group->lastConfig.isEmpty();
                if (withConfig) {
                    cfg.data = group->lastConfig;  // fragmentAndSeal 发送 packet.data
                    cfg.config = group->lastConfig;
                    cfg.configPacket = true;
                    cfg.keyframe = true;
                    cfg.frameId = 0;  // CONFIG 保留 frameId（见 createGroup 注释）
                    cfg.ptsUs = packet.ptsUs;
                    cfg.width = packet.width;
                    cfg.height = packet.height;
                    cfg.codec = packet.codec;
                }
                for (StreamSender* s : group->senders) {
                    if (withConfig) s->enqueue(cfg);
                    s->enqueue(packet);
                }
            },
            Qt::DirectConnection);
    // P0-1 实测输出统计：与 createGroup 相同的 1s 桶逻辑
    connect(encoder, &EncoderWorker::encoded, this,
            [group](const EncodedPacket& packet) {
                if (packet.configPacket) return;
                const quint64 bytes = quint64(packet.data.size());
                group->encodeWindowBytes.fetch_add(bytes, std::memory_order_relaxed);
                const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
                const qint64 startMs = group->encodeSampleMs.load(std::memory_order_relaxed);
                if (startMs == 0) {
                    qint64 expected = 0;
                    group->encodeSampleMs.compare_exchange_strong(expected, nowMs,
                                                                  std::memory_order_relaxed);
                    return;
                }
                if (nowMs - startMs >= 1000) {
                    const quint64 win = group->encodeWindowBytes.exchange(0,
                                                                          std::memory_order_relaxed);
                    qint64 expected = startMs;
                    if (group->encodeSampleMs.compare_exchange_strong(
                            expected, nowMs, std::memory_order_relaxed)) {
                        group->measuredEncodeKbps.store(
                            quint32(win * 8 / 1000), std::memory_order_relaxed);
                    }
                }
            },
            Qt::DirectConnection);
    connect(encoder, &EncoderWorker::opened, this,
            [this, groupKey, reason](const EncoderInfo& info, const EncoderCapacity& capacity) {
                Group* g = findGroup(groupKey);
                if (!g) return;
                m_capacity = capacity;
                if (m_encoderManager && m_capacity.hwHevcVendor.isEmpty()) {
                    m_capacity.hwHevcVendor =
                        m_encoderManager->hardwareEncoderVendor(Codec::H265);
                }
                emit capacityChanged(m_capacity);
                emit logMessage(QStringLiteral("编码会话就绪（%1 重建）：%2（%3）")
                                    .arg(QString::fromLatin1(reason), info.backend, info.name));
            });
    connect(encoder, &EncoderWorker::openFailed, this,
            [this, groupKey](quint16 code, const QString& text) {
                Group* g = findGroup(groupKey);
                if (!g) return;
                for (ControlSession* s : g->members) {
                    if (s) s->sendError(code, text);
                }
                emit logMessage(QStringLiteral("编码器打开失败：%1").arg(text));
            });
}

/** requestKeyframeForGroup 的免节流变体：降级/重建后 TV 立刻需要 IDR 重建参考链。 */
void SessionOrchestrator::requestKeyframeBurstForGroup(Group* group) {
    if (!group || !group->encoder) return;
    m_lastKeyframeReqMs.insert(group->key, QDateTime::currentMSecsSinceEpoch());
    group->encoder->requestKeyframeBurst();
    if (auto cfg = group->encoder->configData(); !cfg.isEmpty()) {
        QMutexLocker lock(&group->mutex);
        for (auto it = group->senders.begin(); it != group->senders.end(); ++it) {
            it.value()->resendConfig(cfg);
        }
    }
}

/** 把新 StreamConfig 广播给组内全部成员：STREAM_CONFIG_ACK + STREAM_START（sessionTag +
 *  新 config）。V2 会话写 statsIntervalMs=200（0x0076）与 qosAction（0x0079）；
 *  V1 会话不写 0x0079（契约 §2：V1 会话无 qos_action，TV 不因它触发重建）、
 *  也不写 0x0076。网络/加密工作在组锁外执行（复核：持组锁做 AES+socket write
 *  会把 IO 放进临界区，回调重入时阻塞）。 */
void SessionOrchestrator::broadcastStreamConfigToGroup(Group* group, const StreamConfig& newCfg,
                                                       quint8 qosAction) {
    if (!group || !m_control) return;
    struct Outgoing {
        ControlSession* session = nullptr;
        QByteArray startBody;
        QByteArray ackBody;
    };
    QVector<Outgoing> outgoing;
    {
        QMutexLocker lock(&group->mutex);
        for (ControlSession* s : group->members) {
            if (!s) continue;
            const bool isV2 = s->protoVersion() >= proto::kProtocolVersionV2;
            StreamConfig perSession = newCfg;
            perSession.qosAction = isV2 ? qosAction : 0;  // V1 不写 0x0079
            perSession.statsIntervalMs = isV2 ? 200 : 500;
            Outgoing o;
            o.session = s;
            {
                proto::TlvWriter w;
                w.addU32(proto::Tag::SessionTag, s->sessionTag());
                o.startBody = w.take();
            }
            o.startBody.append(proto::encodeStreamConfig(perSession));
            o.ackBody = proto::encodeStreamConfigAck(perSession, 0, QString());
            outgoing.append(o);
        }
    }
    // 锁外逐个发送（sealControl 含 AES + socket write）
    for (const Outgoing& o : outgoing) {
        if (!o.session) continue;
        o.session->sendControl(proto::MsgType::StreamStart, o.startBody);
        o.session->sendControl(proto::MsgType::StreamConfigAck, o.ackBody);
    }
}

/** 多会话共享 Group（P1-6）：落地码率取组内所有活跃成员目标码率的最小值，
 *  避免不同质量的会话互相覆盖（低质量会话降到 4Mbps 后不能被高质量会话拉回 16Mbps）。 */
quint32 SessionOrchestrator::groupTargetBitrate(Group* group, quint32 fallbackKbps) const {
    if (!group) return fallbackKbps;
    quint32 minKbps = 0;
    {
        QMutexLocker lock(&group->mutex);
        for (ControlSession* s : group->members) {
            if (!s) continue;
            const quint32 sid = s->sessionId();
            const quint32 target = m_sessionBitrate.value(
                sid, m_sessionConfig.value(sid).bitrateKbps);
            if (target > 0 && (minKbps == 0 || target < minKbps)) minKbps = target;
        }
    }
    return minKbps > 0 ? minKbps : fallbackKbps;
}

void SessionOrchestrator::requestKeyframeForGroup(Group* group, quint8 reason, const char* via) {
    if (!group || !group->encoder) return;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    quint32 kbps = 16000;
    {
        QMutexLocker lock(&group->mutex);
        kbps = group->currentKbps;
    }
    // 码率越低，一个 IDR 越贵：150KB 的 IDR 在 2Mbps 下要 0.6s，1s 间隔会把 P 帧挤光。
    // UDP 反馈 + TCP 控制 + ABR 三个来源共用这一个节流窗口（原来 UDP/TCP 各自 1s，
    // 实际合成 ~2 个 IDR/秒，是 fps 抖动的直接推手之一）。
    const int minGapMs = reason == 1 ? 0 : (kbps < 2500 ? 3000 : (kbps < 4500 ? 2000 : 1000));
    const qint64 last = m_lastKeyframeReqMs.value(group->key, 0);
    if (reason != 1 && now - last < minGapMs) return;
    m_lastKeyframeReqMs.insert(group->key, now);

    group->encoder->requestKeyframe();
    bool resentConfig = false;
    if (auto cfg = group->encoder->configData(); !cfg.isEmpty()) {
        QMutexLocker lock(&group->mutex);
        for (auto it = group->senders.begin(); it != group->senders.end(); ++it) {
            it.value()->resendConfig(cfg);
        }
        resentConfig = true;
    }
    qCInfo(lcOrchestrator).noquote()
        << QStringLiteral("lsc.tx: KEYFRAME_REQ reason=%1 via=%2 → 强制 IDR%3（节流下限 %4ms）")
               .arg(reason)
               .arg(QString::fromLatin1(via))
               .arg(resentConfig ? QStringLiteral(" + 重发 CONFIG") : QString())
               .arg(minGapMs);
}

void SessionOrchestrator::onInputEvent(ControlSession* session, const proto::InputEventMsg& event,
                                       quint32* dropped) {
    Q_UNUSED(event)
    Q_UNUSED(session)
    // 输入注入（SendInput/Secure Desktop 校验）属于 W16，不在本次实现范围。
    // 这里只做授权/暂停状态计数，避免客户端认为事件已生效。
    if (dropped) ++(*dropped);
}

void SessionOrchestrator::onKeyframeRequest(ControlSession* session, quint8 reason) {
    // TCP 控制通道的 KEYFRAME_REQ：与 UDP 反馈、ABR 共用同一套按码率自适应的节流。
    requestKeyframeForGroup(groupOfSession(session ? session->sessionId() : 0), reason, "tcp");
}

void SessionOrchestrator::onNack(ControlSession* session, quint32 frameId,
                                 const QByteArray& bitmap) {
    if (!session) return;
    Group* g = groupOfSession(session->sessionId());
    if (!g) return;
    QMutexLocker lock(&g->mutex);
    auto it = g->senders.find(session->sessionTag());
    if (it != g->senders.end()) it.value()->onNack(frameId, bitmap);
}

void SessionOrchestrator::onClipboard(ControlSession* session, const QString& mime,
                                      const QByteArray& data, quint8 mode) {
    Q_UNUSED(session)
    qCInfo(lcOrchestrator) << "收到剪贴板" << mime << data.size() << "mode" << mode
                           << "（默认关闭，v1 不自动应用）";
}

quint16 SessionOrchestrator::feedbackPort() const {
    return m_feedback ? m_feedback->port() : 0;
}

// ---------------------------------------------------------------- Group 管理
SessionOrchestrator::Group* SessionOrchestrator::findGroup(const QString& key) const {
    QMutexLocker lock(&m_groupsMutex);
    return m_groups.value(key, nullptr);
}

SessionOrchestrator::Group* SessionOrchestrator::groupOfSession(quint32 sessionId) const {
    QMutexLocker lock(&m_groupsMutex);
    for (Group* g : m_groups) {
        for (ControlSession* s : g->members) {
            if (s && s->sessionId() == sessionId) return g;
        }
    }
    return nullptr;
}

SessionOrchestrator::Group* SessionOrchestrator::createGroup(const ScreenTarget& target,
                                                             const DxgiDisplaySource::Config& cfg,
                                                             QString* error) {
    QString startError;
    if (!m_targets->startTarget(target, &startError)) {
        if (error) *error = startError;
        return nullptr;
    }

    auto* group = new Group();
    group->key = LayoutModel::groupKey(target);
    group->captureKey = cfg.sourceKey;
    group->targetId = target.id;
    group->monitorPath = cfg.monitorPath;
    group->displayId = cfg.displayId;
    group->config = target.config;
    group->userBaseConfig = target.config;  // 降级阶梯的回升上限（契约 §6.4）
    group->baseBitrate = target.config.bitrateKbps;

    EncoderConfig encCfg;
    encCfg.codec = target.config.codec == Codec::Auto ? Codec::H264 : target.config.codec;
    encCfg.width = cfg.outWidth;
    encCfg.height = cfg.outHeight;
    encCfg.fps = cfg.fps;
    encCfg.bitrateKbps = target.config.bitrateKbps;
    encCfg.gopMs = target.config.gopMs;
    encCfg.rc = target.config.rc;
    encCfg.quality = target.config.quality;
    // 时间驱动 IDR 间隔（默认 1000ms，见 EncoderConfig::keyframeIntervalMs）。
    // 现场排障可用 LSC_KEYFRAME_INTERVAL_MS 覆盖，不必改协议/UI。
    {
        bool ok = false;
        const int overrideMs = qEnvironmentVariableIntValue("LSC_KEYFRAME_INTERVAL_MS", &ok);
        if (ok && overrideMs >= 100 && overrideMs <= 10000) {
            encCfg.keyframeIntervalMs = quint16(overrideMs);
        }
    }

    group->encoder = new EncoderWorker(encCfg, EncoderBackend::Auto, m_encoderManager.get(), this);

    const QString groupKey = group->key;
    connect(group->encoder, &EncoderWorker::encoded, this,
            [group](const EncodedPacket& packet) {
                // 在编码线程直接 fan-out（StreamSender::enqueue 线程安全）
                QMutexLocker lock(&group->mutex);
                if (packet.configPacket) group->lastConfig = packet.config;
                // 关键帧前补发参数集（VPS/SPS/PPS）：
                // 会话刚建立时接收端 UDP 可能尚未就绪，首包 config 丢失会让解码器
                // 永远拿不到 csd（真机复现：rx 有包、decryptFail=0、fps 恒为 0）。
                // 参数集很小（约 50-100B），随每个 IDR 重发一次，代价可忽略。
                EncodedPacket cfg;
                const bool withConfig = !packet.configPacket && packet.keyframe &&
                                        !group->lastConfig.isEmpty();
                if (withConfig) {
                    cfg.data = group->lastConfig;  // fragmentAndSeal 发送 packet.data
                    cfg.config = group->lastConfig;
                    cfg.configPacket = true;
                    cfg.keyframe = true;
                    // CONFIG 使用保留 frameId=0，绝不能和随后 IDR 同 frameId：
                    // 接收端组帧器按 frameId 建 pending，若 CONFIG 和 IDR 同 id，
                    // 任何一次轻微的 UDP 乱序都会让 CONFIG 被判"fragCount 不一致"丢弃
                    // （真机：1.3.6 能出画、某个会话起再也收不到 CONFIG）。
                    cfg.frameId = 0;
                    cfg.ptsUs = packet.ptsUs;
                    cfg.width = packet.width;
                    cfg.height = packet.height;
                    cfg.codec = packet.codec;
                }
                for (StreamSender* s : group->senders) {
                    if (withConfig) s->enqueue(cfg);
                    s->enqueue(packet);
                }
            },
            Qt::DirectConnection);
    // P0-1 编码器实测输出：非 CONFIG 包字节按 1s 桶累计 → measuredEncodeKbps（atomic）。
    // encoded 是 DirectConnection（编码线程），回调本身无锁：Group 内三个 atomic 独立更新，
    // 读取端最多读到旧一拍的样本，对"码率不生效"判据（1.35× 容差）足够。
    connect(group->encoder, &EncoderWorker::encoded, this,
            [group](const EncodedPacket& packet) {
                if (packet.configPacket) return;
                const quint64 bytes = quint64(packet.data.size());
                group->encodeWindowBytes.fetch_add(bytes, std::memory_order_relaxed);
                const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
                const qint64 startMs = group->encodeSampleMs.load(std::memory_order_relaxed);
                if (startMs == 0) {
                    qint64 expected = 0;
                    group->encodeSampleMs.compare_exchange_strong(expected, nowMs,
                                                                  std::memory_order_relaxed);
                    return;
                }
                if (nowMs - startMs >= 1000) {
                    const quint64 win = group->encodeWindowBytes.exchange(0,
                                                                          std::memory_order_relaxed);
                    qint64 expected = startMs;
                    // 抢窗口：并发时只有一个线程结算这一拍
                    if (group->encodeSampleMs.compare_exchange_strong(
                            expected, nowMs, std::memory_order_relaxed)) {
                        group->measuredEncodeKbps.store(
                            quint32(win * 8 / 1000), std::memory_order_relaxed);
                    }
                }
            },
            Qt::DirectConnection);
    connect(group->encoder, &EncoderWorker::opened, this,
            [this, groupKey](const EncoderInfo& info, const EncoderCapacity& capacity) {
                Group* g = findGroup(groupKey);
                if (!g) return;
                m_capacity = capacity;
                // D2(c)：capacityChanged 暴露硬件 HEVC 厂商（空 = 无硬 HEVC）
                if (m_encoderManager && m_capacity.hwHevcVendor.isEmpty()) {
                    m_capacity.hwHevcVendor =
                        m_encoderManager->hardwareEncoderVendor(Codec::H265);
                }
                emit capacityChanged(m_capacity);
                emit logMessage(QStringLiteral("编码会话就绪：%1（%2）")
                                    .arg(info.backend)
                                    .arg(info.name));
                // 首次打开后做一次真实容量探测（架构 §12；200ms 预算，结果缓存）
                if (!m_capacityProbed) {
                    DevicePtr device = g->encoder ? g->encoder->device() : DevicePtr();
                    if (device) {
                        m_capacityProbed = true;
                        const EncoderManager::BackendReport probed = m_encoderManager->probe(
                            device.get(),
                            g->config.codec == Codec::Auto ? Codec::H264 : g->config.codec);
                        m_capacity = probed.capacity;
                        if (m_encoderManager && m_capacity.hwHevcVendor.isEmpty()) {
                            m_capacity.hwHevcVendor =
                                m_encoderManager->hardwareEncoderVendor(Codec::H265);
                        }
                        emit capacityChanged(m_capacity);
                        emit logMessage(QStringLiteral("编码容量探测：%1，%2 路")
                                            .arg(probed.capacity.backend)
                                            .arg(probed.capacity.maxSessions));
                    }
                }
            });
    connect(group->encoder, &EncoderWorker::openFailed, this,
            [this, groupKey](quint16 code, const QString& text) {
                Group* g = findGroup(groupKey);
                if (!g) return;
                const bool hevcGroup = g->config.codec == Codec::H265;
                if (hevcGroup && m_encoderManager) {
                    // D2：H.265 是硬约束（不静默软编）。硬编打开失败→标记不可用，
                    // 关闭会话让 TV 重连；下一次协商按 hasHardwareEncoder=false 回退 H.264。
                    m_encoderManager->noteHardwareEncoderFailure(Codec::H265);
                    // 让 UI/诊断立即看到"硬件 HEVC 不可用"（capacityChanged 暴露该字段）
                    m_capacity.hwHevcVendor.clear();
                    emit capacityChanged(m_capacity);
                    const QString hint = QStringLiteral(
                        "硬件 HEVC 编码器不可用，已回退 H.264，请重试");
                    emit logMessage(QStringLiteral("H.265 硬编打开失败，回退 H.264：%1").arg(text));
                    // closeSession 会同步回调 onSessionClosed → detachSession 并可能销毁 group，
                    // 因此必须先复制成员列表再逐个关闭（不能遍历 g->members）。
                    const QVector<ControlSession*> members = g->members;
                    for (ControlSession* s : members) {
                        if (s) s->closeSession(proto::ErrUnsupportedCodec, hint);
                    }
                    return;
                }
                for (ControlSession* s : g->members) {
                    if (s) s->sendError(code, text);
                }
                emit logMessage(QStringLiteral("编码器打开失败：%1").arg(text));
            });
    group->encoder->start();

    {
        QMutexLocker lock(&m_groupsMutex);
        m_groups.insert(group->key, group);
        m_groupsByCaptureKey.insert(group->captureKey, group);
    }
    qCInfo(lcOrchestrator) << "创建 StreamGroup" << group->key << "capture" << group->captureKey;
    return group;
}

void SessionOrchestrator::destroyGroup(Group* group) {
    if (!group) return;
    bool otherCaptureUser = false;
    {
        QMutexLocker lock(&m_groupsMutex);
        m_groups.remove(group->key);
        m_groupsByCaptureKey.remove(group->captureKey);
        // 共享采集源：DLNA 副屏会话可能复用同一 captureKey，TV 组先结束不能拆掉它的采集源
        if (m_dlnaSession && m_dlnaSession->captureKey() == group->captureKey) {
            otherCaptureUser = true;
        }
        if (!otherCaptureUser) {
            for (Group* g : m_groups) {
                if (g && g->captureKey == group->captureKey) {
                    otherCaptureUser = true;
                    break;
                }
            }
        }
    }
    {
        QMutexLocker lock(&group->mutex);
        for (StreamSender* s : group->senders) {
            s->stopSending();
            s->deleteLater();
        }
        group->senders.clear();
        group->members.clear();
    }
    if (group->encoder) {
        disconnect(group->encoder, nullptr, this, nullptr);
        group->encoder->stopWorker();
        group->encoder->deleteLater();
        group->encoder = nullptr;
    }
    if (m_capture && !otherCaptureUser) m_capture->stopMonitor(group->captureKey);
    qCInfo(lcOrchestrator) << "销毁 StreamGroup" << group->key
                           << (otherCaptureUser ? "（共享采集源保留）" : QString());
    delete group;
}

void SessionOrchestrator::attachSession(Group* group, ControlSession* session) {
    if (!group || !session) return;
    if (group->senders.contains(session->sessionTag())) return;

    StreamSender::Config cfg;
    cfg.address = session->peerAddress();
    cfg.port = session->mediaPort();
    cfg.sessionTag = session->sessionTag();
    cfg.keys = session->keys();
    cfg.bitrateKbps = group->baseBitrate;
    cfg.payloadType = payloadFor(group->config.codec);
    // 协议 V2（契约 §9 冻结对接）：协商版本 >= 2 即启用 V2 媒体头 + FEC parity。
    // V1 会话强制 protoVersion=1 / fecEnabled=false，线上字节与现状完全一致。
    cfg.protoVersion = session->protoVersion() >= proto::kProtocolVersionV2
                           ? proto::kProtocolVersionV2
                           : proto::kProtocolVersion;
    cfg.fecEnabled = session->protoVersion() >= proto::kProtocolVersionV2;
    // P1-8 出口绑定：与会话 TCP 相同的本机地址（拿不到时留空走默认路由）
    {
        const QHostAddress peer = session->peerAddress();
        if (peer.protocol() == QAbstractSocket::IPv4Protocol && !peer.isNull()) {
            for (const QNetworkInterface& iface : QNetworkInterface::allInterfaces()) {
                if (!(iface.flags() & QNetworkInterface::IsUp) ||
                    (iface.flags() & QNetworkInterface::IsLoopBack)) continue;
                for (const QNetworkAddressEntry& entry : iface.addressEntries()) {
                    const QHostAddress local = entry.ip();
                    if (local.protocol() != QAbstractSocket::IPv4Protocol || local.isLoopback())
                        continue;
                    // 同网段（/24）近似判定：本机地址与对端同属一个子网则绑定该地址
                    const quint32 a = local.toIPv4Address();
                    const quint32 b = peer.toIPv4Address();
                    if ((a & 0xFFFFFF00u) == (b & 0xFFFFFF00u)) {
                        cfg.localAddress = local;
                        break;
                    }
                }
                if (!cfg.localAddress.isNull()) break;
            }
        }
    }
    // 4K / ≥30Mbps 会话关闭媒体加密（用户拍板：画质/帧率/流畅度优先）：
    // 控制通道仍加密+认证，媒体包不带加密标志，TV 端按标志直通。
    // LSC_ENCRYPT_MEDIA=1/0 可强制覆盖（测试用）。
    cfg.encrypt = !(group->config.height >= 2160 || group->baseBitrate >= 30000);
    if (qEnvironmentVariableIsSet("LSC_ENCRYPT_MEDIA")) {
        cfg.encrypt = qEnvironmentVariableIntValue("LSC_ENCRYPT_MEDIA") != 0;
    }
    if (!cfg.encrypt) {
        qCInfo(lcOrchestrator).noquote()
            << QStringLiteral("lsc.tx: 高码率会话媒体明文传输（%1x%2 %3kbps，控制通道仍加密）")
                   .arg(group->config.width).arg(group->config.height).arg(group->baseBitrate);
    }
    if (cfg.protoVersion >= proto::kProtocolVersionV2) {
        qCInfo(lcOrchestrator).noquote()
            << QStringLiteral("lsc.tx: 会话 %1 协议 V2：媒体头 version=2 + FEC parity 开启%2")
                   .arg(session->sessionId())
                   .arg(cfg.localAddress.isNull()
                            ? QString()
                            : QStringLiteral("（出口绑定 %1）").arg(cfg.localAddress.toString()));
    }

    auto* sender = new StreamSender(cfg, this);
    connect(sender, &StreamSender::keyframeRequested, group->encoder,
            &EncoderWorker::requestKeyframe, Qt::DirectConnection);
    connect(sender, &StreamSender::sendError, this,
            [this](const QString& text) { emit logMessage(text); });
    sender->start();

    QByteArray lastConfig;
    {
        QMutexLocker lock(&group->mutex);
        group->senders.insert(session->sessionTag(), sender);
        group->members.append(session);
        lastConfig = group->lastConfig;
        if (lastConfig.isEmpty()) {
            // 新会话需要立即拿到参数集
        }
    }
    if (m_feedback) m_feedback->registerSession(session->sessionTag(), session->keys());

    if (!lastConfig.isEmpty()) {
        EncodedPacket cfgPacket;
        cfgPacket.data = lastConfig;
        cfgPacket.config = lastConfig;
        cfgPacket.configPacket = true;
        cfgPacket.keyframe = true;
        cfgPacket.codec = group->config.codec;
        cfgPacket.width = int(group->config.width);
        cfgPacket.height = int(group->config.height);
        sender->enqueue(cfgPacket);
    }
    // 首帧冗余：会话开始后连续 3 个 IDR（间隔 100ms）。现场证据显示首包到达时
    // 服务端已发出 frag=47/198 —— 首个 IDR 在 TV 接收端就绪前就丢了；
    // 连发三个 IDR，前两个丢了第 3 个仍能解码，黑屏窗口从秒级压到 ~200ms。
    group->encoder->requestKeyframeBurst();
    qCInfo(lcOrchestrator) << "会话加入 StreamGroup session" << session->sessionId();
}

void SessionOrchestrator::detachSession(ControlSession* session) {
    if (!session) return;
    stopAudioForSession(session->sessionTag());
    // 会话级 ABR/快速反馈状态随会话清掉：防跨 RESUME 残留（契约 §6.4 RESUME/detach）
    const quint32 detachSid = session->sessionId();
    m_lastStatsCounters.remove(detachSid);
    m_lastSenderDroppedQueued.remove(detachSid);
    m_qosWindows.remove(detachSid);
    m_sessionQosState.remove(detachSid);
    m_lastSenderThroughput.remove(detachSid);
    Group* group = nullptr;
    {
        QMutexLocker lock(&m_groupsMutex);
        for (Group* g : m_groups) {
            if (g->members.contains(session)) {
                group = g;
                break;
            }
        }
    }
    if (!group) return;

    StreamSender* sender = nullptr;
    {
        QMutexLocker lock(&group->mutex);
        sender = group->senders.take(session->sessionTag());
        group->members.removeAll(session);
    }
    if (m_feedback) m_feedback->unregisterSession(session->sessionTag());
    if (sender) {
        sender->stopSending();
        sender->deleteLater();
    }
    bool empty = false;
    {
        QMutexLocker lock(&group->mutex);
        empty = group->members.isEmpty();
    }
    if (empty) destroyGroup(group);
}

// ---------------------------------------------------------------- 音频
bool SessionOrchestrator::audioAvailable() const { return m_audioSupported; }

void SessionOrchestrator::updateSessionAudio(ControlSession* session) {
    if (!session || !m_audio) return;
    QMutexLocker<QRecursiveMutex> control(&m_audioControlMutex);
    const quint32 tag = session->sessionTag();
    const StreamConfig cfg = m_sessionConfig.value(session->sessionId(), session->config());
    const bool tvAudioCap = (session->clientCaps() & proto::caps::kCapAudioOpus) != 0;
    const bool want = session->isStreaming() && cfg.audio && tvAudioCap && m_audioSupported &&
                      deviceAudioEnabled(session->deviceIdHex());
    if (!want || tag == 0) {
        stopAudioForSession(tag);
        return;
    }
    {
        QMutexLocker lock(&m_audioMutex);
        if (m_audioSenders.contains(tag)) return;
    }
    if (!m_audio->isRunning()) {
        QString err;
        if (!m_audio->start(&err)) {
            qCWarning(lcOrchestrator) << "lsc.audio: 音频引擎启动失败:" << err;
            return;
        }
    }
    AudioStreamSender::Config ac;
    ac.address = session->peerAddress();
    ac.port = quint16(session->mediaPort() + 1);  // 协议 ports.md：音频 = media_port + 1
    ac.sessionTag = tag;
    ac.keys = session->keys();
    ac.bitrateKbps = 128;
    auto* sender = new AudioStreamSender(ac, this);
    sender->start();
    {
        QMutexLocker lock(&m_audioMutex);
        if (m_audioSenders.contains(tag)) {
            sender->stopSending();
            sender->deleteLater();
            return;
        }
        m_audioSenders.insert(tag, sender);
    }
    qCInfo(lcOrchestrator).noquote()
        << QStringLiteral("lsc.audio: 会话 %1 开始推送音频 → %2:%3 tag=%4")
               .arg(session->sessionId())
               .arg(ac.address.toString())
               .arg(ac.port)
               .arg(tag);
}

void SessionOrchestrator::stopAudioForSession(quint32 sessionTag) {
    if (sessionTag == 0) return;
    QMutexLocker<QRecursiveMutex> control(&m_audioControlMutex);
    AudioStreamSender* sender = nullptr;
    bool stopEngine = false;
    {
        QMutexLocker lock(&m_audioMutex);
        sender = m_audioSenders.take(sessionTag);
        stopEngine = m_audioSenders.isEmpty();
    }
    if (sender) {
        sender->stopSending();
        sender->deleteLater();
        qCInfo(lcOrchestrator) << "lsc.audio: 停止会话音频 tag=" << sessionTag;
    }
    // 锁已释放（音频引擎线程回调会取 m_audioMutex）；最后一条音频会话结束后停止采集/编码
    if (stopEngine && m_audio) m_audio->stop();
}

void SessionOrchestrator::stopAllAudio() {
    QMutexLocker<QRecursiveMutex> control(&m_audioControlMutex);
    QVector<AudioStreamSender*> senders;
    {
        QMutexLocker lock(&m_audioMutex);
        senders = m_audioSenders.values().toVector();
        m_audioSenders.clear();
    }
    for (AudioStreamSender* s : senders) {
        if (!s) continue;
        s->stopSending();
        s->deleteLater();
    }
    if (m_audio) m_audio->stop();
}

void SessionOrchestrator::routeFrame(const CapturedFrame& frame) {
    // 在持有组表锁的情况下入队：保证 destroyGroup 删除组之前不会被采集线程使用。
    QMutexLocker lock(&m_groupsMutex);
    // DLNA 副屏投送与 TV 串流可共享同一虚拟屏采集源：先分发给活跃 DLNA 会话，
    // 再走原有 StreamGroup 早退逻辑（互不抢占）。
    if (m_dlnaSession && m_dlnaSession->isActive() &&
        frame.sourceKey == m_dlnaSession->captureKey()) {
        m_dlnaSession->onCapturedFrame(frame);
    }
    Group* group = m_groupsByCaptureKey.value(frame.sourceKey, nullptr);
    if (!group || !group->encoder) return;
    // 尺寸切换瞬间丢弃尚未完成缩放的旧尺寸残余帧：编码器输入按 m_config.width/height 读取
    if (frame.width > 0 && frame.height > 0) {
        const quint16 ew = group->config.width;
        const quint16 eh = group->config.height;
        if (ew > 0 && eh > 0 && (frame.width != int(ew) || frame.height != int(eh))) {
            return;
        }
    }
    group->encoder->enqueue(frame);
}

// ---------------------------------------------------------------- 其它
bool SessionOrchestrator::forgetDevice(const QString& deviceId) {
    if (!m_registry) return false;
    const QByteArray rawId = fromHex(deviceId);
    // 先撤 resume token：closeSession 本身不会删除 30s 有效的 token，
    // 否则刚"移除"的设备还能用旧 PSK 恢复会话（B4）。
    if (m_control && rawId.size() == 16) {
        m_control->revokeResumeTokens(rawId);
        m_control->clearDecryptFailures(rawId);
    }
    if (m_control) {
        for (ControlSession* s : m_control->sessions()) {
            if (s->deviceIdHex().compare(deviceId, Qt::CaseInsensitive) == 0) {
                s->closeSession(0, QStringLiteral("设备已被移除"));
            }
        }
    }
    if (m_trust) m_trust->removePsk(deviceId);
    const bool ok = m_registry->forget(deviceId);
    // 手动"移除并忘记"的语义是"别再问我"：对该设备进入拒绝冷却，
    // 否则 TV 每 60s 自动重连会立刻再弹一次确认框（用户反馈的正是这个）。
    // 这与自动 forget（身份漂移/密钥不一致，不加冷却）是两条不同的路径。
    m_deniedConsentUntil.insert(deviceId, QDateTime::currentMSecsSinceEpoch() + 10 * 60 * 1000);
    m_allowConsentUntil.remove(deviceId);
    m_deviceModeOverride.remove(deviceId);
    m_castPrefs.remove(deviceId);
    m_castDisabled.remove(deviceId);
    m_audioDisabled.remove(deviceId);
    emit devicesChanged();
    if (m_virtualDisplay && m_virtualDisplay->isEnabled()) {
        autoReleaseSecondaryIfIdle();
    }
    return ok;
}

QVector<EncoderInfo> SessionOrchestrator::availableBackends(Codec codec) {
    QVector<EncoderInfo> result;
    // 不主动打开会话，仅枚举（容量探测在 stream start 时由 EncoderWorker 触发）
    for (const auto& c : MfEncoder::enumerate(codec == Codec::Auto ? Codec::H264 : codec, true)) {
        EncoderInfo info;
        info.backend = QStringLiteral("MF/") + c.backend;
        info.name = c.name;
        info.hardware = true;
        info.codec = codec;
        result.append(info);
    }
    for (const auto& c : MfEncoder::enumerate(codec == Codec::Auto ? Codec::H264 : codec, false)) {
        EncoderInfo info;
        info.backend = QStringLiteral("MF/") + c.backend;
        info.name = c.name;
        info.hardware = false;
        info.codec = codec;
        result.append(info);
    }
    return result;
}

QString SessionOrchestrator::diagnosticSummary() const {
    QStringList lines;
    const QVector<MonitorInfo> monitors = CaptureEngine::enumerateMonitors();
    lines << QStringLiteral("显示器：%1 块").arg(monitors.size());
    for (const MonitorInfo& m : monitors) {
        lines << QStringLiteral("  %1 %2 %3x%4 @(%5,%6)%7")
                     .arg(m.deviceName)
                     .arg(m.adapterName)
                     .arg(m.geometry.width())
                     .arg(m.geometry.height())
                     .arg(m.geometry.x())
                     .arg(m.geometry.y())
                     .arg(m.primary ? QStringLiteral(" [主]") : QString());
    }
    lines << QStringLiteral("控制端口：%1，反馈端口：%2")
                 .arg(m_control ? m_control->port() : 0)
                 .arg(feedbackPort());
    {
        QMutexLocker lock(&m_groupsMutex);
        lines << QStringLiteral("StreamGroup：%1 个").arg(m_groups.size());
        for (Group* g : m_groups) {
            lines << QStringLiteral("  %1 → %2 会话，码率 %3 kbps")
                         .arg(g->key)
                         .arg(g->members.size())
                         .arg(g->baseBitrate);
        }
    }
    lines << QStringLiteral("编码容量：%1（%2 路）")
                 .arg(m_capacity.backend.isEmpty() ? QStringLiteral("未探测") : m_capacity.backend)
                 .arg(m_capacity.maxSessions);
    {
        QMutexLocker lock(&m_audioMutex);
        lines << QStringLiteral("音频：%1（会话 %2）")
                     .arg(m_audio ? m_audio->statusSummary() : QStringLiteral("未初始化"))
                     .arg(m_audioSenders.size());
    }
    return lines.join(QLatin1Char('\n'));
}

QStringList SessionOrchestrator::activeSessionSummary() const {
    QStringList lines;
    if (!m_control) return lines;
    for (ControlSession* s : m_control->sessions()) {
        lines << QStringLiteral("会话 %1 %2 %3 phase=%4")
                     .arg(s->sessionId())
                     .arg(s->deviceName())
                     .arg(s->peerAddress().toString())
                     .arg(int(s->phase()));
    }
    return lines;
}

quint32 SessionOrchestrator::effectiveBitrate(ControlSession* session) const {
    return m_sessionBitrate.value(session ? session->sessionId() : 0,
                                  m_sessionConfig.value(session ? session->sessionId() : 0).bitrateKbps);
}

}  // namespace lsc
