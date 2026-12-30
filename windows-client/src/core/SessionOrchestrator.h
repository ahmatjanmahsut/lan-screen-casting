#pragma once
// 会话编排：服务端状态机、准入、容量预算、Target 生命周期、QoS（架构 §14.1 / W14）
//
// 本模块把采集、编码、发送、控制串起来，并实现 IControlHost 供网络层回调。
// 输入注入（SendInput 键鼠映射）属于 W16，不在本次 6 项范围内：
// onInputEvent 只做授权/前台校验前的计数与日志，不注入系统输入。

#include "capture/CaptureEngine.h"
#include "capture/DxgiDisplaySource.h"
#include "core/DeviceRegistry.h"
#include "core/LayoutModel.h"
#include "core/ScreenTargetManager.h"
#include "core/SourceSupervisor.h"
#include "encode/EncoderManager.h"
#include "net/CastDiscovery.h"
#include "net/ControlHost.h"
#include "security/ConsentGate.h"
#include "security/TrustStore.h"

#include <QHash>
#include <QMutex>
#include <QObject>
#include <QPair>
#include <QSet>
#include <QSize>
#include <QString>

#include <memory>

namespace lsc {

class ControlServer;
class DiscoveryResponder;
class FeedbackReceiver;
class EncoderWorker;
class StreamSender;
class AudioStreamSender;
class WindowsVirtualDisplayProvider;
class DlnaCastSession;

namespace audio {
class AudioEngine;
}

class SessionOrchestrator : public QObject, public IControlHost {
    Q_OBJECT
public:
    SessionOrchestrator(DeviceRegistry* registry, TrustStore* trust, QObject* parent = nullptr);
    ~SessionOrchestrator() override;

    void setConsentGate(IConsentGate* gate) { m_consentGate = gate; }

    bool init(const QString& layoutPath, QString* error = nullptr);
    void shutdown();

    bool startNetwork(const QString& alias, bool discoverable, QString* error = nullptr);
    void setDiscoverable(bool on);
    bool isDiscoverable() const;

    ControlServer* control() const { return m_control.get(); }
    DiscoveryResponder* discovery() const { return m_discovery.get(); }
    FeedbackReceiver* feedback() const { return m_feedback.get(); }
    LayoutModel* layout() const { return m_layout.get(); }
    SourceSupervisor* supervisor() const { return m_supervisor.get(); }
    CaptureEngine* capture() const { return m_capture.get(); }
    EncoderManager* encoderManager() const { return m_encoderManager.get(); }
    ScreenTargetManager* targets() const { return m_targets.get(); }

    void setInputPaused(bool paused);
    bool inputPaused() const { return m_inputPaused; }
    bool forgetDevice(const QString& deviceId);

    // ---- 显示模式（按设备）----
    // 复制 = 镜像主屏；扩展 = IddCx 虚拟屏作为第二显示器。
    // 未设置的设备沿用 LSC_EXTEND 全局默认（缺省「复制」）。
    enum class DisplayMode { Mirror, Extend };
    DisplayMode displayMode(const QString& deviceId) const;
    // 设置设备偏好（写 DeviceRegistry 并持久化），不改变进行中的会话；
    // 需要立即生效请调 applyDisplayMode()。
    bool setDeviceMode(const QString& deviceId, DisplayMode mode);
    // 对 deviceId 的所有在线流会话切换显示模式并立即重建采集/编码。
    // 失败时回退到旧模式，error 返回人类可读原因。返回是否全部成功。
    bool applyDisplayMode(const QString& deviceId, DisplayMode mode, QString* error = nullptr);
    bool isDeviceStreaming(const QString& deviceId) const;

    // ---- 设备二级菜单：投屏开关 / 在线状态 / 音频开关 / 断开 ----
    /** 设备是否有已认证或串流中的在线控制会话 */
    bool isDeviceOnline(const QString& deviceId) const;
    /**
     * 投屏开关：false = 已暂停（PC 侧拒绝该设备的 STREAM_CONFIG/起播）。
     * 关闭时会停掉当前串流并断开该设备的控制会话；打开时清除暂停并在设备不在线时
     * 触发电视端回连（TV App 接收服务 UDP 47825）。
     */
    bool deviceCastEnabled(const QString& deviceId) const;
    bool setDeviceCastEnabled(const QString& deviceId, bool enabled, QString* error = nullptr);
    /** 音频开关：false = 不向该设备推送系统音频（对在线会话即时生效，新会话协商时也生效） */
    bool deviceAudioEnabled(const QString& deviceId) const;
    bool setDeviceAudioEnabled(const QString& deviceId, bool enabled, QString* error = nullptr);
    /** 断开该设备的所有控制会话（保留配对），返回断开的会话数 */
    int disconnectDevice(const QString& deviceId);

