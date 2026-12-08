// 握手派生与控制面加密封装测试
#include "test_framework.h"

#include <algorithm>
#include <cstdio>
#include <string>

#include "lsc/protocol/codec.h"
#include "lsc/protocol/crypto.h"
#include "lsc/protocol/handshake.h"
#include "lsc/protocol/tlv.h"

using namespace lsc::protocol;
using namespace lsc::protocol::crypto;

namespace {

Bytes fixedBytes(std::size_t n, std::uint8_t value) { return Bytes(n, value); }

Bytes pubKey(std::uint8_t seed) {
    Bytes key(65, seed);
    key[0] = 0x04;
    return key;
}

HandshakeInputs sampleInputs() {
    HandshakeInputs inputs;
    inputs.proto = 1;
    inputs.serverId = fixedBytes(16, 0x10);
    inputs.deviceId = fixedBytes(16, 0x20);
    inputs.serverIdentityPub = pubKey(0x30);
    inputs.deviceIdentityPub = pubKey(0x40);
    inputs.serverEphPub = pubKey(0x50);
    inputs.deviceEphPub = pubKey(0x60);
    inputs.serverNonce = fixedBytes(16, 0x70);
    inputs.deviceNonce = fixedBytes(16, 0x80);
    inputs.policy = PairingPolicy::Sas;
    return inputs;
}

Bytes samplePsk() { return fixedBytes(32, 0x5A); }

}  // namespace

LST_TEST(handshake_transcript_is_deterministic_and_sensitive) {
    const HandshakeInputs inputs = sampleInputs();
    auto first = buildTranscript(inputs);
    auto second = buildTranscript(inputs);
    LST_CHECK(first.ok() && second.ok());
    LST_EQ(first.value().size(), static_cast<std::size_t>(32));
    LST_BYTES_EQ(first.value(), second.value());

    // 任一字段变化 → transcript 必须变化
    HandshakeInputs changed = inputs;
    changed.policy = PairingPolicy::Pin;
    LST_CHECK(!constantTimeEquals(ByteView(first.value()),
                                  ByteView(buildTranscript(changed).value())));

    changed = inputs;
    changed.deviceNonce[0] ^= 0x01;
    LST_CHECK(!constantTimeEquals(ByteView(first.value()),
                                  ByteView(buildTranscript(changed).value())));

    changed = inputs;
    changed.proto = 2;
    LST_CHECK(!constantTimeEquals(ByteView(first.value()),
                                  ByteView(buildTranscript(changed).value())));

    // 长度非法的输入必须拒绝
    HandshakeInputs bad = inputs;
    bad.deviceId = fixedBytes(15, 0x20);
    LST_STATUS(buildTranscript(bad).status(), Status::OutOfRange);
    bad = inputs;
    bad.serverEphPub = fixedBytes(64, 0x50);
    LST_STATUS(buildTranscript(bad).status(), Status::OutOfRange);
}

LST_TEST(handshake_six_digit_code_matches_spec) {
    const Bytes transcript = crypto::sha256(ByteView(
        reinterpret_cast<const std::uint8_t *>("lanscreen-code"), 13));
    auto code = sixDigitCode(ByteView(transcript));
    LST_CHECK(code.ok());
    LST_EQ(code.value().size(), static_cast<std::size_t>(6));

    const std::uint32_t be = (static_cast<std::uint32_t>(transcript[0]) << 24) |
                             (static_cast<std::uint32_t>(transcript[1]) << 16) |
                             (static_cast<std::uint32_t>(transcript[2]) << 8) |
                             static_cast<std::uint32_t>(transcript[3]);
    const std::string expected = [&] {
        char buffer[8] = {0};
        std::snprintf(buffer, sizeof(buffer), "%06u", static_cast<unsigned>(be % 1000000u));
        return std::string(buffer);
    }();
    LST_EQ(code.value(), expected);

    LST_STATUS(sixDigitCode(ByteView(transcript).first(3)).status(), Status::OutOfRange);
}

