// LanScreen 协议库 — 配对/认证握手与控制面加密封装（spec/protocol.md §6、§3）
#pragma once

#include <array>
#include <cstdint>
#include <string>

#include "lsc/protocol/bytes.h"
#include "lsc/protocol/types.h"

namespace lsc::protocol {

struct HandshakeInputs {
    std::uint16_t proto = kProtocolVersion;
    Bytes serverId;           // 16 B
    Bytes deviceId;           // 16 B
    Bytes serverIdentityPub;  // 65 B
    Bytes deviceIdentityPub;  // 65 B
    Bytes serverEphPub;       // 65 B
    Bytes deviceEphPub;       // 65 B
    Bytes serverNonce;        // 16 B
    Bytes deviceNonce;        // 16 B
    PairingPolicy policy = PairingPolicy::Sas;
};

// transcript = SHA-256("LanScreen/1" || proto u16 || ... || policy u8)，见规范 §6.2。
Result<Bytes> buildTranscript(const HandshakeInputs &inputs);

// 6 位码（SAS 显示 / PIN 比对），code 永不上网。
Result<std::string> sixDigitCode(ByteView transcript);

// 首次配对：HKDF(shared, transcript, "LanScreen-PSK-v1", 32)。
Result<Bytes> pairingSecret(ByteView shared, ByteView transcript);

// 已配对：HKDF(stored_psk || pairing_secret, transcript, "LanScreen-PSK-Combine-v1", 32)。
Result<Bytes> combinePsk(ByteView storedPsk, ByteView pairingSecret, ByteView transcript);

struct PairKeys {
    Bytes keyC2S;
    Bytes keyS2C;
    std::array<std::uint8_t, 4> saltC2S{};
    std::array<std::uint8_t, 4> saltS2C{};
};

Result<PairKeys> derivePairKeys(ByteView psk, ByteView transcript);

struct SessionKeys {
    Bytes ctrlKeyC2S;
    Bytes ctrlKeyS2C;
    Bytes videoKey;
    Bytes audioKey;
    std::array<std::uint8_t, 4> ctrlSaltC2S{};
    std::array<std::uint8_t, 4> ctrlSaltS2C{};
    std::array<std::uint8_t, 4> videoSalt{};
    std::array<std::uint8_t, 4> audioSalt{};
    Bytes fecKey;   // 仅 V2（[144,176)）；V1 为空
    Bytes fecSalt;  // 仅 V2（[176,180)）；V1 为空
};

// salt = nonceC || nonceS（AUTH 为 nonceC2||nonceS；RESUME 为 nonceC3||nonceS2）。
// protoVersion >= 2 时用 "LanScreen-Session-v2" 派生 208B（前 144B 布局同 V1）。
Result<SessionKeys> deriveSessionKeys(ByteView psk, ByteView nonceC, ByteView nonceS,
                                      std::uint16_t protoVersion = 1);

// proofC/proofS：type 为 0x03/0x04，client 决定 "LSPAIR1/client" 或 "/server"。
Result<Bytes> pairProof(ByteView psk, ByteView transcript, MessageType type,
                         ByteView bodyNoProof, bool client);

// 便捷：从完整 body 中剔除 0x000F 后计算 proof。
Result<Bytes> pairProofFromBody(ByteView psk, ByteView transcript, MessageType type,
                                ByteView bodyWithProof, bool client);

// proofAuth = HMAC(psk, "LSAUTH1" || device_id || nonceC2 || nonceS)。
Result<Bytes> authProof(ByteView psk, ByteView deviceId, ByteView nonceC2, ByteView nonceS);

// ---------- 控制面加密封装 ----------

// 发送方向：维护 seq（每个密钥 epoch 从 1 开始）。
class ControlSealer {
public:
    ControlSealer() = default;
    ControlSealer(ByteView key, ByteView salt4);

    // 返回 false 表示 key/salt 长度非法（fail-fast、调用方可观测），不静默沿用旧密钥。
    bool resetEpoch(ByteView key, ByteView salt4);
    bool hasKey() const noexcept { return !key_.empty(); }
    std::uint32_t nextSeq() const noexcept { return seq_; }

    // 控制帧头 version（默认 1；V2 会话设为 2）。HELLO/HELLO_ACK 明文帧恒为 1。
    void setVersion(std::uint8_t version) noexcept;
    std::uint8_t version() const noexcept { return version_; }

    // 加密并组帧：bodyLen = plaintext.size() + 16。
    Result<Bytes> seal(MessageType type, ByteView plaintextBody, std::uint16_t status = 0,
                       std::uint8_t extraFlags = 0);

    // 明文帧（仅 HELLO / HELLO_ACK / 早期 AUTH_FAIL）。
    Result<Bytes> sealPlaintext(MessageType type, ByteView body, std::uint16_t status = 0,
                                std::uint8_t flags = 0);

private:
    Bytes key_;
    std::array<std::uint8_t, 4> salt_{};
    std::uint32_t seq_ = 1;
    std::uint8_t version_ = kProtocolVersion;
};

struct OpenedControl {
    ControlHeader header;
    Bytes body;
};

// 接收方向：校验头、重放窗口 64、GCM 解密。
class ControlOpener {
public:
    ControlOpener() = default;

    void setEpoch(ByteView key, ByteView salt4);  // 新密钥 → 清空重放窗口
    void clearEpoch();
    bool hasKey() const noexcept { return !key_.empty(); }

    Result<OpenedControl> open(ByteView frame);

private:
    struct ReplayWindow {
        std::uint32_t highest = 0;
        std::uint64_t bits = 0;
        bool any = false;
        // 先只读检查（避免伪造包推进窗口），解密成功后再 commit。
        bool check(std::uint32_t seq) const;
        void commit(std::uint32_t seq);
        void reset();
    };

    Bytes key_;
    std::array<std::uint8_t, 4> salt_{};
    ReplayWindow window_;
};

}  // namespace lsc::protocol
