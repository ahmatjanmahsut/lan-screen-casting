#pragma once
// 控制会话宿主接口：由 SessionOrchestrator 实现，ControlServer/ControlSession 回调。
//
// 这样网络层不直接依赖采集/编码/UI，编排层负责准入、容量、授权与串流启停。

#include "core/Types.h"
#include "protocol/Protocol.h"

#include <QByteArray>
#include <QString>

namespace lsc {

class ControlSession;

class IControlHost {
public:
    virtual ~IControlHost() = default;

    // ---- 信任与配对 ----
    // 查询设备记录：返回是否存在；blocked/autoAllow/name/identityPub 通过出参返回。
    virtual bool lookupDevice(const QByteArray& deviceId, bool* blocked, bool* autoAllow,
                              QString* name, QByteArray* identityPub) = 0;
    virtual QByteArray storedPsk(const QByteArray& deviceId) = 0;
    /// 清除该设备的配对凭据（PSK + 信任记录）。
    /// 用途：双方密钥/凭据不一致（重装、清数据、旧 resume）时自愈——
    /// 下次握手退回"未配对 → 人工确认"，而不是一轮轮解密失败死循环。
    virtual void forgetPairing(const QByteArray& deviceId) = 0;
    virtual bool storePairing(const DeviceInfo& device, const QByteArray& psk,
                              const ConsentDecision& consent) = 0;
    virtual ConsentDecision requestConsent(const DeviceInfo& device, const QString& pcFingerprint,
                                           const QString& sixDigitCode, int timeoutMs) = 0;

    // ---- 会话 ----
    virtual void onSessionAuthenticated(ControlSession* session) = 0;
    virtual void onSessionClosed(ControlSession* session) = 0;
    virtual void onSessionHeartbeat(ControlSession* session, int level) = 0;  // 1=degraded 2=suspended

    // ---- 串流 ----
    virtual StreamConfig applyStreamConfig(ControlSession* session, const StreamConfig& requested,
                                            quint16* errorCode, QString* errorText) = 0;
    virtual bool startStream(ControlSession* session, quint16* errorCode, QString* errorText) = 0;
    virtual void stopStream(ControlSession* session, quint8 reason) = 0;

    // ---- 反馈 ----
    virtual void onStats(ControlSession* session, const SessionStats& stats) = 0;
    virtual void onInputEvent(ControlSession* session, const proto::InputEventMsg& event,
                              quint32* dropped) = 0;
    virtual void onKeyframeRequest(ControlSession* session, quint8 reason) = 0;
    virtual void onNack(ControlSession* session, quint32 frameId, const QByteArray& bitmap) = 0;
    virtual void onClipboard(ControlSession* session, const QString& mime, const QByteArray& data,
                             quint8 mode) = 0;

    virtual quint16 feedbackPort() const = 0;
    virtual quint32 maxBitrateKbps() const { return 50000; }
    /// 本机是否具备音频推送能力（FFmpeg opus 编码器可用）；AUTH_OK capsGranted 据此通告。
    virtual bool audioAvailable() const { return false; }
};

}  // namespace lsc
