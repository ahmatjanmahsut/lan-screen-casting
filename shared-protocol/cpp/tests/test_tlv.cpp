// TLV 读写测试
#include "test_framework.h"

#include "lsc/protocol/tlv.h"

using namespace lsc::protocol;

LST_TEST(tlv_writer_reader_roundtrip) {
    TlvWriter writer;
    writer.putU8(Tag::Codec, 2);
    writer.putU16(Tag::Width, 1920);
    writer.putI16(Tag::Wheel, -120);
    writer.putU32(Tag::BitrateKbps, 16000);
    writer.putU64(Tag::Caps, 0x0000000000010003ull);
    writer.putBytes(Tag::Proof, Bytes{0xAA, 0xBB});
    writer.putString(Tag::DeviceName, "客厅电视");
    LST_CHECK(writer.ok());
    LST_EQ(writer.count(), static_cast<std::size_t>(7));

    const Bytes body = writer.bytes();
    TlvReader reader{ByteView(body)};
    LST_CHECK(reader.ok());
    LST_EQ(reader.size(), static_cast<std::size_t>(7));

    Status st = Status::Ok;
    LST_EQ(static_cast<int>(*tlvU8(reader, Tag::Codec, st)), 2);
    LST_EQ(static_cast<int>(*tlvU16(reader, Tag::Width, st)), 1920);
    LST_EQ(static_cast<int>(*tlvI16(reader, Tag::Wheel, st)), -120);
    LST_EQ(*tlvU32(reader, Tag::BitrateKbps, st), 16000u);
    LST_EQ(*tlvU64(reader, Tag::Caps, st), 0x0000000000010003ull);
    LST_BYTES_EQ(*tlvBytes(reader, Tag::Proof, st, 32), (Bytes{0xAA, 0xBB}));
    LST_EQ(*tlvString(reader, Tag::DeviceName, st, 64), std::string("客厅电视"));
    LST_STATUS(st, Status::Ok);

    // 实际编码字节：tag(2)+len(2)+value
    LST_EQ(body[0], static_cast<std::uint8_t>(0x20));
    LST_EQ(body[1], static_cast<std::uint8_t>(0x00));
    LST_EQ(body[2], static_cast<std::uint8_t>(0x01));
    LST_EQ(body[3], static_cast<std::uint8_t>(0x00));

    // 不存在的 tag 返回 nullopt 且不改变状态
    LST_CHECK(!tlvU8(reader, Tag::Quality, st).has_value());
    LST_STATUS(st, Status::Ok);
    LST_CHECK(!reader.has(Tag::Quality));
}

LST_TEST(tlv_unknown_tag_skipped) {
    // 手工构造：未知 tag 0x0099 在前，已知 0x0020 在后。
    Bytes body;
    writeU16(body, 0x0099);
    writeU16(body, 3);
    writeBytes(body, Bytes{1, 2, 3});
    writeU16(body, 0x0020);
    writeU16(body, 1);
    writeU8(body, 1);

    TlvReader reader{ByteView(body)};
    LST_CHECK(reader.ok());
    LST_EQ(reader.size(), static_cast<std::size_t>(2));
    Status st = Status::Ok;
    LST_EQ(static_cast<int>(*tlvU8(reader, Tag::Codec, st)), 1);
    LST_STATUS(st, Status::Ok);
}

LST_TEST(tlv_truncated_value) {
    Bytes body;
    writeU16(body, 0x0020);
    writeU16(body, 4);      // 声明 4 字节，实际只有 1 字节
    writeU8(body, 0x01);
    TlvReader reader{ByteView(body)};
    LST_STATUS(reader.status(), Status::Truncated);

    Bytes shortHeader;
    writeU16(shortHeader, 0x0020);
    writeU8(shortHeader, 0x01);
    TlvReader reader2{ByteView(shortHeader)};
    LST_STATUS(reader2.status(), Status::Truncated);
}

LST_TEST(tlv_too_many_fields) {
    TlvWriter writer;
    for (int i = 0; i < 129; ++i) writer.putU8(Tag::Quality, 1);
    LST_STATUS(writer.status(), Status::TooManyFields);
    // 128 条可以成功
    TlvWriter okWriter;
    for (int i = 0; i < 128; ++i) okWriter.putU8(Tag::Quality, 1);
    LST_STATUS(okWriter.status(), Status::Ok);
    TlvReader reader{ByteView(okWriter.bytes())};
    LST_CHECK(reader.ok());
    LST_EQ(reader.size(), static_cast<std::size_t>(128));
}