LST_TEST(handshake_key_derivation) {
    const HandshakeInputs inputs = sampleInputs();
    const Bytes transcript = buildTranscript(inputs).value();
    const Bytes sharedPsk = samplePsk();

    auto pairKeys = derivePairKeys(ByteView(sharedPsk), ByteView(transcript));
    LST_CHECK(pairKeys.ok());
    LST_EQ(pairKeys.value().keyC2S.size(), static_cast<std::size_t>(32));
    LST_EQ(pairKeys.value().keyS2C.size(), static_cast<std::size_t>(32));
    LST_CHECK(!constantTimeEquals(ByteView(pairKeys.value().keyC2S),
                                  ByteView(pairKeys.value().keyS2C)));
    LST_CHECK(!std::equal(pairKeys.value().saltC2S.begin(), pairKeys.value().saltC2S.end(),
                          pairKeys.value().saltS2C.begin()));

    auto sessionKeys = deriveSessionKeys(ByteView(sharedPsk), ByteView(inputs.deviceNonce),
                                         ByteView(inputs.serverNonce));
    LST_CHECK(sessionKeys.ok());
    LST_EQ(sessionKeys.value().ctrlKeyC2S.size(), static_cast<std::size_t>(32));
    LST_EQ(sessionKeys.value().videoKey.size(), static_cast<std::size_t>(32));
    LST_EQ(sessionKeys.value().audioKey.size(), static_cast<std::size_t>(32));
    // 四个 key 必须两两不同（音视频 nonce 空间独立的前提）
    LST_CHECK(!constantTimeEquals(ByteView(sessionKeys.value().ctrlKeyC2S),
                                  ByteView(sessionKeys.value().ctrlKeyS2C)));
    LST_CHECK(!constantTimeEquals(ByteView(sessionKeys.value().videoKey),
                                  ByteView(sessionKeys.value().audioKey)));
    LST_CHECK(!constantTimeEquals(ByteView(sessionKeys.value().videoSalt),
                                  ByteView(sessionKeys.value().audioSalt)));

    // 换 nonce → 会话密钥全变
    Bytes otherNonce = inputs.serverNonce;
    otherNonce[0] ^= 0x01;
    auto other = deriveSessionKeys(ByteView(sharedPsk), ByteView(inputs.deviceNonce),
                                    ByteView(otherNonce));
    LST_CHECK(other.ok());
    LST_CHECK(!constantTimeEquals(ByteView(sessionKeys.value().ctrlKeyC2S),
                                  ByteView(other.value().ctrlKeyC2S)));

    // 长度错误
    LST_STATUS(derivePairKeys(ByteView(fixedBytes(31, 1)), ByteView(transcript)).status(),
               Status::OutOfRange);
    LST_STATUS(deriveSessionKeys(ByteView(sharedPsk), ByteView(fixedBytes(15, 1)),
                                 ByteView(inputs.serverNonce))
                   .status(),
               Status::OutOfRange);
}

LST_TEST(handshake_pairing_secret_and_combine) {
    const Bytes shared = fixedBytes(32, 0x11);
    const Bytes transcript = fixedBytes(32, 0x22);
    auto first = pairingSecret(ByteView(shared), ByteView(transcript));
    LST_CHECK(first.ok());
    LST_EQ(first.value().size(), static_cast<std::size_t>(32));

    // 已配对：与 stored_psk 混合后必须不同
    auto combined = combinePsk(ByteView(fixedBytes(32, 0x33)), ByteView(first.value()),
                               ByteView(transcript));
    LST_CHECK(combined.ok());
    LST_EQ(combined.value().size(), static_cast<std::size_t>(32));
    LST_CHECK(!constantTimeEquals(ByteView(first.value()), ByteView(combined.value())));

    // 相同输入稳定
    LST_BYTES_EQ(combined.value(),
                 combinePsk(ByteView(fixedBytes(32, 0x33)), ByteView(first.value()),
                            ByteView(transcript))
                     .value());
}

