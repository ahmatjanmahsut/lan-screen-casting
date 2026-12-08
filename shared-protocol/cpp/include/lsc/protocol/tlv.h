// LanScreen 协议库 — TLV 读写（spec/protocol.md §4）
//
// 编码：u16 tag || u16 len || value[len]，整数 little-endian。
// 约束：条目 ≤ 128、单字段 ≤ 65535 B、嵌套 ≤ 4 层、整条 body ≤ 1 MiB。
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "lsc/protocol/bytes.h"
#include "lsc/protocol/types.h"

namespace lsc::protocol {

struct TlvEntry {
    Tag tag;
    ByteView value;
    std::size_t headerOffset;  // 在原始 body 中的起始偏移（用于安全剔除某条 TLV）
};

// 单字段 value 上限（spec/tags.md 的 max 列）；0 表示未知 tag，不限制。
std::size_t maxValueLen(Tag tag) noexcept;

// TLV 写入器：所有 put* 都不会抛异常；越界/超限时把 status() 置为非 Ok 并丢弃该字段。
class TlvWriter {
public:
    TlvWriter() = default;

    void putU8(Tag tag, std::uint8_t value);
    void putBool(Tag tag, bool value) { putU8(tag, value ? 1 : 0); }
    void putU16(Tag tag, std::uint16_t value);
    void putI16(Tag tag, std::int16_t value);
    void putU32(Tag tag, std::uint32_t value);
    void putI32(Tag tag, std::int32_t value);
    void putU64(Tag tag, std::uint64_t value);
    void putBytes(Tag tag, ByteView value);
    void putString(Tag tag, std::string_view value);
    // 容器：value 为调用方预先编码好的 TLV 序列（本类不负责嵌套深度，由读取方校验）。
    void putContainer(Tag tag, ByteView innerTlvs);

    const Bytes &bytes() const noexcept { return buffer_; }
    Bytes take() { return std::move(buffer_); }
    Status status() const noexcept { return status_; }
    bool ok() const noexcept { return status_ == Status::Ok; }
    std::size_t count() const noexcept { return count_; }

private:
    bool beginField(Tag tag, std::size_t len);
    Bytes buffer_;
    Status status_ = Status::Ok;
    std::size_t count_ = 0;
};

// TLV 读取器：构造即校验；未知 tag 不报错（调用方跳过）。
class TlvReader {
public:
    explicit TlvReader(ByteView body, int depth = 0);

    Status status() const noexcept { return status_; }
    bool ok() const noexcept { return status_ == Status::Ok; }
    std::size_t size() const noexcept { return entries_.size(); }
    bool has(Tag tag) const noexcept;
    std::optional<ByteView> find(Tag tag) const noexcept;
    // 取容器字段并解析为子读取器（深度 +1）。
    std::optional<TlvReader> sub(Tag tag) const;
    const std::vector<TlvEntry> &entries() const noexcept { return entries_; }

private:
    std::vector<TlvEntry> entries_;
    Status status_ = Status::Ok;
    int depth_ = 0;
};

// 从 TLV 序列中剔除指定 tag（只剔除第一条），用于 proof 计算的 bodyNoProof。
std::optional<Bytes> stripTlv(ByteView body, Tag tag);

// 便捷读取：字段存在但长度/取值非法时返回 nullopt 并置 status。
std::optional<std::uint8_t> tlvU8(const TlvReader &reader, Tag tag, Status &status);
std::optional<std::uint16_t> tlvU16(const TlvReader &reader, Tag tag, Status &status);
std::optional<std::uint32_t> tlvU32(const TlvReader &reader, Tag tag, Status &status);
std::optional<std::uint64_t> tlvU64(const TlvReader &reader, Tag tag, Status &status);
std::optional<std::int16_t> tlvI16(const TlvReader &reader, Tag tag, Status &status);
std::optional<std::int32_t> tlvI32(const TlvReader &reader, Tag tag, Status &status);
std::optional<std::string> tlvString(const TlvReader &reader, Tag tag, Status &status,
                                     std::size_t maxLen = 512);
std::optional<Bytes> tlvBytes(const TlvReader &reader, Tag tag, Status &status,
                              std::size_t maxLen = 65);

}  // namespace lsc::protocol
