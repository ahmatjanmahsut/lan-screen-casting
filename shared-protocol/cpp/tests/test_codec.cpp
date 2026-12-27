// 控制消息编解码测试
#include "test_framework.h"

#include "lsc/protocol/codec.h"
#include "lsc/protocol/tlv.h"

using namespace lsc::protocol;

namespace {

Bytes fixedBytes(std::size_t n, std::uint8_t value) { return Bytes(n, value); }

Bytes pubKey(std::uint8_t seed) {
    Bytes key(65, seed);
    key[0] = 0x04;
    return key;
}

StreamConfig sampleConfig() {
    StreamConfig c;
    c.codec = VideoCodec::Hevc;
    c.width = 1920;
    c.height = 1080;
    c.fps = 60;
    c.bitrateKbps = 16000;
    c.gopMs = 2000;
    c.rc = RateControl::Vbr;
    c.quality = 4;
    c.audio = true;
    c.scale = ScaleMode::Fill;
    c.rotation = 90;
    return c;
}

void checkConfigEq(const StreamConfig &a, const StreamConfig &b) {
    LST_EQ(static_cast<int>(a.codec), static_cast<int>(b.codec));
    LST_EQ(a.width, b.width);
    LST_EQ(a.height, b.height);
    LST_EQ(static_cast<int>(a.fps), static_cast<int>(b.fps));
    LST_EQ(a.bitrateKbps, b.bitrateKbps);
    LST_EQ(a.gopMs, b.gopMs);
    LST_EQ(static_cast<int>(a.rc), static_cast<int>(b.rc));
    LST_EQ(static_cast<int>(a.quality), static_cast<int>(b.quality));
    LST_EQ(a.audio, b.audio);
    LST_EQ(static_cast<int>(a.scale), static_cast<int>(b.scale));
    LST_EQ(a.rotation, b.rotation);
}

}  // namespace

LST_TEST(codec_control_header_roundtrip) {
    ControlHeader header;
    header.type = static_cast<std::uint8_t>(MessageType::StreamConfig);
    header.bodyLen = 123;
    header.seq = 77;
    header.flags = kFlagEncrypted | kFlagAckReq;
    header.status = 0;

    const Bytes bytes = header.encode();
    LST_EQ(bytes.size(), kControlHeaderSize);
    auto decoded = ControlHeader::decode(ByteView(bytes));
    LST_CHECK(decoded.ok());
    LST_EQ(static_cast<int>(decoded.value().type), static_cast<int>(header.type));
    LST_EQ(decoded.value().bodyLen, 123u);
    LST_EQ(decoded.value().seq, 77u);
    LST_EQ(static_cast<int>(decoded.value().flags), kFlagEncrypted | kFlagAckReq);
    LST_EQ(decoded.value().status, 0);
    LST_CHECK(decoded.value().encrypted());

    // magic 错误
    Bytes badMagic = bytes;
    badMagic[0] = 0x00;
    LST_STATUS(ControlHeader::decode(ByteView(badMagic)).status(), Status::BadMagic);
    // 版本错误
    Bytes badVersion = bytes;
    badVersion[2] = 9;
    LST_STATUS(ControlHeader::decode(ByteView(badVersion)).status(), Status::BadVersion);
    // 未知类型
    Bytes badType = bytes;
    badType[3] = 0x55;
    LST_STATUS(ControlHeader::decode(ByteView(badType)).status(), Status::BadType);
    // 保留 flag 位
    Bytes badFlags = bytes;
    badFlags[12] = 0x80;
    LST_STATUS(ControlHeader::decode(ByteView(badFlags)).status(), Status::BadLength);
    // 保留字节非零
    Bytes badReserved = bytes;
    badReserved[13] = 1;
    LST_STATUS(ControlHeader::decode(ByteView(badReserved)).status(), Status::BadLength);
    // 截断
    LST_STATUS(ControlHeader::decode(ByteView(bytes).first(15)).status(), Status::Truncated);
}

