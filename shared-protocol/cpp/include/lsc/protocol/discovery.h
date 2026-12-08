// LanScreen 协议库 — 发现协议：UDP 47820 报文 + mDNS/NSD 记录（spec/protocol.md §9）
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "lsc/protocol/bytes.h"
#include "lsc/protocol/types.h"

namespace lsc::protocol {

// ---------- UDP 发现报文 ----------

inline constexpr std::size_t kDiscoveryHeaderSize = 12;
inline constexpr std::size_t kDiscoveryMaxAliasBytes = 32;

enum class DiscoveryType : std::uint8_t {
    Probe = 1,
    Announce = 2,
    Bye = 3,
};

const char *discoveryTypeName(DiscoveryType type) noexcept;

struct DiscoveryMessage {
    DiscoveryType type = DiscoveryType::Probe;
    std::uint32_t requestId = 0;
    std::uint16_t protoMin = 1;
    std::uint16_t protoMax = kProtocolVersion;
    Bytes serverId;          // 16 B（PROBE 可为空）
    std::string alias;       // ≤32 B
    std::uint16_t tcpPort = kDefaultControlPort;
    Bytes fingerprint;       // 32 B（PROBE 可为空）
    bool consentRequired = false;
};

Bytes encodeDiscovery(const DiscoveryMessage &msg);
Result<DiscoveryMessage> decodeDiscovery(ByteView datagram);

// ANNOUNCE 是否携带了足够信息供 TV 连接。
bool isCompleteAnnounce(const DiscoveryMessage &msg) noexcept;

// 探针节奏：0/200/500/1000 ms 重试；1.2 s 后启动 /24 单播扫描。
inline constexpr std::uint32_t kProbeRetryDelaysMs[] = {0, 200, 500, 1000};
inline constexpr std::uint32_t kSubnetScanStartDelayMs = 1200;
inline constexpr std::uint32_t kSubnetScanMaxDurationMs = 10000;
inline constexpr std::uint32_t kSubnetScanConcurrency = 32;
inline constexpr std::uint32_t kSubnetScanTimeoutMs = 30;

// 当前是否应该启动兜底扫描。
bool shouldStartSubnetScan(std::uint32_t elapsedMs) noexcept;

// ---------- mDNS / DNS-SD ----------

namespace mdns {

inline constexpr std::string_view kServiceType = "_lanscreen._tcp.local.";
inline constexpr std::string_view kInstancePrefix = "LanScreen-";
inline constexpr std::uint32_t kTtlSeconds = 120;

struct ServiceInfo {
    Bytes serverId;      // 16 B
    std::string alias;   // ≤32 B
    Bytes fingerprint;   // 32 B
    std::uint16_t port = kDefaultControlPort;
    bool consentRequired = false;
    std::uint8_t version = 1;
};

// 实例名：LanScreen-<server_id 前 8 位十六进制>
std::string instanceLabel(const ServiceInfo &info);

// TXT 键值（按 DNS-SD 规范：v/id/alias/fp/port/consent）。
std::vector<std::pair<std::string, std::string>> toTxtRecords(const ServiceInfo &info);
std::optional<ServiceInfo> fromTxtRecords(
    const std::vector<std::pair<std::string, std::string>> &records);

// TXT rdata：每项为 1 字节长度 + 字符串。
Bytes encodeTxtRdata(const std::vector<std::pair<std::string, std::string>> &records);
std::vector<std::pair<std::string, std::string>> decodeTxtRdata(ByteView rdata);

// DNS 名字编码（不带压缩）。
Bytes encodeDnsName(std::string_view name);
// 名字解码（支持压缩指针）；offset 为输入/输出，depth 防止指针环。
std::optional<std::string> decodeDnsName(ByteView message, std::size_t &offset, int depth = 0);

enum class DnsType : std::uint16_t {
    A = 1,
    Ptr = 12,
    Txt = 16,
    Aaaa = 28,
    Srv = 33,
    Any = 255,
};

// 资源记录 RDATA 构造
Bytes encodePtrRdata(std::string_view target);
Bytes encodeSrvRdata(std::uint16_t priority, std::uint16_t weight, std::uint16_t port,
                     std::string_view target);
Bytes encodeARdata(std::uint8_t a, std::uint8_t b, std::uint8_t c, std::uint8_t d);

// 资源记录编码：name + type + class(IN=1) + ttl + rdata。
Bytes encodeDnsRecord(std::string_view name, DnsType type, std::uint32_t ttl, ByteView rdata);

struct DnsRecordView {
    std::string name;
    std::uint16_t type = 0;
    std::uint16_t klass = 0;
    std::uint32_t ttl = 0;
    ByteView rdata;
    // 便捷解析（按类型填充）
    std::optional<std::string> ptrTarget;
    std::optional<std::string> srvTarget;
    std::optional<std::uint16_t> srvPort;
    Bytes address;  // A/AAAA
};

// 解析 DNS 报文（含 header/questions + answer/authority/additional 全部记录）。
Result<std::vector<DnsRecordView>> parseDnsMessage(ByteView message);

}  // namespace mdns

}  // namespace lsc::protocol
