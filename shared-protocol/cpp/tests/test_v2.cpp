// 协议 V2 一致性测试：读取 vectors/v2/*.json + V1/V2 兼容边界
#include "test_framework.h"

#include <cstdint>
#include <string>
#include <vector>

#include "lsc/protocol/codec.h"
#include "lsc/protocol/crypto.h"
#include "lsc/protocol/fec.h"
#include "lsc/protocol/feedback.h"
#include "lsc/protocol/handshake.h"
#include "lsc/protocol/media.h"
#include "lsc/protocol/tlv.h"
#include "util/json_min.h"
#include "util/vector_loader.h"

using namespace lsc::protocol;

namespace {

Bytes fixedBytes(std::size_t n, std::uint8_t value) { return Bytes(n, value); }

HandshakeInputs inputsFromV2Json(const jsonmin::Value &doc) {
    const jsonmin::Value &in = doc.at("inputs");
    HandshakeInputs inputs;
    inputs.proto = static_cast<std::uint16_t>(in.at("proto").asInt());
    inputs.serverId = vectest::hexAt(in, "server_id");
    inputs.deviceId = vectest::hexAt(in, "device_id");
    inputs.serverIdentityPub = vectest::hexAt(in, "server_identity_pub");
    inputs.deviceIdentityPub = vectest::hexAt(in, "device_identity_pub");
    inputs.serverEphPub = vectest::hexAt(in, "server_eph_pub");
    inputs.deviceEphPub = vectest::hexAt(in, "device_eph_pub");
    inputs.serverNonce = vectest::hexAt(in, "server_nonce");
    inputs.deviceNonce = vectest::hexAt(in, "device_nonce");
    inputs.policy = static_cast<PairingPolicy>(in.at("pairing_policy").asInt());
    return inputs;
}

std::uint8_t byteAt(const Bytes &bytes, std::size_t offset) { return bytes[offset]; }

}  // namespace

LST_TEST(v2_handshake_vector) {
    const jsonmin::Value doc = vectest::loadV2("handshake_v2.json");
    const HandshakeInputs inputs = inputsFromV2Json(doc);
    const jsonmin::Value &expected = doc.at("expected");
    LST_EQ(static_cast<int>(inputs.proto), 2);

    // ECDH 共享秘密与 V1 同源（proto 只影响 transcript 与 session 派生）
    auto serverPair = crypto::EcdhKeyPair::fromPrivate(
        vectest::hexAt(doc.at("inputs"), "server_eph_private"), ByteView(inputs.serverEphPub));
    LST_CHECK(serverPair.ok());
    auto serverShared = serverPair.value().agree(ByteView(inputs.deviceEphPub));
    LST_CHECK(serverShared.ok());
    LST_BYTES_EQ(serverShared.value(), vectest::hexAt(doc, "shared_secret"));

    auto devicePair = crypto::EcdhKeyPair::fromPrivate(
        vectest::hexAt(doc.at("inputs"), "device_eph_private"), ByteView(inputs.deviceEphPub));
    LST_CHECK(devicePair.ok());
    auto deviceShared = devicePair.value().agree(ByteView(inputs.serverEphPub));
    LST_CHECK(deviceShared.ok());
    LST_BYTES_EQ(deviceShared.value(), vectest::hexAt(doc, "shared_secret"));

    // transcript：前缀仍是 "LanScreen/1"，u16 proto = 2
    auto transcript = buildTranscript(inputs);
    LST_CHECK(transcript.ok());
    LST_BYTES_EQ(transcript.value(), vectest::hexAt(expected, "transcript"));
    auto code = sixDigitCode(ByteView(transcript.value()));
    LST_CHECK(code.ok());
    LST_EQ(code.value(), expected.at("code").asString());

    // PSK / 配对密钥与 V1 完全一致
    auto secret = pairingSecret(ByteView(serverShared.value()), ByteView(transcript.value()));
    LST_CHECK(secret.ok());
    LST_BYTES_EQ(secret.value(), vectest::hexAt(expected, "pairing_secret"));
    auto combined = combinePsk(ByteView(vectest::hexAt(doc, "stored_psk")), ByteView(secret.value()),
                               ByteView(transcript.value()));
    LST_CHECK(combined.ok());
    LST_BYTES_EQ(combined.value(), vectest::hexAt(expected, "combined_psk"));
    auto pairKeys = derivePairKeys(ByteView(combined.value()), ByteView(transcript.value()));
    LST_CHECK(pairKeys.ok());
    LST_BYTES_EQ(pairKeys.value().keyC2S, vectest::hexAt(expected, "pair_key_c2s"));
    LST_BYTES_EQ(pairKeys.value().keyS2C, vectest::hexAt(expected, "pair_key_s2c"));
    LST_BYTES_EQ(Bytes(pairKeys.value().saltC2S.begin(), pairKeys.value().saltC2S.end()),
                 vectest::hexAt(expected, "pair_salt_c2s"));
    LST_BYTES_EQ(Bytes(pairKeys.value().saltS2C.begin(), pairKeys.value().saltS2C.end()),
                 vectest::hexAt(expected, "pair_salt_s2c"));

    // 208B session material：HKDF info "LanScreen-Session-v2"
    Bytes salt = inputs.deviceNonce;
    salt.insert(salt.end(), inputs.serverNonce.begin(), inputs.serverNonce.end());
    static constexpr char kInfoV2[] = "LanScreen-Session-v2";
    const Bytes material = crypto::hkdfSha256(
        ByteView(combined.value()), ByteView(salt),
        ByteView(reinterpret_cast<const std::uint8_t *>(kInfoV2), sizeof(kInfoV2) - 1), 208);
    LST_EQ(material.size(), static_cast<std::size_t>(208));
    LST_BYTES_EQ(material, vectest::hexAt(expected, "session_material_208_hex"));

    auto session = deriveSessionKeys(ByteView(combined.value()), ByteView(inputs.deviceNonce),
                                     ByteView(inputs.serverNonce), 2);
    LST_CHECK(session.ok());
    LST_BYTES_EQ(session.value().ctrlKeyC2S, vectest::hexAt(expected, "session_ctrl_key_c2s"));
    LST_BYTES_EQ(session.value().ctrlKeyS2C, vectest::hexAt(expected, "session_ctrl_key_s2c"));
    LST_BYTES_EQ(session.value().videoKey, vectest::hexAt(expected, "session_video_key"));
    LST_BYTES_EQ(session.value().audioKey, vectest::hexAt(expected, "session_audio_key"));
    LST_BYTES_EQ(Bytes(session.value().ctrlSaltC2S.begin(), session.value().ctrlSaltC2S.end()),
                 vectest::hexAt(expected, "session_ctrl_salt_c2s"));
    LST_BYTES_EQ(Bytes(session.value().ctrlSaltS2C.begin(), session.value().ctrlSaltS2C.end()),
                 vectest::hexAt(expected, "session_ctrl_salt_s2c"));
    LST_BYTES_EQ(Bytes(session.value().videoSalt.begin(), session.value().videoSalt.end()),
                 vectest::hexAt(expected, "session_video_salt"));
    LST_BYTES_EQ(Bytes(session.value().audioSalt.begin(), session.value().audioSalt.end()),
                 vectest::hexAt(expected, "session_audio_salt"));
    LST_BYTES_EQ(session.value().fecKey, vectest::hexAt(expected, "session_fec_key"));
    LST_BYTES_EQ(session.value().fecSalt, vectest::hexAt(expected, "session_fec_salt"));
    // 切片位置精确：fecKey = material[144,176)，fecSalt = material[176,180)
    LST_BYTES_EQ(session.value().fecKey, (Bytes(material.begin() + 144, material.begin() + 176)));
    LST_BYTES_EQ(session.value().fecSalt, (Bytes(material.begin() + 176, material.begin() + 180)));

    // V1 默认行为不变：144B、Session-v1、fecKey/fecSalt 为空
    auto sessionV1 = deriveSessionKeys(ByteView(combined.value()), ByteView(inputs.deviceNonce),
                                       ByteView(inputs.serverNonce));
    LST_CHECK(sessionV1.ok());
    LST_CHECK(sessionV1.value().fecKey.empty());
    LST_CHECK(sessionV1.value().fecSalt.empty());
    LST_CHECK(!crypto::constantTimeEquals(ByteView(sessionV1.value().videoKey),
                                          ByteView(session.value().videoKey)));

    // proof 完全不变
    auto proofC = pairProof(ByteView(combined.value()), ByteView(transcript.value()),
                            MessageType::PairConfirm,
                            ByteView(vectest::hexAt(expected, "pair_confirm_body_no_proof")), true);
    LST_CHECK(proofC.ok());
    LST_BYTES_EQ(proofC.value(), vectest::hexAt(expected, "proof_c"));
    auto proofS = pairProof(ByteView(combined.value()), ByteView(transcript.value()),
                            MessageType::PairResult,
                            ByteView(vectest::hexAt(expected, "pair_result_body_no_proof")), false);
    LST_CHECK(proofS.ok());
    LST_BYTES_EQ(proofS.value(), vectest::hexAt(expected, "proof_s"));
    auto proofAuth = authProof(ByteView(combined.value()), ByteView(inputs.deviceId),
                               ByteView(vectest::hexAt(doc.at("inputs"), "auth_nonce_c2")),
                               ByteView(inputs.serverNonce));
    LST_CHECK(proofAuth.ok());
    LST_BYTES_EQ(proofAuth.value(), vectest::hexAt(expected, "proof_auth"));
}