    QString virtualDisplayStatus() const {
        return m_targets ? m_targets->virtualDisplayStatus() : QString();
    }

    // ---- 副屏 / DLNA 投送（OS 级虚拟屏 + 接收端发现）----
    CastDiscovery* castDiscovery() const { return m_castDiscovery.get(); }
    /** 副屏状态：未安装驱动 / 未启用 / 已启用+分辨率+旋转+位置 */
    QString secondaryDisplayStatus() const;
    /** 虚拟显示驱动是否已安装（设备被禁用时仍为 true，可重新开启） */
    bool secondaryDisplayAvailable() const;
    /** 虚拟屏幕当前是否开启（系统里存在虚拟显示器） */
    bool secondaryDisplayEnabled() const;
    /** 虚拟副屏当前实际桌面尺寸（未启用返回空 QSize） */
    QSize secondaryDisplayDesktopSize() const;
    /** 记住期望尺寸/旋转并调用 provider create() + 旋转；成功 emit secondaryDisplayChanged() */
    bool ensureSecondaryDisplay(const QSize& size, quint16 rotationDegrees,
                                QString* error = nullptr);
    /** 释放虚拟屏（关闭 Root\MttVDD 设备）；DLNA 投送中或有活跃 StreamGroup 使用虚拟屏时拒绝 */
    bool releaseSecondaryDisplay(QString* error = nullptr);
    /** 非扩展状态自动关闭：没有设备处于扩展模式且虚拟屏空闲时释放虚拟屏 */
    bool autoReleaseSecondaryIfIdle(QString* error = nullptr);
    /**
     * 用户主动开关副屏（唯一的启用入口）：on=true 启用虚拟屏并记住用户意图；
     * on=false 关闭并清除意图。投送/扩展模式都不会替用户开启副屏。
     * size/rotationDegrees 有效时按它创建虚拟屏（副屏页选的输出档位/旋转）。
     */
    bool setSecondaryDisplayEnabled(bool on, QString* error = nullptr, const QSize& size = QSize(),
                                    quint16 rotationDegrees = 0);
    /** 用户是否主动开启了副屏（自动回收逻辑不会关闭用户开启的副屏） */
    bool secondaryDisplayUserEnabled() const { return m_secondaryUserEnabled; }

    /** 投送源：主屏（镜像本机主显示器）或 副屏（用户已开启的虚拟显示器） */
    enum class CastSource { Primary, Secondary };
    /** 触发 LanScreen TV App 接收端：按投送源设置设备模式（主屏=复制 / 副屏=扩展）+ 发 tv-cast */
    bool startLanScreenCast(const CastDevice& receiver, CastSource source,
                            QString* error = nullptr);
    /** 启动 DLNA 实时流投送（主屏或副屏采集 + H264/TS/HTTP + AAC 音频 + AVTransport） */
    bool startDlnaCast(const CastDevice& device, const StreamConfig& config, CastSource source,
                       QString* error = nullptr);
    void stopDlnaCast();
    bool isDlnaCasting() const;
    QString dlnaCastStatus() const;

    /**
     * PC 侧投送参数偏好：TV App 回连时按此钳制（分辨率覆盖 / 码率上限 / 音频开关）。
     * DLNA 投送直接用调用方传入的 StreamConfig，不走这里。
     */
    struct CastPreference {
        bool valid = false;
        quint16 width = 0;            // 0 = 不覆盖
        quint16 height = 0;           // 0 = 不覆盖
        quint32 maxBitrateKbps = 0;   // 0 = 不限制
        bool audio = true;            // false = 强制关闭音频
    };
    void setCastPreference(const QString& deviceId, const CastPreference& preference);
    void clearCastPreference(const QString& deviceId);

    QVector<EncoderInfo> availableBackends(Codec codec = Codec::H264);
    /// 流配置协商（纯函数，便于自测）：数值钳制 + 按 TV caps / PC 硬件编码能力解析 codec。
    /// - AUTO：TV 声明 H265_DEC 且 PC 有硬件 HEVC 编码器 → H265，否则 H264；
    /// - 显式 H265 但 TV 未声明 H265_DEC 或 PC 无硬 HEVC → 回填 H264，errorCode=0x1008；
    /// - 显式 H264/旧端（caps=0）→ H264。
    static StreamConfig negotiateStreamConfig(const StreamConfig& requested, quint32 maxBitrateKbps,
                                              quint64 tvCaps, bool pcHasHardwareHevc,
                                              quint16* errorCode = nullptr, QString* errorText = nullptr);
    EncoderCapacity activeCapacity() const { return m_capacity; }
    QString diagnosticSummary() const;
    QStringList activeSessionSummary() const;

