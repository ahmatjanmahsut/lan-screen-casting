// LanScreen 协议库 — 发现协议实现（UDP 报文 + mDNS 记录）
#include "lsc/protocol/discovery.h"

#include <algorithm>
#include <array>
#include <cstring>

#include "lsc/protocol/tlv.h"

namespace lsc::protocol {

// ---------- UDP 发现报文 ----------

const char *discoveryTypeName(DiscoveryType type) noexcept {
    switch (type) {
        case DiscoveryType::Probe: return "PROBE";
        case DiscoveryType::Announce: return "ANNOUNCE";
        case DiscoveryType::Bye: return "BYE";
    }
    return "UNKNOWN";
}

Bytes encodeDiscovery(const DiscoveryMessage &msg) {
    TlvWriter writer;
    writer.putU16(Tag::ProtoMin, msg.protoMin);
    writer.putU16(Tag::ProtoMax, msg.protoMax);
    if (!msg.serverId.empty()) writer.putBytes(Tag::DeviceId, msg.serverId);
    if (!msg.alias.empty()) writer.putString(Tag::DeviceName, msg.alias);
    if (msg.type == DiscoveryType::Announce) {
        writer.putU16(Tag::MediaPort, msg.tcpPort);
        writer.putBytes(Tag::Fingerprint, msg.fingerprint);
        writer.putBool(Tag::Consent, msg.consentRequired);
    }
    // BYE 只带 proto + server_id（与 ANNOUNCE 区分，避免泄露端口信息）。
    const Bytes body = writer.bytes();
    if (body.size() > 0xFFFF) return {};

    Bytes out;
    out.reserve(kDiscoveryHeaderSize + body.size());
    writeU32(out, kDiscoveryMagic);
    writeU8(out, kProtocolVersion);
    writeU8(out, static_cast<std::uint8_t>(msg.type));
    writeU16(out, static_cast<std::uint16_t>(body.size()));
    writeU32(out, msg.requestId);
    writeBytes(out, body);
    return out;
}

Result<DiscoveryMessage> decodeDiscovery(ByteView datagram) {
    if (datagram.size() < kDiscoveryHeaderSize) return Status::Truncated;
    ByteReader reader(datagram);
    std::uint32_t magic = 0;
    std::uint8_t version = 0;
    std::uint8_t type = 0;
    std::uint16_t bodyLen = 0;
    std::uint32_t requestId = 0;
    if (!reader.readU32(magic) || magic != kDiscoveryMagic) return Status::BadMagic;
    if (!reader.readU8(version) || version != kProtocolVersion) return Status::BadVersion;
    if (!reader.readU8(type)) return Status::Truncated;
    if (type < 1 || type > 3) return Status::BadType;
    if (!reader.readU16(bodyLen)) return Status::Truncated;
    if (!reader.readU32(requestId)) return Status::Truncated;
    if (bodyLen != reader.remaining()) return Status::BadLength;

    DiscoveryMessage msg;
    msg.type = static_cast<DiscoveryType>(type);
    msg.requestId = requestId;

    TlvReader tlv(reader.rest());
    if (!tlv.ok()) return tlv.status();
    Status st = Status::Ok;
    if (auto v = tlvU16(tlv, Tag::ProtoMin, st)) msg.protoMin = *v;
    if (st != Status::Ok) return st;
    if (auto v = tlvU16(tlv, Tag::ProtoMax, st)) msg.protoMax = *v;
    if (st != Status::Ok) return st;
    if (auto v = tlvBytes(tlv, Tag::DeviceId, st, 16)) {
        if (v->size() != 16) return Status::BadLength;
        msg.serverId = std::move(*v);
    }
    if (st != Status::Ok) return st;
    if (auto v = tlvString(tlv, Tag::DeviceName, st, kDiscoveryMaxAliasBytes)) msg.alias = *v;
    if (st != Status::Ok) return st;
    if (auto v = tlvU16(tlv, Tag::MediaPort, st)) msg.tcpPort = *v;
    if (st != Status::Ok) return st;
    if (auto v = tlvBytes(tlv, Tag::Fingerprint, st, 32)) {
        if (v->size() != 32) return Status::BadLength;
        msg.fingerprint = std::move(*v);
    }
    if (st != Status::Ok) return st;
    if (auto v = tlvU8(tlv, Tag::Consent, st)) {
        if (*v > 1) return Status::InvalidEncoding;
        msg.consentRequired = *v == 1;
    }
    if (st != Status::Ok) return st;
    return msg;
}

bool isCompleteAnnounce(const DiscoveryMessage &msg) noexcept {
    return msg.type == DiscoveryType::Announce && msg.serverId.size() == 16 &&
           msg.fingerprint.size() == 32 && msg.tcpPort != 0 && !msg.alias.empty();
}

bool shouldStartSubnetScan(std::uint32_t elapsedMs) noexcept {
    return elapsedMs >= kSubnetScanStartDelayMs;
}

// ---------- mDNS ----------

namespace mdns {

namespace {

std::string toLowerAscii(std::string_view text) {
    std::string out(text);
    for (char &c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

// 按 UTF-8 边界截断到 maxBytes。
std::string truncateUtf8(std::string_view text, std::size_t maxBytes) {
    if (text.size() <= maxBytes) return std::string(text);
    std::size_t cut = maxBytes;
    while (cut > 0 && (static_cast<std::uint8_t>(text[cut]) & 0xC0) == 0x80) --cut;
    return std::string(text.substr(0, cut));
}

bool parseU16(std::string_view text, std::uint16_t &out) {
    if (text.empty() || text.size() > 5) return false;
    std::uint32_t value = 0;
    for (char c : text) {
        if (c < '0' || c > '9') return false;
        value = value * 10 + static_cast<std::uint32_t>(c - '0');
        if (value > 0xFFFF) return false;
    }
    out = static_cast<std::uint16_t>(value);
    return true;
}

// DNS 报文使用网络字节序（大端）；协议其余部分是小端，不要混用。
void writeU16Be(Bytes &out, std::uint16_t value) {
    out.push_back(static_cast<std::uint8_t>(value >> 8));
    out.push_back(static_cast<std::uint8_t>(value & 0xFF));
}

void writeU32Be(Bytes &out, std::uint32_t value) {
    for (int shift = 24; shift >= 0; shift -= 8)
        out.push_back(static_cast<std::uint8_t>((value >> shift) & 0xFF));
}

bool readU16Be(ByteReader &reader, std::uint16_t &value) {
    std::uint8_t hi = 0;
    std::uint8_t lo = 0;
    if (!reader.readU8(hi) || !reader.readU8(lo)) return false;
    value = static_cast<std::uint16_t>((hi << 8) | lo);
    return true;
}

bool readU32Be(ByteReader &reader, std::uint32_t &value) {
    std::uint32_t out = 0;
    for (int i = 0; i < 4; ++i) {
        std::uint8_t byte = 0;
        if (!reader.readU8(byte)) return false;
        out = (out << 8) | static_cast<std::uint32_t>(byte);
    }
    value = out;
    return true;
}

}  // namespace

std::string instanceLabel(const ServiceInfo &info) {
    const std::size_t take = std::min<std::size_t>(8, info.serverId.size());
    Bytes prefix(info.serverId.begin(), info.serverId.begin() + static_cast<std::ptrdiff_t>(take));
    return std::string(kInstancePrefix) + toHex(prefix);
}

std::vector<std::pair<std::string, std::string>> toTxtRecords(const ServiceInfo &info) {
    std::vector<std::pair<std::string, std::string>> records;
    records.emplace_back("v", std::to_string(info.version));
    records.emplace_back("id", toHex(info.serverId));
    records.emplace_back("alias", truncateUtf8(info.alias, kDiscoveryMaxAliasBytes));
    records.emplace_back("fp", toHex(info.fingerprint));
    records.emplace_back("port", std::to_string(info.port));
    records.emplace_back("consent", info.consentRequired ? "1" : "0");
    return records;
}

std::optional<ServiceInfo> fromTxtRecords(
    const std::vector<std::pair<std::string, std::string>> &records) {
    ServiceInfo info;
    bool hasId = false;
    bool hasFp = false;
    bool hasPort = false;
    for (const auto &[key, value] : records) {
        const std::string k = toLowerAscii(key);
        if (k == "v") {
            std::uint16_t v = 0;
            if (!parseU16(value, v) || v != 1) return std::nullopt;
            info.version = 1;
        } else if (k == "id") {
            auto id = fromHex(value);
            if (!id || id->size() != 16) return std::nullopt;
            info.serverId = std::move(*id);
            hasId = true;
        } else if (k == "alias") {
            info.alias = value;
        } else if (k == "fp") {
            auto fp = fromHex(value);
            if (!fp || fp->size() != 32) return std::nullopt;
            info.fingerprint = std::move(*fp);
            hasFp = true;
        } else if (k == "port") {
            std::uint16_t port = 0;
            if (!parseU16(value, port) || port == 0) return std::nullopt;
            info.port = port;
            hasPort = true;
        } else if (k == "consent") {
            if (value != "0" && value != "1") return std::nullopt;
            info.consentRequired = value == "1";
        }
    }
    if (!hasId || !hasFp || !hasPort) return std::nullopt;
    return info;
}

Bytes encodeTxtRdata(const std::vector<std::pair<std::string, std::string>> &records) {
    Bytes out;
    for (const auto &[key, value] : records) {
        const std::string item = key + "=" + value;
        if (item.empty() || item.size() > 255) return {};
        out.push_back(static_cast<std::uint8_t>(item.size()));
        writeString(out, item);
    }
    return out;
}

std::vector<std::pair<std::string, std::string>> decodeTxtRdata(ByteView rdata) {
    std::vector<std::pair<std::string, std::string>> records;
    std::size_t offset = 0;
    while (offset < rdata.size()) {
        const std::size_t length = rdata[offset++];
        if (length == 0) continue;
        if (offset + length > rdata.size()) {
            records.clear();
            return records;
        }
        const std::string item(reinterpret_cast<const char *>(rdata.data() + offset), length);
        offset += length;
        const std::size_t eq = item.find('=');
        if (eq == std::string::npos) {
            records.emplace_back(toLowerAscii(item), std::string());
        } else {
            records.emplace_back(toLowerAscii(item.substr(0, eq)), item.substr(eq + 1));
        }
    }
    return records;
}

Bytes encodeDnsName(std::string_view name) {
    Bytes out;
    std::size_t start = 0;
    while (start < name.size()) {
        std::size_t dot = name.find('.', start);
        if (dot == std::string_view::npos) dot = name.size();
        const std::size_t length = dot - start;
        if (length > 63) return {};  // 单标签上限
        if (length > 0) {
            out.push_back(static_cast<std::uint8_t>(length));
            writeString(out, name.substr(start, length));
        }
        start = dot + 1;
    }
    out.push_back(0);
    if (out.size() > 255) return {};
    return out;
}

namespace {
std::optional<std::string> decodeNameImpl(ByteView message, std::size_t &offset, int depth) {
    if (depth > 8) return std::nullopt;
    std::string name;
    std::size_t pos = offset;
    bool jumped = false;
    std::size_t consumed = 0;

    while (true) {
        if (pos >= message.size()) return std::nullopt;
        const std::uint8_t length = message[pos];
        if (length == 0) {
            ++pos;
            consumed = jumped ? consumed : pos;
            break;
        }
        if ((length & 0xC0) == 0xC0) {
            if (pos + 1 >= message.size()) return std::nullopt;
            const std::size_t pointer =
                (static_cast<std::size_t>(length & 0x3F) << 8) | message[pos + 1];
            if (!jumped) consumed = pos + 2;
            jumped = true;
            std::size_t target = pointer;
            auto rest = decodeNameImpl(message, target, depth + 1);
            if (!rest) return std::nullopt;
            if (!name.empty() && !rest->empty()) name.push_back('.');
            name += *rest;
            pos = consumed;
            break;
        }
        if ((length & 0xC0) != 0) return std::nullopt;  // 保留位非零
        if (pos + 1 + length > message.size()) return std::nullopt;
        if (!name.empty()) name.push_back('.');
        name.append(reinterpret_cast<const char *>(message.data() + pos + 1), length);
        pos += 1 + length;
        if (!jumped) consumed = pos;
    }
    if (!jumped) consumed = pos;
    offset = consumed;
    return name;
}
}  // namespace

std::optional<std::string> decodeDnsName(ByteView message, std::size_t &offset, int depth) {
    return decodeNameImpl(message, offset, depth);
}

Bytes encodePtrRdata(std::string_view target) { return encodeDnsName(target); }

Bytes encodeSrvRdata(std::uint16_t priority, std::uint16_t weight, std::uint16_t port,
                     std::string_view target) {
    Bytes out;
    writeU16Be(out, priority);
    writeU16Be(out, weight);
    writeU16Be(out, port);
    Bytes name = encodeDnsName(target);
    if (name.empty()) return {};
    writeBytes(out, name);
    return out;
}

Bytes encodeARdata(std::uint8_t a, std::uint8_t b, std::uint8_t c, std::uint8_t d) {
    return Bytes{a, b, c, d};
}

Bytes encodeDnsRecord(std::string_view name, DnsType type, std::uint32_t ttl, ByteView rdata) {
    Bytes out = encodeDnsName(name);
    if (out.empty()) return {};
    writeU16Be(out, static_cast<std::uint16_t>(type));
    writeU16Be(out, 1);  // class IN
    writeU32Be(out, ttl);
    writeU16Be(out, static_cast<std::uint16_t>(rdata.size()));
    writeBytes(out, rdata);
    return out;
}

Result<std::vector<DnsRecordView>> parseDnsMessage(ByteView message) {
    if (message.size() < 12) return Status::Truncated;
    ByteReader reader(message);
    std::uint16_t id = 0, flags = 0, qd = 0, an = 0, ns = 0, ar = 0;
    // DNS 是网络字节序（大端），与协议其余部分的小端约定不同，必须显式读写。
    if (!readU16Be(reader, id) || !readU16Be(reader, flags) || !readU16Be(reader, qd) ||
        !readU16Be(reader, an) || !readU16Be(reader, ns) || !readU16Be(reader, ar))
        return Status::Truncated;

    std::vector<DnsRecordView> out;

    // 跳过 question 区
    for (std::uint16_t i = 0; i < qd; ++i) {
        std::size_t offset = reader.offset();
        auto name = decodeDnsName(message, offset);
        if (!name) return Status::Truncated;
        std::uint16_t qtype = 0, qclass = 0;
        ByteReader q(message);
        if (!q.seek(offset) || !readU16Be(q, qtype) || !readU16Be(q, qclass))
            return Status::Truncated;
        reader.seek(q.offset());
    }

    const std::uint32_t total = static_cast<std::uint32_t>(an) + ns + ar;
    for (std::uint32_t i = 0; i < total; ++i) {
        std::size_t offset = reader.offset();
        auto name = decodeDnsName(message, offset);
        if (!name) return Status::Truncated;
        ByteReader rec(message);
        if (!rec.seek(offset)) return Status::Truncated;
        std::uint16_t type = 0, klass = 0;
        std::uint32_t ttl = 0;
        std::uint16_t rdlen = 0;
        if (!readU16Be(rec, type) || !readU16Be(rec, klass) || !readU32Be(rec, ttl) ||
            !readU16Be(rec, rdlen))
            return Status::Truncated;
        ByteView rdata;
        if (!rec.readBytes(rdlen, rdata)) return Status::Truncated;

        DnsRecordView view;
        view.name = *name;
        view.type = type;
        view.klass = klass;
        view.ttl = ttl;
        view.rdata = rdata;

        const std::size_t rdataOffset = rec.offset() - rdlen;
        if (type == static_cast<std::uint16_t>(DnsType::Ptr)) {
            std::size_t ptrOffset = rdataOffset;
            view.ptrTarget = decodeDnsName(message, ptrOffset);
        } else if (type == static_cast<std::uint16_t>(DnsType::Srv)) {
            ByteReader srv(rdata);
            std::uint16_t priority = 0, weight = 0, port = 0;
            if (readU16Be(srv, priority) && readU16Be(srv, weight) && readU16Be(srv, port)) {
                view.srvPort = port;
                std::size_t targetOffset = rdataOffset + 6;
                view.srvTarget = decodeDnsName(message, targetOffset);
            }
        } else if (type == static_cast<std::uint16_t>(DnsType::A) ||
                   type == static_cast<std::uint16_t>(DnsType::Aaaa)) {
            view.address.assign(rdata.begin(), rdata.end());
        } else if (type == static_cast<std::uint16_t>(DnsType::Txt)) {
            // rdata 由调用方用 decodeTxtRdata 解析
        }
        out.push_back(std::move(view));
        reader.seek(rec.offset());
    }
    return out;
}

}  // namespace mdns

}  // namespace lsc::protocol
