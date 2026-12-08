// 发现协议与 mDNS 测试
#include "test_framework.h"

#include <algorithm>
#include <cctype>

#include "lsc/protocol/discovery.h"
#include "lsc/protocol/tlv.h"

using namespace lsc::protocol;

namespace {

Bytes fixedBytes(std::size_t n, std::uint8_t value) { return Bytes(n, value); }

DiscoveryMessage sampleAnnounce() {
    DiscoveryMessage msg;
    msg.type = DiscoveryType::Announce;
    msg.requestId = 0xDEADBEEF;
    msg.serverId = fixedBytes(16, 0x12);
    msg.alias = "PC-ABC123";
    msg.tcpPort = 47821;
    msg.fingerprint = fixedBytes(32, 0x34);
    msg.consentRequired = true;
    return msg;
}

}  // namespace

LST_TEST(discovery_probe_roundtrip) {
    DiscoveryMessage msg;
    msg.type = DiscoveryType::Probe;
    msg.requestId = 1234;
    msg.protoMin = 1;
    msg.protoMax = 1;
    const Bytes datagram = encodeDiscovery(msg);
    LST_EQ(datagram.size() - kDiscoveryHeaderSize,
           static_cast<std::size_t>(datagram[6] | (datagram[7] << 8)));

    auto decoded = decodeDiscovery(ByteView(datagram));
    LST_CHECK(decoded.ok());
    LST_EQ(static_cast<int>(decoded.value().type), static_cast<int>(DiscoveryType::Probe));
    LST_EQ(decoded.value().requestId, 1234u);
    LST_CHECK(decoded.value().serverId.empty());
    LST_CHECK(!isCompleteAnnounce(decoded.value()));
}

LST_TEST(discovery_announce_roundtrip) {
    const DiscoveryMessage msg = sampleAnnounce();
    const Bytes datagram = encodeDiscovery(msg);
    auto decoded = decodeDiscovery(ByteView(datagram));
    LST_CHECK(decoded.ok());
    LST_EQ(static_cast<int>(decoded.value().type), static_cast<int>(DiscoveryType::Announce));
    LST_EQ(decoded.value().requestId, 0xDEADBEEFu);
    LST_BYTES_EQ(decoded.value().serverId, msg.serverId);
    LST_EQ(decoded.value().alias, msg.alias);
    LST_EQ(decoded.value().tcpPort, 47821);
    LST_BYTES_EQ(decoded.value().fingerprint, msg.fingerprint);
    LST_CHECK(decoded.value().consentRequired);
    LST_CHECK(isCompleteAnnounce(decoded.value()));

    // ANNOUNCE 不得携带主机名/型号/完整 caps：body 中不允许出现 0005/0006/000A
    TlvReader body{ByteView(datagram).subspan(kDiscoveryHeaderSize)};
    LST_CHECK(body.ok());
    LST_CHECK(!body.has(Tag::Model));
    LST_CHECK(!body.has(Tag::AppVersion));
    LST_CHECK(!body.has(Tag::Caps));
    LST_CHECK(body.has(Tag::DeviceName));  // alias 合法使用 0004
}

LST_TEST(discovery_bye_and_magic_checks) {
    DiscoveryMessage msg;
    msg.type = DiscoveryType::Bye;
    msg.requestId = 7;
    msg.serverId = fixedBytes(16, 0x55);
    const Bytes datagram = encodeDiscovery(msg);
    auto decoded = decodeDiscovery(ByteView(datagram));
    LST_CHECK(decoded.ok());
    LST_EQ(static_cast<int>(decoded.value().type), static_cast<int>(DiscoveryType::Bye));
    LST_BYTES_EQ(decoded.value().serverId, msg.serverId);

    Bytes badMagic = datagram;
    badMagic[0] = 0;
    LST_STATUS(decodeDiscovery(ByteView(badMagic)).status(), Status::BadMagic);

    Bytes badVersion = datagram;
    badVersion[4] = 2;
    LST_STATUS(decodeDiscovery(ByteView(badVersion)).status(), Status::BadVersion);

    Bytes badType = datagram;
    badType[5] = 9;
    LST_STATUS(decodeDiscovery(ByteView(badType)).status(), Status::BadType);

    // bodyLen 与实际不符
    Bytes badLen = datagram;
    badLen[6] = static_cast<std::uint8_t>(badLen[6] + 1);
    LST_STATUS(decodeDiscovery(ByteView(badLen)).status(), Status::BadLength);

    // 截断
    LST_STATUS(decodeDiscovery(ByteView(datagram).first(11)).status(), Status::Truncated);
}