LST_TEST(v2_control_frames_vector) {
    const jsonmin::Value doc = vectest::loadV2("control_frames_v2.json");
    const Bytes key = vectest::hexAt(doc, "key");
    const Bytes salt = vectest::hexAt(doc, "salt");
    const auto &frames = doc.at("frames").items();
    LST_CHECK(frames.size() >= 6);

    for (const auto &item : frames) {
        const std::string name = item.at("name").asString();
        const auto type = static_cast<MessageType>(item.at("type").asInt());
        const bool encrypted = item.at("encrypted").asBool();
        const auto seq = static_cast<std::uint32_t>(item.at("seq").asInt());
        const Bytes frame = vectest::hexAt(item, "hex");
        const Bytes plaintext = vectest::hexAt(item, "plaintext_hex");

        auto header = ControlHeader::decode(ByteView(frame));
        if (!header.ok())
            throw lstest::Failure("ControlHeader 解码失败: " + name + " (" +
                                  statusName(header.status()) + ")");
        LST_EQ(static_cast<int>(header.value().type), static_cast<int>(type));
        LST_EQ(header.value().encrypted(), encrypted);
        // HELLO / HELLO_ACK 帧头 version 固定 1；加密控制帧 version=2
        LST_EQ(static_cast<int>(header.value().version), encrypted ? 2 : 1);

        if (encrypted) {
            LST_CHECK(header.value().version >= 2);
            LST_EQ(header.value().seq, seq);
            ControlOpener opener;
            opener.setEpoch(ByteView(key), ByteView(salt));
            auto opened = opener.open(ByteView(frame));
            if (!opened.ok())
                throw lstest::Failure("V2 控制帧解密失败: " + name + " (" +
                                      statusName(opened.status()) + ")");
            LST_BYTES_EQ(opened.value().body, plaintext);
            LST_EQ(opened.value().header.seq, seq);
            LST_EQ(static_cast<int>(opened.value().header.version), 2);

            // 重加密逐字节一致（version=2 写进控制头并作为 AAD）
            ControlSealer sealer{ByteView(key), ByteView(salt)};
            sealer.setVersion(kProtocolVersionV2);
            const Bytes dummy = Bytes{0x20, 0x00, 0x01, 0x00, 0x01};
            for (std::uint32_t i = 1; i < seq; ++i) {
                auto skipped = sealer.seal(MessageType::StreamConfig, ByteView(dummy));
                LST_CHECK(skipped.ok());
            }
            auto sealed = sealer.seal(type, ByteView(plaintext));
            LST_CHECK(sealed.ok());
            LST_BYTES_EQ(sealed.value(), frame);

            // 篡改 tag → 接收失败
            Bytes tampered = frame;
            tampered.back() ^= 0x01;
            ControlOpener tamperOpener;
            tamperOpener.setEpoch(ByteView(key), ByteView(salt));
            LST_CHECK(!tamperOpener.open(ByteView(tampered)).ok());
        } else {
            LST_EQ(static_cast<int>(header.value().version), 1);
            LST_EQ(header.value().seq, 0u);
            const ByteView body = ByteView(frame).subspan(kControlHeaderSize);
            LST_BYTES_EQ(Bytes(body.begin(), body.end()), plaintext);
            // 明文 HELLO/HELLO_ACK：version 恒为 1
            ControlSealer sealer;
            auto plain = sealer.sealPlaintext(type, ByteView(plaintext));
            LST_CHECK(plain.ok());
            LST_BYTES_EQ(plain.value(), frame);
            // 协商 TLV：proto_min=1, proto_max=2
            TlvReader r{ByteView(plaintext)};
            LST_CHECK(r.ok());
            Status st = Status::Ok;
            auto pmin = tlvU16(r, Tag::ProtoMin, st);
            auto pmax = tlvU16(r, Tag::ProtoMax, st);
            LST_CHECK(pmin && pmax && st == Status::Ok);
            LST_EQ(*pmin, 1);
            LST_EQ(*pmax, 2);
        }

        if (name == "stream_config_stats_interval_200") {
            auto cfg = decodeStreamConfig(ByteView(plaintext));
            LST_CHECK(cfg.ok());
            LST_EQ(static_cast<int>(cfg.value().codec), static_cast<int>(VideoCodec::Hevc));
            LST_EQ(cfg.value().width, 1920);
            LST_EQ(cfg.value().height, 1080);
            LST_EQ(static_cast<int>(cfg.value().fps), 60);
            LST_EQ(cfg.value().bitrateKbps, 16000u);
            LST_EQ(cfg.value().statsIntervalMs, 200);
            LST_EQ(static_cast<int>(cfg.value().qosAction), 0);
        } else if (name == "stream_config_ack_qos_degrade_fps") {
            auto ack = decodeStreamConfigAck(ByteView(plaintext));
            LST_CHECK(ack.ok());
            LST_EQ(ack.value().actual.statsIntervalMs, 200);
            LST_EQ(static_cast<int>(ack.value().actual.qosAction), 2);
            LST_EQ(static_cast<int>(ack.value().actual.fps), 30);
            LST_EQ(ack.value().actual.bitrateKbps, 4000u);
            LST_CHECK(!ack.value().errorCode.has_value());
        } else if (name == "stream_start_qos_degrade_resolution") {
            auto start = decodeStreamStart(ByteView(plaintext));
            LST_CHECK(start.ok());
            LST_EQ(start.value().sessionTag, 99u);
            LST_EQ(start.value().config.statsIntervalMs, 200);
            LST_EQ(static_cast<int>(start.value().config.qosAction), 3);
            LST_EQ(static_cast<int>(start.value().config.codec),
                   static_cast<int>(VideoCodec::H264));
            LST_EQ(start.value().config.width, 1280);
            LST_EQ(start.value().config.height, 720);
            LST_EQ(static_cast<int>(start.value().config.fps), 24);
            LST_EQ(start.value().config.bitrateKbps, 2000u);
        } else if (name == "ping_encrypted_v2") {
            auto ping = decodePing(ByteView(plaintext));
            LST_CHECK(ping.ok());
            LST_EQ(ping.value().t0Us, 1111u);
        }
    }
}

