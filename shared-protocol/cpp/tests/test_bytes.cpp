// 基础字节工具测试
#include "test_framework.h"

#include "lsc/protocol/bytes.h"

using namespace lsc::protocol;

LST_TEST(bytes_le_roundtrip) {
    Bytes buffer;
    writeU8(buffer, 0x7F);
    writeU16(buffer, 0x1234);
    writeU32(buffer, 0x89ABCDEFu);
    writeU64(buffer, 0x0102030405060708ull);
    writeI16(buffer, -2);
    writeI32(buffer, -123456);
    writeString(buffer, "abc");

    LST_EQ(buffer.size(), static_cast<std::size_t>(1 + 2 + 4 + 8 + 2 + 4 + 3));
    // 小端逐字节检查
    const Bytes expected = {0x7F, 0x34, 0x12, 0xEF, 0xCD, 0xAB, 0x89, 0x08, 0x07, 0x06,
                            0x05, 0x04, 0x03, 0x02, 0x01, 0xFE, 0xFF, 0xC0, 0x1D, 0xFE,
                            0xFF, 0x61, 0x62, 0x63};
    LST_BYTES_EQ(buffer, expected);

    ByteReader reader(buffer);
    std::uint8_t u8 = 0;
    std::uint16_t u16 = 0;
    std::uint32_t u32 = 0;
    std::uint64_t u64 = 0;
    std::int16_t i16 = 0;
    std::int32_t i32 = 0;
    LST_CHECK(reader.readU8(u8));
    LST_EQ(static_cast<int>(u8), 0x7F);
    LST_CHECK(reader.readU16(u16));
    LST_EQ(static_cast<int>(u16), 0x1234);
    LST_CHECK(reader.readU32(u32));
    LST_EQ(u32, 0x89ABCDEFu);
    LST_CHECK(reader.readU64(u64));
    LST_EQ(u64, 0x0102030405060708ull);
    LST_CHECK(reader.readI16(i16));
    LST_EQ(static_cast<int>(i16), -2);
    LST_CHECK(reader.readI32(i32));
    LST_EQ(i32, -123456);
    ByteView rest;
    LST_CHECK(reader.readBytes(3, rest));
    LST_EQ(std::string(reinterpret_cast<const char *>(rest.data()), rest.size()), std::string("abc"));
    LST_CHECK(reader.atEnd());
}

LST_TEST(bytes_reader_truncation) {
    const Bytes data = {0x01, 0x02};
    ByteReader reader(data);
    std::uint16_t v16 = 0;
    LST_CHECK(reader.readU16(v16));  // 恰好 2 字节可以读完
    LST_EQ(static_cast<int>(v16), 0x0201);
    std::uint8_t v8 = 0;
    LST_CHECK(!reader.readU8(v8));  // 已到末尾
    std::uint32_t v32 = 0;
    LST_CHECK(!reader.readU32(v32));
    LST_CHECK(!reader.seek(data.size() + 1));

    ByteReader oneByte(Bytes{0x7F});
    std::uint16_t tooLarge = 0;
    LST_CHECK(!oneByte.readU16(tooLarge));
}

LST_TEST(bytes_hex_roundtrip) {
    const Bytes original = {0x00, 0x01, 0xDE, 0xAD, 0xBE, 0xEF, 0xFF};
    const std::string hex = toHex(original);
    LST_EQ(hex, std::string("0001deadbeefff"));
    auto parsed = fromHex(hex);
    LST_CHECK(parsed.has_value());
    LST_BYTES_EQ(*parsed, original);

    auto upper = fromHex("DEADBEEF");
    LST_CHECK(upper.has_value());
    LST_BYTES_EQ(*upper, (Bytes{0xDE, 0xAD, 0xBE, 0xEF}));

    LST_CHECK(!fromHex("abc").has_value());       // 奇数长度
    LST_CHECK(!fromHex("zz").has_value());        // 非十六进制
    LST_CHECK(fromHex("").has_value());           // 空串合法
    LST_EQ(fromHex("")->size(), static_cast<std::size_t>(0));
}

LST_TEST(bytes_utf8_validation) {
    LST_CHECK(isValidUtf8("plain ascii"));
    LST_CHECK(isValidUtf8("中文测试"));       // 3 字节序列
    LST_CHECK(isValidUtf8("😀"));             // 4 字节序列

    const Bytes c0 = {0xC0, 0x80};            // 过长编码
    LST_CHECK(!isValidUtf8(ByteView(c0)));
    const Bytes lone = {0x80};                // 孤立续字节
    LST_CHECK(!isValidUtf8(ByteView(lone)));
    const Bytes surrogate = {0xED, 0xA0, 0x80};  // U+D800
    LST_CHECK(!isValidUtf8(ByteView(surrogate)));
    const Bytes truncated = {0xE4, 0xB8};     // 截断的 3 字节序列
    LST_CHECK(!isValidUtf8(ByteView(truncated)));
    const Bytes tooHigh = {0xF4, 0x90, 0x80, 0x80};  // > U+10FFFF
    LST_CHECK(!isValidUtf8(ByteView(tooHigh)));
}

LST_TEST(bytes_status_names_are_stable) {
    LST_EQ(std::string(statusName(Status::Ok)), std::string("Ok"));
    LST_EQ(std::string(statusName(Status::AuthFailed)), std::string("AuthFailed"));
    LST_EQ(std::string(statusName(Status::Internal)), std::string("Internal"));
}

LST_TEST(bytes_secure_zero) {
    Bytes buffer = {1, 2, 3, 4};
    secureZero(buffer);
    for (std::uint8_t b : buffer) LST_EQ(static_cast<int>(b), 0);
}

LST_TEST(bytes_concat) {
    const Bytes a = {1, 2};
    const Bytes b = {3};
    const Bytes c = concat({ByteView(a), ByteView(b)});
    LST_BYTES_EQ(c, (Bytes{1, 2, 3}));
}
