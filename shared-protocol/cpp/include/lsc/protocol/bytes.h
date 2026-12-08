// LanScreen 协议库 — 字节与错误基础工具
//
// 约定：所有定长整数一律 little-endian；字符串 UTF-8 无 NUL 结尾。
// 本文件不依赖 Qt，也不依赖任何第三方库。
#pragma once

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lsc::protocol {

using Bytes = std::vector<std::uint8_t>;
using ByteView = std::span<const std::uint8_t>;

// 协议库内部状态。取值与线上错误码（spec/protocol.md §13）分开：
// 这里只表达"解析/校验/加密"层面的结果，错误码由上层映射。
enum class Status : std::uint16_t {
    Ok = 0,
    Truncated,        // 字节不足
    BadMagic,         // magic 不匹配
    BadVersion,       // 版本不支持
    BadType,          // 未知消息类型
    BadLength,        // 字段长度与实际不符
    TooManyFields,    // TLV 条目超过 128
    DepthExceeded,    // TLV 嵌套超过 4 层
    MissingField,     // 缺少必需字段
    OutOfRange,       // 字段值越界
    InvalidEncoding,  // 非法 UTF-8 / 布尔值非 0/1
    AuthFailed,       // HMAC/tag/签名校验失败
    CryptoFailed,     // 加密原语调用失败
    Replay,           // 重放/重复包
    BadSession,       // sessionTag 不匹配
    Unsupported,      // 未实现的分支
    Internal,         // 内部错误（如内存/句柄）
};

const char *statusName(Status status) noexcept;

// 极简 Result：要么带值，要么带状态。T 必须可默认构造（本库所有类型都满足）。
template <typename T>
class Result {
public:
    Result(T value) : status_(Status::Ok), value_(std::move(value)) {}
    Result(Status status) : status_(status) {}
    Result(const Result &) = default;
    Result(Result &&) noexcept = default;
    Result &operator=(const Result &) = default;
    Result &operator=(Result &&) noexcept = default;

    bool ok() const noexcept { return status_ == Status::Ok; }
    explicit operator bool() const noexcept { return ok(); }
    Status status() const noexcept { return status_; }

    const T &value() const & { return value_; }
    T &value() & { return value_; }
    T &&take() { return std::move(value_); }

    // 失败时返回兜底值，便于上层写"可选字段"逻辑。
    T valueOr(T fallback) const { return ok() ? value_ : std::move(fallback); }

private:
    Status status_;
    T value_{};
};

// 只表达成功/失败的 Result。
class StatusResult {
public:
    StatusResult() noexcept = default;
    StatusResult(Status status) noexcept : status_(status) {}
    bool ok() const noexcept { return status_ == Status::Ok; }
    explicit operator bool() const noexcept { return ok(); }
    Status status() const noexcept { return status_; }

private:
    Status status_ = Status::Ok;
};

// ---------- 小端读写 ----------

void writeU8(Bytes &out, std::uint8_t v);
void writeU16(Bytes &out, std::uint16_t v);
void writeU32(Bytes &out, std::uint32_t v);
void writeU64(Bytes &out, std::uint64_t v);
void writeI16(Bytes &out, std::int16_t v);
void writeI32(Bytes &out, std::int32_t v);
void writeBytes(Bytes &out, ByteView v);
void writeString(Bytes &out, std::string_view v);

// 顺序读取器：任何越界都返回 false，调用方负责映射 Status。
class ByteReader {
public:
    explicit ByteReader(ByteView data) : data_(data) {}

    bool readU8(std::uint8_t &v);
    bool readU16(std::uint16_t &v);
    bool readU32(std::uint32_t &v);
    bool readU64(std::uint64_t &v);
    bool readI16(std::int16_t &v);
    bool readI32(std::int32_t &v);
    bool readBytes(std::size_t n, ByteView &out);

    std::size_t offset() const noexcept { return pos_; }
    std::size_t remaining() const noexcept { return data_.size() - pos_; }
    ByteView rest() const noexcept { return data_.subspan(pos_); }
    bool atEnd() const noexcept { return pos_ == data_.size(); }
    // 回到指定偏移（仅允许向回或原地，解析压缩指针时用不到，这里只用于顺序结构）。
    bool seek(std::size_t pos);

private:
    ByteView data_;
    std::size_t pos_ = 0;
};

// 把多个片段拼接成一个 Bytes。
Bytes concat(std::initializer_list<ByteView> parts);

// ---------- 十六进制 ----------

std::string toHex(ByteView data);
// 解析失败（奇数长度/非法字符）返回 nullopt；忽略大小写。
std::optional<Bytes> fromHex(std::string_view hex);

// ---------- UTF-8 ----------

// 严格 UTF-8 校验：拒绝过长编码、代理区、超出 U+10FFFF。
bool isValidUtf8(ByteView data);
bool isValidUtf8(std::string_view text);

// ---------- 安全清零 ----------

// 用编译器无法优化掉的方式清零内存（易失写）。
void secureZero(void *p, std::size_t n) noexcept;
void secureZero(Bytes &buffer) noexcept;

}  // namespace lsc::protocol