LST_TEST(codec_hello_roundtrip) {
    Hello msg;
    msg.protoMin = 1;
    msg.protoMax = 1;
    msg.deviceId = fixedBytes(16, 0x11);
    msg.ephPub = pubKey(0x21);
    msg.nonce = fixedBytes(16, 0x31);
    msg.mediaPort = 47822;
    msg.identityPub = pubKey(0x41);

    const Bytes body = encodeHello(msg);
    auto decoded = decodeHello(ByteView(body));
    LST_CHECK(decoded.ok());
    LST_BYTES_EQ(decoded.value().deviceId, msg.deviceId);
    LST_BYTES_EQ(decoded.value().ephPub, msg.ephPub);
    LST_BYTES_EQ(decoded.value().nonce, msg.nonce);
    LST_BYTES_EQ(decoded.value().identityPub, msg.identityPub);
    LST_EQ(decoded.value().mediaPort, 47822);
    // 重新编码必须逐字节一致
    LST_BYTES_EQ(encodeHello(decoded.value()), body);
}

LST_TEST(codec_hello_ack_roundtrip) {
    HelloAck msg;
    msg.serverId = fixedBytes(16, 0x51);
    msg.ephPub = pubKey(0x61);
    msg.nonce = fixedBytes(16, 0x71);
    msg.identityPub = pubKey(0x81);
    msg.identitySig = fixedBytes(64, 0x91);
    msg.fingerprint = fixedBytes(32, 0xA1);
    msg.pairingPolicy = PairingPolicy::Pin;
    msg.feedbackPort = 47824;

    const Bytes body = encodeHelloAck(msg);
    auto decoded = decodeHelloAck(ByteView(body));
    LST_CHECK(decoded.ok());
    LST_BYTES_EQ(decoded.value().identitySig, msg.identitySig);
    LST_BYTES_EQ(decoded.value().fingerprint, msg.fingerprint);
    LST_EQ(static_cast<int>(decoded.value().pairingPolicy), 2);
    LST_CHECK(decoded.value().feedbackPort.has_value());
    LST_EQ(*decoded.value().feedbackPort, 47824);
    LST_BYTES_EQ(encodeHelloAck(decoded.value()), body);
}

LST_TEST(codec_pair_messages_roundtrip) {
    PairConfirm confirm;
    confirm.deviceId = fixedBytes(16, 0x01);
    confirm.deviceName = "客厅电视";
    confirm.model = "TV-9000";
    confirm.appVersion = "1.2.3";
    confirm.androidSdk = 28;
    confirm.caps = kCapH264Dec | kCapH265Dec;
    confirm.sasAck = true;
    confirm.proof = fixedBytes(32, 0xAB);

    const Bytes confirmBody = encodePairConfirm(confirm);
    auto confirmDecoded = decodePairConfirm(ByteView(confirmBody));
    LST_CHECK(confirmDecoded.ok());
    LST_EQ(confirmDecoded.value().deviceName, confirm.deviceName);
    LST_EQ(confirmDecoded.value().model, confirm.model);
    LST_EQ(confirmDecoded.value().androidSdk, 28);
    LST_EQ(confirmDecoded.value().caps, confirm.caps);
    LST_CHECK(confirmDecoded.value().sasAck);
    LST_BYTES_EQ(confirmDecoded.value().proof, confirm.proof);
    LST_BYTES_EQ(encodePairConfirm(confirmDecoded.value()), confirmBody);

    PairResult result;
    result.serverId = fixedBytes(16, 0x02);
    result.alias = "PC-ABC123";
    result.model = "Laptop";
    result.caps = kCapH264Enc | kCapH265Enc;
    result.trusted = true;
    result.proof = fixedBytes(32, 0xCD);

    const Bytes resultBody = encodePairResult(result);
    auto resultDecoded = decodePairResult(ByteView(resultBody));
    LST_CHECK(resultDecoded.ok());
    LST_CHECK(resultDecoded.value().trusted);
    LST_BYTES_EQ(resultDecoded.value().proof, result.proof);
    LST_BYTES_EQ(encodePairResult(resultDecoded.value()), resultBody);
}