LST_TEST(v2_stream_config_optional_tags) {
    StreamConfig cfg;
    cfg.codec = VideoCodec::Hevc;
    cfg.width = 1920;
    cfg.height = 1080;
    cfg.fps = 60;
    cfg.bitrateKbps = 16000;
    cfg.gopMs = 2000;
    cfg.rc = RateControl::Cbr;
    cfg.quality = 3;
    cfg.audio = false;
    cfg.scale = ScaleMode::Fit;
    cfg.rotation = 0;

    // 默认值不写出 0x0076 / 0x0079（V1 向量重编码逐字节一致的硬要求）
    LST_EQ(cfg.statsIntervalMs, 500);
    LST_EQ(static_cast<int>(cfg.qosAction), 0);
    const Bytes defaultBytes = encodeStreamConfig(cfg);
    {
        TlvReader r{ByteView(defaultBytes)};
        LST_CHECK(r.ok());
        LST_CHECK(!r.has(Tag::StatsIntervalMs));
        LST_CHECK(!r.has(Tag::QosAction));
        auto decoded = decodeStreamConfig(ByteView(defaultBytes));
        LST_CHECK(decoded.ok());
        LST_EQ(decoded.value().statsIntervalMs, 500);
        LST_EQ(static_cast<int>(decoded.value().qosAction), 0);
    }

    // 非默认值才写
    cfg.statsIntervalMs = 200;
    cfg.qosAction = 3;
    const Bytes v2Bytes = encodeStreamConfig(cfg);
    {
        TlvReader r{ByteView(v2Bytes)};
        LST_CHECK(r.ok());
        LST_CHECK(r.has(Tag::StatsIntervalMs));
        LST_CHECK(r.has(Tag::QosAction));
        auto decoded = decodeStreamConfig(ByteView(v2Bytes));
        LST_CHECK(decoded.ok());
        LST_EQ(decoded.value().statsIntervalMs, 200);
        LST_EQ(static_cast<int>(decoded.value().qosAction), 3);
    }

    // 解码越界：stats_interval 在 [50,2000] 外取 500；qos_action > 3 取 0
    {
        auto build = [](int stats, int qos) {
            TlvWriter w;
            w.putU8(Tag::Codec, 1);
            w.putU16(Tag::Width, 1280);
            w.putU16(Tag::Height, 720);
            w.putU8(Tag::Fps, 30);
            w.putU32(Tag::BitrateKbps, 4000);
            if (stats >= 0) w.putU16(Tag::StatsIntervalMs, static_cast<std::uint16_t>(stats));
            if (qos >= 0) w.putU8(Tag::QosAction, static_cast<std::uint8_t>(qos));
            return w.take();
        };
        auto badStats = decodeStreamConfig(ByteView(build(10, -1)));
        LST_CHECK(badStats.ok());
        LST_EQ(badStats.value().statsIntervalMs, 500);
        auto badStatsHigh = decodeStreamConfig(ByteView(build(3000, -1)));
        LST_CHECK(badStatsHigh.ok());
        LST_EQ(badStatsHigh.value().statsIntervalMs, 500);
        auto minStats = decodeStreamConfig(ByteView(build(50, -1)));
        LST_CHECK(minStats.ok());
        LST_EQ(minStats.value().statsIntervalMs, 50);
        auto maxStats = decodeStreamConfig(ByteView(build(2000, -1)));
        LST_CHECK(maxStats.ok());
        LST_EQ(maxStats.value().statsIntervalMs, 2000);
        auto badQos = decodeStreamConfig(ByteView(build(500, 5)));
        LST_CHECK(badQos.ok());
        LST_EQ(static_cast<int>(badQos.value().qosAction), 0);
        auto goodQos = decodeStreamConfig(ByteView(build(500, 2)));
        LST_CHECK(goodQos.ok());
        LST_EQ(static_cast<int>(goodQos.value().qosAction), 2);
    }

    // isValidStreamConfig 范围校验
    StreamConfig check;
    LST_CHECK(isValidStreamConfig(check));
    check.statsIntervalMs = 49;
    LST_CHECK(!isValidStreamConfig(check));
    check.statsIntervalMs = 2001;
    LST_CHECK(!isValidStreamConfig(check));
    check.statsIntervalMs = 50;
    LST_CHECK(isValidStreamConfig(check));
    check.statsIntervalMs = 2000;
    LST_CHECK(isValidStreamConfig(check));
    check.statsIntervalMs = 500;
    check.qosAction = 4;
    LST_CHECK(!isValidStreamConfig(check));
    check.qosAction = 3;
    LST_CHECK(isValidStreamConfig(check));
}

