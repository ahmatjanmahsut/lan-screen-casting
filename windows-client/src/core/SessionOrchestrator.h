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

    // 显示模式：false=复制（镜像主屏，默认）；true=扩展（创建 IddCx 虚拟屏，TV 即第二显示器）
    void setExtendMode(bool on) { m_extendMode = on; }
    bool extendMode() const { return m_extendMode; }
    QString virtualDisplayStatus() const {
        return m_targets ? m_targets->virtualDisplayStatus() : QString();
    }

    QVector<EncoderInfo> availableBackends(Codec codec = Codec::H264);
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

signals:
    void logMessage(const QString& text);
    void devicesChanged();
    void sessionStateChanged(quint32 sessionId, lsc::SessionState state, const QString& detail);
    void sourceStateChanged(const QString& targetId, lsc::SourceState state, const QString& reason);
    void statsUpdated(quint32 sessionId, const lsc::SessionStats& stats);
    void inputIndicatorChanged(bool active, const QString& deviceName);
    void capacityChanged(const lsc::EncoderCapacity& capacity);
    void networkError(const QString& text);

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

    mutable QMutex m_groupsMutex;
    QHash<QString, Group*> m_groups;              // key → group
    QHash<QString, Group*> m_groupsByCaptureKey;  // captureKey → group（采集线程路由）
    QHash<quint32, StreamConfig> m_sessionConfig; // sessionId → 最近一次请求的配置
    QHash<quint32, qint64> m_lastQosMs;
    QHash<quint32, quint32> m_sessionBitrate;
    QHash<quint32, QPair<quint64, quint64>> m_lastStatsCounters;  // sessionId → (recv, lost) 上次累计值
    EncoderCapacity m_capacity;
    bool m_capacityProbed = false;
    bool m_inputPaused = false;
    // 设备 id → 拒绝冷却截止时间（ms）。避免客户端自动重连造成确认框风暴。
    QHash<QString, qint64> m_deniedConsentUntil;
    // 设备 id → 授权有效截止时间（ms）。同设备短时间内的第二条会话复用授权。
    QHash<QString, qint64> m_allowConsentUntil;
    bool m_extendMode = false;   // 扩展屏模式（需 IddCx 虚拟显示驱动）
    bool m_initialized = false;
};

}  // namespace lsc
