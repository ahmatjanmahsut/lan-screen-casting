// LanScreen 协议库 — 密码学实现（Windows CNG/BCrypt）
//
// 本文件只有 Windows 实现；如需其它平台，实现同一 crypto.h 接口即可。
// 关键实测（见 spec/protocol.md §2.1）：
//   * ECDH 必须 BCryptSecretAgreement → BCryptDeriveKey(RAW_SECRET)，结果需字节反转；
//   * BCryptHash 不能直接传算法名字符串，必须用 BCryptCreateHash 流程；
//   * ECDSA 签名固定输出 64 B r||s。
#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <cstring>
#include <map>
#include <mutex>
#include <optional>
#include <string>

#include "lsc/protocol/crypto.h"
#include "lsc/protocol/types.h"

#pragma comment(lib, "bcrypt.lib")

namespace lsc::protocol::crypto {

namespace {

bool ntOk(NTSTATUS s) { return s >= 0; }

BCRYPT_ALG_HANDLE openAlg(LPCWSTR id, ULONG flags = 0) {
    BCRYPT_ALG_HANDLE handle = nullptr;
    if (!ntOk(BCryptOpenAlgorithmProvider(&handle, id, nullptr, flags))) return nullptr;
    return handle;
}

// 进程级缓存：算法提供程序句柄打开一次即可，BCrypt* 调用本身线程安全。
// 注意：缓存键必须包含 flags —— 同一个 SHA-256 算法名在"普通哈希"与
// "HMAC 提供程序"（BCRYPT_ALG_HANDLE_HMAC_FLAG）下是不同句柄，混用会让
// BCryptCreateHash 带 key 调用失败。
BCRYPT_ALG_HANDLE cachedAlg(LPCWSTR id, ULONG flags = 0) {
    static std::mutex mutex;
    static std::map<std::wstring, BCRYPT_ALG_HANDLE> cache;
    std::lock_guard<std::mutex> lock(mutex);
    const std::wstring key = std::wstring(id) + L"#" + std::to_wstring(flags);
    auto it = cache.find(key);
    if (it != cache.end()) return it->second;
    BCRYPT_ALG_HANDLE handle = openAlg(id, flags);
    cache.emplace(key, handle);
    return handle;
}

BCRYPT_ALG_HANDLE aesGcmAlg() {
    static std::once_flag once;
    static BCRYPT_ALG_HANDLE handle = nullptr;
    std::call_once(once, [] {
        handle = openAlg(BCRYPT_AES_ALGORITHM);
        if (handle) {
            BCryptSetProperty(handle, BCRYPT_CHAINING_MODE, (PUCHAR)BCRYPT_CHAIN_MODE_GCM,
                              sizeof(BCRYPT_CHAIN_MODE_GCM), 0);
        }
    });
    return handle;
}

struct HashHandle {
    BCRYPT_HASH_HANDLE handle = nullptr;
    ~HashHandle() {
        if (handle) BCryptDestroyHash(handle);
    }
};

struct KeyHandle {
    BCRYPT_KEY_HANDLE handle = nullptr;
    ~KeyHandle() {
        if (handle) BCryptDestroyKey(handle);
    }
};

// 从 72 B ECC 公钥 blob（magic + cbKey + X + Y）转换成 65 B 非压缩点。
Bytes blobToPublic(ByteView blob, ULONG expectedMagic) {
    if (blob.size() != sizeof(BCRYPT_ECCKEY_BLOB) + 64) return {};
    BCRYPT_ECCKEY_BLOB header{};
    std::memcpy(&header, blob.data(), sizeof(header));
    if (header.dwMagic != expectedMagic || header.cbKey != 32) return {};
    Bytes out;
    out.reserve(65);
    out.push_back(0x04);
    out.insert(out.end(), blob.begin() + sizeof(header), blob.end());
    return out;
}

// 从 65 B 非压缩点构造 72 B 公钥 blob。
std::optional<Bytes> publicToBlob(ByteView pub, ULONG magic) {
    if (pub.size() != 65 || pub[0] != 0x04) return std::nullopt;
    Bytes blob(sizeof(BCRYPT_ECCKEY_BLOB) + 64);
    BCRYPT_ECCKEY_BLOB header{};
    header.dwMagic = magic;
    header.cbKey = 32;
    std::memcpy(blob.data(), &header, sizeof(header));
    std::copy(pub.begin() + 1, pub.end(), blob.begin() + sizeof(header));
    return blob;
}

// 构造 104 B 私钥 blob：magic + cbKey + X + Y + d。
std::optional<Bytes> privateToBlob(ByteView d, ByteView pub, ULONG magic) {
    if (d.size() != 32) return std::nullopt;
    if (pub.size() != 65 || pub[0] != 0x04) return std::nullopt;
    Bytes blob(sizeof(BCRYPT_ECCKEY_BLOB) + 96);
    BCRYPT_ECCKEY_BLOB header{};
    header.dwMagic = magic;
    header.cbKey = 32;
    std::memcpy(blob.data(), &header, sizeof(header));
    std::copy(pub.begin() + 1, pub.end(), blob.begin() + sizeof(header));
    std::copy(d.begin(), d.end(), blob.begin() + sizeof(header) + 64);
    return blob;
}

// 导出并转换成 65 B 公钥。
Bytes exportPublic(BCRYPT_KEY_HANDLE key, ULONG magic) {
    ULONG size = 0;
    if (!ntOk(BCryptExportKey(key, nullptr, BCRYPT_ECCPUBLIC_BLOB, nullptr, 0, &size, 0)))
        return {};
    Bytes blob(size);
    if (!ntOk(BCryptExportKey(key, nullptr, BCRYPT_ECCPUBLIC_BLOB, blob.data(), size, &size, 0)))
        return {};
    blob.resize(size);
    return blobToPublic(blob, magic);
}

// 导出并取 d（32 B，大端）。
Bytes exportPrivateScalar(BCRYPT_KEY_HANDLE key) {
    ULONG size = 0;
    if (!ntOk(BCryptExportKey(key, nullptr, BCRYPT_ECCPRIVATE_BLOB, nullptr, 0, &size, 0)))
        return {};
    Bytes blob(size);
    if (!ntOk(BCryptExportKey(key, nullptr, BCRYPT_ECCPRIVATE_BLOB, blob.data(), size, &size, 0)))
        return {};
    if (blob.size() != sizeof(BCRYPT_ECCKEY_BLOB) + 96) return {};
    // X(32) + Y(32) 之后是 d(32)
    return Bytes(blob.begin() + sizeof(BCRYPT_ECCKEY_BLOB) + 64, blob.end());
}

}  // namespace

// PIMPL 定义必须放在具名命名空间（不能在匿名命名空间里定义类的成员）。
struct EcdhKeyPair::Impl {
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_KEY_HANDLE key = nullptr;
    ~Impl() {
        if (key) BCryptDestroyKey(key);
        if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    }
};

struct EcdsaKeyPair::Impl {
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_KEY_HANDLE key = nullptr;
    ~Impl() {
        if (key) BCryptDestroyKey(key);
        if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    }
};

// ---------- 随机数 ----------

Bytes randomBytes(std::size_t n) {
    Bytes out(n);
    if (n == 0) return out;
    if (!ntOk(BCryptGenRandom(nullptr, out.data(), static_cast<ULONG>(n),
                              BCRYPT_USE_SYSTEM_PREFERRED_RNG))) {
        secureZero(out);
        out.clear();
    }
    return out;
}

// ---------- SHA-256 / HMAC ----------

Bytes sha256(ByteView data) {
    BCRYPT_ALG_HANDLE alg = cachedAlg(BCRYPT_SHA256_ALGORITHM);
    if (!alg) return {};
    HashHandle hash;
    if (!ntOk(BCryptCreateHash(alg, &hash.handle, nullptr, 0, nullptr, 0, 0))) return {};
    if (!data.empty() &&
        !ntOk(BCryptHashData(hash.handle, const_cast<PUCHAR>(data.data()),
                             static_cast<ULONG>(data.size()), 0)))
        return {};
    Bytes out(kSha256Size);
    if (!ntOk(BCryptFinishHash(hash.handle, out.data(), static_cast<ULONG>(out.size()), 0)))
        return {};
    return out;
}

Bytes hmacSha256(ByteView key, ByteView data) {
    BCRYPT_ALG_HANDLE alg = cachedAlg(BCRYPT_SHA256_ALGORITHM, BCRYPT_ALG_HANDLE_HMAC_FLAG);
    if (!alg) return {};
    HashHandle hash;
    if (!ntOk(BCryptCreateHash(alg, &hash.handle, nullptr, 0,
                               const_cast<PUCHAR>(key.data()), static_cast<ULONG>(key.size()), 0)))
        return {};
    if (!data.empty() &&
        !ntOk(BCryptHashData(hash.handle, const_cast<PUCHAR>(data.data()),
                             static_cast<ULONG>(data.size()), 0)))
        return {};
    Bytes out(kHmacSha256Size);
    if (!ntOk(BCryptFinishHash(hash.handle, out.data(), static_cast<ULONG>(out.size()), 0)))
        return {};
    return out;
}

// ---------- HKDF（RFC 5869） ----------

Bytes hkdfSha256(ByteView ikm, ByteView salt, ByteView info, std::size_t length) {
    if (length > kMaxHkdfLength) return {};
    // Extract：salt 为空时使用 32 字节零盐（RFC 5869 §2.2）。
    Bytes effectiveSalt;
    if (salt.empty()) {
        effectiveSalt.assign(kSha256Size, 0);
    } else {
        effectiveSalt.assign(salt.begin(), salt.end());
    }
    Bytes prk = hmacSha256(effectiveSalt, ikm);
    secureZero(effectiveSalt);
    if (prk.size() != kSha256Size) return {};

    // Expand：T(0)=空，T(i)=HMAC(PRK, T(i-1)||info||i)
    Bytes okm;
    okm.reserve(length);
    Bytes previous;
    std::uint8_t counter = 1;
    while (okm.size() < length) {
        Bytes input;
        input.reserve(previous.size() + info.size() + 1);
        input.insert(input.end(), previous.begin(), previous.end());
        input.insert(input.end(), info.begin(), info.end());
        input.push_back(counter);
        Bytes block = hmacSha256(prk, input);
        secureZero(input);
        if (block.size() != kSha256Size) {
            secureZero(prk);
            secureZero(okm);
            return {};
        }
        const std::size_t take = std::min(block.size(), length - okm.size());
        okm.insert(okm.end(), block.begin(), block.begin() + static_cast<std::ptrdiff_t>(take));
        previous = std::move(block);
        if (counter == 255 && okm.size() < length) break;  // 理论上不会发生（长度上限已校验）
        ++counter;
    }
    secureZero(previous);
    secureZero(prk);
    return okm;
}

// ---------- 常量时间比较 ----------

bool constantTimeEquals(ByteView a, ByteView b) {
    if (a.size() != b.size()) return false;
    std::uint8_t diff = 0;
    for (std::size_t i = 0; i < a.size(); ++i) diff |= static_cast<std::uint8_t>(a[i] ^ b[i]);
    return diff == 0;
}

bool constantTimeEqualsPrefix(ByteView a, ByteView b, std::size_t n) {
    if (a.size() < n || b.size() < n) return false;
    std::uint8_t diff = 0;
    for (std::size_t i = 0; i < n; ++i) diff |= static_cast<std::uint8_t>(a[i] ^ b[i]);
    return diff == 0;
}

// ---------- AES-256-GCM ----------

Result<AeadResult> aesGcmEncrypt(ByteView key, ByteView nonce, ByteView aad,
                                 ByteView plaintext) {
    if (key.size() != kAes256KeySize || nonce.size() != kNonceSize)
        return Status::OutOfRange;
    BCRYPT_ALG_HANDLE alg = aesGcmAlg();
    if (!alg) return Status::CryptoFailed;
    KeyHandle keyHandle;
    if (!ntOk(BCryptGenerateSymmetricKey(alg, &keyHandle.handle, nullptr, 0,
                                         const_cast<PUCHAR>(key.data()),
                                         static_cast<ULONG>(key.size()), 0)))
        return Status::CryptoFailed;

    AeadResult result;
    result.ciphertext.resize(plaintext.size());
    result.tag.assign(kGcmTagSize, 0);

    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info;
    BCRYPT_INIT_AUTH_MODE_INFO(info);
    info.pbNonce = const_cast<PUCHAR>(nonce.data());
    info.cbNonce = static_cast<ULONG>(nonce.size());
    info.pbAuthData = aad.empty() ? nullptr : const_cast<PUCHAR>(aad.data());
    info.cbAuthData = static_cast<ULONG>(aad.size());
    info.pbTag = result.tag.data();
    info.cbTag = static_cast<ULONG>(result.tag.size());

    ULONG written = 0;
    const NTSTATUS status =
        BCryptEncrypt(keyHandle.handle, const_cast<PUCHAR>(plaintext.data()),
                      static_cast<ULONG>(plaintext.size()), &info, nullptr, 0,
                      result.ciphertext.data(), static_cast<ULONG>(result.ciphertext.size()),
                      &written, 0);
    if (!ntOk(status) || written != result.ciphertext.size()) return Status::CryptoFailed;
    return result;
}

Result<Bytes> aesGcmDecrypt(ByteView key, ByteView nonce, ByteView aad, ByteView ciphertext,
                            ByteView tag) {
    if (key.size() != kAes256KeySize || nonce.size() != kNonceSize || tag.size() != kGcmTagSize)
        return Status::OutOfRange;
    BCRYPT_ALG_HANDLE alg = aesGcmAlg();
    if (!alg) return Status::CryptoFailed;
    KeyHandle keyHandle;
    if (!ntOk(BCryptGenerateSymmetricKey(alg, &keyHandle.handle, nullptr, 0,
                                         const_cast<PUCHAR>(key.data()),
                                         static_cast<ULONG>(key.size()), 0)))
        return Status::CryptoFailed;

    Bytes plaintext(ciphertext.size());
    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info;
    BCRYPT_INIT_AUTH_MODE_INFO(info);
    info.pbNonce = const_cast<PUCHAR>(nonce.data());
    info.cbNonce = static_cast<ULONG>(nonce.size());
    info.pbAuthData = aad.empty() ? nullptr : const_cast<PUCHAR>(aad.data());
    info.cbAuthData = static_cast<ULONG>(aad.size());
    info.pbTag = const_cast<PUCHAR>(tag.data());
    info.cbTag = static_cast<ULONG>(tag.size());

    ULONG written = 0;
    const NTSTATUS status =
        BCryptDecrypt(keyHandle.handle, const_cast<PUCHAR>(ciphertext.data()),
                      static_cast<ULONG>(ciphertext.size()), &info, nullptr, 0,
                      plaintext.data(), static_cast<ULONG>(plaintext.size()), &written, 0);
    if (status == static_cast<NTSTATUS>(0xC000A002L)) {  // STATUS_AUTH_TAG_MISMATCH
        secureZero(plaintext);
        return Status::AuthFailed;
    }
    if (!ntOk(status) || written != plaintext.size()) return Status::CryptoFailed;
    return plaintext;
}

// ---------- ECDH ----------

EcdhKeyPair::EcdhKeyPair() = default;
EcdhKeyPair::~EcdhKeyPair() = default;
EcdhKeyPair::EcdhKeyPair(EcdhKeyPair &&) noexcept = default;
EcdhKeyPair &EcdhKeyPair::operator=(EcdhKeyPair &&) noexcept = default;

Result<EcdhKeyPair> EcdhKeyPair::generate() {
    EcdhKeyPair pair;
    pair.impl_ = std::make_unique<Impl>();
    pair.impl_->alg = openAlg(BCRYPT_ECDH_P256_ALGORITHM);
    if (!pair.impl_->alg) return Status::CryptoFailed;
    if (!ntOk(BCryptGenerateKeyPair(pair.impl_->alg, &pair.impl_->key, 256, 0)))
        return Status::CryptoFailed;
    if (!ntOk(BCryptFinalizeKeyPair(pair.impl_->key, 0))) return Status::CryptoFailed;
    return pair;
}

Result<EcdhKeyPair> EcdhKeyPair::fromPrivate(ByteView privateRaw, ByteView publicKey) {
    auto blob = privateToBlob(privateRaw, publicKey, BCRYPT_ECDH_PRIVATE_P256_MAGIC);
    if (!blob) return Status::OutOfRange;
    EcdhKeyPair pair;
    pair.impl_ = std::make_unique<Impl>();
    pair.impl_->alg = openAlg(BCRYPT_ECDH_P256_ALGORITHM);
    if (!pair.impl_->alg) return Status::CryptoFailed;
    if (!ntOk(BCryptImportKeyPair(pair.impl_->alg, nullptr, BCRYPT_ECCPRIVATE_BLOB,
                                  &pair.impl_->key, blob->data(),
                                  static_cast<ULONG>(blob->size()), 0)))
        return Status::CryptoFailed;
    return pair;
}

Bytes EcdhKeyPair::publicKey() const {
    if (!impl_ || !impl_->key) return {};
    return exportPublic(impl_->key, BCRYPT_ECDH_PUBLIC_P256_MAGIC);
}

Bytes EcdhKeyPair::privateRaw() const {
    if (!impl_ || !impl_->key) return {};
    return exportPrivateScalar(impl_->key);
}

Result<Bytes> EcdhKeyPair::agree(ByteView peerPublic) const {
    if (!impl_ || !impl_->key) return Status::Internal;
    auto peerBlob = publicToBlob(peerPublic, BCRYPT_ECDH_PUBLIC_P256_MAGIC);
    if (!peerBlob) return Status::OutOfRange;

    BCRYPT_KEY_HANDLE peer = nullptr;
    if (!ntOk(BCryptImportKeyPair(impl_->alg, nullptr, BCRYPT_ECCPUBLIC_BLOB, &peer,
                                  peerBlob->data(), static_cast<ULONG>(peerBlob->size()), 0)))
        return Status::CryptoFailed;

    BCRYPT_SECRET_HANDLE secret = nullptr;
    NTSTATUS status = BCryptSecretAgreement(impl_->key, peer, &secret, 0);
    BCryptDestroyKey(peer);
    if (!ntOk(status) || !secret) return Status::CryptoFailed;

    ULONG length = 0;
    status = BCryptDeriveKey(secret, BCRYPT_KDF_RAW_SECRET, nullptr, nullptr, 0, &length, 0);
    Bytes out(length);
    if (ntOk(status) && length == 32) {
        status = BCryptDeriveKey(secret, BCRYPT_KDF_RAW_SECRET, nullptr, out.data(), length,
                                 &length, 0);
    }
    BCryptDestroySecret(secret);
    if (!ntOk(status) || length != 32) {
        secureZero(out);
        return Status::CryptoFailed;
    }
    // CNG RAW_SECRET 为小端，反转为标准大端（JCA generateSecret 的结果）。
    std::reverse(out.begin(), out.end());
    return out;
}

// ---------- ECDSA ----------

EcdsaKeyPair::EcdsaKeyPair() = default;
EcdsaKeyPair::~EcdsaKeyPair() = default;
EcdsaKeyPair::EcdsaKeyPair(EcdsaKeyPair &&) noexcept = default;
EcdsaKeyPair &EcdsaKeyPair::operator=(EcdsaKeyPair &&) noexcept = default;

Result<EcdsaKeyPair> EcdsaKeyPair::generate() {
    EcdsaKeyPair pair;
    pair.impl_ = std::make_unique<Impl>();
    pair.impl_->alg = openAlg(BCRYPT_ECDSA_P256_ALGORITHM);
    if (!pair.impl_->alg) return Status::CryptoFailed;
    if (!ntOk(BCryptGenerateKeyPair(pair.impl_->alg, &pair.impl_->key, 256, 0)))
        return Status::CryptoFailed;
    if (!ntOk(BCryptFinalizeKeyPair(pair.impl_->key, 0))) return Status::CryptoFailed;
    return pair;
}

Result<EcdsaKeyPair> EcdsaKeyPair::fromPrivate(ByteView privateRaw, ByteView publicKey) {
    auto blob = privateToBlob(privateRaw, publicKey, BCRYPT_ECDSA_PRIVATE_P256_MAGIC);
    if (!blob) return Status::OutOfRange;
    EcdsaKeyPair pair;
    pair.impl_ = std::make_unique<Impl>();
    pair.impl_->alg = openAlg(BCRYPT_ECDSA_P256_ALGORITHM);
    if (!pair.impl_->alg) return Status::CryptoFailed;
    if (!ntOk(BCryptImportKeyPair(pair.impl_->alg, nullptr, BCRYPT_ECCPRIVATE_BLOB,
                                  &pair.impl_->key, blob->data(),
                                  static_cast<ULONG>(blob->size()), 0)))
        return Status::CryptoFailed;
    return pair;
}

Bytes EcdsaKeyPair::publicKey() const {
    if (!impl_ || !impl_->key) return {};
    return exportPublic(impl_->key, BCRYPT_ECDSA_PUBLIC_P256_MAGIC);
}

Bytes EcdsaKeyPair::privateRaw() const {
    if (!impl_ || !impl_->key) return {};
    return exportPrivateScalar(impl_->key);
}

Result<Bytes> EcdsaKeyPair::sign(ByteView message) const {
    if (!impl_ || !impl_->key) return Status::Internal;
    Bytes digest = sha256(message);
    if (digest.size() != kSha256Size) return Status::CryptoFailed;

    Bytes signature(kP256SignatureSize);
    ULONG written = 0;
    const NTSTATUS status =
        BCryptSignHash(impl_->key, nullptr, digest.data(), static_cast<ULONG>(digest.size()),
                       signature.data(), static_cast<ULONG>(signature.size()), &written, 0);
    if (!ntOk(status)) return Status::CryptoFailed;
    if (written != kP256SignatureSize) return Status::CryptoFailed;
    return signature;
}

Result<bool> EcdsaKeyPair::verify(ByteView publicKey, ByteView message, ByteView signature) {
    if (signature.size() != kP256SignatureSize) return Status::OutOfRange;
    auto blob = publicToBlob(publicKey, BCRYPT_ECDSA_PUBLIC_P256_MAGIC);
    if (!blob) return Status::OutOfRange;

    BCRYPT_ALG_HANDLE alg = openAlg(BCRYPT_ECDSA_P256_ALGORITHM);
    if (!alg) return Status::CryptoFailed;
    BCRYPT_KEY_HANDLE key = nullptr;
    if (!ntOk(BCryptImportKeyPair(alg, nullptr, BCRYPT_ECCPUBLIC_BLOB, &key, blob->data(),
                                  static_cast<ULONG>(blob->size()), 0))) {
        BCryptCloseAlgorithmProvider(alg, 0);
        return Status::CryptoFailed;
    }

    Bytes digest = sha256(message);
    const NTSTATUS status =
        BCryptVerifySignature(key, nullptr, digest.data(), static_cast<ULONG>(digest.size()),
                              const_cast<PUCHAR>(signature.data()),
                              static_cast<ULONG>(signature.size()), 0);
    BCryptDestroyKey(key);
    BCryptCloseAlgorithmProvider(alg, 0);
    if (status == static_cast<NTSTATUS>(0xC000A000L)) return false;  // STATUS_INVALID_SIGNATURE
    if (!ntOk(status)) return Status::CryptoFailed;
    return true;
}

}  // namespace lsc::protocol::crypto