LST_TEST(v2_version_acceptance) {
    // ControlHeader：接受 1/2，拒绝 0 与 3+
    ControlHeader header;
    header.type = static_cast<std::uint8_t>(MessageType::Ping);
    header.version = kProtocolVersionV2;
    header.bodyLen = 0;
    const Bytes encoded = header.encode();
    auto decoded = ControlHeader::decode(ByteView(encoded));
    LST_CHECK(decoded.ok());
    LST_EQ(static_cast<int>(decoded.value().version), 2);
    for (std::uint8_t bad : {std::uint8_t{0}, std::uint8_t{3}, std::uint8_t{9}}) {
        Bytes bytes = encoded;
        bytes[2] = bad;
        LST_STATUS(ControlHeader::decode(ByteView(bytes)).status(), Status::BadVersion);
    }

    // MediaHeader：接受 1/2，拒绝 0/3/9
    MediaHeader mh;
    mh.version = kProtocolVersionV2;
    mh.flags = mediaFlagsWithPayloadType(kMediaKeyframe, PayloadType::H264);
    mh.sessionTag = 1;
    mh.packetSeq = 2;
    mh.frameId = 3;
    mh.fragIndex = 0;
    mh.fragCount = 1;
    mh.sendTsUs = 4;
    const Bytes mhBytes = mh.encode();
    auto mhDecoded = MediaHeader::decode(ByteView(mhBytes));
    LST_CHECK(mhDecoded.ok());
    LST_EQ(static_cast<int>(mhDecoded.value().version), 2);
    for (std::uint8_t bad : {std::uint8_t{0}, std::uint8_t{3}, std::uint8_t{9}}) {
        Bytes bytes = mhBytes;
        bytes[2] = bad;
        LST_STATUS(MediaHeader::decode(ByteView(bytes)).status(), Status::BadVersion);
    }

    // fragmentFrame / makeConfigPacket 默认 version=1，显式参数写 2
    const Bytes frame = fixedBytes(1500, 0x5A);
    auto fragsV1 = fragmentFrame(7, 100, 55, PayloadType::H264, kMediaKeyframe, ByteView(frame),
                                 123456);
    LST_CHECK(fragsV1.ok());
    LST_EQ(static_cast<int>(fragsV1.value()[0].header.version), 1);
    LST_EQ(static_cast<int>(fragsV1.value()[0].header.encode()[2]), 1);
    auto fragsV2 = fragmentFrame(7, 100, 55, PayloadType::H264, kMediaKeyframe, ByteView(frame),
                                 123456, kProtocolVersionV2);
    LST_CHECK(fragsV2.ok());
    LST_EQ(static_cast<int>(fragsV2.value()[0].header.version), 2);
    LST_EQ(static_cast<int>(fragsV2.value()[0].header.encode()[2]), 2);

    const Bytes configBytes = fixedBytes(100, 0x11);
    auto cfgV1 = makeConfigPacket(9, 42, 3, PayloadType::H265, ByteView(configBytes), 777);
    LST_CHECK(cfgV1.ok());
    LST_EQ(static_cast<int>(cfgV1.value().header.version), 1);
    auto cfgV2 = makeConfigPacket(9, 42, 3, PayloadType::H265, ByteView(configBytes), 777,
                                  kProtocolVersionV2);
    LST_CHECK(cfgV2.ok());
    LST_EQ(static_cast<int>(cfgV2.value().header.version), 2);
    LST_EQ(static_cast<int>(cfgV2.value().header.encode()[2]), 2);

    // FEC flag 保留在 flags 中且 payloadType 仍正确解析
    MediaHeader fec;
    fec.version = kProtocolVersionV2;
    fec.flags = mediaFlagsWithPayloadType(kMediaFec, PayloadType::H265);
    fec.sessionTag = 1;
    fec.packetSeq = 2;
    fec.frameId = 3;
    fec.fragIndex = 0;
    fec.fragCount = 3;
    LST_CHECK(fec.fec());
    LST_EQ(static_cast<int>(fec.payloadType()), static_cast<int>(PayloadType::H265));
    auto fecDecoded = MediaHeader::decode(ByteView(fec.encode()));
    LST_CHECK(fecDecoded.ok());
    LST_CHECK(fecDecoded.value().fec());
    LST_EQ(static_cast<int>(fecDecoded.value().payloadType()),
           static_cast<int>(PayloadType::H265));
    LST_CHECK((fecDecoded.value().flags & kMediaFec) != 0);
}