    // ---- IControlHost ----
    bool lookupDevice(const QByteArray& deviceId, bool* blocked, bool* autoAllow, QString* name,
                      QByteArray* identityPub) override;
    QByteArray storedPsk(const QByteArray& deviceId) override;
    void forgetPairing(const QByteArray& deviceId) override;
    bool storePairing(const DeviceInfo& device, const QByteArray& psk,
                      const ConsentDecision& consent) override;
    ConsentDecision requestConsent(const DeviceInfo& device, const QString& pcFingerprint,
                                   const QString& sixDigitCode, int timeoutMs) override;

    void onSessionAuthenticated(ControlSession* session) override;
    void onSessionClosed(ControlSession* session) override;
    void onSessionHeartbeat(ControlSession* session, int level) override;

    StreamConfig applyStreamConfig(ControlSession* session, const StreamConfig& requested,
                                   quint16* errorCode, QString* errorText) override;
    bool startStream(ControlSession* session, quint16* errorCode, QString* errorText) override;
    void stopStream(ControlSession* session, quint8 reason) override;

    void onStats(ControlSession* session, const SessionStats& stats) override;
    void onInputEvent(ControlSession* session, const proto::InputEventMsg& event,
                      quint32* dropped) override;
    void onKeyframeRequest(ControlSession* session, quint8 reason) override;
    void onNack(ControlSession* session, quint32 frameId, const QByteArray& bitmap) override;
    void onClipboard(ControlSession* session, const QString& mime, const QByteArray& data,
                     quint8 mode) override;

    quint16 feedbackPort() const override;
    quint32 maxBitrateKbps() const override { return 50000; }
    bool audioAvailable() const override;

signals:
    void logMessage(const QString& text);
    void devicesChanged();
    void sessionStateChanged(quint32 sessionId, lsc::SessionState state, const QString& detail);
    void sourceStateChanged(const QString& targetId, lsc::SourceState state, const QString& reason);
    void statsUpdated(quint32 sessionId, const lsc::SessionStats& stats);
    void streamingIndicatorChanged(bool active, const QString& deviceName);
    void capacityChanged(const lsc::EncoderCapacity& capacity);
    void networkError(const QString& text);
    // 设备显示模式已切换（extend=true 扩展 / false 复制）；失败时 ok=false
    void displayModeChanged(const QString& deviceId, bool extend, bool ok, const QString& detail);
    // 副屏（虚拟显示）配置/状态变化
    void secondaryDisplayChanged();
    // DLNA 投送状态变化（active=true 开始投送，false 已停止）
    void dlnaCastStateChanged(bool active, const QString& detail);

private:
    struct Group;

