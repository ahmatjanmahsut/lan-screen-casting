// LanScreen 协议库 — TLV 读写实现
#include "lsc/protocol/tlv.h"

namespace lsc::protocol {

std::size_t maxValueLen(Tag tag) noexcept {
    switch (tag) {
        case Tag::DeviceId:
        case Tag::Nonce:
        case Tag::ResumeToken: return 16;
        case Tag::DeviceName:
        case Tag::Model:
        case Tag::TargetId:
        case Tag::Mime: return 64;
        case Tag::AppVersion: return 32;
        case Tag::EphPub:
        case Tag::IdentityPub: return 65;
        case Tag::IdentitySig: return 64;
        case Tag::Proof: return 32;
        case Tag::Fingerprint: return 32;
        case Tag::ErrorText: return 512;
        case Tag::Text: return 256;
        case Tag::FragBitmap: return 1024;
        case Tag::Data: return 262144;
        case Tag::StatsIntervalMs: return 2;
        case Tag::EncoderOutKbps: return 4;
        case Tag::QosAction: return 1;
        default: return 0;
    }
}

// ---------- TlvWriter ----------

bool TlvWriter::beginField(Tag tag, std::size_t len) {
    if (status_ != Status::Ok) return false;
    if (count_ >= kMaxTlvCount) {
        status_ = Status::TooManyFields;
        return false;
    }
    if (len > 0xFFFF) {
        status_ = Status::BadLength;
        return false;
    }
    const std::size_t maxLen = maxValueLen(tag);
    if (maxLen != 0 && len > maxLen) {
        status_ = Status::OutOfRange;
        return false;
    }
    if (buffer_.size() + 4 + len > kMaxControlBody) {
        status_ = Status::BadLength;
        return false;
    }
    writeU16(buffer_, static_cast<std::uint16_t>(tag));
    writeU16(buffer_, static_cast<std::uint16_t>(len));
    ++count_;
    return true;
}

void TlvWriter::putU8(Tag tag, std::uint8_t value) {
    if (!beginField(tag, 1)) return;
    writeU8(buffer_, value);
}

void TlvWriter::putU16(Tag tag, std::uint16_t value) {
    if (!beginField(tag, 2)) return;
    writeU16(buffer_, value);
}

void TlvWriter::putI16(Tag tag, std::int16_t value) {
    if (!beginField(tag, 2)) return;
    writeI16(buffer_, value);
}

void TlvWriter::putU32(Tag tag, std::uint32_t value) {
    if (!beginField(tag, 4)) return;
    writeU32(buffer_, value);
}

void TlvWriter::putI32(Tag tag, std::int32_t value) {
    if (!beginField(tag, 4)) return;
    writeI32(buffer_, value);
}

void TlvWriter::putU64(Tag tag, std::uint64_t value) {
    if (!beginField(tag, 8)) return;
    writeU64(buffer_, value);
}

void TlvWriter::putBytes(Tag tag, ByteView value) {
    if (!beginField(tag, value.size())) return;
    writeBytes(buffer_, value);
}

void TlvWriter::putString(Tag tag, std::string_view value) {
    // 拒绝写出非法 UTF-8，避免对端解码时出现替换字符。
    if (!isValidUtf8(value)) {
        status_ = Status::InvalidEncoding;
        return;
    }
    if (!beginField(tag, value.size())) return;
    writeString(buffer_, value);
}

void TlvWriter::putContainer(Tag tag, ByteView innerTlvs) {
    if (!beginField(tag, innerTlvs.size())) return;
    writeBytes(buffer_, innerTlvs);
}

// ---------- TlvReader ----------

TlvReader::TlvReader(ByteView body, int depth) : depth_(depth) {
    if (depth_ > static_cast<int>(kMaxTlvDepth)) {
        status_ = Status::DepthExceeded;
        return;
    }
    ByteReader reader(body);
    while (!reader.atEnd()) {
        if (entries_.size() >= kMaxTlvCount) {
            status_ = Status::TooManyFields;
            return;
        }
        const std::size_t offset = reader.offset();
        std::uint16_t tag = 0;
        std::uint16_t len = 0;
        if (!reader.readU16(tag) || !reader.readU16(len)) {
            status_ = Status::Truncated;
            return;
        }
        ByteView value;
        if (!reader.readBytes(len, value)) {
            status_ = Status::Truncated;
            return;
        }
        entries_.push_back(TlvEntry{static_cast<Tag>(tag), value, offset});
    }
}

bool TlvReader::has(Tag tag) const noexcept {
    for (const auto &e : entries_) {
        if (e.tag == tag) return true;
    }
    return false;
}

std::optional<ByteView> TlvReader::find(Tag tag) const noexcept {
    // 同一 tag 重复出现时取第一条（规范 §4）。
    for (const auto &e : entries_) {
        if (e.tag == tag) return e.value;
    }
    return std::nullopt;
}

std::optional<TlvReader> TlvReader::sub(Tag tag) const {
    auto v = find(tag);
    if (!v) return std::nullopt;
    return TlvReader(*v, depth_ + 1);
}

std::optional<Bytes> stripTlv(ByteView body, Tag tag) {
    ByteReader reader(body);
    while (!reader.atEnd()) {
        const std::size_t offset = reader.offset();
        std::uint16_t rawTag = 0;
        std::uint16_t len = 0;
        if (!reader.readU16(rawTag) || !reader.readU16(len)) return std::nullopt;
        ByteView value;
        if (!reader.readBytes(len, value)) return std::nullopt;
        if (static_cast<Tag>(rawTag) == tag) {
            Bytes out;
            out.reserve(body.size() - (4 + len));
            out.insert(out.end(), body.begin(), body.begin() + static_cast<std::ptrdiff_t>(offset));
            out.insert(out.end(), body.begin() + static_cast<std::ptrdiff_t>(offset + 4 + len),
                       body.end());
            return out;
        }
    }
    return std::nullopt;
}

// ---------- 便捷读取 ----------

namespace {
bool checkLen(ByteView value, std::size_t expected) { return value.size() == expected; }
}  // namespace

std::optional<std::uint8_t> tlvU8(const TlvReader &reader, Tag tag, Status &status) {
    auto v = reader.find(tag);
    if (!v) return std::nullopt;
    if (!checkLen(*v, 1)) {
        status = Status::BadLength;
        return std::nullopt;
    }
    return (*v)[0];
}

std::optional<std::uint16_t> tlvU16(const TlvReader &reader, Tag tag, Status &status) {
    auto v = reader.find(tag);
    if (!v) return std::nullopt;
    if (!checkLen(*v, 2)) {
        status = Status::BadLength;
        return std::nullopt;
    }
    return static_cast<std::uint16_t>((*v)[0] | (static_cast<std::uint16_t>((*v)[1]) << 8));
}

std::optional<std::uint32_t> tlvU32(const TlvReader &reader, Tag tag, Status &status) {
    auto v = reader.find(tag);
    if (!v) return std::nullopt;
    if (!checkLen(*v, 4)) {
        status = Status::BadLength;
        return std::nullopt;
    }
    std::uint32_t out = 0;
    for (int i = 0; i < 4; ++i) out |= static_cast<std::uint32_t>((*v)[i]) << (8 * i);
    return out;
}

std::optional<std::uint64_t> tlvU64(const TlvReader &reader, Tag tag, Status &status) {
    auto v = reader.find(tag);
    if (!v) return std::nullopt;
    if (!checkLen(*v, 8)) {
        status = Status::BadLength;
        return std::nullopt;
    }
    std::uint64_t out = 0;
    for (int i = 0; i < 8; ++i) out |= static_cast<std::uint64_t>((*v)[i]) << (8 * i);
    return out;
}

std::optional<std::int16_t> tlvI16(const TlvReader &reader, Tag tag, Status &status) {
    auto v = tlvU16(reader, tag, status);
    if (!v) return std::nullopt;
    return static_cast<std::int16_t>(*v);
}

std::optional<std::int32_t> tlvI32(const TlvReader &reader, Tag tag, Status &status) {
    auto v = tlvU32(reader, tag, status);
    if (!v) return std::nullopt;
    return static_cast<std::int32_t>(*v);
}

std::optional<std::string> tlvString(const TlvReader &reader, Tag tag, Status &status,
                                     std::size_t maxLen) {
    auto v = reader.find(tag);
    if (!v) return std::nullopt;
    if (v->size() > maxLen) {
        status = Status::BadLength;
        return std::nullopt;
    }
    if (!isValidUtf8(*v)) {
        status = Status::InvalidEncoding;
        return std::nullopt;
    }
    return std::string(reinterpret_cast<const char *>(v->data()), v->size());
}

std::optional<Bytes> tlvBytes(const TlvReader &reader, Tag tag, Status &status,
                              std::size_t maxLen) {
    auto v = reader.find(tag);
    if (!v) return std::nullopt;
    if (v->size() > maxLen) {
        status = Status::BadLength;
        return std::nullopt;
    }
    return Bytes(v->begin(), v->end());
}

}  // namespace lsc::protocol