LST_TEST(v2_media_packets_vector) {
    const jsonmin::Value doc = vectest::loadV2("media_packets_v2.json");

    // fragment_cases（version=2）
    for (const auto &item : doc.at("fragment_cases").items()) {
        const auto version = static_cast<std::uint8_t>(item.at("version").asInt());
        const Bytes frame = vectest::hexAt(item, "frame_hex");
        auto fragments = fragmentFrame(
            static_cast<std::uint32_t>(item.at("session_tag").asInt()),
            static_cast<std::uint32_t>(item.at("first_seq").asInt()),
            static_cast<std::uint32_t>(item.at("frame_id").asInt()),
            static_cast<PayloadType>(item.at("payload_type").asInt()),
            static_cast<std::uint8_t>(item.at("extra_flags").asInt()), ByteView(frame),
            static_cast<std::uint32_t>(item.at("send_ts_us").asInt()), version);
        LST_CHECK(fragments.ok());
        LST_EQ(static_cast<int>(version), 2);
        const auto &expected = item.at("fragments").items();
        LST_EQ(fragments.value().size(), expected.size());
        Bytes rebuilt;
        for (std::size_t i = 0; i < expected.size(); ++i) {
            const auto &h = fragments.value()[i].header;
            LST_EQ(static_cast<int>(h.version), static_cast<int>(version));
            LST_EQ(static_cast<int>(h.encode()[2]), static_cast<int>(version));
            LST_EQ(h.packetSeq, static_cast<std::uint32_t>(expected[i].at("packet_seq").asInt()));
            LST_EQ(h.fragIndex, static_cast<std::uint16_t>(expected[i].at("frag_index").asInt()));
            LST_EQ(h.fragCount, static_cast<std::uint16_t>(expected[i].at("frag_count").asInt()));
            LST_EQ(h.marker(), expected[i].at("marker").asBool());
            LST_BYTES_EQ(fragments.value()[i].payload, vectest::hexAt(expected[i], "payload_hex"));
            rebuilt.insert(rebuilt.end(), fragments.value()[i].payload.begin(),
                           fragments.value()[i].payload.end());
        }
        LST_BYTES_EQ(rebuilt, frame);
    }

    // sealed_cases：V2 AAD 掩 RETRANSMIT
    for (const auto &item : doc.at("sealed_cases").items()) {
        const Bytes key = vectest::hexAt(item, "key");
        const Bytes salt = vectest::hexAt(item, "salt");
        const Bytes plaintext = vectest::hexAt(item, "plaintext_hex");
        const Bytes datagram = vectest::hexAt(item, "datagram_hex");
        const Bytes retransmitDatagram = vectest::hexAt(item, "retransmit_datagram_hex");
        const Bytes retransmitAad = vectest::hexAt(item, "retransmit_aad_hex");

        MediaHeader header;
        header.version = static_cast<std::uint8_t>(item.at("version").asInt());
        LST_EQ(static_cast<int>(header.version), 2);
        header.flags = static_cast<std::uint8_t>(item.at("flags").asInt());
        header.sessionTag = static_cast<std::uint32_t>(item.at("session_tag").asInt());
        header.packetSeq = static_cast<std::uint32_t>(item.at("packet_seq").asInt());
        header.frameId = static_cast<std::uint32_t>(item.at("frame_id").asInt());
        header.fragIndex = static_cast<std::uint16_t>(item.at("frag_index").asInt());
        header.fragCount = static_cast<std::uint16_t>(item.at("frag_count").asInt());
        header.sendTsUs = static_cast<std::uint32_t>(item.at("send_ts_us").asInt());

        // 原包逐字节一致
        auto sealed = sealMediaPacket(header, ByteView(plaintext), ByteView(key), ByteView(salt));
        LST_CHECK(sealed.ok());
        LST_BYTES_EQ(sealed.value(), datagram);

        MediaHeader openedHeader;
        auto opened = openMediaPacket(ByteView(datagram), ByteView(key), ByteView(salt), openedHeader);
        LST_CHECK(opened.ok());
        LST_BYTES_EQ(opened.value(), plaintext);
        LST_EQ(static_cast<int>(openedHeader.version), 2);
        LST_CHECK(openedHeader.encrypted());
        LST_CHECK(!openedHeader.retransmit());
        LST_EQ(openedHeader.packetSeq, header.packetSeq);

        // 重传包：线头 flags bit3=1，密文部分与原包逐字节相同
        LST_EQ(byteAt(retransmitDatagram, 3),
               static_cast<std::uint8_t>(byteAt(datagram, 3) | kMediaRetransmit));
        LST_BYTES_EQ(Bytes(retransmitDatagram.begin() + kMediaHeaderSize, retransmitDatagram.end()),
                     Bytes(datagram.begin() + kMediaHeaderSize, datagram.end()));
        // retransmit_aad_hex 是掩掉 bit3 的 24B 头（等于原包头）
        LST_BYTES_EQ(retransmitAad, Bytes(datagram.begin(), datagram.begin() + kMediaHeaderSize));
        MediaHeader rtxHeader = header;
        rtxHeader.flags = static_cast<std::uint8_t>(rtxHeader.flags | kMediaRetransmit);
        MediaHeader rtxWire = rtxHeader;
        rtxWire.flags = static_cast<std::uint8_t>(rtxWire.flags | kMediaEncrypted);
        Bytes maskedHeader = rtxWire.encode();
        maskedHeader[3] = static_cast<std::uint8_t>(maskedHeader[3] & ~kMediaRetransmit);
        LST_BYTES_EQ(maskedHeader, retransmitAad);

        auto sealedRtx =
            sealMediaPacket(rtxHeader, ByteView(plaintext), ByteView(key), ByteView(salt));
        LST_CHECK(sealedRtx.ok());
        LST_BYTES_EQ(sealedRtx.value(), retransmitDatagram);

        // 接收端用掩码 AAD 能打开重传包，明文一致且 header.retransmit()=true
        MediaHeader rtxOut;
        auto openedRtx = openMediaPacket(ByteView(retransmitDatagram), ByteView(key),
                                         ByteView(salt), rtxOut);
        LST_CHECK(openedRtx.ok());
        LST_BYTES_EQ(openedRtx.value(), plaintext);
        LST_CHECK(rtxOut.retransmit());
        LST_CHECK(rtxOut.encrypted());
        LST_EQ(static_cast<int>(rtxOut.version), 2);

        // 仅把原线包 flags 置 bit3（密文/tag 不变）也必须能打开（AAD 掩码核心性质）
        Bytes wireRtx = datagram;
        wireRtx[3] = static_cast<std::uint8_t>(wireRtx[3] | kMediaRetransmit);
        // 注意：上面的 retransmitDatagram 已经是等价构造，这里再验证它和掩码 AAD 一致即可
        MediaHeader wireRtxOut;
        LST_CHECK(openMediaPacket(ByteView(wireRtx), ByteView(key), ByteView(salt), wireRtxOut).ok());

        // 篡改密文 → AuthFailed
        Bytes tampered = retransmitDatagram;
        tampered[kMediaHeaderSize + 1] ^= 0x01;
        MediaHeader ignore;
        LST_STATUS(openMediaPacket(ByteView(tampered), ByteView(key), ByteView(salt), ignore).status(),
                   Status::AuthFailed);
    }

    // fec_packet_case：MediaHeader 解析 flags 含 bit7、payloadType=1，payload 为 12B 前缀 + parity
    {
        const jsonmin::Value &item = doc.at("fec_packet_case");
        const Bytes datagram = vectest::hexAt(item, "datagram_hex");
        const auto flagsByte = static_cast<std::uint8_t>(item.at("header_flags_byte").asInt());
        LST_EQ(static_cast<int>(flagsByte), 0xA0);

        auto header = MediaHeader::decode(ByteView(datagram));
        LST_CHECK(header.ok());
        LST_EQ(static_cast<int>(header.value().version), 2);
        LST_EQ(static_cast<int>(header.value().flags), static_cast<int>(flagsByte));
        LST_CHECK(header.value().fec());
        LST_CHECK((header.value().flags & kMediaFec) != 0);
        LST_CHECK(!header.value().encrypted());
        LST_EQ(static_cast<int>(header.value().payloadType()), static_cast<int>(PayloadType::H264));
        LST_EQ(header.value().sessionTag, 77u);
        LST_EQ(header.value().packetSeq, 500u);
        LST_EQ(header.value().frameId, 10u);
        LST_EQ(header.value().fragIndex, 0);
        LST_EQ(header.value().fragCount, 3);
        LST_EQ(header.value().sendTsUs, 2000u);

        const ByteView payload = ByteView(datagram).subspan(kMediaHeaderSize);
        LST_CHECK(payload.size() >= kFecParityPrefixSize);
        auto params = decodeFecPrefix(payload);
        LST_CHECK(params.ok());
        LST_EQ(static_cast<int>(params.value().k), 4);
        LST_EQ(static_cast<int>(params.value().m), 1);
        LST_EQ(params.value().baseFrag, 0);
        LST_EQ(params.value().totalFragCount, 3);
        LST_EQ(params.value().shardLen, 16);
        LST_EQ(params.value().lastShardLen, 16);
        LST_EQ(payload.size(), kFecParityPrefixSize + static_cast<std::size_t>(params.value().shardLen));
    }
}