LST_TEST(codec_auth_messages_roundtrip) {
    AuthReq req;
    req.deviceId = fixedBytes(16, 0x03);
    req.nonce = fixedBytes(16, 0x04);
    req.caps = kCapH264Dec;
    req.mediaPort = 50000;
    req.proof = fixedBytes(32, 0x05);
    const Bytes reqBody = encodeAuthReq(req);
    auto reqDecoded = decodeAuthReq(ByteView(reqBody));
    LST_CHECK(reqDecoded.ok());
    LST_EQ(reqDecoded.value().mediaPort, 50000);
    LST_BYTES_EQ(encodeAuthReq(reqDecoded.value()), reqBody);

    AuthOk ok;
    ok.sessionId = 42;
    ok.sessionTag = 7;
    ok.capsGranted = kCapH264Dec | kCapAudioOpus;
    ok.resumeToken = fixedBytes(16, 0x06);
    ok.heartbeatMs = 2000;
    ok.serverTimeMs = 123456789;
    ok.maxBitrateKbps = 50000;
    ok.feedbackPort = 47824;
    const Bytes okBody = encodeAuthOk(ok);
    auto okDecoded = decodeAuthOk(ByteView(okBody));
    LST_CHECK(okDecoded.ok());
    LST_EQ(okDecoded.value().sessionId, 42u);
    LST_EQ(okDecoded.value().sessionTag, 7u);
    LST_BYTES_EQ(okDecoded.value().resumeToken, ok.resumeToken);
    LST_EQ(okDecoded.value().serverTimeMs, 123456789ull);
    LST_BYTES_EQ(encodeAuthOk(okDecoded.value()), okBody);

    AuthFail fail;
    fail.errorCode = static_cast<std::uint16_t>(ErrorCode::ConsentDenied);
    fail.errorText = "用户在 Windows 端拒绝";
    fail.retryAfterMs = 5000;
    const Bytes failBody = encodeAuthFail(fail);
    auto failDecoded = decodeAuthFail(ByteView(failBody));
    LST_CHECK(failDecoded.ok());
    LST_EQ(failDecoded.value().errorCode, 0x1003);
    LST_EQ(failDecoded.value().errorText, fail.errorText);
    LST_BYTES_EQ(encodeAuthFail(failDecoded.value()), failBody);
}

LST_TEST(codec_stream_messages_roundtrip) {
    const StreamConfig config = sampleConfig();
    const Bytes configBody = encodeStreamConfig(config);
    auto configDecoded = decodeStreamConfig(ByteView(configBody));
    LST_CHECK(configDecoded.ok());
    checkConfigEq(configDecoded.value(), config);
    LST_BYTES_EQ(encodeStreamConfig(configDecoded.value()), configBody);

    StreamConfigAck ack;
    ack.actual = config;
    ack.errorCode = static_cast<std::uint16_t>(ErrorCode::UnsupportedCodec);
    ack.errorText = "HEVC 不可用，已回退 H.264";
    const Bytes ackBody = encodeStreamConfigAck(ack);
    auto ackDecoded = decodeStreamConfigAck(ByteView(ackBody));
    LST_CHECK(ackDecoded.ok());
    checkConfigEq(ackDecoded.value().actual, config);
    LST_CHECK(ackDecoded.value().errorCode.has_value());
    LST_EQ(*ackDecoded.value().errorCode, 0x1008);
    LST_BYTES_EQ(encodeStreamConfigAck(ackDecoded.value()), ackBody);

    StreamStart start;
    start.sessionTag = 99;
    start.config = config;
    const Bytes startBody = encodeStreamStart(start);
    auto startDecoded = decodeStreamStart(ByteView(startBody));
    LST_CHECK(startDecoded.ok());
    LST_EQ(startDecoded.value().sessionTag, 99u);
    checkConfigEq(startDecoded.value().config, config);
    LST_BYTES_EQ(encodeStreamStart(startDecoded.value()), startBody);

    StreamStop stop;
    stop.reason = static_cast<std::uint8_t>(StreamReason::ConfigChange);
    const Bytes stopBody = encodeStreamStop(stop);
    LST_CHECK(decodeStreamStop(ByteView(stopBody)).ok());
    LST_EQ(static_cast<int>(decodeStreamStop(ByteView(stopBody)).value().reason), 4);

    KeyframeReq keyframe;
    keyframe.reason = static_cast<std::uint8_t>(StreamReason::PacketLoss);
    const Bytes keyframeBody = encodeKeyframeReq(keyframe);
    LST_EQ(static_cast<int>(decodeKeyframeReq(ByteView(keyframeBody)).value().reason), 2);

    NackMessage nack;
    nack.frameId = 1234;
    nack.bitmap = Bytes{0b00000101, 0b10000000};
    nack.reason = 2;
    const Bytes nackBody = encodeNack(nack);
    auto nackDecoded = decodeNack(ByteView(nackBody));
    LST_CHECK(nackDecoded.ok());
    LST_EQ(nackDecoded.value().frameId, 1234u);
    LST_BYTES_EQ(nackDecoded.value().bitmap, nack.bitmap);
    LST_BYTES_EQ(encodeNack(nackDecoded.value()), nackBody);
}

