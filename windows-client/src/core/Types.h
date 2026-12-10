#pragma once
// LanScreen Windows 客户端 —— 公共数据类型
// 与架构文档 §2 “关键接口与代码结构 / Windows C++ 核心类型” 一一对应。
// 注意：本文件不依赖 D3D11，采集层专用类型见 capture/CaptureTypes.h。

#include <QByteArray>
#include <QMetaType>
#include <QPoint>
#include <QRect>
#include <QString>
#include <QStringList>
#include <QVector>
#include <cstdint>

namespace lsc {

// ---------------------------------------------------------------- 基础枚举
enum class Codec : quint8 { Auto = 0, H264 = 1, H265 = 2 };
enum class RateControl : quint8 { CBR = 0, VBR = 1 };
enum class ScaleMode : quint8 { Fit = 0, Fill = 1, Stretch = 2 };

enum class SessionState {
    Idle,
    Handshaking,
    ConsentPending,
    Pairing,
    AuthPending,
    Authenticated,
    Streaming,
    Reconfiguring,
    Degraded,
    SourceDegraded,
    Suspended,
    Closing,
    Closed
};

enum class SourceState : quint8 {
    Starting = 0,
    Active = 1,
    Suspended = 2,
    Fallback = 3,
    Lost = 4
};

enum class InputGrant : quint8 { None = 0, Remote = 1, Full = 2 };

// 采集源种类。v1 只实现 Mirror / Region（应用级 ScreenTarget）；
// Window 与 Virtual 为架构预留扩展点（见 core/ScreenTargetManager.h 说明）。
enum class SourceKind : quint8 { Mirror = 0, Window = 1, Region = 2, Virtual = 3 };

// ---------------------------------------------------------------- 设备
struct DeviceInfo {
    QString id;                 // 16 字节 device_id 的十六进制表示
    QString name;
    QString model;
    QString ip;
    quint16 controlPort = 47821;
    quint64 caps = 0;
    bool trusted = false;
    QByteArray identityPub;     // 65B 非压缩 P-256 公钥
};

// ---------------------------------------------------------------- 流配置
struct StreamConfig {
    Codec codec = Codec::Auto;
    quint16 width = 1920;
    quint16 height = 1080;
    quint8 fps = 60;
    quint32 bitrateKbps = 16000;
    quint16 gopMs = 2000;
    RateControl rc = RateControl::CBR;
    quint8 quality = 3;
    bool audio = false;

    bool operator==(const StreamConfig& o) const {
        return codec == o.codec && width == o.width && height == o.height && fps == o.fps &&
               bitrateKbps == o.bitrateKbps && gopMs == o.gopMs && rc == o.rc &&
               quality == o.quality && audio == o.audio;
    }
    bool operator!=(const StreamConfig& o) const { return !(*this == o); }
};

// ---------------------------------------------------------------- 布局
struct LayoutRect {
    qint32 x = 0;
    qint32 y = 0;
    quint32 w = 1920;
    quint32 h = 1080;
    ScaleMode scale = ScaleMode::Fit;
    quint16 rotation = 0;

    QRect toRect() const { return QRect(x, y, int(w), int(h)); }
};

// ---------------------------------------------------------------- 统计
struct SessionStats {
    quint32 rttMs = 0;
    quint32 lossPermille = 0;
    quint32 jitterMs = 0;
    quint32 decodeMs = 0;
    quint32 renderFps = 0;
    quint32 sendKbps = 0;
    // STATS_REPORT 原始计数（TV 侧累计值；服务端按间隔做差算实时丢包率）
    quint64 recvPackets = 0;
    quint64 lostPackets = 0;
    quint64 recoveredPackets = 0;
    quint32 intervalMs = 0;
};

// ---------------------------------------------------------------- 编码容量
struct EncoderCapacity {
    QString backend;    // "NVENC" / "AMF" / "QSV" / "MF-SW" / "OpenH264"
    int maxSessions = 0;
    int maxWidth = 0;
    int maxHeight = 0;
    int maxFps = 0;
    bool hevc = false;
    bool hardware = false;
    // 本机硬件 HEVC 编码器厂商（"NVIDIA"/"AMD"/"Intel"）；空 = 无硬件 HEVC。
    // H.265 硬约束（D2）：为空时流配置协商不允许落到 H.265，避免静默软件编码。
    QString hwHevcVendor;
};

// ---------------------------------------------------------------- 授权
struct ConsentDecision {
    bool allow = false;
    bool always = false;
    bool allowInput = true;
    bool clipboard = false;
    QString sixDigitCode;   // 供审计记录，不参与密钥派生
};

// ---------------------------------------------------------------- 屏幕目标
struct ScreenTarget {
    QString id;                 // 稳定 id（uuid）
    QString deviceId;           // 归属 TV
    QString alias;
    SourceKind sourceKind = SourceKind::Mirror;
    quint32 displayId = 0;      // DXGI output 的序号（运行时可能变化）
    QString monitorPath;        // 设备名，拓扑变化时用于重绑
    QRect sourceRect;           // Region 源的有效区域（桌面坐标）
    LayoutRect layout;
    StreamConfig config;
    SourceState sourceState = SourceState::Starting;
    InputGrant inputGrant = InputGrant::Remote;
    bool active = false;
    bool mirrorPrimary = true;
    bool fallbackToPrimary = true;
};

QString toString(Codec c);
QString toString(SourceState s);
QString toString(SessionState s);
QString toHex(const QByteArray& data);
QByteArray fromHex(const QString& hex, bool* ok = nullptr);

}  // namespace lsc

Q_DECLARE_METATYPE(lsc::ConsentDecision)
Q_DECLARE_METATYPE(lsc::SessionStats)
Q_DECLARE_METATYPE(lsc::SourceState)
Q_DECLARE_METATYPE(lsc::StreamConfig)
Q_DECLARE_METATYPE(lsc::SessionState)
Q_DECLARE_METATYPE(lsc::ScreenTarget)