LST_TEST(v2_media_aad_mask_v1_unchanged) {
    const Bytes key = fixedBytes(32, 0x51);
    const Bytes salt{0x61, 0x62, 0x63, 0x64};
    const Bytes plain = fixedBytes(100, 0xA0);

    MediaHeader base;
    base.flags = mediaFlagsWithPayloadType(kMediaKeyframe, PayloadType::H264);
    base.sessionTag = 77;
    base.packetSeq = 4242;
    base.frameId = 10;
    base.fragIndex = 0;
    base.fragCount = 1;
    base.sendTsUs = 1000;

    // ---- V1：AAD = 原始 24B 头，RETRANSMIT 位参与 AAD ----
    MediaHeader v1 = base;
    v1.version = kProtocolVersion;
    MediaHeader v1Rtx = v1;
    v1Rtx.flags = static_cast<std::uint8_t>(v1Rtx.flags | kMediaRetransmit);
    auto sealedV1 = sealMediaPacket(v1, ByteView(plain), ByteView(key), ByteView(salt));
    auto sealedV1Rtx = sealMediaPacket(v1Rtx, ByteView(plain), ByteView(key), ByteView(salt));
    LST_CHECK(sealedV1.ok() && sealedV1Rtx.ok());
    // GCM 密文（CTR）相同但 tag 必须不同（AAD 值得不同）
    LST_CHECK(!(sealedV1.value() == sealedV1Rtx.value()));
    LST_BYTES_EQ(Bytes(sealedV1.value().begin() + kMediaHeaderSize,
                       sealedV1.value().end() - kGcmTagSize),
                 Bytes(sealedV1Rtx.value().begin() + kMediaHeaderSize,
                       sealedV1Rtx.value().end() - kGcmTagSize));
    LST_CHECK(!(Bytes(sealedV1.value().end() - kGcmTagSize, sealedV1.value().end()) ==
               Bytes(sealedV1Rtx.value().end() - kGcmTagSize, sealedV1Rtx.value().end())));

    // V1 下仅把线头 bit3 置 1 而不重封 → AAD 不匹配，必须 AuthFailed
    Bytes v1WireRtx = sealedV1.value();
    v1WireRtx[3] = static_cast<std::uint8_t>(v1WireRtx[3] | kMediaRetransmit);
    MediaHeader out;
    LST_STATUS(openMediaPacket(ByteView(v1WireRtx), ByteView(key), ByteView(salt), out).status(),
               Status::AuthFailed);
    // V1 用带 RETRANSMIT 的头重封后可正常打开
    LST_CHECK(openMediaPacket(ByteView(sealedV1Rtx.value()), ByteView(key), ByteView(salt), out).ok());
    LST_CHECK(out.retransmit());

    // ---- V2：AAD 掩掉 bit3，因此原包密文+tag 与重传包完全一致 ----
    MediaHeader v2 = base;
    v2.version = kProtocolVersionV2;
    MediaHeader v2Rtx = v2;
    v2Rtx.flags = static_cast<std::uint8_t>(v2Rtx.flags | kMediaRetransmit);
    auto sealedV2 = sealMediaPacket(v2, ByteView(plain), ByteView(key), ByteView(salt));
    auto sealedV2Rtx = sealMediaPacket(v2Rtx, ByteView(plain), ByteView(key), ByteView(salt));
    LST_CHECK(sealedV2.ok() && sealedV2Rtx.ok());
    LST_BYTES_EQ(Bytes(sealedV2.value().begin() + kMediaHeaderSize, sealedV2.value().end()),
                 Bytes(sealedV2Rtx.value().begin() + kMediaHeaderSize, sealedV2Rtx.value().end()));
    LST_EQ(byteAt(sealedV2Rtx.value(), 3),
           static_cast<std::uint8_t>(byteAt(sealedV2.value(), 3) | kMediaRetransmit));

    // V2 下仅把线头 bit3 置 1（不重封）仍能打开
    Bytes v2WireRtx = sealedV2.value();
    v2WireRtx[3] = static_cast<std::uint8_t>(v2WireRtx[3] | kMediaRetransmit);
    MediaHeader v2Out;
    auto opened = openMediaPacket(ByteView(v2WireRtx), ByteView(key), ByteView(salt), v2Out);
    LST_CHECK(opened.ok());
    LST_BYTES_EQ(opened.value(), plain);
    LST_CHECK(v2Out.retransmit());

    // V2 篡改非 RETRANSMIT 的 flag 位（如 KEYFRAME）仍必须 AuthFailed
    Bytes v2Tamper = sealedV2.value();
    v2Tamper[3] = static_cast<std::uint8_t>(v2Tamper[3] ^ kMediaKeyframe);
    LST_STATUS(openMediaPacket(ByteView(v2Tamper), ByteView(key), ByteView(salt), out).status(),
               Status::AuthFailed);
}