LST_TEST(codec_stats_roundtrip) {
    StatsReport report;
    report.intervalMs = 500;
    report.recvPackets = 10000;
    report.lostPackets = 42;
    report.recoveredPackets = 30;
    report.decodeMsAvg = 7;
    report.decodeMsMax = 21;
    report.renderFps = 60;
    report.jitterMs = 12;
    report.rttMs = 3;
    report.bufferMs = 33;
    report.sendKbps = 16000;
    report.encoderMs = 6;
    report.queueMs = 1;
    const Bytes body = encodeStatsReport(report);
    auto decoded = decodeStatsReport(ByteView(body));
    LST_CHECK(decoded.ok());
    LST_EQ(decoded.value().recvPackets, 10000u);
    LST_EQ(decoded.value().lostPackets, 42u);
    LST_EQ(decoded.value().decodeMsMax, 21);
    LST_BYTES_EQ(encodeStatsReport(decoded.value()), body);

    StatsSnapshot snapshot;
    snapshot.intervalMs = 500;
    snapshot.renderFps = 59;
    snapshot.sendKbps = 12000;
    snapshot.encoderMs = 5;
    snapshot.queueMs = 0;
    snapshot.rttMs = 4;
    snapshot.lostPackets = 5;
    const Bytes snapshotBody = encodeStatsSnapshot(snapshot);
    auto snapshotDecoded = decodeStatsSnapshot(ByteView(snapshotBody));
    LST_CHECK(snapshotDecoded.ok());
    LST_EQ(snapshotDecoded.value().renderFps, 59);
    LST_BYTES_EQ(encodeStatsSnapshot(snapshotDecoded.value()), snapshotBody);
}

LST_TEST(codec_input_roundtrip) {
    InputEvent event;
    event.kind = InputKind::Mouse;
    event.action = InputAction::Move;
    event.xNorm = 65535;
    event.yNorm = 32768;
    event.buttons = 0b101;
    event.wheel = -120;
    event.modifiers = 0b0011;
    event.clientTsUs = 123456;
    event.inputSeq = 9001;
    const Bytes body = encodeInputEvent(event);
    auto decoded = decodeInputEvent(ByteView(body));
    LST_CHECK(decoded.ok());
    LST_EQ(static_cast<int>(decoded.value().kind), static_cast<int>(InputKind::Mouse));
    LST_EQ(decoded.value().xNorm, 65535);
    LST_EQ(static_cast<int>(decoded.value().wheel), -120);
    LST_EQ(decoded.value().inputSeq, 9001u);
    LST_BYTES_EQ(encodeInputEvent(decoded.value()), body);

    InputEvent text;
    text.kind = InputKind::Text;
    text.action = InputAction::Release;
    text.text = "你好 LanScreen";
    text.inputSeq = 9002;
    const Bytes textBody = encodeInputEvent(text);
    auto textDecoded = decodeInputEvent(ByteView(textBody));
    LST_CHECK(textDecoded.ok());
    LST_EQ(textDecoded.value().text, text.text);

    InputAck ack;
    ack.inputSeq = 9001;
    ack.dropped = 3;
    const Bytes ackBody = encodeInputAck(ack);
    auto ackDecoded = decodeInputAck(ByteView(ackBody));
    LST_CHECK(ackDecoded.ok());
    LST_EQ(ackDecoded.value().dropped, 3u);
}