LST_TEST(discovery_field_validation) {
    // server_id 长度错误
    TlvWriter writer;
    writer.putU16(Tag::ProtoMin, 1);
    writer.putU16(Tag::ProtoMax, 1);
    writer.putBytes(Tag::DeviceId, fixedBytes(8, 1));
    Bytes body = writer.bytes();
    Bytes datagram;
    writeU32(datagram, kDiscoveryMagic);
    writeU8(datagram, kProtocolVersion);
    writeU8(datagram, static_cast<std::uint8_t>(DiscoveryType::Announce));
    writeU16(datagram, static_cast<std::uint16_t>(body.size()));
    writeU32(datagram, 1);
    writeBytes(datagram, body);
    LST_STATUS(decodeDiscovery(ByteView(datagram)).status(), Status::BadLength);

    // alias 超过 32 字节
    TlvWriter longAlias;
    longAlias.putString(Tag::DeviceName, std::string(40, 'a'));
    Bytes longBody = longAlias.bytes();
    Bytes longDatagram;
    writeU32(longDatagram, kDiscoveryMagic);
    writeU8(longDatagram, kProtocolVersion);
    writeU8(longDatagram, static_cast<std::uint8_t>(DiscoveryType::Announce));
    writeU16(longDatagram, static_cast<std::uint16_t>(longBody.size()));
    writeU32(longDatagram, 1);
    writeBytes(longDatagram, longBody);
    LST_STATUS(decodeDiscovery(ByteView(longDatagram)).status(), Status::BadLength);

    // consent 非 0/1
    TlvWriter badConsent;
    badConsent.putU8(Tag::Consent, 2);
    Bytes consentBody = badConsent.bytes();
    Bytes consentDatagram;
    writeU32(consentDatagram, kDiscoveryMagic);
    writeU8(consentDatagram, kProtocolVersion);
    writeU8(consentDatagram, static_cast<std::uint8_t>(DiscoveryType::Announce));
    writeU16(consentDatagram, static_cast<std::uint16_t>(consentBody.size()));
    writeU32(consentDatagram, 1);
    writeBytes(consentDatagram, consentBody);
    LST_STATUS(decodeDiscovery(ByteView(consentDatagram)).status(), Status::InvalidEncoding);
}

LST_TEST(discovery_probe_schedule) {
    LST_CHECK(!shouldStartSubnetScan(0));
    LST_CHECK(!shouldStartSubnetScan(1199));
    LST_CHECK(shouldStartSubnetScan(1200));
    LST_EQ(kProbeRetryDelaysMs[0], 0u);
    LST_EQ(kProbeRetryDelaysMs[1], 200u);
    LST_EQ(kProbeRetryDelaysMs[2], 500u);
    LST_EQ(kProbeRetryDelaysMs[3], 1000u);
    LST_EQ(kSubnetScanStartDelayMs, 1200u);
    LST_EQ(kSubnetScanMaxDurationMs, 10000u);
}

LST_TEST(discovery_mdns_instance_label) {
    mdns::ServiceInfo info;
    info.serverId = Bytes{0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09,
                          0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F};
    LST_EQ(mdns::instanceLabel(info), std::string("LanScreen-0001020304050607"));
}