LST_TEST(v2_feedback_packets_vector) {
    const jsonmin::Value doc = vectest::loadV2("feedback_packets_v2.json");
    const Bytes key = vectest::hexAt(doc, "key");
    const auto &cases = doc.at("cases").items();
    LST_CHECK(cases.size() >= 5);

    for (const auto &item : cases) {
        const std::string name = item.at("name").asString();
        FeedbackPacket packet;
        packet.type = static_cast<FeedbackType>(item.at("type").asInt());
        packet.version = static_cast<std::uint8_t>(item.at("version").asInt());
        packet.sessionTag = static_cast<std::uint32_t>(item.at("session_tag").asInt());
        packet.feedbackSeq = static_cast<std::uint32_t>(item.at("feedback_seq").asInt());
        packet.frameId = static_cast<std::uint32_t>(item.at("frame_id").asInt());
        packet.reason = static_cast<std::uint16_t>(item.at("reason").asInt());
        packet.bitmap = vectest::hexAt(item, "bitmap_hex");
        const Bytes expectedDatagram = vectest::hexAt(item, "datagram_hex");

        auto encoded = encodeFeedbackPacket(packet, ByteView(key));
        if (!encoded.ok())
            throw lstest::Failure("反馈包编码失败: " + name + " (" +
                                  statusName(encoded.status()) + ")");
        LST_BYTES_EQ(encoded.value(), expectedDatagram);
        LST_EQ(static_cast<int>(byteAt(encoded.value(), 2)), static_cast<int>(packet.version));

        auto decoded = decodeFeedbackPacket(ByteView(expectedDatagram), ByteView(key));
        LST_CHECK(decoded.ok());
        LST_EQ(static_cast<int>(decoded.value().type), static_cast<int>(packet.type));
        LST_EQ(static_cast<int>(decoded.value().version), static_cast<int>(packet.version));
        LST_EQ(decoded.value().sessionTag, packet.sessionTag);
        LST_EQ(decoded.value().feedbackSeq, packet.feedbackSeq);
        LST_EQ(decoded.value().frameId, packet.frameId);
        LST_EQ(decoded.value().reason, packet.reason);
        LST_BYTES_EQ(decoded.value().bitmap, packet.bitmap);

        // 重编码稳定
        auto again = encodeFeedbackPacket(decoded.value(), ByteView(key));
        LST_CHECK(again.ok());
        LST_BYTES_EQ(again.value(), expectedDatagram);

        // 篡改 → AuthFailed
        Bytes tampered = expectedDatagram;
        tampered.back() ^= 0x01;
        LST_STATUS(decodeFeedbackPacket(ByteView(tampered), ByteView(key)).status(),
                   Status::AuthFailed);

        if (name == "stats_fast_v2") {
            // 18B payload 逐字段核对
            LST_EQ(decoded.value().bitmap.size(), static_cast<std::size_t>(18));
            ByteReader r(ByteView(decoded.value().bitmap));
            std::uint16_t loss = 0;
            std::uint32_t lost = 0;
            std::uint32_t recv = 0;
            std::uint16_t jitter = 0;
            std::int16_t trend = 0;
            std::uint16_t decodeMs = 0;
            std::uint16_t buffer = 0;
            LST_CHECK(r.readU16(loss));
            LST_CHECK(r.readU32(lost));
            LST_CHECK(r.readU32(recv));
            LST_CHECK(r.readU16(jitter));
            LST_CHECK(r.readI16(trend));
            LST_CHECK(r.readU16(decodeMs));
            LST_CHECK(r.readU16(buffer));
            LST_CHECK(r.atEnd());
            const jsonmin::Value &fields = item.at("payload_fields");
            LST_EQ(static_cast<int>(loss), static_cast<int>(fields.at("loss_permille").asInt()));
            LST_EQ(lost, static_cast<std::uint32_t>(fields.at("interval_lost").asInt()));
            LST_EQ(recv, static_cast<std::uint32_t>(fields.at("interval_recv").asInt()));
            LST_EQ(static_cast<int>(jitter), static_cast<int>(fields.at("jitter_scaled").asInt()));
            LST_EQ(static_cast<int>(trend),
                   static_cast<int>(fields.at("trend_delay_ms").asInt()));
            LST_EQ(static_cast<int>(decodeMs),
                   static_cast<int>(fields.at("decode_ms_avg").asInt()));
            LST_EQ(static_cast<int>(buffer),
                   static_cast<int>(fields.at("buffer_frames").asInt()));
            LST_EQ(static_cast<int>(trend), -7);
        } else if (name == "stats_fast_v1_empty") {
            LST_EQ(static_cast<int>(decoded.value().version), 1);
            LST_CHECK(decoded.value().bitmap.empty());
        }
    }
}

