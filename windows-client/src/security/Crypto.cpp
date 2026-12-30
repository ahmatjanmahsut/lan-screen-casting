#include "Crypto.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>
#include <wincrypt.h>

#include <cstring>

#ifndef STATUS_SUCCESS
#define STATUS_SUCCESS ((NTSTATUS)0x00000000L)
#endif

namespace lsc::crypto {
namespace {

bool bcryptOk(NTSTATUS st) { return st == STATUS_SUCCESS; }

void secureZero(QByteArray& b) {
    if (!b.isEmpty()) SecureZeroMemory(b.data(), size_t(b.size()));
}

// BCrypt 的 P-256 坐标是**大端** 32B；协议 65B 非压缩点也是大端 —— 直接拷贝，不能翻转。
// （仅 BCRYPT_KDF_RAW_SECRET 返回的共享 x 坐标是小端，deriveShared 里另行翻转。）
QByteArray reverse32(const QByteArray& in) {
    QByteArray out = in;
    std::reverse(out.begin(), out.end());
    return out;
}

QByteArray importKeyPairBlob(BCRYPT_ALG_HANDLE alg, const QByteArray& blob) {
    BCRYPT_KEY_HANDLE h = nullptr;
    if (!bcryptOk(BCryptImportKeyPair(alg, nullptr, BCRYPT_ECCPUBLIC_BLOB, &h,
                                      reinterpret_cast<PUCHAR>(const_cast<char*>(blob.constData())),
                                      ULONG(blob.size()), 0))) {
        return {};
    }
    return QByteArray(reinterpret_cast<char*>(&h), sizeof(h));
}

}  // namespace

// ---------------------------------------------------------------- 随机/散列
QByteArray randomBytes(int n) {
    QByteArray out(n, Qt::Uninitialized);
    if (n <= 0) return out;
    if (!bcryptOk(BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(out.data()), ULONG(n),
                                  BCRYPT_USE_SYSTEM_PREFERRED_RNG))) {
        return {};
    }
    return out;
}

namespace {
struct AlgHandle {
    BCRYPT_ALG_HANDLE handle = nullptr;
    ~AlgHandle() {
        if (handle) BCryptCloseAlgorithmProvider(handle, 0);
    }
    bool open(LPCWSTR name, ULONG flags = 0) {
        return bcryptOk(BCryptOpenAlgorithmProvider(&handle, name, nullptr, flags));
    }
};
}  // namespace

QByteArray sha256(const QByteArray& data) {
    AlgHandle alg;
    if (!alg.open(BCRYPT_SHA256_ALGORITHM)) return {};
    BCRYPT_HASH_HANDLE hash = nullptr;
    if (!bcryptOk(BCryptCreateHash(alg.handle, &hash, nullptr, 0, nullptr, 0, 0))) return {};
    QByteArray out(32, Qt::Uninitialized);
    bool ok = bcryptOk(BCryptHashData(hash, reinterpret_cast<PUCHAR>(const_cast<char*>(data.constData())),
                                      ULONG(data.size()), 0)) &&
              bcryptOk(BCryptFinishHash(hash, reinterpret_cast<PUCHAR>(out.data()), 32, 0));
    BCryptDestroyHash(hash);
    if (!ok) return {};
    return out;
}

QByteArray hmacSha256(const QByteArray& key, const QByteArray& data) {
    AlgHandle alg;
    if (!alg.open(BCRYPT_SHA256_ALGORITHM, BCRYPT_ALG_HANDLE_HMAC_FLAG)) return {};
    BCRYPT_HASH_HANDLE hash = nullptr;
    if (!bcryptOk(BCryptCreateHash(alg.handle, &hash, nullptr, 0,
                                   reinterpret_cast<PUCHAR>(const_cast<char*>(key.constData())),
                                   ULONG(key.size()), 0))) {
        return {};
    }
    QByteArray out(32, Qt::Uninitialized);
    bool ok = bcryptOk(BCryptHashData(hash, reinterpret_cast<PUCHAR>(const_cast<char*>(data.constData())),
                                      ULONG(data.size()), 0)) &&
              bcryptOk(BCryptFinishHash(hash, reinterpret_cast<PUCHAR>(out.data()), 32, 0));
    BCryptDestroyHash(hash);
    if (!ok) return {};
    return out;
}

