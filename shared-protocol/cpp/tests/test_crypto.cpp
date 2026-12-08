// 密码学套件测试：HKDF/RFC5869、ECDH、ECDSA、AES-GCM、常量时间比较
#include "test_framework.h"

#include <string>

#include "lsc/protocol/crypto.h"

using namespace lsc::protocol;
using namespace lsc::protocol::crypto;

namespace {

Bytes hexVec(std::string_view text) {
    auto parsed = fromHex(text);
    if (!parsed) throw lstest::Failure(std::string("测试向量十六进制非法: ") + std::string(text));
    return *parsed;
}

Bytes repeatPattern(std::size_t count, std::uint8_t value) {
    return Bytes(count, value);
}

// 递增序列：from 到 to（含两端），用于 RFC 5869 TC2 的长输入。
Bytes increasingRange(std::uint8_t from, std::uint8_t to) {
    Bytes out;
    for (int v = from; v <= to; ++v) out.push_back(static_cast<std::uint8_t>(v));
    return out;
}

}  // namespace

LST_TEST(crypto_hkdf_rfc5869_case1) {
    // RFC 5869 A.1（SHA-256）：权威来源 https://www.rfc-editor.org/rfc/rfc5869.txt
    const Bytes ikm = repeatPattern(22, 0x0b);
    const Bytes salt = hexVec("000102030405060708090a0b0c");
    const Bytes info = hexVec("f0f1f2f3f4f5f6f7f8f9");
    const Bytes expected = hexVec(
        "3cb25f25faacd57a90434f64d0362f2a"
        "2d2d0a90cf1a5a4c5db02d56ecc4c5bf"
        "34007208d5b887185865");
    const Bytes okm = hkdfSha256(ByteView(ikm), ByteView(salt), ByteView(info), 42);
    LST_BYTES_EQ(okm, expected);
}

LST_TEST(crypto_hkdf_rfc5869_case2) {
    const Bytes ikm = increasingRange(0x00, 0x4f);  // 80 字节
    const Bytes salt = increasingRange(0x60, 0xaf);
    const Bytes info = increasingRange(0xb0, 0xff);
    const Bytes expected = hexVec(
        "b11e398dc80327a1c8e7f78c596a4934"
        "4f012eda2d4efad8a050cc4c19afa97c"
        "59045a99cac7827271cb41c65e590e09"
        "da3275600c2f09b8367793a9aca3db71"
        "cc30c58179ec3e87c14c01d5c1f3434f"
        "1d87");
    const Bytes okm = hkdfSha256(ByteView(ikm), ByteView(salt), ByteView(info), 82);
    LST_BYTES_EQ(okm, expected);
}

LST_TEST(crypto_hkdf_rfc5869_case3_empty_salt_info) {
    const Bytes ikm = repeatPattern(22, 0x0b);
    const Bytes expected = hexVec(
        "8da4e775a563c18f715f802a063c5a31"
        "b8a11f5c5ee1879ec3454e5f3c738d2d"
        "9d201395faa4b61a96c8");
    const Bytes okm = hkdfSha256(ByteView(ikm), ByteView(), ByteView(), 42);
    LST_BYTES_EQ(okm, expected);
}

LST_TEST(crypto_hkdf_length_limits) {
    const Bytes ikm = repeatPattern(8, 0x01);
    LST_EQ(hkdfSha256(ByteView(ikm), ByteView(ikm), ByteView(), 32).size(),
           static_cast<std::size_t>(32));
    // 超过 255*32 应失败（返回空）
    LST_CHECK(hkdfSha256(ByteView(ikm), ByteView(ikm), ByteView(), 255 * 32 + 1).empty());
}

LST_TEST(crypto_sha256_hmac_sizes) {
    const Bytes digest = sha256(ByteView(reinterpret_cast<const std::uint8_t *>("abc"), 3));
    LST_EQ(digest.size(), static_cast<std::size_t>(32));
    const Bytes mac = hmacSha256(ByteView(repeatPattern(32, 0x0b)), ByteView(digest));
    LST_EQ(mac.size(), static_cast<std::size_t>(32));
    // 同样的输入必须得到同样的输出
    LST_BYTES_EQ(mac, hmacSha256(ByteView(repeatPattern(32, 0x0b)), ByteView(digest)));
}