LST_TEST(handshake_proofs) {
    const Bytes psk = samplePsk();
    const Bytes transcript = buildTranscript(sampleInputs()).value();

    // 规范 §6.6：bodyNoProof 是"去掉 0x000F 的完整 TLV body"
    TlvWriter bodyWriter;
    bodyWriter.putBytes(Tag::DeviceId, fixedBytes(16, 0x01));
    bodyWriter.putU64(Tag::Caps, kCapH264Dec);
    const Bytes bodyNoProof = bodyWriter.bytes();

    auto clientProof = pairProof(ByteView(psk), ByteView(transcript),
                                 MessageType::PairConfirm, ByteView(bodyNoProof), true);
    auto serverProof = pairProof(ByteView(psk), ByteView(transcript),
                                 MessageType::PairConfirm, ByteView(bodyNoProof), false);
    LST_CHECK(clientProof.ok() && serverProof.ok());
    LST_EQ(clientProof.value().size(), static_cast<std::size_t>(32));
    // 角色与消息类型都必须进入 HMAC
    LST_CHECK(!constantTimeEquals(ByteView(clientProof.value()), ByteView(serverProof.value())));
    auto otherType = pairProof(ByteView(psk), ByteView(transcript), MessageType::PairResult,
                               ByteView(bodyNoProof), true);
    LST_CHECK(!constantTimeEquals(ByteView(clientProof.value()), ByteView(otherType.value())));

    // 完整 body = bodyNoProof + proof 字段；剔除后重算必须一致
    TlvWriter withProofWriter;
    withProofWriter.putContainer(Tag::Proof, ByteView(clientProof.value()));
    Bytes bodyWithProof = bodyNoProof;
    writeBytes(bodyWithProof, withProofWriter.bytes());
    auto fromBody = pairProofFromBody(ByteView(psk), ByteView(transcript),
                                      MessageType::PairConfirm, ByteView(bodyWithProof), true);
    LST_CHECK(fromBody.ok());
    LST_BYTES_EQ(fromBody.value(), clientProof.value());

    // proof 字节不同 → bodyNoProof 不同 → proof 不同
    TlvWriter otherBody;
    otherBody.putBytes(Tag::DeviceId, fixedBytes(16, 0x02));
    otherBody.putU64(Tag::Caps, kCapH264Dec);
    auto flipped = pairProof(ByteView(psk), ByteView(transcript), MessageType::PairConfirm,
                             ByteView(otherBody.bytes()), true);
    LST_CHECK(!constantTimeEquals(ByteView(clientProof.value()), ByteView(flipped.value())));

    const Bytes deviceId = fixedBytes(16, 0x20);
    auto auth = authProof(ByteView(psk), ByteView(deviceId), ByteView(fixedBytes(16, 0x01)),
                          ByteView(fixedBytes(16, 0x02)));
    LST_CHECK(auth.ok());
    LST_EQ(auth.value().size(), static_cast<std::size_t>(32));
    auto authOther = authProof(ByteView(psk), ByteView(deviceId), ByteView(fixedBytes(16, 0x01)),
                               ByteView(fixedBytes(16, 0x03)));
    LST_CHECK(authOther.ok());
    LST_CHECK(!constantTimeEquals(ByteView(auth.value()), ByteView(authOther.value())));
}

LST_TEST(handshake_sealer_opener_roundtrip) {
    const Bytes key = fixedBytes(32, 0x0F);
    const Bytes salt = Bytes{1, 2, 3, 4};

    ControlSealer sealer{ByteView(key), ByteView(salt)};
    ControlOpener opener;
    opener.setEpoch(ByteView(key), ByteView(salt));

    TlvWriter writer;
    writer.putU16(Tag::SessionId, 7);
    const Bytes body = writer.bytes();

    auto sealed = sealer.seal(MessageType::AuthOk, ByteView(body));
    LST_CHECK(sealed.ok());
    LST_EQ(sealer.nextSeq(), 2u);

    auto opened = opener.open(ByteView(sealed.value()));
    LST_CHECK(opened.ok());
    LST_EQ(static_cast<int>(opened.value().header.type),
           static_cast<int>(MessageType::AuthOk));
    LST_EQ(opened.value().header.seq, 1u);
    LST_CHECK(opened.value().header.encrypted());
    LST_BYTES_EQ(opened.value().body, body);

    // 第二条 seq=2
    auto sealed2 = sealer.seal(MessageType::Ping, ByteView(body));
    LST_CHECK(sealed2.ok());
    LST_EQ(sealer.nextSeq(), 3u);
    auto opened2 = opener.open(ByteView(sealed2.value()));
    LST_CHECK(opened2.ok());
    LST_EQ(opened2.value().header.seq, 2u);

    // 明文类型不能走加密路径
    LST_STATUS(sealer.seal(MessageType::Hello, ByteView(body)).status(), Status::Unsupported);
}