QByteArray hkdfSha256(const QByteArray& ikm, const QByteArray& salt, const QByteArray& info,
                      int length) {
    if (length <= 0 || length > 255 * 32) return {};
    const QByteArray actualSalt = salt.isEmpty() ? QByteArray(32, '\0') : salt;
    const QByteArray prk = hmacSha256(actualSalt, ikm);
    if (prk.size() != 32) return {};
    QByteArray out;
    QByteArray t;
    quint8 counter = 1;
    while (out.size() < length) {
        QByteArray input = t;
        input.append(info);
        input.append(char(counter));
        t = hmacSha256(prk, input);
        if (t.size() != 32) return {};
        out.append(t);
        ++counter;
    }
    out.truncate(length);
    return out;
}

bool constantTimeEquals(const QByteArray& a, const QByteArray& b) {
    if (a.size() != b.size()) return false;
    unsigned char diff = 0;
    for (int i = 0; i < a.size(); ++i) {
        diff |= static_cast<unsigned char>(a.at(i) ^ b.at(i));
    }
    return diff == 0;
}

// ---------------------------------------------------------------- AES-GCM
struct AesGcm::Impl {
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_KEY_HANDLE key = nullptr;
    QByteArray keyBytes;

    ~Impl() {
        if (key) BCryptDestroyKey(key);
        if (alg) BCryptCloseAlgorithmProvider(alg, 0);
        secureZero(keyBytes);
    }
};

AesGcm::AesGcm(const QByteArray& key32) { setKey(key32); }

bool AesGcm::setKey(const QByteArray& key32) {
    if (key32.size() != 32) return false;
    auto impl = std::make_shared<Impl>();
    if (!bcryptOk(BCryptOpenAlgorithmProvider(&impl->alg, BCRYPT_AES_ALGORITHM, nullptr, 0))) {
        return false;
    }
    if (!bcryptOk(BCryptSetProperty(impl->alg, BCRYPT_CHAINING_MODE,
                                    reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(BCRYPT_CHAIN_MODE_GCM)),
                                    sizeof(BCRYPT_CHAIN_MODE_GCM), 0))) {
        return false;
    }
    if (!bcryptOk(BCryptGenerateSymmetricKey(impl->alg, &impl->key, nullptr, 0,
                                             reinterpret_cast<PUCHAR>(const_cast<char*>(key32.constData())),
                                             ULONG(key32.size()), 0))) {
        return false;
    }
    impl->keyBytes = key32;
    m_impl = impl;
    return true;
}

QByteArray AesGcm::key() const { return m_impl ? m_impl->keyBytes : QByteArray(); }

QByteArray AesGcm::seal(const QByteArray& nonce12, const QByteArray& aad, const QByteArray& plain,
                        bool* ok) const {
    if (ok) *ok = false;
    if (!m_impl || nonce12.size() != 12) return {};
    QByteArray out(plain.size() + 16, Qt::Uninitialized);
    QByteArray tag(16, Qt::Uninitialized);
    UCHAR macContext[16] = {0};

    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info;
    BCRYPT_INIT_AUTH_MODE_INFO(info);
    info.pbNonce = reinterpret_cast<PUCHAR>(const_cast<char*>(nonce12.constData()));
    info.cbNonce = ULONG(nonce12.size());
    info.pbAuthData = aad.isEmpty() ? nullptr
                                   : reinterpret_cast<PUCHAR>(const_cast<char*>(aad.constData()));
    info.cbAuthData = ULONG(aad.size());
    info.pbTag = reinterpret_cast<PUCHAR>(tag.data());
    info.cbTag = 16;
    info.pbMacContext = macContext;
    info.cbMacContext = sizeof(macContext);

    ULONG written = 0;
    const NTSTATUS st = BCryptEncrypt(
        m_impl->key,
        plain.isEmpty() ? nullptr : reinterpret_cast<PUCHAR>(const_cast<char*>(plain.constData())),
        ULONG(plain.size()), &info, nullptr, 0,
        reinterpret_cast<PUCHAR>(out.data()), ULONG(plain.size()), &written, 0);
    if (!bcryptOk(st)) return {};
    out.replace(plain.size(), 16, tag);
    if (ok) *ok = true;
    return out;
}