LST_TEST(tlv_nesting_depth) {
    // 构造 5 层容器嵌套（Data 容器套 Data 容器），第 5 层解析时必须报 DepthExceeded。
    Bytes l5;
    writeU16(l5, 0x0071);
    writeU16(l5, 0);
    Bytes l4;
    writeU16(l4, 0x0071);
    writeU16(l4, static_cast<std::uint16_t>(l5.size()));
    writeBytes(l4, l5);
    Bytes l3;
    writeU16(l3, 0x0071);
    writeU16(l3, static_cast<std::uint16_t>(l4.size()));
    writeBytes(l3, l4);
    Bytes l2;
    writeU16(l2, 0x0071);
    writeU16(l2, static_cast<std::uint16_t>(l3.size()));
    writeBytes(l2, l3);
    Bytes l1;
    writeU16(l1, 0x0071);
    writeU16(l1, static_cast<std::uint16_t>(l2.size()));
    writeBytes(l1, l2);

    TlvReader r1{ByteView(l1), 1};
    LST_CHECK(r1.ok());
    auto r2 = r1.sub(Tag::Data);
    LST_CHECK(r2.has_value());
    LST_CHECK(r2->ok());
    auto r3 = r2->sub(Tag::Data);
    LST_CHECK(r3.has_value());
    LST_CHECK(r3->ok());
    auto r4 = r3->sub(Tag::Data);
    LST_CHECK(r4.has_value());
    LST_CHECK(r4->ok());
    auto r5 = r4->sub(Tag::Data);
    LST_CHECK(r5.has_value());
    LST_STATUS(r5->status(), Status::DepthExceeded);
}

LST_TEST(tlv_string_utf8_enforced) {
    TlvWriter writer;
    const Bytes invalid = {0xC0, 0x80};
    writer.putString(Tag::DeviceName, std::string(reinterpret_cast<const char *>(invalid.data()), 2));
    LST_STATUS(writer.status(), Status::InvalidEncoding);
    LST_EQ(writer.count(), static_cast<std::size_t>(0));

    // 解码方向：非法 UTF-8 的字符串字段
    Bytes body;
    writeU16(body, static_cast<std::uint16_t>(Tag::DeviceName));
    writeU16(body, 2);
    writeBytes(body, invalid);
    TlvReader reader{ByteView(body)};
    Status st = Status::Ok;
    auto text = tlvString(reader, Tag::DeviceName, st, 64);
    LST_CHECK(!text.has_value());
    LST_STATUS(st, Status::InvalidEncoding);
}

LST_TEST(tlv_fixed_length_enforced) {
    Bytes body;
    writeU16(body, static_cast<std::uint16_t>(Tag::Width));
    writeU16(body, 1);  // u16 字段却只有 1 字节
    writeU8(body, 1);
    TlvReader reader{ByteView(body)};
    Status st = Status::Ok;
    LST_CHECK(!tlvU16(reader, Tag::Width, st).has_value());
    LST_STATUS(st, Status::BadLength);
}

LST_TEST(tlv_strip_tag) {
    TlvWriter writer;
    writer.putBytes(Tag::DeviceId, Bytes(16, 0x11));
    writer.putBytes(Tag::Proof, Bytes(32, 0x22));
    writer.putU8(Tag::SasAck, 1);
    const Bytes body = writer.bytes();

    auto stripped = stripTlv(ByteView(body), Tag::Proof);
    LST_CHECK(stripped.has_value());
    TlvReader reader{ByteView(*stripped)};
    LST_CHECK(reader.ok());
    LST_EQ(reader.size(), static_cast<std::size_t>(2));
    LST_CHECK(!reader.has(Tag::Proof));

    LST_CHECK(!stripTlv(ByteView(body), Tag::Trusted).has_value());
}

LST_TEST(tlv_writer_size_limit) {
    TlvWriter writer;
    // 单字段长度上限 65535
    Bytes huge(70000, 0x01);
    writer.putBytes(Tag::Data, ByteView(huge));
    LST_STATUS(writer.status(), Status::BadLength);
}