LST_TEST(crypto_ecdh_symmetry) {
    auto alice = EcdhKeyPair::generate();
    auto bob = EcdhKeyPair::generate();
    LST_CHECK(alice.ok() && bob.ok());
    LST_EQ(alice.value().publicKey().size(), kP256PublicKeySize);
    LST_EQ(alice.value().privateRaw().size(), kP256PrivateRawSize);
    LST_EQ(alice.value().publicKey()[0], static_cast<std::uint8_t>(0x04));

    auto secretA = alice.value().agree(ByteView(bob.value().publicKey()));
    auto secretB = bob.value().agree(ByteView(alice.value().publicKey()));
    LST_CHECK(secretA.ok() && secretB.ok());
    LST_EQ(secretA.value().size(), static_cast<std::size_t>(32));
    LST_BYTES_EQ(secretA.value(), secretB.value());
}

LST_TEST(crypto_ecdh_import_private) {
    auto alice = EcdhKeyPair::generate();
    auto bob = EcdhKeyPair::generate();
    LST_CHECK(alice.ok() && bob.ok());

    auto restored = EcdhKeyPair::fromPrivate(ByteView(alice.value().privateRaw()),
                                             ByteView(alice.value().publicKey()));
    LST_CHECK(restored.ok());
    LST_BYTES_EQ(restored.value().publicKey(), alice.value().publicKey());

    auto original = alice.value().agree(ByteView(bob.value().publicKey()));
    auto again = restored.value().agree(ByteView(bob.value().publicKey()));
    LST_CHECK(original.ok() && again.ok());
    LST_BYTES_EQ(original.value(), again.value());

    // 非法公钥（压缩点）必须拒绝
    Bytes bad(65, 0x00);
    bad[0] = 0x02;
    LST_CHECK(!alice.value().agree(ByteView(bad)).ok());
}

LST_TEST(crypto_ecdsa_sign_verify) {
    auto key = EcdsaKeyPair::generate();
    LST_CHECK(key.ok());
    const std::string message = "lanscreen-identity-transcript";
    const Bytes pub = key.value().publicKey();
    LST_EQ(pub.size(), kP256PublicKeySize);

    auto signature = key.value().sign(
        ByteView(reinterpret_cast<const std::uint8_t *>(message.data()), message.size()));
    LST_CHECK(signature.ok());
    LST_EQ(signature.value().size(), kP256SignatureSize);

    auto ok = EcdsaKeyPair::verify(
        ByteView(pub),
        ByteView(reinterpret_cast<const std::uint8_t *>(message.data()), message.size()),
        ByteView(signature.value()));
    LST_CHECK(ok.ok() && ok.value());

    // 篡改消息
    const std::string tampered = "lanscreen-identity-transcripT";
    auto badMsg = EcdsaKeyPair::verify(
        ByteView(pub),
        ByteView(reinterpret_cast<const std::uint8_t *>(tampered.data()), tampered.size()),
        ByteView(signature.value()));
    LST_CHECK(badMsg.ok() && !badMsg.value());

    // 篡改签名
    Bytes badSig = signature.value();
    badSig[10] ^= 0x01;
    auto bad = EcdsaKeyPair::verify(
        ByteView(pub),
        ByteView(reinterpret_cast<const std::uint8_t *>(message.data()), message.size()),
        ByteView(badSig));
    LST_CHECK(bad.ok() && !bad.value());
}

LST_TEST(crypto_ecdsa_import_private) {
    auto key = EcdsaKeyPair::generate();
    LST_CHECK(key.ok());
    auto restored = EcdsaKeyPair::fromPrivate(ByteView(key.value().privateRaw()),
                                              ByteView(key.value().publicKey()));
    LST_CHECK(restored.ok());
    LST_BYTES_EQ(restored.value().publicKey(), key.value().publicKey());

    const std::string message = "persisted-identity";
    auto sig = restored.value().sign(
        ByteView(reinterpret_cast<const std::uint8_t *>(message.data()), message.size()));
    LST_CHECK(sig.ok());
    auto verify = EcdsaKeyPair::verify(
        ByteView(restored.value().publicKey()),
        ByteView(reinterpret_cast<const std::uint8_t *>(message.data()), message.size()),
        ByteView(sig.value()));
    LST_CHECK(verify.ok() && verify.value());
}