    Group* findGroup(const QString& key) const;
    Group* createGroup(const ScreenTarget& target, const DxgiDisplaySource::Config& cfg,
                       QString* error);
    void destroyGroup(Group* group);
    void attachSession(Group* group, ControlSession* session);
    void detachSession(ControlSession* session);
    void routeFrame(const CapturedFrame& frame);
    ScreenTarget ensureTargetForSession(ControlSession* session, const StreamConfig& config);
    void applyQos(ControlSession* session, const SessionStats& stats);
    /** STATS_FAST 快反馈驱动的快速降档（契约 §6.4）：只降不升，最小间隔 500ms。 */
    void applyFastQos(ControlSession* session, quint32 lossPermille, qint32 trendDelayMs);
    /** STATS_FAST 18B payload（小端）→ (lossPermille, trendDelayMs, decodeMs, rttMs)。 */
    static bool parseStatsFastPayload(const QByteArray& payload, quint32* lossPermille,
                                      qint32* trendDelayMs, quint32* decodeMs, quint32* rttMs);
    /** 降级阶梯（契约 §6.4）：qosAction=2 降 fps（60→30→24）；qosAction=3 降一档分辨率
     *  （3840→2560→1920→1280）；每次节流 5s。返回是否发生降级。 */
    bool degradeGroup(Group* group, quint8 qosAction, qint64 nowMs);
    /** 逐级回升（先分辨率后 fps，按阶梯回一档，迟滞 15s，不超过 userBaseConfig）。
     *  windowLossPermille 为本 2s 窗丢包率，localDropThisWindow 为本窗有无本地丢弃。
     *  返回是否发生回升。 */
    bool maybeRecoverGroup(Group* group, quint32 windowLossPermille, bool localDropThisWindow,
                           qint64 nowMs);
    /** P0-1 "码率不生效"自愈：连续 3 周期 → 重新 setBitrate → 重建编码器（可切 H264，
     *  上限 2 次）。localDropPermille/windowDropped 为本窗口本地丢弃增量。 */
    void checkEncoderBitrateHealth(Group* group, quint32 sessionId, quint32 targetKbps,
                                   quint32 lossPermille, quint64 windowDropped,
                                   quint32 localDropPermille, qint64 nowMs);
    /** 全部成员支持 H264 解码（旧端 caps=0 视为支持）；members 为已复制快照，
     *  调用方不得持有 group->mutex。 */
    bool allMembersSupportH264(const QVector<ControlSession*>& members) const;
    /** Group 编码器重建（降级阶梯 / 码率不生效自愈共用）：停旧 worker → 新 cfg 新建 worker，
     *  复用 createGroup 的全部信号连接逻辑。不得在持 group->mutex 时阻塞等待线程退出。 */
    void restartGroupEncoder(Group* group, const StreamConfig& newCfg, const char* reason);
    /** 编码器信号连接（createGroup / restartGroupEncoder 共用）。 */
    void connectEncoderSignals(Group* group, EncoderWorker* encoder, const char* reason);
    /** 重建/降级后免节流的 IDR 突发 + CONFIG 重发。 */
    void requestKeyframeBurstForGroup(Group* group);
    /** 把新 StreamConfig 广播给组内全部成员：STREAM_CONFIG_ACK（带 qosAction）+ STREAM_START，
     *  TV 收到新 width/height/fps 或 qos_action 时重建解码器（契约 §2）。 */
    void broadcastStreamConfigToGroup(Group* group, const StreamConfig& newCfg, quint8 qosAction);
    /** 降级/回升重建后把 Group 的当前配置同步进组内每个成员的 m_sessionConfig，
     *  否则 applyQos 继续按旧档位算地板/帧预算/码率上限。 */
    void syncSessionConfigFromGroup(Group* group);
    /** 多会话共享 Group（P1-6）：落地码率取组内所有活跃成员目标码率的最小值。 */
    quint32 groupTargetBitrate(Group* group, quint32 fallbackKbps) const;
    /** 当前配置的按分辨率地板码率（降级阶梯 / 快速 ABR 共用同一档位）。 */
    static quint32 bitrateFloorFor(const StreamConfig& cfg);
    Group* groupOfSession(quint32 sessionId) const;
    quint32 effectiveBitrate(ControlSession* session) const;
    /** 音频（系统环回→Opus→UDP 47823）：按会话配置启停发送器；共享 AudioEngine。 */
    void updateSessionAudio(ControlSession* session);
    void stopAudioForSession(quint32 sessionTag);
    void stopAllAudio();
    /** 统一的 KEYFRAME_REQ 入口（UDP 反馈 / TCP 控制 / ABR 共用一套按码率自适应的节流）。 */
    void requestKeyframeForGroup(Group* group, quint8 reason, const char* via);
    /**
     * ABR 评估窗：把 TV 每 500ms 的增量累计满 2s 再决策，避免单样本抖动；
     * cleanWindows/lastDownMs 用于升档迟滞。
     */
    struct QosWindow {
        quint64 recv = 0;
        quint64 lost = 0;
        qint64 startMs = 0;
        int cleanWindows = 0;
        qint64 lastDownMs = 0;
    };

    // 会话级 ABR 扩展状态（detachSession 必须同步清理，防跨 RESUME 残留）
    struct SessionQosState {
        qint64 lastFastDownMs = 0;      // 上次 STATS_FAST 降档时间
        qint64 lastLocalDropMs = 0;     // 上次按本地丢弃率降档时间
        quint32 encodeOveruseCycles = 0;   // 码率不生效连续周期计数
        qint64 encoderBitrateResetMs = 0;  // 第 1 级"重新 setBitrate"时间
    };

    DeviceRegistry* m_registry = nullptr;
    TrustStore* m_trust = nullptr;
    IConsentGate* m_consentGate = nullptr;

