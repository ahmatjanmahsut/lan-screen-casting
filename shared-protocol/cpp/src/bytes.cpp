// LanScreen 协议库 — 基础字节工具实现
#include "lsc/protocol/bytes.h"

#include <array>
#include <cstring>

namespace lsc::protocol {

const char *statusName(Status status) noexcept {
    switch (status) {
        case Status::Ok: return "Ok";
        case Status::Truncated: return "Truncated";
        case Status::BadMagic: return "BadMagic";
        case Status::BadVersion: return "BadVersion";
        case Status::BadType: return "BadType";
        case Status::BadLength: return "BadLength";
        case Status::TooManyFields: return "TooManyFields";
        case Status::DepthExceeded: return "DepthExceeded";
        case Status::MissingField: return "MissingField";
        case Status::OutOfRange: return "OutOfRange";
        case Status::InvalidEncoding: return "InvalidEncoding";
        case Status::AuthFailed: return "AuthFailed";
        case Status::CryptoFailed: return "CryptoFailed";
        case Status::Replay: return "Replay";
        case Status::BadSession: return "BadSession";
        case Status::Unsupported: return "Unsupported";
        case Status::Internal: return "Internal";
    }
    return "Unknown";
}

// ---------- 小端写入 ----------

void writeU8(Bytes &out, std::uint8_t v) { out.push_back(v); }

void writeU16(Bytes &out, std::uint16_t v) {
    out.push_back(static_cast<std::uint8_t>(v & 0xFF));
    out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFF));
}

void writeU32(Bytes &out, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<std::uint8_t>((v >> (8 * i)) & 0xFF));
}

void writeU64(Bytes &out, std::uint64_t v) {
    for (int i = 0; i < 8; ++i) out.push_back(static_cast<std::uint8_t>((v >> (8 * i)) & 0xFF));
}

void writeI16(Bytes &out, std::int16_t v) { writeU16(out, static_cast<std::uint16_t>(v)); }
void writeI32(Bytes &out, std::int32_t v) { writeU32(out, static_cast<std::uint32_t>(v)); }

void writeBytes(Bytes &out, ByteView v) { out.insert(out.end(), v.begin(), v.end()); }
void writeString(Bytes &out, std::string_view v) {
    out.insert(out.end(), reinterpret_cast<const std::uint8_t *>(v.data()),
               reinterpret_cast<const std::uint8_t *>(v.data()) + v.size());
}

// ---------- 顺序读取 ----------

bool ByteReader::readU8(std::uint8_t &v) {
    if (remaining() < 1) return false;
    v = data_[pos_++];
    return true;
}

bool ByteReader::readU16(std::uint16_t &v) {
    if (remaining() < 2) return false;
    v = static_cast<std::uint16_t>(data_[pos_]) |
        static_cast<std::uint16_t>(static_cast<std::uint16_t>(data_[pos_ + 1]) << 8);
    pos_ += 2;
    return true;
}

bool ByteReader::readU32(std::uint32_t &v) {
    if (remaining() < 4) return false;
    v = 0;
    for (int i = 0; i < 4; ++i) v |= static_cast<std::uint32_t>(data_[pos_ + i]) << (8 * i);
    pos_ += 4;
    return true;
}

bool ByteReader::readU64(std::uint64_t &v) {
    if (remaining() < 8) return false;
    v = 0;
    for (int i = 0; i < 8; ++i) v |= static_cast<std::uint64_t>(data_[pos_ + i]) << (8 * i);
    pos_ += 8;
    return true;
}

bool ByteReader::readI16(std::int16_t &v) {
    std::uint16_t raw = 0;
    if (!readU16(raw)) return false;
    v = static_cast<std::int16_t>(raw);
    return true;
}

bool ByteReader::readI32(std::int32_t &v) {
    std::uint32_t raw = 0;
    if (!readU32(raw)) return false;
    v = static_cast<std::int32_t>(raw);
    return true;
}

bool ByteReader::readBytes(std::size_t n, ByteView &out) {
    if (remaining() < n) return false;
    out = data_.subspan(pos_, n);
    pos_ += n;
    return true;
}

bool ByteReader::seek(std::size_t pos) {
    if (pos > data_.size()) return false;
    pos_ = pos;
    return true;
}

Bytes concat(std::initializer_list<ByteView> parts) {
    std::size_t total = 0;
    for (const auto &p : parts) total += p.size();
    Bytes out;
    out.reserve(total);
    for (const auto &p : parts) out.insert(out.end(), p.begin(), p.end());
    return out;
}

// ---------- 十六进制 ----------

static char hexDigit(std::uint8_t v) {
    return static_cast<char>(v < 10 ? ('0' + v) : ('a' + (v - 10)));
}

std::string toHex(ByteView data) {
    std::string out;
    out.reserve(data.size() * 2);
    for (std::uint8_t b : data) {
        out.push_back(hexDigit(static_cast<std::uint8_t>(b >> 4)));
        out.push_back(hexDigit(static_cast<std::uint8_t>(b & 0x0F)));
    }
    return out;
}

static int hexValue(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

std::optional<Bytes> fromHex(std::string_view hex) {
    if (hex.size() % 2 != 0) return std::nullopt;
    Bytes out;
    out.reserve(hex.size() / 2);
    for (std::size_t i = 0; i < hex.size(); i += 2) {
        const int hi = hexValue(hex[i]);
        const int lo = hexValue(hex[i + 1]);
        if (hi < 0 || lo < 0) return std::nullopt;
        out.push_back(static_cast<std::uint8_t>((hi << 4) | lo));
    }
    return out;
}

// ---------- UTF-8 ----------

bool isValidUtf8(ByteView data) {
    std::size_t i = 0;
    while (i < data.size()) {
        const std::uint8_t c = data[i];
        if (c < 0x80) {
            ++i;
            continue;
        }
        std::size_t extra = 0;
        std::uint32_t cp = 0;
        if ((c & 0xE0) == 0xC0) {
            extra = 1;
            cp = c & 0x1Fu;
            if (cp < 2) return false;  // 过长编码（C0/C1）
        } else if ((c & 0xF0) == 0xE0) {
            extra = 2;
            cp = c & 0x0Fu;
        } else if ((c & 0xF8) == 0xF0) {
            extra = 3;
            cp = c & 0x07u;
        } else {
            return false;  // 0x80-0xBF 孤立续字节或 0xF8+ 非法首字节
        }
        if (i + extra >= data.size()) return false;
        for (std::size_t k = 1; k <= extra; ++k) {
            const std::uint8_t b = data[i + k];
            if ((b & 0xC0) != 0x80) return false;
            cp = (cp << 6) | (b & 0x3Fu);
        }
        if (extra == 2 && cp < 0x800) return false;
        if (extra == 3 && cp < 0x10000) return false;
        if (cp >= 0xD800 && cp <= 0xDFFF) return false;  // 代理区
        if (cp > 0x10FFFF) return false;
        i += extra + 1;
    }
    return true;
}

bool isValidUtf8(std::string_view text) {
    return isValidUtf8(ByteView(reinterpret_cast<const std::uint8_t *>(text.data()), text.size()));
}

// ---------- 安全清零 ----------

void secureZero(void *p, std::size_t n) noexcept {
    volatile std::uint8_t *vp = static_cast<volatile std::uint8_t *>(p);
    while (n--) *vp++ = 0;
}

void secureZero(Bytes &buffer) noexcept {
    if (!buffer.empty()) secureZero(buffer.data(), buffer.size());
}

}  // namespace lsc::protocol