bool AesGcm::open(const QByteArray& nonce12, const QByteArray& aad, const QByteArray& sealed,
                  QByteArray* plain) const {
    if (!m_impl || nonce12.size() != 12 || sealed.size() < 16) return false;
    const int cryptLen = int(sealed.size()) - 16;
    QByteArray out(cryptLen, Qt::Uninitialized);
    QByteArray tag = sealed.right(16);
    UCHAR macContext[16] = {0};

    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info;
    BCRYPT_INIT_AUTH_MODE_INFO(info);
    info.pbNonce = reinterpret_cast<PUCHAR>(const_cast<char*>(nonce12.constData()));
    info.cbNonce = ULONG(nonce12.size());
    info.pbAuthData = aad.isEmpty() ? nullptr
                                   : reinterpret_cast<PUCHAR>(const_cast<char*>(aad.constData()));
    info.cbAuthData = ULONG(aad.size());
    info.pbTag = reinterpret_cast<PUCHAR>(tag.data());
    info.cbTag = 16;
    info.pbMacContext = macContext;
    info.cbMacContext = sizeof(macContext);

    ULONG written = 0;
    const NTSTATUS st = BCryptDecrypt(
        m_impl->key,
        cryptLen == 0 ? nullptr
                      : reinterpret_cast<PUCHAR>(const_cast<char*>(sealed.constData())),
        ULONG(cryptLen), &info, nullptr, 0,
        cryptLen == 0 ? nullptr : reinterpret_cast<PUCHAR>(out.data()), ULONG(cryptLen), &written, 0);
    if (!bcryptOk(st)) return false;
    if (plain) *plain = out;
    return true;
}

// ---------------------------------------------------------------- ECDH
namespace {
constexpr ULONG kEccKeyBytes = 32;

QByteArray eccBlobToUncompressed(const QByteArray& blob, quint32 /*magic*/) {
    // BCRYPT_ECCKEY_BLOB: ULONG magic; ULONG cbKey; X[cbKey]; Y[cbKey]
    if (blob.size() < 8) return {};
    const quint32 cbKey = quint32(quint8(blob.at(4))) | (quint32(quint8(blob.at(5))) << 8) |
                          (quint32(quint8(blob.at(6))) << 16) | (quint32(quint8(blob.at(7))) << 24);
    if (cbKey != kEccKeyBytes || blob.size() < int(8 + 2 * cbKey)) return {};
    QByteArray out;
    out.append(char(0x04));
    // CNG 坐标与协议同为 big-endian：直接搬运（不可 reverse，否则导入/导出点会失效）
    out.append(blob.mid(8, cbKey));
    out.append(blob.mid(8 + cbKey, cbKey));
    return out;
}

QByteArray uncompressedToEccBlob(const QByteArray& pub65, quint32 magic) {
    if (pub65.size() != 65 || quint8(pub65.at(0)) != 0x04) return {};
    QByteArray blob(8, Qt::Uninitialized);
    blob[0] = char(magic & 0xFF);
    blob[1] = char((magic >> 8) & 0xFF);
    blob[2] = char((magic >> 16) & 0xFF);
    blob[3] = char((magic >> 24) & 0xFF);
    blob[4] = char(32);
    blob[5] = 0;
    blob[6] = 0;
    blob[7] = 0;
    // 协议 65B 点是大端，CNG ECCKEY_BLOB 也是大端：直接拷贝
    blob.append(pub65.mid(1, 32));
    blob.append(pub65.mid(33, 32));
    return blob;
}
}  // namespace

