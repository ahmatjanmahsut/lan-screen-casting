// UDP 反馈通道测试
#include "test_framework.h"

#include "lsc/protocol/crypto.h"
#include "lsc/protocol/feedback.h"

using namespace lsc::protocol;

namespace {
Bytes fixedBytes(std::size_t n, std::uint8_t value) { return Bytes(n, value); }
const Bytes kKey = fixedBytes(32, 0x3C);
}  // namespace

LST_TEST(feedback_nack_roundtrip) {
    FeedbackPacket packet;
    packet.type = FeedbackType::Nack;
    packet.sessionTag = 0x11223344;
    packet.feedbackSeq = 9;
    packet.frameId = 777;
    packet.bitmap = Bytes{0b00000101, 0b10000000};

    auto encoded = encodeFeedbackPacket(packet, ByteView(kKey));
    LST_CHECK(encoded.ok());
    LST_EQ(encoded.value().size(),
           kFeedbackHeaderSize + packet.bitmap.size() + kFeedbackHmacSize);
    // magic 检查
    LST_EQ(encoded.value()[0], static_cast<std::uint8_t>(0x46));
    LST_EQ(encoded.value()[1], static_cast<std::uint8_t>(0x4C));

    auto decoded = decodeFeedbackPacket(ByteView(encoded.value()), ByteView(kKey));
    LST_CHECK(decoded.ok());
    LST_EQ(decoded.value().sessionTag, 0x11223344u);
    LST_EQ(decoded.value().feedbackSeq, 9u);
    LST_EQ(decoded.value().frameId, 777u);
    LST_BYTES_EQ(decoded.value().bitmap, packet.bitmap);

    // 重编码稳定
    auto again = encodeFeedbackPacket(decoded.value(), ByteView(kKey));
    LST_CHECK(again.ok());
    LST_BYTES_EQ(again.value(), encoded.value());
}

LST_TEST(feedback_keyframe_request_roundtrip) {
    FeedbackPacket packet;
    packet.type = FeedbackType::KeyframeRequest;
    packet.sessionTag = 5;
    packet.feedbackSeq = 1;
    packet.frameId = 42;
    packet.reason = 2;
    auto encoded = encodeFeedbackPacket(packet, ByteView(kKey));
    LST_CHECK(encoded.ok());
    LST_EQ(encoded.value().size(), kFeedbackHeaderSize + kFeedbackHmacSize);
    auto decoded = decodeFeedbackPacket(ByteView(encoded.value()), ByteView(kKey));
    LST_CHECK(decoded.ok());
    LST_EQ(static_cast<int>(decoded.value().type),
           static_cast<int>(FeedbackType::KeyframeRequest));
    LST_EQ(decoded.value().reason, 2);
    LST_CHECK(decoded.value().bitmap.empty());

    // 非 NACK 不允许携带 bitmap
    FeedbackPacket invalid = packet;
    invalid.bitmap = Bytes{1};
    LST_STATUS(encodeFeedbackPacket(invalid, ByteView(kKey)).status(), Status::OutOfRange);
    // NACK 必须带 bitmap
    FeedbackPacket emptyNack;
    emptyNack.type = FeedbackType::Nack;
    LST_STATUS(encodeFeedbackPacket(emptyNack, ByteView(kKey)).status(), Status::OutOfRange);
}

LST_TEST(feedback_hmac_and_tamper) {
    FeedbackPacket packet;
    packet.type = FeedbackType::Nack;
    packet.sessionTag = 1;
    packet.feedbackSeq = 2;
    packet.frameId = 3;
    packet.bitmap = Bytes{0xFF, 0x00};
    auto encoded = encodeFeedbackPacket(packet, ByteView(kKey));
    LST_CHECK(encoded.ok());

    // 篡改 bitmap
    Bytes tampered = encoded.value();
    tampered[kFeedbackHeaderSize] ^= 0x01;
    LST_STATUS(decodeFeedbackPacket(ByteView(tampered), ByteView(kKey)).status(),
               Status::AuthFailed);

    // 篡改 sessionTag
    Bytes tamperedHeader = encoded.value();
    tamperedHeader[4] ^= 0x01;
    LST_STATUS(decodeFeedbackPacket(ByteView(tamperedHeader), ByteView(kKey)).status(),
               Status::AuthFailed);

    // 错误 key
    LST_STATUS(decodeFeedbackPacket(ByteView(encoded.value()), ByteView(fixedBytes(32, 0x01))).status(),
               Status::AuthFailed);

    // 截断：丢掉 1 字节后长度仍 ≥ 头+HMAC，HMAC 校验失败（AuthFailed）；
    // 短于最小长度时才报 Truncated。
    Bytes truncated = encoded.value();
    truncated.pop_back();
    LST_STATUS(decodeFeedbackPacket(ByteView(truncated), ByteView(kKey)).status(),
               Status::AuthFailed);
    Bytes tooShort(encoded.value().begin(), encoded.value().begin() + 10);
    LST_STATUS(decodeFeedbackPacket(ByteView(tooShort), ByteView(kKey)).status(),
               Status::Truncated);
}