LST_TEST(codec_clipboard_roundtrip) {
    ClipboardMessage msg;
    msg.mime = "text/plain";
    msg.data = Bytes{'h', 'i'};
    msg.mode = ClipboardMode::PcToTv;
    const Bytes body = encodeClipboard(msg);
    auto decoded = decodeClipboard(ByteView(body));
    LST_CHECK(decoded.ok());
    LST_EQ(decoded.value().mime, "text/plain");
    LST_BYTES_EQ(decoded.value().data, msg.data);
    LST_EQ(static_cast<int>(decoded.value().mode), 1);
    LST_BYTES_EQ(encodeClipboard(decoded.value()), body);
}

LST_TEST(codec_layout_roundtrip) {
    LayoutUpdate update;
    update.targetId = "tv-1";
    update.rect.x = -100;
    update.rect.y = 32;
    update.rect.w = 1920;
    update.rect.h = 1080;
    update.sourceKind = SourceKind::Region;
    update.sourceId = 3;
    update.sourceRect = {10, 20, 800, 600};
    update.sourceState = SourceState::Fallback;
    update.sourceReason = SourceReason::Minimized;

    const Bytes body = encodeLayoutUpdate(update);
    auto decoded = decodeLayoutUpdate(ByteView(body));
    LST_CHECK(decoded.ok());
    LST_EQ(decoded.value().targetId, "tv-1");
    LST_EQ(decoded.value().rect.x, -100);
    LST_EQ(decoded.value().rect.w, 1920u);
    LST_EQ(static_cast<int>(*decoded.value().sourceKind), 2);
    LST_EQ(decoded.value().sourceRect[2], 800);
    LST_EQ(static_cast<int>(decoded.value().sourceState), 3);
    LST_EQ(static_cast<int>(decoded.value().sourceReason), 1);
    LST_BYTES_EQ(encodeLayoutUpdate(decoded.value()), body);

    LayoutAck ack;
    ack.targetId = "tv-1";
    ack.rect = update.rect;
    const Bytes ackBody = encodeLayoutAck(ack);
    auto ackDecoded = decodeLayoutAck(ByteView(ackBody));
    LST_CHECK(ackDecoded.ok());
    LST_EQ(ackDecoded.value().rect.y, 32);
    LST_BYTES_EQ(encodeLayoutAck(ackDecoded.value()), ackBody);
}

LST_TEST(codec_ping_pong_roundtrip) {
    Ping ping;
    ping.t0Us = 1111;
    const Bytes pingBody = encodePing(ping);
    LST_EQ(decodePing(ByteView(pingBody)).value().t0Us, 1111ull);
    LST_BYTES_EQ(encodePing(decodePing(ByteView(pingBody)).value()), pingBody);

    Pong pong;
    pong.t0Us = 1111;
    pong.t1Us = 2222;
    pong.t2Us = 3333;
    const Bytes pongBody = encodePong(pong);
    auto decoded = decodePong(ByteView(pongBody));
    LST_CHECK(decoded.ok());
    LST_EQ(decoded.value().t2Us, 3333ull);
    LST_BYTES_EQ(encodePong(decoded.value()), pongBody);
}

LST_TEST(codec_resume_roundtrip) {
    ResumeReq req;
    req.resumeToken = fixedBytes(16, 0x77);
    req.nonce = fixedBytes(16, 0x88);
    const Bytes reqBody = encodeResumeReq(req);
    auto reqDecoded = decodeResumeReq(ByteView(reqBody));
    LST_CHECK(reqDecoded.ok());
    LST_BYTES_EQ(reqDecoded.value().resumeToken, req.resumeToken);
    LST_BYTES_EQ(reqDecoded.value().nonce, req.nonce);
    LST_BYTES_EQ(encodeResumeReq(reqDecoded.value()), reqBody);

    ResumeOk ok;
    ok.sessionId = 5;
    ok.sessionTag = 6;
    ok.nonce = fixedBytes(16, 0x99);
    ok.config = sampleConfig();
    ok.idrPending = true;
    ok.feedbackPort = 47824;
    const Bytes okBody = encodeResumeOk(ok);
    auto okDecoded = decodeResumeOk(ByteView(okBody));
    LST_CHECK(okDecoded.ok());
    LST_EQ(okDecoded.value().sessionTag, 6u);
    LST_CHECK(okDecoded.value().idrPending);
    checkConfigEq(okDecoded.value().config, ok.config);
    LST_BYTES_EQ(encodeResumeOk(okDecoded.value()), okBody);
}