struct EcdhKey::Impl {
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_KEY_HANDLE key = nullptr;
    bool privateKey = false;

    ~Impl() {
        if (key) BCryptDestroyKey(key);
        if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    }
};

EcdhKey EcdhKey::generate() {
    EcdhKey k;
    auto impl = std::make_shared<Impl>();
    if (!bcryptOk(BCryptOpenAlgorithmProvider(&impl->alg, BCRYPT_ECDH_P256_ALGORITHM, nullptr, 0))) {
        return k;
    }
    if (!bcryptOk(BCryptGenerateKeyPair(impl->alg, &impl->key, 256, 0)) ||
        !bcryptOk(BCryptFinalizeKeyPair(impl->key, 0))) {
        return k;
    }
    impl->privateKey = true;
    k.m_impl = impl;
    return k;
}

EcdhKey EcdhKey::fromPublicKey(const QByteArray& pub65) {
    EcdhKey k;
    auto impl = std::make_shared<Impl>();
    if (!bcryptOk(BCryptOpenAlgorithmProvider(&impl->alg, BCRYPT_ECDH_P256_ALGORITHM, nullptr, 0))) {
        return k;
    }
    QByteArray blob = uncompressedToEccBlob(pub65, BCRYPT_ECDH_PUBLIC_P256_MAGIC);
    if (blob.isEmpty()) return k;
    if (!bcryptOk(BCryptImportKeyPair(impl->alg, nullptr, BCRYPT_ECCPUBLIC_BLOB, &impl->key,
                                      reinterpret_cast<PUCHAR>(blob.data()), ULONG(blob.size()), 0))) {
        return k;
    }
    impl->privateKey = false;
    k.m_impl = impl;
    return k;
}

EcdhKey EcdhKey::fromPrivateScalar(const QByteArray& d32, const QByteArray& pub65) {
    EcdhKey k;
    if (d32.size() != 32) return k;
    auto impl = std::make_shared<Impl>();
    if (!bcryptOk(BCryptOpenAlgorithmProvider(&impl->alg, BCRYPT_ECDH_P256_ALGORITHM, nullptr, 0))) {
        return k;
    }
    // BCRYPT_ECCPRIVATE_BLOB = ECCKEY_BLOB 头 || X || Y || d（均 32B 大端）
    QByteArray blob = uncompressedToEccBlob(pub65, BCRYPT_ECDH_PRIVATE_P256_MAGIC);
    if (blob.isEmpty()) return k;
    blob.append(d32);
    if (!bcryptOk(BCryptImportKeyPair(impl->alg, nullptr, BCRYPT_ECCPRIVATE_BLOB, &impl->key,
                                      reinterpret_cast<PUCHAR>(blob.data()), ULONG(blob.size()), 0))) {
        return k;
    }
    impl->privateKey = true;
    k.m_impl = impl;
    return k;
}

bool EcdhKey::hasPrivate() const { return m_impl && m_impl->privateKey; }

QByteArray EcdhKey::publicKey() const {
    if (!m_impl) return {};
    ULONG size = 0;
    if (!bcryptOk(BCryptExportKey(m_impl->key, nullptr, BCRYPT_ECCPUBLIC_BLOB, nullptr, 0, &size, 0))) {
        return {};
    }
    QByteArray blob(int(size), Qt::Uninitialized);
    if (!bcryptOk(BCryptExportKey(m_impl->key, nullptr, BCRYPT_ECCPUBLIC_BLOB,
                                  reinterpret_cast<PUCHAR>(blob.data()), size, &size, 0))) {
        return {};
    }
    blob.resize(int(size));
    return eccBlobToUncompressed(blob, BCRYPT_ECDH_PUBLIC_P256_MAGIC);
}