    std::unique_ptr<CaptureEngine> m_capture;
    std::unique_ptr<EncoderManager> m_encoderManager;
    std::unique_ptr<LayoutModel> m_layout;
    std::unique_ptr<SourceSupervisor> m_supervisor;
    std::unique_ptr<ScreenTargetManager> m_targets;
    std::unique_ptr<FeedbackReceiver> m_feedback;
    std::unique_ptr<ControlServer> m_control;
    std::unique_ptr<DiscoveryResponder> m_discovery;
    std::unique_ptr<audio::AudioEngine> m_audio;
    mutable QRecursiveMutex m_audioControlMutex;  // 串行化音频启停（控制线程并发）
    mutable QMutex m_audioMutex;
    QHash<quint32, AudioStreamSender*> m_audioSenders;  // sessionTag → sender
    bool m_audioSupported = false;

    std::shared_ptr<WindowsVirtualDisplayProvider> m_virtualDisplay;
    std::unique_ptr<CastDiscovery> m_castDiscovery;
    DlnaCastSession* m_dlnaSession = nullptr;  // 受 m_groupsMutex 保护
    QString m_dlnaStatus;                      // 受 m_groupsMutex 保护
    QSize m_secondaryDesiredSize{1920, 1080};
    quint16 m_secondaryDesiredRotation = 0;
    bool m_secondaryConfigured = false;
    /** 用户是否主动打开了副屏开关：true 时自动回收逻辑不得替用户关屏 */
    bool m_secondaryUserEnabled = false;
    /** deviceId → PC 侧投送参数偏好（TV App 回连时钳制分辨率/码率/音频） */
    QHash<QString, CastPreference> m_castPrefs;
    /** 投屏开关关闭（暂停投屏）的设备：PC 侧拒绝其 STREAM_CONFIG/起播 */
    QSet<QString> m_castDisabled;
    /** 音频开关关闭的设备：不推送系统音频 */
    QSet<QString> m_audioDisabled;
    /** 是否有设备（含未持久化偏好）处于扩展模式；用于非扩展自动关闭判定 */
    bool anyDeviceExtend() const;
    /** 已连接会话 + 已配对设备里 TV 上报的最高显示模式（上限 3840x2160；无上报返回无效 QSize） */
    QSize bestTvDisplaySize() const;
    /** 用户已开副屏且虚拟屏空闲时，把副屏升级到 TV 最高分辨率（不降级、不打断串流） */
    void maybeUpgradeSecondaryForTv(const QSize& tvSize);
    QString m_alias;

    mutable QMutex m_groupsMutex;
    QHash<QString, Group*> m_groups;              // key → group
    QHash<QString, Group*> m_groupsByCaptureKey;  // captureKey → group（采集线程路由）
    QHash<quint32, StreamConfig> m_sessionConfig; // sessionId → 最近一次请求的配置
    QHash<quint32, qint64> m_lastQosMs;
    QHash<quint32, quint32> m_sessionBitrate;
    // group key → 上次处理 KEYFRAME_REQ 的时间（ms）。1s 全局限流，防 IDR 风暴吃光带宽。
    QHash<QString, qint64> m_lastKeyframeReqMs;
    QHash<quint32, QPair<quint64, quint64>> m_lastStatsCounters;  // sessionId → (recv, lost) 上次累计值
    // sessionId → 发送端"已分配 seq 但从未发出"的分片累计数。TV 从 seq 跨度算出的
    // lostPackets 会把这部分当网络丢包；ABR 必须扣掉，否则本地主动丢弃会推着码率往下走。
    QHash<quint32, quint64> m_lastSenderDroppedQueued;
    QHash<quint32, QosWindow> m_qosWindows;
    // sessionId → STATS_FAST 快速 ABR / 码率自愈状态（detach 清理，防跨 RESUME 残留）
    QHash<quint32, SessionQosState> m_sessionQosState;
    // sessionId → 发送/入队分片累计（本地丢弃率分母），窗口做差用
    QHash<quint32, QPair<quint64, quint64>> m_lastSenderThroughput;
    EncoderCapacity m_capacity;
    bool m_capacityProbed = false;
    bool m_inputPaused = false;
    // 设备 id → 拒绝冷却截止时间（ms）。避免客户端自动重连造成确认框风暴。
    QHash<QString, qint64> m_deniedConsentUntil;
    // 设备 id → 授权有效截止时间（ms）。同设备短时间内的第二条会话复用授权。
    QHash<QString, qint64> m_allowConsentUntil;
    // 设备 id → 显示模式覆盖（LSC_EXTEND=1 时所有未显式设置的设备用扩展）
    QHash<QString, DisplayMode> m_deviceModeOverride;
    bool m_extendModeDefault = false;  // LSC_EXTEND 全局默认，供未设置偏好的设备沿用
    bool m_initialized = false;
};

}  // namespace lsc
