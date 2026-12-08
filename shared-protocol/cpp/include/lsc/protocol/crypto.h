// LanScreen 协议库 — 密码学套件（Windows CNG/BCrypt 实现）
//
// 只使用标准原语：SHA-256、HMAC-SHA256、HKDF-SHA256（RFC 5869）、
// P-256 ECDH / ECDSA、AES-256-GCM、CSPRNG。
// 实测约束（spec/protocol.md §2.1）：
//   * CNG 的 ECDH RAW_SECRET 为小端，返回前已反转为标准大端；
//   * CNG 的 ECDSA 签名是 64 B r||s（P1363），与 Kotlin/JCA 的 DER 互转。
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>

#include "lsc/protocol/bytes.h"

namespace lsc::protocol::crypto {

inline constexpr std::size_t kSha256Size = 32;
inline constexpr std::size_t kHmacSha256Size = 32;
inline constexpr std::size_t kP256PublicKeySize = 65;
inline constexpr std::size_t kP256PrivateRawSize = 32;
inline constexpr std::size_t kP256SignatureSize = 64;
inline constexpr std::size_t kAes256KeySize = 32;
inline constexpr std::size_t kMaxHkdfLength = 255 * kSha256Size;

// CSPRNG（BCryptGenRandom，系统首选 RNG）。
Bytes randomBytes(std::size_t n);

Bytes sha256(ByteView data);
Bytes hmacSha256(ByteView key, ByteView data);

// RFC 5869 HKDF-SHA256。salt 为空时按规范使用 32 字节零盐。
Bytes hkdfSha256(ByteView ikm, ByteView salt, ByteView info, std::size_t length);

// 常量时间比较（长度不同直接失败，但长度本身不是秘密）。
bool constantTimeEquals(ByteView a, ByteView b);

// 常量时间比较前 n 字节（用于 8 字节 HMAC 截断）。
bool constantTimeEqualsPrefix(ByteView a, ByteView b, std::size_t n);

struct AeadResult {
    Bytes ciphertext;
    Bytes tag;
};

// AES-256-GCM：key 32 B、nonce 12 B、tag 16 B。
Result<AeadResult> aesGcmEncrypt(ByteView key, ByteView nonce, ByteView aad, ByteView plaintext);
Result<Bytes> aesGcmDecrypt(ByteView key, ByteView nonce, ByteView aad, ByteView ciphertext,
                            ByteView tag);

// 临时 ECDH 密钥对（P-256）。
class EcdhKeyPair {
public:
    EcdhKeyPair();
    ~EcdhKeyPair();
    EcdhKeyPair(const EcdhKeyPair &) = delete;
    EcdhKeyPair &operator=(const EcdhKeyPair &) = delete;
    EcdhKeyPair(EcdhKeyPair &&) noexcept;
    EcdhKeyPair &operator=(EcdhKeyPair &&) noexcept;

    static Result<EcdhKeyPair> generate();
    // 从持久化的 d(32B 大端) + 公钥(65B) 恢复（仅用于测试/密钥导入）。
    static Result<EcdhKeyPair> fromPrivate(ByteView privateRaw, ByteView publicKey);

    Bytes publicKey() const;    // 65 B 非压缩点
    Bytes privateRaw() const;   // 32 B 大端 d

    // 与对端公钥做 ECDH，返回 32 B 大端 X 坐标。
    Result<Bytes> agree(ByteView peerPublic) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// 长期身份密钥（P-256 ECDSA）。
class EcdsaKeyPair {
public:
    EcdsaKeyPair();
    ~EcdsaKeyPair();
    EcdsaKeyPair(const EcdsaKeyPair &) = delete;
    EcdsaKeyPair &operator=(const EcdsaKeyPair &) = delete;
    EcdsaKeyPair(EcdsaKeyPair &&) noexcept;
    EcdsaKeyPair &operator=(EcdsaKeyPair &&) noexcept;

    static Result<EcdsaKeyPair> generate();
    static Result<EcdsaKeyPair> fromPrivate(ByteView privateRaw, ByteView publicKey);

    Bytes publicKey() const;
    Bytes privateRaw() const;

    // 对 message 做 SHA-256 后签名，输出 64 B r||s。
    Result<Bytes> sign(ByteView message) const;

    // 用对端 65 B 公钥验证 message 的 64 B 签名。
    static Result<bool> verify(ByteView publicKey, ByteView message, ByteView signature);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// 由公钥计算指纹：SHA-256(identity_pub)。
inline Bytes fingerprintOf(ByteView publicKey) { return sha256(publicKey); }

}  // namespace lsc::protocol::crypto