QByteArray EcdhKey::deriveShared(const EcdhKey& peer) const {
    if (!m_impl || !peer.m_impl || !m_impl->privateKey) return {};
    BCRYPT_SECRET_HANDLE secret = nullptr;
    if (!bcryptOk(BCryptSecretAgreement(m_impl->key, peer.m_impl->key, &secret, 0))) return {};
    QByteArray raw(64, Qt::Uninitialized);
    ULONG size = 0;
    // BCRYPT_KDF_RAW_SECRET 返回 x 坐标（小端）
    NTSTATUS st = BCryptDeriveKey(secret, BCRYPT_KDF_RAW_SECRET, nullptr,
                                  reinterpret_cast<PUCHAR>(raw.data()), ULONG(raw.size()), &size, 0);
    BCryptDestroySecret(secret);
    if (!bcryptOk(st) || size < 32) return {};
    raw.resize(32);
    return reverse32(raw);  // 转大端，与 JCA 的 ECDH 输出一致
}

// ---------------------------------------------------------------- ECDSA
struct EcdsaKey::Impl {
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_KEY_HANDLE key = nullptr;
    bool privateKey = false;

    ~Impl() {
        if (key) BCryptDestroyKey(key);
        if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    }
};

EcdsaKey EcdsaKey::generate() {
    EcdsaKey k;
    auto impl = std::make_shared<Impl>();
    if (!bcryptOk(BCryptOpenAlgorithmProvider(&impl->alg, BCRYPT_ECDSA_P256_ALGORITHM, nullptr, 0))) {
        return k;
    }
    if (!bcryptOk(BCryptGenerateKeyPair(impl->alg, &impl->key, 256, 0)) ||
        !bcryptOk(BCryptFinalizeKeyPair(impl->key, 0))) {
        return k;
    }
    impl->privateKey = true;
    k.m_impl = impl;
    return k;
}

EcdsaKey EcdsaKey::fromPrivateBlob(const QByteArray& blob) {
    EcdsaKey k;
    if (blob.isEmpty()) return k;
    auto impl = std::make_shared<Impl>();
    if (!bcryptOk(BCryptOpenAlgorithmProvider(&impl->alg, BCRYPT_ECDSA_P256_ALGORITHM, nullptr, 0))) {
        return k;
    }
    if (!bcryptOk(BCryptImportKeyPair(impl->alg, nullptr, BCRYPT_ECCPRIVATE_BLOB, &impl->key,
                                      reinterpret_cast<PUCHAR>(const_cast<char*>(blob.constData())),
                                      ULONG(blob.size()), 0))) {
        return k;
    }
    impl->privateKey = true;
    k.m_impl = impl;
    return k;
}

EcdsaKey EcdsaKey::fromPublicKey(const QByteArray& pub65) {
    EcdsaKey k;
    auto impl = std::make_shared<Impl>();
    if (!bcryptOk(BCryptOpenAlgorithmProvider(&impl->alg, BCRYPT_ECDSA_P256_ALGORITHM, nullptr, 0))) {
        return k;
    }
    QByteArray blob = uncompressedToEccBlob(pub65, BCRYPT_ECDSA_PUBLIC_P256_MAGIC);
    if (blob.isEmpty()) return k;
    if (!bcryptOk(BCryptImportKeyPair(impl->alg, nullptr, BCRYPT_ECCPUBLIC_BLOB, &impl->key,
                                      reinterpret_cast<PUCHAR>(blob.data()), ULONG(blob.size()), 0))) {
        return k;
    }
    impl->privateKey = false;
    k.m_impl = impl;
    return k;
}

bool EcdsaKey::hasPrivate() const { return m_impl && m_impl->privateKey; }

