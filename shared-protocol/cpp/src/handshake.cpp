// LanScreen 协议库 — 握手派生与控制面加密封装实现
#include "lsc/protocol/handshake.h"

#include <algorithm>
#include <cstdio>
#include <string_view>

#include "lsc/protocol/codec.h"
#include "lsc/protocol/crypto.h"
#include "lsc/protocol/tlv.h"

namespace lsc::protocol {

namespace {

Result<Bytes> derive(ByteView ikm, ByteView salt, std::string_view info, std::size_t length) {
    Bytes out = crypto::hkdfSha256(
        ikm, salt, ByteView(reinterpret_cast<const std::uint8_t *>(info.data()), info.size()),
        length);
    if (out.size() != length) return Status::CryptoFailed;
    return out;
}

bool validPub(ByteView pub) { return pub.size() == 65 && pub[0] == 0x04; }
bool validId(ByteView id) { return id.size() == 16; }
bool validNonce(ByteView nonce) { return nonce.size() == 16; }

}  // namespace

// ---------- transcript ----------

Result<Bytes> buildTranscript(const HandshakeInputs &inputs) {
    if (!validId(inputs.serverId) || !validId(inputs.deviceId)) return Status::OutOfRange;
    if (!validPub(inputs.serverIdentityPub) || !validPub(inputs.deviceIdentityPub))
        return Status::OutOfRange;
    if (!validPub(inputs.serverEphPub) || !validPub(inputs.deviceEphPub)) return Status::OutOfRange;
    if (!validNonce(inputs.serverNonce) || !validNonce(inputs.deviceNonce)) return Status::OutOfRange;
    if (!isValidPairingPolicy(static_cast<std::uint8_t>(inputs.policy))) return Status::OutOfRange;

    Bytes input;
    input.reserve(338);
    static constexpr char kLabel[] = "LanScreen/1";  // 11 B，无 NUL
    writeString(input, std::string_view(kLabel, sizeof(kLabel) - 1));
    writeU16(input, inputs.proto);
    writeBytes(input, inputs.serverId);
    writeBytes(input, inputs.deviceId);
    writeBytes(input, inputs.serverIdentityPub);
    writeBytes(input, inputs.deviceIdentityPub);
    writeBytes(input, inputs.serverEphPub);
    writeBytes(input, inputs.deviceEphPub);
    writeBytes(input, inputs.serverNonce);
    writeBytes(input, inputs.deviceNonce);
    writeU8(input, static_cast<std::uint8_t>(inputs.policy));

    Bytes transcript = crypto::sha256(input);
    secureZero(input);
    if (transcript.size() != crypto::kSha256Size) return Status::CryptoFailed;
    return transcript;
}

Result<std::string> sixDigitCode(ByteView transcript) {
    if (transcript.size() < 4) return Status::OutOfRange;
    const std::uint32_t value = (static_cast<std::uint32_t>(transcript[0]) << 24) |
                                (static_cast<std::uint32_t>(transcript[1]) << 16) |
                                (static_cast<std::uint32_t>(transcript[2]) << 8) |
                                static_cast<std::uint32_t>(transcript[3]);
    char buffer[8] = {0};
    std::snprintf(buffer, sizeof(buffer), "%06u", static_cast<unsigned>(value % 1000000u));
    return std::string(buffer);
}

// ---------- PSK ----------

Result<Bytes> pairingSecret(ByteView shared, ByteView transcript) {
    if (shared.size() != 32 || transcript.size() != 32) return Status::OutOfRange;
    return derive(shared, transcript, "LanScreen-PSK-v1", 32);
}

Result<Bytes> combinePsk(ByteView storedPsk, ByteView pairingSecretValue, ByteView transcript) {
    if (storedPsk.size() != 32 || pairingSecretValue.size() != 32 || transcript.size() != 32)
        return Status::OutOfRange;
    Bytes ikm;
    ikm.reserve(64);
    writeBytes(ikm, storedPsk);
    writeBytes(ikm, pairingSecretValue);
    Result<Bytes> out = derive(ikm, transcript, "LanScreen-PSK-Combine-v1", 32);
    secureZero(ikm);
    return out;
}

// ---------- 配对密钥 / 会话密钥 ----------

Result<PairKeys> derivePairKeys(ByteView psk, ByteView transcript) {
    if (psk.size() != 32 || transcript.size() != 32) return Status::OutOfRange;
    auto material = derive(psk, transcript, "LanScreen-Pair-v1", 72);
    if (!material.ok()) return material.status();
    const Bytes &m = material.value();
    PairKeys keys;
    keys.keyC2S.assign(m.begin(), m.begin() + 32);
    keys.keyS2C.assign(m.begin() + 32, m.begin() + 64);
    std::copy(m.begin() + 64, m.begin() + 68, keys.saltC2S.begin());
    std::copy(m.begin() + 68, m.begin() + 72, keys.saltS2C.begin());
    return keys;
}

Result<SessionKeys> deriveSessionKeys(ByteView psk, ByteView nonceC, ByteView nonceS,
                                      std::uint16_t protoVersion) {
    if (psk.size() != 32 || !validNonce(nonceC) || !validNonce(nonceS)) return Status::OutOfRange;
    if (protoVersion == 0) return Status::OutOfRange;
    Bytes salt;
    salt.reserve(32);
    writeBytes(salt, nonceC);
    writeBytes(salt, nonceS);
    const bool v2 = protoVersion >= 2;
    auto material = v2 ? derive(psk, salt, "LanScreen-Session-v2", 208)
                       : derive(psk, salt, "LanScreen-Session-v1", 144);
    secureZero(salt);
    if (!material.ok()) return material.status();
    const Bytes &m = material.value();
    SessionKeys keys;
    keys.ctrlKeyC2S.assign(m.begin(), m.begin() + 32);
    keys.ctrlKeyS2C.assign(m.begin() + 32, m.begin() + 64);
    keys.videoKey.assign(m.begin() + 64, m.begin() + 96);
    keys.audioKey.assign(m.begin() + 96, m.begin() + 128);
    std::copy(m.begin() + 128, m.begin() + 132, keys.ctrlSaltC2S.begin());
    std::copy(m.begin() + 132, m.begin() + 136, keys.ctrlSaltS2C.begin());
    std::copy(m.begin() + 136, m.begin() + 140, keys.videoSalt.begin());
    std::copy(m.begin() + 140, m.begin() + 144, keys.audioSalt.begin());
    if (v2) {
        keys.fecKey.assign(m.begin() + 144, m.begin() + 176);
        keys.fecSalt.assign(m.begin() + 176, m.begin() + 180);
    }
    return keys;
}

// ---------- proof ----------

Result<Bytes> pairProof(ByteView psk, ByteView transcript, MessageType type,
                         ByteView bodyNoProof, bool client) {
    if (psk.size() != 32 || transcript.size() != 32) return Status::OutOfRange;
    if (type != MessageType::PairConfirm && type != MessageType::PairResult)
        return Status::OutOfRange;
    if (bodyNoProof.size() > 0xFFFF) return Status::OutOfRange;

    Bytes input;
    input.reserve(16 + 32 + 1 + 2 + bodyNoProof.size());
    const std::string_view label = client ? "LSPAIR1/client" : "LSPAIR1/server";
    writeString(input, label);
    writeBytes(input, transcript);
    writeU8(input, static_cast<std::uint8_t>(type));
    writeU16(input, static_cast<std::uint16_t>(bodyNoProof.size()));
    writeBytes(input, bodyNoProof);

    Bytes proof = crypto::hmacSha256(psk, input);
    secureZero(input);
    if (proof.size() != crypto::kHmacSha256Size) return Status::CryptoFailed;
    return proof;
}

Result<Bytes> pairProofFromBody(ByteView psk, ByteView transcript, MessageType type,
                                ByteView bodyWithProof, bool client) {
    auto stripped = stripTlv(bodyWithProof, Tag::Proof);
    if (!stripped) return Status::MissingField;
    return pairProof(psk, transcript, type, ByteView(*stripped), client);
}

Result<Bytes> authProof(ByteView psk, ByteView deviceId, ByteView nonceC2, ByteView nonceS) {
    if (psk.size() != 32 || !validId(deviceId) || !validNonce(nonceC2) || !validNonce(nonceS))
        return Status::OutOfRange;
    Bytes input;
    input.reserve(7 + 16 + 16 + 16);
    static constexpr char kLabel[] = "LSAUTH1";
    writeString(input, std::string_view(kLabel, sizeof(kLabel) - 1));
    writeBytes(input, deviceId);
    writeBytes(input, nonceC2);
    writeBytes(input, nonceS);
    Bytes proof = crypto::hmacSha256(psk, input);
    secureZero(input);
    if (proof.size() != crypto::kHmacSha256Size) return Status::CryptoFailed;
    return proof;
}

// ---------- ControlSealer ----------

ControlSealer::ControlSealer(ByteView key, ByteView salt4) { (void)resetEpoch(key, salt4); }

bool ControlSealer::resetEpoch(ByteView key, ByteView salt4) {
    if (key.size() != crypto::kAes256KeySize || salt4.size() != 4) return false;
    key_.assign(key.begin(), key.end());
    std::copy(salt4.begin(), salt4.end(), salt_.begin());
    seq_ = 1;
    return true;
}

void ControlSealer::setVersion(std::uint8_t version) noexcept {
    if (version == kProtocolVersion || version == kProtocolVersionV2) version_ = version;
}

Result<Bytes> ControlSealer::seal(MessageType type, ByteView plaintextBody, std::uint16_t status,
                                  std::uint8_t extraFlags) {
    if (key_.empty()) return Status::Internal;
    if (type == MessageType::Hello || type == MessageType::HelloAck)
        return Status::Unsupported;  // 明文类型不应该走加密路径
    if (plaintextBody.size() + kGcmTagSize > kMaxControlBody) return Status::BadLength;
    if (seq_ == 0xFFFFFFFFu) return Status::OutOfRange;  // 回绕前必须重新握手

    ControlHeader header;
    header.version = version_;
    header.type = static_cast<std::uint8_t>(type);
    header.bodyLen = static_cast<std::uint32_t>(plaintextBody.size() + kGcmTagSize);
    header.seq = seq_;
    header.flags = static_cast<std::uint8_t>(kFlagEncrypted | (extraFlags & ~kFlagEncrypted));
    header.status = status;

    const Bytes headerBytes = header.encode();
    Bytes nonce;
    nonce.reserve(kNonceSize);
    writeBytes(nonce, ByteView(salt_.data(), salt_.size()));
    writeU64(nonce, static_cast<std::uint64_t>(seq_));

    auto aead = crypto::aesGcmEncrypt(ByteView(key_), nonce, headerBytes, plaintextBody);
    if (!aead.ok()) return aead.status();

    Bytes out;
    out.reserve(headerBytes.size() + aead.value().ciphertext.size() + aead.value().tag.size());
    out.insert(out.end(), headerBytes.begin(), headerBytes.end());
    out.insert(out.end(), aead.value().ciphertext.begin(), aead.value().ciphertext.end());
    out.insert(out.end(), aead.value().tag.begin(), aead.value().tag.end());
    ++seq_;
    return out;
}

Result<Bytes> ControlSealer::sealPlaintext(MessageType type, ByteView body, std::uint16_t status,
                                           std::uint8_t flags) {
    ControlHeader header;
    // HELLO/HELLO_ACK 帧头版本必须恒为 1，旧端才能解析（版本通过 TLV 协商）。
    header.version = (type == MessageType::Hello || type == MessageType::HelloAck)
                         ? kProtocolVersion
                         : version_;
    header.type = static_cast<std::uint8_t>(type);
    header.bodyLen = static_cast<std::uint32_t>(body.size());
    header.seq = 0;
    header.flags = static_cast<std::uint8_t>(flags & ~kFlagEncrypted);
    header.status = status;
    Bytes out = header.encode();
    writeBytes(out, body);
    return out;
}

// ---------- ControlOpener ----------

void ControlOpener::setEpoch(ByteView key, ByteView salt4) {
    if (key.size() != crypto::kAes256KeySize || salt4.size() != 4) return;
    key_.assign(key.begin(), key.end());
    std::copy(salt4.begin(), salt4.end(), salt_.begin());
    window_.reset();
}

void ControlOpener::clearEpoch() {
    secureZero(key_);
    key_.clear();
    window_.reset();
}

bool ControlOpener::ReplayWindow::check(std::uint32_t seq) const {
    if (!any) return true;
    if (seq > highest) return true;
    const std::uint32_t distance = highest - seq;
    if (distance >= 64) return false;
    return (bits & (1ull << distance)) == 0;
}

void ControlOpener::ReplayWindow::commit(std::uint32_t seq) {
    if (!any) {
        any = true;
        highest = seq;
        bits = 1;
        return;
    }
    if (seq > highest) {
        const std::uint32_t distance = seq - highest;
        bits = distance >= 64 ? 1 : ((bits << distance) | 1ull);
        highest = seq;
        return;
    }
    bits |= (1ull << (highest - seq));
}

void ControlOpener::ReplayWindow::reset() {
    highest = 0;
    bits = 0;
    any = false;
}

Result<OpenedControl> ControlOpener::open(ByteView frame) {
    if (frame.size() < kControlHeaderSize) return Status::Truncated;
    auto header = ControlHeader::decode(frame);
    if (!header.ok()) return header.status();

    const ControlHeader h = header.value();
    if (h.bodyLen > kMaxControlBody) return Status::BadLength;
    if (frame.size() != kControlHeaderSize + h.bodyLen) return Status::BadLength;

    OpenedControl opened;
    opened.header = h;
    const ByteView body = frame.subspan(kControlHeaderSize);

    if (!h.encrypted()) {
        if (!isPlaintextMessage(static_cast<MessageType>(h.type))) return Status::Unsupported;
        opened.body.assign(body.begin(), body.end());
        return opened;
    }

    if (key_.empty()) return Status::AuthFailed;
    if (h.bodyLen < kGcmTagSize) return Status::BadLength;
    if (!window_.check(h.seq)) return Status::Replay;

    const ByteView ciphertext = body.first(body.size() - kGcmTagSize);
    const ByteView tag = body.subspan(body.size() - kGcmTagSize);

    Bytes nonce;
    nonce.reserve(kNonceSize);
    writeBytes(nonce, ByteView(salt_.data(), salt_.size()));
    writeU64(nonce, static_cast<std::uint64_t>(h.seq));

    auto plaintext =
        crypto::aesGcmDecrypt(ByteView(key_), nonce, frame.first(kControlHeaderSize),
                              ciphertext, tag);
    if (!plaintext.ok()) return plaintext.status();

    // 解密成功后校验 TLV 结构，失败视为畸形消息。
    TlvReader tlv(ByteView(plaintext.value()));
    if (!tlv.ok()) return tlv.status();

    window_.commit(h.seq);
    opened.body = plaintext.take();
    return opened;
}

}  // namespace lsc::protocol