LST_TEST(v2_feedback_validation_rules) {
    const Bytes key = fixedBytes(32, 0x3C);

    // 编码：version 只接受 1/2
    {
        FeedbackPacket p;
        p.type = FeedbackType::KeyframeRequest;
        p.reason = 2;
        p.version = 3;
        LST_STATUS(encodeFeedbackPacket(p, ByteView(key)).status(), Status::BadVersion);
        p.version = 0;
        LST_STATUS(encodeFeedbackPacket(p, ByteView(key)).status(), Status::BadVersion);
    }
    // StatsFast：空或恰好 18B
    {
        FeedbackPacket p;
        p.type = FeedbackType::StatsFast;
        p.version = 2;
        p.reason = 0;
        p.bitmap.clear();
        auto emptyOk = encodeFeedbackPacket(p, ByteView(key));
        LST_CHECK(emptyOk.ok());
        p.bitmap = fixedBytes(18, 0x01);
        auto fullOk = encodeFeedbackPacket(p, ByteView(key));
        LST_CHECK(fullOk.ok());
        p.bitmap = fixedBytes(17, 0x01);
        LST_STATUS(encodeFeedbackPacket(p, ByteView(key)).status(), Status::BadLength);
        p.bitmap = fixedBytes(19, 0x01);
        LST_STATUS(encodeFeedbackPacket(p, ByteView(key)).status(), Status::BadLength);
        p.bitmap = fixedBytes(5, 0x01);
        LST_STATUS(encodeFeedbackPacket(p, ByteView(key)).status(), Status::BadLength);
    }
    // KeyframeRequest 必须空；NACK 必须非空（既有语义保持）
    {
        FeedbackPacket p;
        p.type = FeedbackType::KeyframeRequest;
        p.reason = 1;
        p.bitmap = Bytes{1};
        LST_STATUS(encodeFeedbackPacket(p, ByteView(key)).status(), Status::OutOfRange);
        p.type = FeedbackType::Nack;
        p.reason = 0;
        p.bitmap.clear();
        LST_STATUS(encodeFeedbackPacket(p, ByteView(key)).status(), Status::OutOfRange);
    }

    // 手工构造带合法 HMAC 的包校验 decode 规则
    auto forge = [&](std::uint8_t version, std::uint8_t type, std::uint16_t reason,
                     const Bytes &bitmap) {
        Bytes out;
        writeU16(out, kFeedbackMagic);
        writeU8(out, version);
        writeU8(out, type);
        writeU32(out, 7);
        writeU32(out, 1);
        writeU32(out, 1);
        writeU16(out, static_cast<std::uint16_t>(bitmap.size()));
        writeU16(out, reason);
        writeBytes(out, ByteView(bitmap));
        Bytes mac = crypto::hmacSha256(ByteView(key), ByteView(out));
        out.insert(out.end(), mac.begin(), mac.begin() + static_cast<std::ptrdiff_t>(kFeedbackHmacSize));
        return out;
    };

    // 版本 0/3 → BadVersion
    LST_STATUS(decodeFeedbackPacket(ByteView(forge(0, 3, 0, {})), ByteView(key)).status(),
               Status::BadVersion);
    LST_STATUS(decodeFeedbackPacket(ByteView(forge(3, 3, 0, {})), ByteView(key)).status(),
               Status::BadVersion);
    // STATS_FAST 非 0/18 长度 → BadLength
    LST_STATUS(decodeFeedbackPacket(ByteView(forge(2, 3, 0, fixedBytes(5, 0))), ByteView(key)).status(),
               Status::BadLength);
    LST_STATUS(decodeFeedbackPacket(ByteView(forge(2, 3, 0, fixedBytes(19, 0))), ByteView(key)).status(),
               Status::BadLength);
    // STATS_FAST 0B / 18B 均可
    LST_CHECK(decodeFeedbackPacket(ByteView(forge(2, 3, 0, {})), ByteView(key)).ok());
    LST_CHECK(decodeFeedbackPacket(ByteView(forge(2, 3, 0, fixedBytes(18, 0))), ByteView(key)).ok());
    // KEYFRAME_REQ 带 bitmap → BadLength
    LST_STATUS(decodeFeedbackPacket(ByteView(forge(2, 2, 2, fixedBytes(2, 0))), ByteView(key)).status(),
               Status::BadLength);
    // NACK 空 bitmap → BadLength
    LST_STATUS(decodeFeedbackPacket(ByteView(forge(2, 1, 0, {})), ByteView(key)).status(),
               Status::BadLength);
}

LST_TEST(v2_stats_snapshot_encoder_out_kbps) {
    StatsSnapshot snap;
    snap.intervalMs = 500;
    snap.lostPackets = 3;
    snap.renderFps = 60;
    snap.rttMs = 5;
    snap.sendKbps = 12000;
    snap.encoderMs = 2;
    snap.queueMs = 1;
    const Bytes v1Bytes = encodeStatsSnapshot(snap);
    {
        TlvReader r{ByteView(v1Bytes)};
        LST_CHECK(r.ok());
        LST_CHECK(!r.has(Tag::EncoderOutKbps));
        auto decoded = decodeStatsSnapshot(ByteView(v1Bytes));
        LST_CHECK(decoded.ok());
        LST_EQ(decoded.value().encoderOutKbps, 0u);
        // 重编码字节稳定（默认不写 0x0077）
        LST_BYTES_EQ(encodeStatsSnapshot(decoded.value()), v1Bytes);
    }
    snap.encoderOutKbps = 14500;
    const Bytes v2Bytes = encodeStatsSnapshot(snap);
    {
        TlvReader r{ByteView(v2Bytes)};
        LST_CHECK(r.ok());
        LST_CHECK(r.has(Tag::EncoderOutKbps));
        auto decoded = decodeStatsSnapshot(ByteView(v2Bytes));
        LST_CHECK(decoded.ok());
        LST_EQ(decoded.value().encoderOutKbps, 14500u);
        LST_BYTES_EQ(encodeStatsSnapshot(decoded.value()), v2Bytes);
    }
}

LST_TEST(v2_timestamp_wrap_vector) {
    const jsonmin::Value doc = vectest::loadV2("timestamp_wrap.json");
    const auto &seq = doc.at("seq_u32").items();
    const auto &expected = doc.at("expected_u64").items();
    LST_EQ(seq.size(), expected.size());
    LST_CHECK(seq.size() >= 2);

    std::uint64_t epochHigh = 0;
    std::uint32_t prev = 0;
    for (std::size_t i = 0; i < seq.size(); ++i) {
        const auto cur = static_cast<std::uint32_t>(seq[i].asInt());
        if (i > 0 && cur < prev &&
            static_cast<std::uint64_t>(prev) - static_cast<std::uint64_t>(cur) > 0x80000000ULL) {
            epochHigh += 0x100000000ULL;
        }
        const std::uint64_t value = epochHigh + static_cast<std::uint64_t>(cur);
        LST_EQ(value, static_cast<std::uint64_t>(expected[i].asInt()));
        prev = cur;
    }
}