QByteArray EcdsaKey::publicKey() const {
    if (!m_impl) return {};
    ULONG size = 0;
    if (!bcryptOk(BCryptExportKey(m_impl->key, nullptr, BCRYPT_ECCPUBLIC_BLOB, nullptr, 0, &size, 0))) {
        return {};
    }
    QByteArray blob(int(size), Qt::Uninitialized);
    if (!bcryptOk(BCryptExportKey(m_impl->key, nullptr, BCRYPT_ECCPUBLIC_BLOB,
                                  reinterpret_cast<PUCHAR>(blob.data()), size, &size, 0))) {
        return {};
    }
    blob.resize(int(size));
    return eccBlobToUncompressed(blob, BCRYPT_ECDSA_PUBLIC_P256_MAGIC);
}

QByteArray EcdsaKey::privateBlob() const {
    if (!m_impl || !m_impl->privateKey) return {};
    ULONG size = 0;
    if (!bcryptOk(BCryptExportKey(m_impl->key, nullptr, BCRYPT_ECCPRIVATE_BLOB, nullptr, 0, &size, 0))) {
        return {};
    }
    QByteArray blob(int(size), Qt::Uninitialized);
    if (!bcryptOk(BCryptExportKey(m_impl->key, nullptr, BCRYPT_ECCPRIVATE_BLOB,
                                  reinterpret_cast<PUCHAR>(blob.data()), size, &size, 0))) {
        return {};
    }
    blob.resize(int(size));
    return blob;
}

QByteArray EcdsaKey::sign(const QByteArray& message) const {
    if (!m_impl || !m_impl->privateKey || message.isEmpty()) return {};
    // 规范 §6.2：identity_sig = ECDSA-P256-SHA256(priv, transcript)
    // CNG 的 BCryptSignHash 接收的是**摘要**，因此先对消息做 SHA-256。
    // （JCA 的 SHA256withECDSA 也按消息语义，两端才能互验。）
    const QByteArray digest = sha256(message);
    QByteArray sig(64, Qt::Uninitialized);
    ULONG len = 0;
    if (!bcryptOk(BCryptSignHash(m_impl->key, nullptr,
                                 reinterpret_cast<PUCHAR>(const_cast<char*>(digest.constData())),
                                 ULONG(digest.size()), reinterpret_cast<PUCHAR>(sig.data()),
                                 ULONG(sig.size()), &len, 0))) {
        return {};
    }
    sig.resize(int(len));
    return sig;
}

bool EcdsaKey::verify(const QByteArray& pub65, const QByteArray& message, const QByteArray& sig64) {
    if (message.isEmpty() || sig64.size() < 64) return false;
    EcdsaKey key = fromPublicKey(pub65);
    if (!key.m_impl) return false;
    const QByteArray digest = sha256(message);
    const NTSTATUS st = BCryptVerifySignature(
        key.m_impl->key, nullptr,
        reinterpret_cast<PUCHAR>(const_cast<char*>(digest.constData())), ULONG(digest.size()),
        reinterpret_cast<PUCHAR>(const_cast<char*>(sig64.constData())), ULONG(sig64.size()), 0);
    return bcryptOk(st);
}

// ---------------------------------------------------------------- DPAPI
QByteArray Dpapi::protect(const QByteArray& data, const QByteArray& entropy) {
    DATA_BLOB in;
    in.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(data.constData()));
    in.cbData = DWORD(data.size());
    DATA_BLOB ent;
    ent.pbData = entropy.isEmpty() ? nullptr
                                   : reinterpret_cast<BYTE*>(const_cast<char*>(entropy.constData()));
    ent.cbData = DWORD(entropy.size());
    DATA_BLOB out{};
    if (!CryptProtectData(&in, L"LanScreen", entropy.isEmpty() ? nullptr : &ent, nullptr, nullptr,
                          CRYPTPROTECT_UI_FORBIDDEN, &out)) {
        return {};
    }
    QByteArray result(reinterpret_cast<char*>(out.pbData), int(out.cbData));
    LocalFree(out.pbData);
    return result;
}