LST_TEST(discovery_mdns_txt_roundtrip) {
    mdns::ServiceInfo info;
    info.serverId = fixedBytes(16, 0xAA);
    info.alias = "书房 PC";
    info.fingerprint = fixedBytes(32, 0xBB);
    info.port = 47822;
    info.consentRequired = true;

    const auto records = mdns::toTxtRecords(info);
    const Bytes txt = mdns::encodeTxtRdata(records);
    LST_CHECK(!txt.empty());
    const auto decodedRecords = mdns::decodeTxtRdata(ByteView(txt));
    LST_EQ(decodedRecords.size(), records.size());

    auto parsed = mdns::fromTxtRecords(decodedRecords);
    LST_CHECK(parsed.has_value());
    LST_BYTES_EQ(parsed->serverId, info.serverId);
    LST_EQ(parsed->alias, info.alias);
    LST_BYTES_EQ(parsed->fingerprint, info.fingerprint);
    LST_EQ(parsed->port, 47822);
    LST_CHECK(parsed->consentRequired);

    // 未知 TXT 键忽略
    auto withUnknown = decodedRecords;
    withUnknown.emplace_back("x-note", "hello");
    LST_CHECK(mdns::fromTxtRecords(withUnknown).has_value());
}

LST_TEST(discovery_mdns_txt_validation) {
    auto base = mdns::toTxtRecords([] {
        mdns::ServiceInfo info;
        info.serverId = fixedBytes(16, 0x01);
        info.fingerprint = fixedBytes(32, 0x02);
        info.port = 47821;
        return info;
    }());

    // 缺少 port
    auto missingPort = base;
    missingPort.erase(std::remove_if(missingPort.begin(), missingPort.end(),
                                     [](const auto &kv) { return kv.first == "port"; }),
                      missingPort.end());
    LST_CHECK(!mdns::fromTxtRecords(missingPort).has_value());

    // 缺少指纹
    auto missingFp = base;
    missingFp.erase(std::remove_if(missingFp.begin(), missingFp.end(),
                                   [](const auto &kv) { return kv.first == "fp"; }),
                    missingFp.end());
    LST_CHECK(!mdns::fromTxtRecords(missingFp).has_value());

    // 版本不支持
    auto badVersion = base;
    for (auto &kv : badVersion)
        if (kv.first == "v") kv.second = "2";
    LST_CHECK(!mdns::fromTxtRecords(badVersion).has_value());

    // 指纹非法
    auto badFp = base;
    for (auto &kv : badFp)
        if (kv.first == "fp") kv.second = "zz";
    LST_CHECK(!mdns::fromTxtRecords(badFp).has_value());

    // consent 非法
    auto badConsent = base;
    for (auto &kv : badConsent)
        if (kv.first == "consent") kv.second = "yes";
    LST_CHECK(!mdns::fromTxtRecords(badConsent).has_value());

    // 键大小写不敏感
    auto upper = base;
    for (auto &kv : upper) {
        for (char &c : kv.first) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    LST_CHECK(mdns::fromTxtRecords(upper).has_value());
}

LST_TEST(discovery_mdns_dns_name) {
    const Bytes encoded = mdns::encodeDnsName("_lanscreen._tcp.local.");
    const Bytes expected = [] {
        Bytes out;
        writeU8(out, 10);
        writeString(out, "_lanscreen");
        writeU8(out, 4);
        writeString(out, "_tcp");
        writeU8(out, 5);
        writeString(out, "local");
        writeU8(out, 0);
        return out;
    }();
    LST_BYTES_EQ(encoded, expected);

    std::size_t offset = 0;
    auto decoded = mdns::decodeDnsName(ByteView(encoded), offset);
    LST_CHECK(decoded.has_value());
    LST_EQ(*decoded, std::string("_lanscreen._tcp.local"));
    LST_EQ(offset, encoded.size());

    // 单标签过长
    LST_CHECK(mdns::encodeDnsName(std::string(64, 'a')).empty());
    // 无法解码
    const Bytes garbage = {0xFF};
    std::size_t badOffset = 0;
    LST_CHECK(!mdns::decodeDnsName(ByteView(garbage), badOffset).has_value());
}

LST_TEST(discovery_mdns_name_compression) {
    // 报文：offset 0 为 "local."，offset 7 为 "x" + 指向 0 的压缩指针
    Bytes packet;
    writeU8(packet, 5);
    writeString(packet, "local");
    writeU8(packet, 0);
    const std::size_t secondNameOffset = packet.size();
    writeU8(packet, 1);
    writeString(packet, "x");
    writeU8(packet, 0xC0);  // 指针高两位 11
    writeU8(packet, 0x00);

    std::size_t offset = 0;
    auto first = mdns::decodeDnsName(ByteView(packet), offset);
    LST_CHECK(first.has_value());
    LST_EQ(*first, std::string("local"));
    LST_EQ(offset, secondNameOffset);

    std::size_t compressedOffset = secondNameOffset;
    auto second = mdns::decodeDnsName(ByteView(packet), compressedOffset);
    LST_CHECK(second.has_value());
    LST_EQ(*second, std::string("x.local"));

    // 自引用指针必须被深度限制拒绝
    Bytes loop;
    writeU8(loop, 0xC0);
    writeU8(loop, 0x00);
    std::size_t loopOffset = 0;
    LST_CHECK(!mdns::decodeDnsName(ByteView(loop), loopOffset).has_value());
}

LST_TEST(discovery_mdns_message_parse) {
    // 构造一个最小 mDNS 响应：1 个 question + PTR + SRV + TXT + A
    Bytes message(12, 0);
    // 手工写 header：id=0, flags=0x8400, qd=1, an=4
    message[2] = static_cast<std::uint8_t>(0x84);
    message[3] = 0x00;
    message[4] = 0;
    message[5] = 1;  // qdcount
    message[6] = 0;
    message[7] = 4;  // ancount
    // question: _lanscreen._tcp.local PTR IN
    Bytes question = mdns::encodeDnsName("_lanscreen._tcp.local");
    writeU16(question, 12);
    writeU16(question, 1);
    writeBytes(message, question);

    const std::string service = "_lanscreen._tcp.local";
    const std::string instance = "LanScreen-0001020304050607." + service;
    const std::string host = "pc-alias.local";

    writeBytes(message, mdns::encodeDnsRecord(service, mdns::DnsType::Ptr, 120,
                                              ByteView(mdns::encodePtrRdata(instance))));
    writeBytes(message, mdns::encodeDnsRecord(instance, mdns::DnsType::Srv, 120,
                                              ByteView(mdns::encodeSrvRdata(0, 0, 47821, host))));
    const auto txt = mdns::toTxtRecords([] {
        mdns::ServiceInfo info;
        info.serverId = fixedBytes(16, 0x01);
        info.alias = "PC-TEST";
        info.fingerprint = fixedBytes(32, 0x02);
        info.port = 47821;
        return info;
    }());
    writeBytes(message, mdns::encodeDnsRecord(instance, mdns::DnsType::Txt, 120,
                                              ByteView(mdns::encodeTxtRdata(txt))));
    writeBytes(message, mdns::encodeDnsRecord(host, mdns::DnsType::A, 120,
                                              ByteView(mdns::encodeARdata(192, 168, 1, 5))));

    auto records = mdns::parseDnsMessage(ByteView(message));
    LST_CHECK(records.ok());
    LST_EQ(records.value().size(), static_cast<std::size_t>(4));

    const auto &ptr = records.value()[0];
    LST_EQ(ptr.name, service);
    LST_EQ(static_cast<int>(ptr.type), static_cast<int>(mdns::DnsType::Ptr));
    LST_CHECK(ptr.ptrTarget.has_value());
    LST_EQ(*ptr.ptrTarget, instance);

    const auto &srv = records.value()[1];
    LST_CHECK(srv.srvPort.has_value());
    LST_EQ(*srv.srvPort, 47821);
    LST_CHECK(srv.srvTarget.has_value());
    LST_EQ(*srv.srvTarget, host);

    const auto &txtRecord = records.value()[2];
    const auto parsedTxt = mdns::decodeTxtRdata(txtRecord.rdata);
    auto info = mdns::fromTxtRecords(parsedTxt);
    LST_CHECK(info.has_value());
    LST_EQ(info->port, 47821);
    LST_EQ(info->alias, "PC-TEST");

    const auto &a = records.value()[3];
    LST_BYTES_EQ(a.address, (Bytes{192, 168, 1, 5}));

    // 截断报文必须失败
    LST_CHECK(!mdns::parseDnsMessage(ByteView(message).first(message.size() - 3)).ok());
}
