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
#include "net/ControlHost.h"
#include "security/ConsentGate.h"
#include "security/TrustStore.h"

#include <QHash>
#include <QMutex>
#include <QObject>
#include <QPair>
#include <QString>

#include <memory>

namespace lsc {

class ControlServer;
class DiscoveryResponder;
class FeedbackReceiver;
class EncoderWorker;
class StreamSender;
class AudioStreamSender;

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

    QString virtualDisplayStatus() const {
        return m_targets ? m_targets->virtualDisplayStatus() : QString();
    }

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
    void inputIndicatorChanged(bool active, const QString& deviceName);
    void capacityChanged(const lsc::EncoderCapacity& capacity);
    void networkError(const QString& text);
    // 设备显示模式已切换（extend=true 扩展 / false 复制）；失败时 ok=false
    void displayModeChanged(const QString& deviceId, bool extend, bool ok, const QString& detail);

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
