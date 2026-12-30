#pragma once
// LanScreen 密码学原语（Windows CNG / BCrypt 封装）
//
// 严格按架构 §7.2 使用标准原语：
//   - 长期身份密钥：ECDSA-P256-SHA256（签名 transcript）
//   - 每连接临时密钥：ECDH-P256（前向保密）
//   - 密钥派生：HKDF-SHA256
//   - 消息机密性/完整性：AES-256-GCM
//   - PSK 本地存储：DPAPI（CurrentUser）
// 不发明自定义算法；所有长度/编码约定与 shared-protocol/spec 保持一致。

#include <QByteArray>
#include <QString>
#include <memory>

namespace lsc::crypto {

// ---------------------------------------------------------------- 随机与散列
QByteArray randomBytes(int n);
QByteArray sha256(const QByteArray& data);
QByteArray hmacSha256(const QByteArray& key, const QByteArray& data);
// RFC 5869 HKDF-SHA256；salt/info 可为空。
QByteArray hkdfSha256(const QByteArray& ikm, const QByteArray& salt, const QByteArray& info,
                      int length);

bool constantTimeEquals(const QByteArray& a, const QByteArray& b);

// ---------------------------------------------------------------- AES-256-GCM
// 一个对象持有一个密钥句柄，可并发用于不同 nonce（每包独立 nonce）。
class AesGcm {
public:
    AesGcm() = default;
    explicit AesGcm(const QByteArray& key32);
    bool isValid() const { return m_impl != nullptr; }
    bool setKey(const QByteArray& key32);
    QByteArray key() const;

    // 返回 密文||16B tag；失败返回空并置 ok=false。
    QByteArray seal(const QByteArray& nonce12, const QByteArray& aad, const QByteArray& plain,
                    bool* ok = nullptr) const;
    bool open(const QByteArray& nonce12, const QByteArray& aad, const QByteArray& sealed,
              QByteArray* plain) const;

private:
    struct Impl;
    std::shared_ptr<Impl> m_impl;
};

// ---------------------------------------------------------------- ECDH-P256
class EcdhKey {
public:
    EcdhKey() = default;
    static EcdhKey generate();
    static EcdhKey fromPublicKey(const QByteArray& pub65);  // 用对方公钥导入
    // 用私有标量 d（32B 大端）+ 对应公钥点恢复密钥对（共享 vectors 复核大端约定用）。
    static EcdhKey fromPrivateScalar(const QByteArray& d32, const QByteArray& pub65);

    bool isValid() const { return m_impl != nullptr; }
    bool hasPrivate() const;
    QByteArray publicKey() const;                        // 65B 0x04||X||Y（大端）
    QByteArray deriveShared(const EcdhKey& peer) const;  // 32B，x 坐标大端

private:
    struct Impl;
    std::shared_ptr<Impl> m_impl;
};

// ---------------------------------------------------------------- ECDSA-P256
class EcdsaKey {
public:
    EcdsaKey() = default;
    static EcdsaKey generate();
    static EcdsaKey fromPrivateBlob(const QByteArray& blob);  // BCRYPT_ECCPRIVATE_BLOB
    static EcdsaKey fromPublicKey(const QByteArray& pub65);

    bool isValid() const { return m_impl != nullptr; }
    bool hasPrivate() const;
    QByteArray publicKey() const;      // 65B
    QByteArray privateBlob() const;    // 供 DPAPI 加密后持久化
    QByteArray sign(const QByteArray& message) const;          // ECDSA-P256-SHA256，输出 64B r||s（大端）
    static bool verify(const QByteArray& pub65, const QByteArray& message,
                       const QByteArray& sig64);

private:
    struct Impl;
    std::shared_ptr<Impl> m_impl;
};

// ---------------------------------------------------------------- DPAPI
class Dpapi {
public:
    static QByteArray protect(const QByteArray& data, const QByteArray& entropy = {});
    static QByteArray unprotect(const QByteArray& data, const QByteArray& entropy = {});
};

// ---------------------------------------------------------------- 会话密钥布局
// 与架构 §7.2 一致：
//   V1（protoVersion=1，默认）：session = HKDF(psk, nonceC2||nonceS, "LanScreen-Session-v1", 144)
//   V2（protoVersion>=2）：     session = HKDF(psk, nonceC2||nonceS, "LanScreen-Session-v2", 208)
//     前 144B 布局不变；新增 [144,176) fecKey、[176,180) fecSalt（契约 §1/§6.5）。
struct SessionKeyMaterial {
    QByteArray ctrlKeyC2S;  // 32
    QByteArray ctrlKeyS2C;  // 32
    QByteArray videoKey;    // 32
    QByteArray audioKey;    // 32
    QByteArray ctrlSaltC2S; // 4
    QByteArray ctrlSaltS2C; // 4
    QByteArray videoSalt;   // 4
    QByteArray audioSalt;   // 4
    QByteArray fecKey;      // 32（V2；V1 为空）
    QByteArray fecSalt;     // 4（V2；V1 为空）

    // protoVersion 默认 1：现有调用与 V1 向量逐字节不变。
    static SessionKeyMaterial derive(const QByteArray& psk, const QByteArray& nonceC2,
                                     const QByteArray& nonceS, quint16 protoVersion = 1);
};

// 配对密钥布局：pair = HKDF(psk, transcript, "LanScreen-Pair-v1", 72)
struct PairKeyMaterial {
    QByteArray keyC2S, keyS2C, saltC2S, saltS2C;
    static PairKeyMaterial derive(const QByteArray& psk, const QByteArray& transcript);
};

// nonce = 4B salt || u64(seq) 小端
QByteArray makeNonce(const QByteArray& salt4, quint64 seq);

}  // namespace lsc::crypto