LST_TEST(crypto_aes_gcm_known_vector_from_jca) {
    // 该向量由 Java JCA（AES/GCM/NoPadding）独立算出并交叉验证（见 spec/protocol.md §2/§3.1）。
    const Bytes key = increasingRange(0x01, 0x20);
    const Bytes nonce = hexVec("101112130000000000000001");
    const Bytes aad = increasingRange(0x00, 0x0f);
    const std::string plaintext = "hello-gcm";
    auto sealed = aesGcmEncrypt(ByteView(key), ByteView(nonce), ByteView(aad),
                                ByteView(reinterpret_cast<const std::uint8_t *>(plaintext.data()),
                                         plaintext.size()));
    LST_CHECK(sealed.ok());
    LST_BYTES_EQ(sealed.value().ciphertext, hexVec("3882e208cd14a844b0"));
    LST_BYTES_EQ(sealed.value().tag, hexVec("2a57909de77af1d70cb379d71f3e72ef"));

    auto opened = aesGcmDecrypt(ByteView(key), ByteView(nonce), ByteView(aad),
                                ByteView(sealed.value().ciphertext), ByteView(sealed.value().tag));
    LST_CHECK(opened.ok());
    LST_EQ(std::string(reinterpret_cast<const char *>(opened.value().data()), opened.value().size()),
           plaintext);
}

LST_TEST(crypto_aes_gcm_tamper_detection) {
    const Bytes key = repeatPattern(32, 0x42);
    const Bytes nonce = repeatPattern(12, 0x07);
    const Bytes aad = {1, 2, 3, 4};
    const Bytes plaintext = {0xDE, 0xAD, 0xBE, 0xEF};
    auto sealed = aesGcmEncrypt(ByteView(key), ByteView(nonce), ByteView(aad), ByteView(plaintext));
    LST_CHECK(sealed.ok());

    Bytes badTag = sealed.value().tag;
    badTag[0] ^= 0x80;
    auto failTag = aesGcmDecrypt(ByteView(key), ByteView(nonce), ByteView(aad),
                                 ByteView(sealed.value().ciphertext), ByteView(badTag));
    LST_STATUS(failTag.status(), Status::AuthFailed);

    const Bytes wrongAad = {1, 2, 3, 5};
    auto failAad = aesGcmDecrypt(ByteView(key), ByteView(nonce), ByteView(wrongAad),
                                 ByteView(sealed.value().ciphertext),
                                 ByteView(sealed.value().tag));
    LST_STATUS(failAad.status(), Status::AuthFailed);

    Bytes badCipher = sealed.value().ciphertext;
    badCipher[1] ^= 0x01;
    auto failCipher = aesGcmDecrypt(ByteView(key), ByteView(nonce), ByteView(aad),
                                    ByteView(badCipher), ByteView(sealed.value().tag));
    LST_STATUS(failCipher.status(), Status::AuthFailed);

    // 非法密钥长度
    auto badKey = aesGcmEncrypt(ByteView(repeatPattern(16, 0x01)), ByteView(nonce), ByteView(aad),
                                ByteView(plaintext));
    LST_STATUS(badKey.status(), Status::OutOfRange);
}

LST_TEST(crypto_constant_time_compare) {
    const Bytes a = {1, 2, 3, 4};
    const Bytes b = {1, 2, 3, 4};
    const Bytes c = {1, 2, 3, 5};
    LST_CHECK(constantTimeEquals(ByteView(a), ByteView(b)));
    LST_CHECK(!constantTimeEquals(ByteView(a), ByteView(c)));
    LST_CHECK(!constantTimeEquals(ByteView(a), ByteView(a).first(3)));
    LST_CHECK(constantTimeEqualsPrefix(ByteView(a), ByteView(c), 3));
    LST_CHECK(!constantTimeEqualsPrefix(ByteView(a), ByteView(c), 4));
    LST_CHECK(!constantTimeEqualsPrefix(ByteView(a), ByteView(b), 5));
}

LST_TEST(crypto_random_bytes) {
    const Bytes first = randomBytes(32);
    const Bytes second = randomBytes(32);
    LST_EQ(first.size(), static_cast<std::size_t>(32));
    LST_EQ(second.size(), static_cast<std::size_t>(32));
    LST_CHECK(!constantTimeEquals(ByteView(first), ByteView(second)));
    bool allZero = true;
    for (std::uint8_t b : first) allZero = allZero && b == 0;
    LST_CHECK(!allZero);
    LST_CHECK(randomBytes(0).empty());
}