QByteArray Dpapi::unprotect(const QByteArray& data, const QByteArray& entropy) {
    DATA_BLOB in;
    in.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(data.constData()));
    in.cbData = DWORD(data.size());
    DATA_BLOB ent;
    ent.pbData = entropy.isEmpty() ? nullptr
                                   : reinterpret_cast<BYTE*>(const_cast<char*>(entropy.constData()));
    ent.cbData = DWORD(entropy.size());
    DATA_BLOB out{};
    if (!CryptUnprotectData(&in, nullptr, entropy.isEmpty() ? nullptr : &ent, nullptr, nullptr,
                            CRYPTPROTECT_UI_FORBIDDEN, &out)) {
        return {};
    }
    QByteArray result(reinterpret_cast<char*>(out.pbData), int(out.cbData));
    SecureZeroMemory(out.pbData, out.cbData);
    LocalFree(out.pbData);
    return result;
}

// ---------------------------------------------------------------- 密钥布局
SessionKeyMaterial SessionKeyMaterial::derive(const QByteArray& psk, const QByteArray& nonceC2,
                                             const QByteArray& nonceS, quint16 protoVersion) {
    SessionKeyMaterial m;
    QByteArray salt = nonceC2;
    salt.append(nonceS);
    // 协商版本 >= 2 时用 "LanScreen-Session-v2" 派生 208B（契约 §1）：
    // 前 144B 布局与 V1 相同，新增 fecKey=[144,176)、fecSalt=[176,180)。
    if (protoVersion >= 2) {
        const QByteArray k =
            hkdfSha256(psk, salt, QByteArrayLiteral("LanScreen-Session-v2"), 208);
        if (k.size() != 208) return m;
        m.ctrlKeyC2S = k.mid(0, 32);
        m.ctrlKeyS2C = k.mid(32, 32);
        m.videoKey = k.mid(64, 32);
        m.audioKey = k.mid(96, 32);
        m.ctrlSaltC2S = k.mid(128, 4);
        m.ctrlSaltS2C = k.mid(132, 4);
        m.videoSalt = k.mid(136, 4);
        m.audioSalt = k.mid(140, 4);
        m.fecKey = k.mid(144, 32);
        m.fecSalt = k.mid(176, 4);
        return m;
    }
    const QByteArray k = hkdfSha256(psk, salt, QByteArrayLiteral("LanScreen-Session-v1"), 144);
    if (k.size() != 144) return m;
    m.ctrlKeyC2S = k.mid(0, 32);
    m.ctrlKeyS2C = k.mid(32, 32);
    m.videoKey = k.mid(64, 32);
    m.audioKey = k.mid(96, 32);
    m.ctrlSaltC2S = k.mid(128, 4);
    m.ctrlSaltS2C = k.mid(132, 4);
    m.videoSalt = k.mid(136, 4);
    m.audioSalt = k.mid(140, 4);
    return m;
}

PairKeyMaterial PairKeyMaterial::derive(const QByteArray& psk, const QByteArray& transcript) {
    PairKeyMaterial m;
    const QByteArray k = hkdfSha256(psk, transcript, QByteArrayLiteral("LanScreen-Pair-v1"), 72);
    if (k.size() != 72) return m;
    m.keyC2S = k.mid(0, 32);
    m.keyS2C = k.mid(32, 32);
    m.saltC2S = k.mid(64, 4);
    m.saltS2C = k.mid(68, 4);
    return m;
}

QByteArray makeNonce(const QByteArray& salt4, quint64 seq) {
    QByteArray nonce = salt4.left(4);
    for (int i = 0; i < 8; ++i) nonce.append(char((seq >> (8 * i)) & 0xFF));
    return nonce;
}

}  // namespace lsc::crypto