LST_TEST(codec_disconnect_error_roundtrip) {
    DisconnectMessage disconnect;
    disconnect.reason = 3;
    disconnect.errorCode = static_cast<std::uint16_t>(ErrorCode::IdentityMismatch);
    disconnect.errorText = "PC 指纹不匹配";
    const Bytes body = encodeDisconnect(disconnect);
    auto decoded = decodeDisconnect(ByteView(body));
    LST_CHECK(decoded.ok());
    LST_EQ(static_cast<int>(*decoded.value().reason), 3);
    LST_EQ(*decoded.value().errorCode, 0x100D);

    ErrorMessage error;
    error.errorCode = static_cast<std::uint16_t>(ErrorCode::MalformedMessage);
    error.errorText = "TLV 长度非法";
    const Bytes errorBody = encodeError(error);
    auto errorDecoded = decodeError(ByteView(errorBody));
    LST_CHECK(errorDecoded.ok());
    LST_EQ(errorDecoded.value().errorCode, 0x1002);
    LST_BYTES_EQ(encodeError(errorDecoded.value()), errorBody);
}

LST_TEST(codec_missing_required_fields) {
    // 空 body
    LST_STATUS(decodeHello(ByteView()).status(), Status::MissingField);
    LST_STATUS(decodePing(ByteView()).status(), Status::MissingField);

    // HELLO 缺少 identity_pub
    TlvWriter writer;
    writer.putU16(Tag::ProtoMin, 1);
    writer.putU16(Tag::ProtoMax, 1);
    writer.putBytes(Tag::DeviceId, fixedBytes(16, 1));
    writer.putBytes(Tag::EphPub, pubKey(1));
    writer.putBytes(Tag::Nonce, fixedBytes(16, 1));
    writer.putU16(Tag::MediaPort, 47822);
    LST_STATUS(decodeHello(ByteView(writer.bytes())).status(), Status::MissingField);

    // AUTH_REQ 缺少 proof
    TlvWriter auth;
    auth.putBytes(Tag::DeviceId, fixedBytes(16, 1));
    auth.putBytes(Tag::Nonce, fixedBytes(16, 2));
    LST_STATUS(decodeAuthReq(ByteView(auth.bytes())).status(), Status::MissingField);
}

