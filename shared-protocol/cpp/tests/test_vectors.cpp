// 双端 conformance：读取 vectors/*.json 并逐字节校验
#include "test_framework.h"

#include <iostream>
#include <string>

#include "lsc/protocol/codec.h"
#include "lsc/protocol/crypto.h"
#include "lsc/protocol/discovery.h"
#include "lsc/protocol/feedback.h"
#include "lsc/protocol/handshake.h"
#include "lsc/protocol/media.h"
#include "util/json_min.h"
#include "util/vector_loader.h"

using namespace lsc::protocol;

namespace {

// 按消息类型解码再编码，用于验证"规范顺序/必需字段"与向量一致。
Bytes reencodeBody(MessageType type, ByteView body) {
    switch (type) {
        case MessageType::Hello: {
            auto m = decodeHello(body);
            return m.ok() ? encodeHello(m.value()) : Bytes{};
        }
        case MessageType::HelloAck: {
            auto m = decodeHelloAck(body);
            return m.ok() ? encodeHelloAck(m.value()) : Bytes{};
        }
        case MessageType::PairConfirm: {
            auto m = decodePairConfirm(body);
            return m.ok() ? encodePairConfirm(m.value()) : Bytes{};
        }
        case MessageType::PairResult: {
            auto m = decodePairResult(body);
            return m.ok() ? encodePairResult(m.value()) : Bytes{};
        }
        case MessageType::AuthReq: {
            auto m = decodeAuthReq(body);
            return m.ok() ? encodeAuthReq(m.value()) : Bytes{};
        }
        case MessageType::AuthOk: {
            auto m = decodeAuthOk(body);
            return m.ok() ? encodeAuthOk(m.value()) : Bytes{};
        }
        case MessageType::AuthFail: {
            auto m = decodeAuthFail(body);
            return m.ok() ? encodeAuthFail(m.value()) : Bytes{};
        }
        case MessageType::StreamConfig: {
            auto m = decodeStreamConfig(body);
            return m.ok() ? encodeStreamConfig(m.value()) : Bytes{};
        }
        case MessageType::StreamConfigAck: {
            auto m = decodeStreamConfigAck(body);
            return m.ok() ? encodeStreamConfigAck(m.value()) : Bytes{};
        }
        case MessageType::StreamStart: {
            auto m = decodeStreamStart(body);
            return m.ok() ? encodeStreamStart(m.value()) : Bytes{};
        }
        case MessageType::StreamStop: {
            auto m = decodeStreamStop(body);
            return m.ok() ? encodeStreamStop(m.value()) : Bytes{};
        }
        case MessageType::KeyframeReq: {
            auto m = decodeKeyframeReq(body);
            return m.ok() ? encodeKeyframeReq(m.value()) : Bytes{};
        }
        case MessageType::Nack: {
            auto m = decodeNack(body);
            return m.ok() ? encodeNack(m.value()) : Bytes{};
        }
        case MessageType::StatsReport: {
            auto m = decodeStatsReport(body);
            return m.ok() ? encodeStatsReport(m.value()) : Bytes{};
        }
        case MessageType::StatsSnapshot: {
            auto m = decodeStatsSnapshot(body);
            return m.ok() ? encodeStatsSnapshot(m.value()) : Bytes{};
        }
        case MessageType::InputEvent: {
            auto m = decodeInputEvent(body);
            return m.ok() ? encodeInputEvent(m.value()) : Bytes{};
        }
        case MessageType::InputAck: {
            auto m = decodeInputAck(body);
            return m.ok() ? encodeInputAck(m.value()) : Bytes{};
        }
        case MessageType::Clipboard: {
            auto m = decodeClipboard(body);
            return m.ok() ? encodeClipboard(m.value()) : Bytes{};
        }
        case MessageType::LayoutUpdate: {
            auto m = decodeLayoutUpdate(body);
            return m.ok() ? encodeLayoutUpdate(m.value()) : Bytes{};
        }
        case MessageType::LayoutAck: {
            auto m = decodeLayoutAck(body);
            return m.ok() ? encodeLayoutAck(m.value()) : Bytes{};
        }
        case MessageType::Ping: {
            auto m = decodePing(body);
            return m.ok() ? encodePing(m.value()) : Bytes{};
        }
        case MessageType::Pong: {
            auto m = decodePong(body);
            return m.ok() ? encodePong(m.value()) : Bytes{};
        }
        case MessageType::ResumeReq: {
            auto m = decodeResumeReq(body);
            return m.ok() ? encodeResumeReq(m.value()) : Bytes{};
        }
        case MessageType::ResumeOk: {
            auto m = decodeResumeOk(body);
            return m.ok() ? encodeResumeOk(m.value()) : Bytes{};
        }
        case MessageType::Disconnect: {
            auto m = decodeDisconnect(body);
            return m.ok() ? encodeDisconnect(m.value()) : Bytes{};
        }
        case MessageType::Error: {
            auto m = decodeError(body);
            return m.ok() ? encodeError(m.value()) : Bytes{};
        }
    }
    return {};
}

HandshakeInputs inputsFromJson(const jsonmin::Value &doc) {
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

}  // namespace

LST_TEST(vectors_hkdf_rfc5869) {
    const jsonmin::Value doc = vectest::load("crypto_hkdf.json");
    LST_EQ(doc.at("spec_version").asInt(), 1);
    const auto &cases = doc.at("cases").items();
    LST_CHECK(cases.size() >= 3);
    for (const auto &item : cases) {
        const Bytes ikm = vectest::hexAt(item, "ikm");
        const Bytes salt = vectest::hexAt(item, "salt");
        const Bytes info = vectest::hexAt(item, "info");
        const int length = static_cast<int>(item.at("length").asInt());
        const Bytes expected = vectest::hexAt(item, "okm");
        const Bytes actual = crypto::hkdfSha256(ByteView(ikm), ByteView(salt), ByteView(info),
                                               static_cast<std::size_t>(length));
        if (!(actual == expected)) {
            throw lstest::Failure("HKDF 向量不符: " + item.at("name").asString() + "\n  actual:   " +
                                  toHex(ByteView(actual)) + "\n  expected: " + toHex(ByteView(expected)));
        }
    }
}

LST_TEST(vectors_handshake) {
    const jsonmin::Value doc = vectest::load("handshake.json");
    const HandshakeInputs inputs = inputsFromJson(doc);
    const jsonmin::Value &expected = doc.at("expected");

    // ECDH：用向量里的私有标量恢复密钥并派生共享秘密（锁定大端约定）
    auto serverPair = crypto::EcdhKeyPair::fromPrivate(vectest::hexAt(doc.at("inputs"), "server_eph_private"),
                                                       ByteView(inputs.serverEphPub));
    LST_CHECK(serverPair.ok());
    auto serverShared = serverPair.value().agree(ByteView(inputs.deviceEphPub));
    LST_CHECK(serverShared.ok());
    LST_BYTES_EQ(serverShared.value(), vectest::hexAt(doc, "shared_secret"));

    auto devicePair = crypto::EcdhKeyPair::fromPrivate(vectest::hexAt(doc.at("inputs"), "device_eph_private"),
                                                       ByteView(inputs.deviceEphPub));
    LST_CHECK(devicePair.ok());
    auto deviceShared = devicePair.value().agree(ByteView(inputs.serverEphPub));
    LST_CHECK(deviceShared.ok());
    LST_BYTES_EQ(deviceShared.value(), vectest::hexAt(doc, "shared_secret"));

    // transcript / 6 位码
    auto transcript = buildTranscript(inputs);
    LST_CHECK(transcript.ok());
    LST_BYTES_EQ(transcript.value(), vectest::hexAt(expected, "transcript"));

    auto code = sixDigitCode(ByteView(transcript.value()));
    LST_CHECK(code.ok());
    LST_EQ(code.value(), expected.at("code").asString());

    // PSK 派生
    auto secret = pairingSecret(ByteView(serverShared.value()), ByteView(transcript.value()));
    LST_CHECK(secret.ok());
    LST_BYTES_EQ(secret.value(), vectest::hexAt(expected, "pairing_secret"));

    auto combined = combinePsk(ByteView(vectest::hexAt(doc, "stored_psk")), ByteView(secret.value()),
                               ByteView(transcript.value()));
    LST_CHECK(combined.ok());
    LST_BYTES_EQ(combined.value(), vectest::hexAt(expected, "combined_psk"));

    // 配对密钥
    auto pairKeys = derivePairKeys(ByteView(combined.value()), ByteView(transcript.value()));
    LST_CHECK(pairKeys.ok());
    LST_BYTES_EQ(pairKeys.value().keyC2S, vectest::hexAt(expected, "pair_key_c2s"));
    LST_BYTES_EQ(pairKeys.value().keyS2C, vectest::hexAt(expected, "pair_key_s2c"));
    LST_BYTES_EQ(Bytes(pairKeys.value().saltC2S.begin(), pairKeys.value().saltC2S.end()),
                 vectest::hexAt(expected, "pair_salt_c2s"));
    LST_BYTES_EQ(Bytes(pairKeys.value().saltS2C.begin(), pairKeys.value().saltS2C.end()),
                 vectest::hexAt(expected, "pair_salt_s2c"));

    // 会话密钥
    auto session = deriveSessionKeys(ByteView(combined.value()), ByteView(inputs.deviceNonce),
                                     ByteView(inputs.serverNonce));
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

    // proof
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

LST_TEST(vectors_ecdsa_verify) {
    const jsonmin::Value doc = vectest::load("ecdsa.json");
    const Bytes publicKey = vectest::hexAt(doc, "public_key");
    const std::string message = doc.at("message_utf8").asString();
    const Bytes signature = vectest::hexAt(doc, "signature_r_s");

    auto ok = crypto::EcdsaKeyPair::verify(
        ByteView(publicKey),
        ByteView(reinterpret_cast<const std::uint8_t *>(message.data()), message.size()),
        ByteView(signature));
    LST_CHECK(ok.ok());
    LST_CHECK(ok.value());

    Bytes tampered = signature;
    tampered[0] ^= 0x01;
    auto bad = crypto::EcdsaKeyPair::verify(
        ByteView(publicKey),
        ByteView(reinterpret_cast<const std::uint8_t *>(message.data()), message.size()),
        ByteView(tampered));
    LST_CHECK(bad.ok());
    LST_CHECK(!bad.value());

    LST_BYTES_EQ(crypto::fingerprintOf(ByteView(publicKey)), vectest::hexAt(doc, "fingerprint"));
}

LST_TEST(vectors_control_frames) {
    const jsonmin::Value doc = vectest::load("control_frames.json");
    const Bytes key = vectest::hexAt(doc, "key");
    const Bytes salt = vectest::hexAt(doc, "salt");
    const auto &frames = doc.at("frames").items();
    LST_CHECK(frames.size() >= 10);

    for (const auto &item : frames) {
        const std::string name = item.at("name").asString();
        const auto type = static_cast<MessageType>(item.at("type").asInt());
        const bool encrypted = item.at("encrypted").asBool();
        const auto seq = static_cast<std::uint32_t>(item.at("seq").asInt());
        const Bytes frame = vectest::hexAt(item, "hex");
        const Bytes plaintext = vectest::hexAt(item, "plaintext_hex");

        auto header = ControlHeader::decode(ByteView(frame));
        LST_CHECK(header.ok());
        if (static_cast<int>(header.value().type) != static_cast<int>(type))
            throw lstest::Failure("类型不符: " + name);
        LST_EQ(header.value().encrypted(), encrypted);

        if (encrypted) {
            ControlOpener opener;
            opener.setEpoch(ByteView(key), ByteView(salt));
            auto opened = opener.open(ByteView(frame));
            if (!opened.ok())
                throw lstest::Failure("解密失败: " + name + " (" + statusName(opened.status()) + ")");
            LST_BYTES_EQ(opened.value().body, plaintext);
            LST_EQ(opened.value().header.seq, seq);

            // 重新加密必须得到逐字节相同的帧
            ControlSealer sealer{ByteView(key), ByteView(salt)};
            const Bytes dummy = Bytes{0x20, 0x00, 0x01, 0x00, 0x01};
            for (std::uint32_t i = 1; i < seq; ++i) {
                auto skipped = sealer.seal(MessageType::StreamConfig, ByteView(dummy));
                LST_CHECK(skipped.ok());
            }
            auto sealed = sealer.seal(type, ByteView(plaintext));
            LST_CHECK(sealed.ok());
            LST_BYTES_EQ(sealed.value(), frame);

            // 篡改 → 必须拒绝
            Bytes tampered = frame;
            tampered.back() ^= 0x01;
            ControlOpener tamperOpener;
            tamperOpener.setEpoch(ByteView(key), ByteView(salt));
            LST_CHECK(!tamperOpener.open(ByteView(tampered)).ok());
        } else {
            const ByteView body = ByteView(frame).subspan(kControlHeaderSize);
            LST_BYTES_EQ(Bytes(body.begin(), body.end()), plaintext);
        }

        // 消息层规范化：解码后重新编码必须与 plaintext 完全一致
        const Bytes canonical = reencodeBody(type, ByteView(plaintext));
        if (canonical.empty())
            throw lstest::Failure("消息解码/重编码失败: " + name);
        LST_BYTES_EQ(canonical, plaintext);
    }
}

LST_TEST(vectors_media_fragmentation) {
    const jsonmin::Value doc = vectest::load("media_packets.json");
    for (const auto &item : doc.at("fragment_cases").items()) {
        const Bytes frame = vectest::hexAt(item, "frame_hex");
        auto fragments = fragmentFrame(
            static_cast<std::uint32_t>(item.at("session_tag").asInt()),
            static_cast<std::uint32_t>(item.at("first_seq").asInt()),
            static_cast<std::uint32_t>(item.at("frame_id").asInt()),
            static_cast<PayloadType>(item.at("payload_type").asInt()),
            static_cast<std::uint8_t>(item.at("extra_flags").asInt()), ByteView(frame),
            static_cast<std::uint32_t>(item.at("send_ts_us").asInt()));
        LST_CHECK(fragments.ok());
        const auto &expected = item.at("fragments").items();
        LST_EQ(fragments.value().size(), expected.size());

        Bytes rebuilt;
        for (std::size_t i = 0; i < expected.size(); ++i) {
            LST_EQ(fragments.value()[i].header.packetSeq,
                   static_cast<std::uint32_t>(expected[i].at("packet_seq").asInt()));
            LST_EQ(fragments.value()[i].header.fragIndex,
                   static_cast<std::uint16_t>(expected[i].at("frag_index").asInt()));
            LST_EQ(fragments.value()[i].header.fragCount,
                   static_cast<std::uint16_t>(expected[i].at("frag_count").asInt()));
            LST_EQ(fragments.value()[i].header.marker(), expected[i].at("marker").asBool());
            LST_BYTES_EQ(fragments.value()[i].payload, vectest::hexAt(expected[i], "payload_hex"));
            rebuilt.insert(rebuilt.end(), fragments.value()[i].payload.begin(),
                           fragments.value()[i].payload.end());
        }
        LST_BYTES_EQ(rebuilt, frame);
    }
}

LST_TEST(vectors_media_sealed) {
    const jsonmin::Value doc = vectest::load("media_packets.json");
    for (const auto &item : doc.at("sealed_cases").items()) {
        const Bytes key = vectest::hexAt(item, "key");
        const Bytes salt = vectest::hexAt(item, "salt");
        const Bytes plaintext = vectest::hexAt(item, "plaintext_hex");
        const Bytes datagram = vectest::hexAt(item, "datagram_hex");

        MediaHeader header;
        header.flags = static_cast<std::uint8_t>(item.at("flags").asInt());
        header.sessionTag = static_cast<std::uint32_t>(item.at("session_tag").asInt());
        header.packetSeq = static_cast<std::uint32_t>(item.at("packet_seq").asInt());
        header.frameId = static_cast<std::uint32_t>(item.at("frame_id").asInt());
        header.fragIndex = static_cast<std::uint16_t>(item.at("frag_index").asInt());
        header.fragCount = static_cast<std::uint16_t>(item.at("frag_count").asInt());
        header.sendTsUs = static_cast<std::uint32_t>(item.at("send_ts_us").asInt());

        auto sealed = sealMediaPacket(header, ByteView(plaintext), ByteView(key), ByteView(salt));
        LST_CHECK(sealed.ok());
        LST_BYTES_EQ(sealed.value(), datagram);

        MediaHeader openedHeader;
        auto opened = openMediaPacket(ByteView(datagram), ByteView(key), ByteView(salt), openedHeader);
        LST_CHECK(opened.ok());
        LST_BYTES_EQ(opened.value(), plaintext);
        LST_EQ(openedHeader.sessionTag, header.sessionTag);
        LST_EQ(openedHeader.frameId, header.frameId);

        Bytes tampered = datagram;
        tampered[kMediaHeaderSize + 2] ^= 0x01;
        MediaHeader ignore;
        auto fail = openMediaPacket(ByteView(tampered), ByteView(key), ByteView(salt), ignore);
        LST_STATUS(fail.status(), Status::AuthFailed);
    }
}

LST_TEST(vectors_feedback) {
    const jsonmin::Value doc = vectest::load("feedback_packets.json");
    const Bytes key = vectest::hexAt(doc, "key");
    for (const auto &item : doc.at("cases").items()) {
        FeedbackPacket packet;
        packet.type = static_cast<FeedbackType>(item.at("type").asInt());
        packet.sessionTag = static_cast<std::uint32_t>(item.at("session_tag").asInt());
        packet.feedbackSeq = static_cast<std::uint32_t>(item.at("feedback_seq").asInt());
        packet.frameId = static_cast<std::uint32_t>(item.at("frame_id").asInt());
        packet.reason = static_cast<std::uint16_t>(item.at("reason").asInt());
        packet.bitmap = vectest::hexAt(item, "bitmap_hex");

        auto encoded = encodeFeedbackPacket(packet, ByteView(key));
        LST_CHECK(encoded.ok());
        LST_BYTES_EQ(encoded.value(), vectest::hexAt(item, "datagram_hex"));

        auto decoded = decodeFeedbackPacket(ByteView(encoded.value()), ByteView(key));
        LST_CHECK(decoded.ok());
        LST_EQ(decoded.value().sessionTag, packet.sessionTag);
        LST_EQ(decoded.value().feedbackSeq, packet.feedbackSeq);
        LST_BYTES_EQ(decoded.value().bitmap, packet.bitmap);

        Bytes tampered = encoded.value();
        tampered[tampered.size() - 1] ^= 0x01;
        LST_STATUS(decodeFeedbackPacket(ByteView(tampered), ByteView(key)).status(),
                   Status::AuthFailed);
    }
}

LST_TEST(vectors_discovery) {
    const jsonmin::Value doc = vectest::load("discovery.json");
    for (const auto &item : doc.at("udp_cases").items()) {
        const Bytes datagram = vectest::hexAt(item, "datagram_hex");
        auto decoded = decodeDiscovery(ByteView(datagram));
        if (!decoded.ok())
            throw lstest::Failure("发现报文解码失败: " + item.at("name").asString() + " (" +
                                  statusName(decoded.status()) + ")");
        LST_EQ(static_cast<int>(decoded.value().type), static_cast<int>(item.at("type").asInt()));
        LST_EQ(decoded.value().requestId,
               static_cast<std::uint32_t>(item.at("request_id").asInt()));
        LST_BYTES_EQ(decoded.value().serverId, vectest::hexAt(item, "server_id_hex"));
        LST_EQ(decoded.value().alias, item.at("alias").asString());
        LST_EQ(decoded.value().tcpPort, static_cast<std::uint16_t>(item.at("tcp_port").asInt()));
        LST_BYTES_EQ(decoded.value().fingerprint, vectest::hexAt(item, "fingerprint_hex"));
        LST_EQ(decoded.value().consentRequired, item.at("consent").asBool());

        // 重新编码必须逐字节一致
        LST_BYTES_EQ(encodeDiscovery(decoded.value()), datagram);
    }

    for (const auto &item : doc.at("txt_cases").items()) {
        const jsonmin::Value &info = item.at("service_info");
        mdns::ServiceInfo service;
        service.serverId = vectest::hexAt(info, "server_id");
        service.alias = info.at("alias").asString();
        service.fingerprint = vectest::hexAt(info, "fingerprint");
        service.port = static_cast<std::uint16_t>(info.at("port").asInt());
        service.consentRequired = info.at("consent").asBool();
        service.version = static_cast<std::uint8_t>(info.at("version").asInt());

        const Bytes txt = mdns::encodeTxtRdata(mdns::toTxtRecords(service));
        LST_BYTES_EQ(txt, vectest::hexAt(item, "txt_hex"));
        LST_EQ(mdns::instanceLabel(service), item.at("instance_label").asString());

        auto parsed = mdns::fromTxtRecords(mdns::decodeTxtRdata(ByteView(txt)));
        LST_CHECK(parsed.has_value());
        LST_BYTES_EQ(parsed->serverId, service.serverId);
        LST_BYTES_EQ(parsed->fingerprint, service.fingerprint);
        LST_EQ(parsed->port, service.port);
        LST_EQ(parsed->alias, service.alias);
        LST_EQ(parsed->consentRequired, service.consentRequired);
    }

    for (const auto &item : doc.at("dns_name_cases").items()) {
        const std::string text = item.at("text").asString();
        const Bytes encoded = mdns::encodeDnsName(text);
        LST_BYTES_EQ(encoded, vectest::hexAt(item, "hex"));

        std::size_t offset = 0;
        auto decoded = mdns::decodeDnsName(ByteView(encoded), offset);
        LST_CHECK(decoded.has_value());
        std::string expected = text;
        if (!expected.empty() && expected.back() == '.') expected.pop_back();
        LST_EQ(*decoded, expected);
    }
}
