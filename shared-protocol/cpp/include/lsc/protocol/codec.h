// LanScreen 协议库 — 控制消息编解码（spec/protocol.md §5）
//
// 每个消息一个 encode + 一个 decode；encode 以 tag 升序写出（规范顺序），
// decode 校验必需字段与值域。decode 失败时返回 Status，由上层映射为 0x1002 等错误码。
#pragma once

#include "lsc/protocol/bytes.h"
#include "lsc/protocol/tlv.h"
#include "lsc/protocol/types.h"

namespace lsc::protocol {

// 流配置公共读写（STREAM_CONFIG / STREAM_CONFIG_ACK / STREAM_START / RESUME_OK 共用）。
void writeStreamConfig(TlvWriter &writer, const StreamConfig &config);
Result<StreamConfig> readStreamConfig(const TlvReader &reader);

Bytes encodeHello(const Hello &msg);
Result<Hello> decodeHello(ByteView body);

Bytes encodeHelloAck(const HelloAck &msg);
Result<HelloAck> decodeHelloAck(ByteView body);

Bytes encodePairConfirm(const PairConfirm &msg);
Result<PairConfirm> decodePairConfirm(ByteView body);

Bytes encodePairResult(const PairResult &msg);
Result<PairResult> decodePairResult(ByteView body);

Bytes encodeAuthReq(const AuthReq &msg);
Result<AuthReq> decodeAuthReq(ByteView body);

Bytes encodeAuthOk(const AuthOk &msg);
Result<AuthOk> decodeAuthOk(ByteView body);

Bytes encodeAuthFail(const AuthFail &msg);
Result<AuthFail> decodeAuthFail(ByteView body);

Bytes encodeStreamConfig(const StreamConfig &msg);
Result<StreamConfig> decodeStreamConfig(ByteView body);

Bytes encodeStreamConfigAck(const StreamConfigAck &msg);
Result<StreamConfigAck> decodeStreamConfigAck(ByteView body);

Bytes encodeStreamStart(const StreamStart &msg);
Result<StreamStart> decodeStreamStart(ByteView body);

Bytes encodeStreamStop(const StreamStop &msg);
Result<StreamStop> decodeStreamStop(ByteView body);

Bytes encodeKeyframeReq(const KeyframeReq &msg);
Result<KeyframeReq> decodeKeyframeReq(ByteView body);

Bytes encodeNack(const NackMessage &msg);
Result<NackMessage> decodeNack(ByteView body);

Bytes encodeStatsReport(const StatsReport &msg);
Result<StatsReport> decodeStatsReport(ByteView body);

Bytes encodeStatsSnapshot(const StatsSnapshot &msg);
Result<StatsSnapshot> decodeStatsSnapshot(ByteView body);

Bytes encodeInputEvent(const InputEvent &msg);
Result<InputEvent> decodeInputEvent(ByteView body);

Bytes encodeInputAck(const InputAck &msg);
Result<InputAck> decodeInputAck(ByteView body);

Bytes encodeClipboard(const ClipboardMessage &msg);
Result<ClipboardMessage> decodeClipboard(ByteView body);

Bytes encodeLayoutUpdate(const LayoutUpdate &msg);
Result<LayoutUpdate> decodeLayoutUpdate(ByteView body);

Bytes encodeLayoutAck(const LayoutAck &msg);
Result<LayoutAck> decodeLayoutAck(ByteView body);

Bytes encodePing(const Ping &msg);
Result<Ping> decodePing(ByteView body);

Bytes encodePong(const Pong &msg);
Result<Pong> decodePong(ByteView body);

Bytes encodeResumeReq(const ResumeReq &msg);
Result<ResumeReq> decodeResumeReq(ByteView body);

Bytes encodeResumeOk(const ResumeOk &msg);
Result<ResumeOk> decodeResumeOk(ByteView body);

Bytes encodeDisconnect(const DisconnectMessage &msg);
Result<DisconnectMessage> decodeDisconnect(ByteView body);

Bytes encodeError(const ErrorMessage &msg);
Result<ErrorMessage> decodeError(ByteView body);

// 值域校验（encode 前与 decode 后共用）。
bool isValidStreamConfig(const StreamConfig &config) noexcept;
bool isValidRect(const LayoutRect &rect) noexcept;
bool isValidPairingPolicy(std::uint8_t policy) noexcept;
bool isValidRotation(std::uint16_t rotation) noexcept;

// 输入事件规模上限（编码前校验）。
inline constexpr std::size_t kMaxInputTextBytes = 256;
inline constexpr std::size_t kMaxErrorTextBytes = 512;
inline constexpr std::size_t kMaxTargetIdBytes = 64;
inline constexpr std::size_t kMaxClipboardBytes = 256 * 1024;
inline constexpr std::size_t kMaxNackBitmapBytes = 1024;

}  // namespace lsc::protocol