LST_TEST(codec_invalid_values) {
    auto encodeConfigWith = [](std::uint16_t width, std::uint16_t height, std::uint8_t fps,
                               std::uint32_t bitrate, std::uint16_t rotation) {
        TlvWriter w;
        w.putU8(Tag::Codec, 1);
        w.putU16(Tag::Width, width);
        w.putU16(Tag::Height, height);
        w.putU8(Tag::Fps, fps);
        w.putU32(Tag::BitrateKbps, bitrate);
        w.putU16(Tag::Rotation, rotation);
        return w.bytes();
    };

    LST_STATUS(decodeStreamConfig(ByteView(encodeConfigWith(100, 1080, 60, 16000, 0))).status(),
               Status::OutOfRange);
    // 4K 起 height 上限 2160：2000 合法，4320 越界
    LST_CHECK(decodeStreamConfig(ByteView(encodeConfigWith(3840, 2160, 60, 50000, 0))).ok());
    LST_STATUS(decodeStreamConfig(ByteView(encodeConfigWith(1920, 4320, 60, 16000, 0))).status(),
               Status::OutOfRange);
    LST_STATUS(decodeStreamConfig(ByteView(encodeConfigWith(7680, 2160, 60, 16000, 0))).status(),
               Status::OutOfRange);
    LST_STATUS(decodeStreamConfig(ByteView(encodeConfigWith(1920, 1080, 120, 16000, 0))).status(),
               Status::OutOfRange);
    LST_STATUS(decodeStreamConfig(ByteView(encodeConfigWith(1920, 1080, 60, 100, 0))).status(),
               Status::OutOfRange);
    LST_STATUS(decodeStreamConfig(ByteView(encodeConfigWith(1920, 1080, 60, 16000, 45))).status(),
               Status::OutOfRange);
    LST_CHECK(decodeStreamConfig(ByteView(encodeConfigWith(1920, 1080, 60, 16000, 270))).ok());

    // 输入 kind 越界
    TlvWriter input;
    input.putU8(Tag::InputKind, 9);
    input.putU8(Tag::InputAction, 0);
    input.putU32(Tag::InputSeq, 1);
    LST_STATUS(decodeInputEvent(ByteView(input.bytes())).status(), Status::OutOfRange);

    // 剪贴板 MIME 不在白名单
    TlvWriter clipboard;
    clipboard.putString(Tag::Mime, "application/zip");
    clipboard.putBytes(Tag::Data, Bytes{1});
    clipboard.putU8(Tag::ClipboardMode, 1);
    LST_STATUS(decodeClipboard(ByteView(clipboard.bytes())).status(), Status::OutOfRange);

    // 布局矩形宽度为 0
    TlvWriter layout;
    layout.putString(Tag::TargetId, "tv");
    layout.putI32(Tag::RectX, 0);
    layout.putI32(Tag::RectY, 0);
    layout.putU32(Tag::RectW, 0);
    layout.putU32(Tag::RectH, 1080);
    layout.putU8(Tag::SourceState, 1);
    LST_STATUS(decodeLayoutUpdate(ByteView(layout.bytes())).status(), Status::OutOfRange);

    // 错误文本超长：TlvWriter 的 encode 侧已拒绝，这里手工构造超长原始 TLV 校验 decode 侧
    Bytes error;
    writeU16(error, static_cast<std::uint16_t>(Tag::ErrorCode));
    writeU16(error, 2);
    writeU16(error, 0x1002);
    writeU16(error, static_cast<std::uint16_t>(Tag::ErrorText));
    writeU16(error, 600);
    writeBytes(error, Bytes(600, 'x'));
    LST_STATUS(decodeError(ByteView(error)).status(), Status::BadLength);
}

LST_TEST(codec_unknown_tags_tolerated) {
    Hello msg;
    msg.deviceId = fixedBytes(16, 0x11);
    msg.ephPub = pubKey(0x21);
    msg.nonce = fixedBytes(16, 0x31);
    msg.identityPub = pubKey(0x41);
    Bytes body = encodeHello(msg);

    // 追加一个未知 tag（0x00F0），必须被跳过
    writeU16(body, 0x00F0);
    writeU16(body, 3);
    writeBytes(body, Bytes{9, 9, 9});

    auto decoded = decodeHello(ByteView(body));
    LST_CHECK(decoded.ok());
    LST_BYTES_EQ(decoded.value().deviceId, msg.deviceId);
}

LST_TEST(codec_error_code_mapping) {
    LST_EQ(static_cast<int>(errorCodeFor(Status::AuthFailed)), 0x1005);
    LST_EQ(static_cast<int>(errorCodeFor(Status::Replay)), 0x100B);
    LST_EQ(static_cast<int>(errorCodeFor(Status::Truncated)), 0x1002);
    LST_EQ(std::string(errorCodeName(ErrorCode::CapacityExceeded)), std::string("CAPACITY_EXCEEDED"));
    LST_EQ(std::string(messageTypeName(MessageType::ResumeOk)), std::string("RESUME_OK"));
    LST_CHECK(isPlaintextMessage(MessageType::Hello));
    LST_CHECK(!isPlaintextMessage(MessageType::AuthReq));
    LST_CHECK(isKnownMessageType(0x7F));
    LST_CHECK(!isKnownMessageType(0x00));
}