LST_TEST(handshake_replay_and_tamper_detection) {
    const Bytes key = fixedBytes(32, 0x1F);
    const Bytes salt = Bytes{9, 8, 7, 6};
    ControlSealer sealer{ByteView(key), ByteView(salt)};
    ControlOpener opener;
    opener.setEpoch(ByteView(key), ByteView(salt));

    TlvWriter writer;
    writer.putU8(Tag::Quality, 3);
    const Bytes body = writer.bytes();

    auto first = sealer.seal(MessageType::StreamConfig, ByteView(body)).value();
    auto second = sealer.seal(MessageType::StreamConfig, ByteView(body)).value();
    auto third = sealer.seal(MessageType::StreamConfig, ByteView(body)).value();

    // 重放第一帧
    LST_CHECK(opener.open(ByteView(first)).ok());
    LST_STATUS(opener.open(ByteView(first)).status(), Status::Replay);

    // 乱序：先第三帧再第二帧，都应接受
    LST_CHECK(opener.open(ByteView(third)).ok());
    LST_CHECK(opener.open(ByteView(second)).ok());
    // 再重放第二帧
    LST_STATUS(opener.open(ByteView(second)).status(), Status::Replay);

    // 篡改密文 → AuthFailed
    Bytes tampered = sealer.seal(MessageType::StreamConfig, ByteView(body)).value();
    tampered[20] ^= 0x01;
    LST_STATUS(opener.open(ByteView(tampered)).status(), Status::AuthFailed);

    // 错误密钥 → AuthFailed
    ControlOpener wrongKey;
    wrongKey.setEpoch(ByteView(fixedBytes(32, 0x2F)), ByteView(salt));
    auto fresh = sealer.seal(MessageType::StreamConfig, ByteView(body)).value();
    LST_STATUS(wrongKey.open(ByteView(fresh)).status(), Status::AuthFailed);

    // bodyLen 与实际长度不符 → BadLength
    Bytes truncated = fresh;
    truncated.pop_back();
    LST_STATUS(opener.open(ByteView(truncated)).status(), Status::BadLength);
}

LST_TEST(handshake_plaintext_frames) {
    const Bytes helloBody = Bytes{0x01, 0x00, 0x02, 0x00, 0x01, 0x00};
    ControlSealer sealer;
    auto frame = sealer.sealPlaintext(MessageType::Hello, ByteView(helloBody));
    LST_CHECK(frame.ok());

    ControlOpener opener;
    auto opened = opener.open(ByteView(frame.value()));
    LST_CHECK(opened.ok());
    LST_EQ(static_cast<int>(opened.value().header.type), static_cast<int>(MessageType::Hello));
    LST_CHECK(!opened.value().header.encrypted());
    LST_BYTES_EQ(opened.value().body, helloBody);

    // 非明文类型不允许明文传输
    auto bad = sealer.sealPlaintext(MessageType::AuthReq, ByteView(helloBody));
    LST_CHECK(bad.ok());  // 编码层允许（兼容早期 AUTH_FAIL），但打开时必须拒绝
    LST_STATUS(opener.open(ByteView(bad.value())).status(), Status::Unsupported);
}

LST_TEST(handshake_epoch_reset) {
    const Bytes keyA = fixedBytes(32, 0x31);
    const Bytes keyB = fixedBytes(32, 0x32);
    const Bytes salt = Bytes{5, 5, 5, 5};
    ControlSealer sealer{ByteView(keyA), ByteView(salt)};
    ControlOpener opener;
    opener.setEpoch(ByteView(keyA), ByteView(salt));

    const Bytes body = Bytes{0x20, 0x00, 0x01, 0x00, 0x02};
    LST_CHECK(opener.open(ByteView(sealer.seal(MessageType::StreamConfig, ByteView(body)).value())).ok());

    // 换 epoch：新密钥的 seq 从 1 重新开始，旧窗口必须被清空
    sealer.resetEpoch(ByteView(keyB), ByteView(salt));
    opener.setEpoch(ByteView(keyB), ByteView(salt));
    LST_EQ(sealer.nextSeq(), 1u);
    LST_CHECK(opener.open(ByteView(sealer.seal(MessageType::StreamConfig, ByteView(body)).value())).ok());

    // 旧密钥的帧：现有 opener 的重放窗口已经记录过 seq=1，因此先命中 Replay；
    // 用全新 opener 才能观察到"用错密钥解密失败"（AuthFailed）。
    ControlSealer oldSealer{ByteView(keyA), ByteView(salt)};
    auto oldFrame = oldSealer.seal(MessageType::StreamConfig, ByteView(body));
    LST_CHECK(oldFrame.ok());
    LST_STATUS(opener.open(ByteView(oldFrame.value())).status(), Status::Replay);

    ControlOpener freshOpener;
    freshOpener.setEpoch(ByteView(keyB), ByteView(salt));
    LST_STATUS(freshOpener.open(ByteView(oldFrame.value())).status(), Status::AuthFailed);
}