LST_TEST(feedback_size_limits) {
    FeedbackPacket packet;
    packet.type = FeedbackType::Nack;
    packet.bitmap = Bytes(kFeedbackMaxBitmapLen + 1, 0x00);
    LST_STATUS(encodeFeedbackPacket(packet, ByteView(kKey)).status(), Status::OutOfRange);

    // 恰好 484 字节 bitmap 的包总长 512
    packet.bitmap = Bytes(kFeedbackMaxBitmapLen, 0x00);
    auto encoded = encodeFeedbackPacket(packet, ByteView(kKey));
    LST_CHECK(encoded.ok());
    LST_EQ(encoded.value().size(), kFeedbackMaxSize);

    // 超长输入在解码时拒绝
    Bytes oversize = encoded.value();
    oversize.push_back(0x00);
    LST_STATUS(decodeFeedbackPacket(ByteView(oversize), ByteView(kKey)).status(),
               Status::BadLength);
}

LST_TEST(feedback_header_field_validation) {
    FeedbackPacket packet;
    packet.type = FeedbackType::KeyframeRequest;
    packet.sessionTag = 1;
    packet.feedbackSeq = 1;
    packet.frameId = 1;
    packet.reason = 2;   // spec §8：KEYFRAME_REQ reason ∈ 1..5
    auto encoded = encodeFeedbackPacket(packet, ByteView(kKey));
    LST_CHECK(encoded.ok());

    Bytes badMagic = encoded.value();
    badMagic[0] = 0x00;
    // HMAC 也失效，先改 HMAC 无关的头字段校验顺序：magic 在 HMAC 之后校验，所以这里期望 AuthFailed
    LST_STATUS(decodeFeedbackPacket(ByteView(badMagic), ByteView(kKey)).status(),
               Status::AuthFailed);

    // 用正确 HMAC 但非法 bitmapLen 的包：手工重算 HMAC
    Bytes forged;
    writeU16(forged, kFeedbackMagic);
    writeU8(forged, kProtocolVersion);
    writeU8(forged, static_cast<std::uint8_t>(FeedbackType::KeyframeRequest));
    writeU32(forged, 1);
    writeU32(forged, 1);
    writeU32(forged, 1);
    writeU16(forged, 2);  // bitmapLen=2 但无 bitmap
    writeU16(forged, 0);
    // 追加 2 字节"bitmap"以匹配长度，但类型是 KEYFRAME_REQ → BadLength
    writeBytes(forged, Bytes{0, 0});
    Bytes mac = crypto::hmacSha256(ByteView(kKey), ByteView(forged));
    forged.insert(forged.end(), mac.begin(), mac.begin() + 8);
    LST_STATUS(decodeFeedbackPacket(ByteView(forged), ByteView(kKey)).status(),
               Status::BadLength);
}

LST_TEST(feedback_bitmap_helpers) {
    LST_EQ(bitmapBytesForFragments(1), static_cast<std::size_t>(1));
    LST_EQ(bitmapBytesForFragments(8), static_cast<std::size_t>(1));
    LST_EQ(bitmapBytesForFragments(9), static_cast<std::size_t>(2));
    LST_EQ(bitmapBytesForFragments(8192), static_cast<std::size_t>(1024));

    Bytes bitmap(2, 0);
    setBitmapBit(bitmap, 0);
    setBitmapBit(bitmap, 9);
    LST_CHECK(bitmapBit(ByteView(bitmap), 0));
    LST_CHECK(!bitmapBit(ByteView(bitmap), 1));
    LST_CHECK(bitmapBit(ByteView(bitmap), 9));
    LST_CHECK(!bitmapBit(ByteView(bitmap), 10));  // 越界返回 false
    LST_EQ(static_cast<int>(bitmap[0]), 0b00000001);
    LST_EQ(static_cast<int>(bitmap[1]), 0b00000010);
    // 越界写不改变内容
    setBitmapBit(bitmap, 100);
    LST_BYTES_EQ(bitmap, (Bytes{0b00000001, 0b00000010}));
}
