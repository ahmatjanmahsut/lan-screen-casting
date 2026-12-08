// 媒体包、分片、加解密、重放窗口、帧组装测试
#include "test_framework.h"

#include <string>

#include "lsc/protocol/crypto.h"
#include "lsc/protocol/media.h"

using namespace lsc::protocol;

namespace {

Bytes fixedBytes(std::size_t n, std::uint8_t value) { return Bytes(n, value); }

MediaHeader headerFor(std::uint32_t sessionTag, std::uint32_t seq, std::uint32_t frameId,
                      std::uint16_t index, std::uint16_t count, PayloadType type,
                      std::uint8_t extra, std::uint32_t ts = 1000) {
    MediaHeader header;
    header.flags = mediaFlagsWithPayloadType(
        static_cast<std::uint8_t>(extra | (index + 1 == count ? kMediaMarker : 0)), type);
    header.sessionTag = sessionTag;
    header.packetSeq = seq;
    header.frameId = frameId;
    header.fragIndex = index;
    header.fragCount = count;
    header.sendTsUs = ts;
    return header;
}

}  // namespace

LST_TEST(media_header_roundtrip) {
    const MediaHeader header = headerFor(0xAABBCCDD, 12345, 678, 1, 3, PayloadType::H265,
                                         kMediaKeyframe | kMediaRetransmit);
    const Bytes bytes = header.encode();
    LST_EQ(bytes.size(), kMediaHeaderSize);
    auto decoded = MediaHeader::decode(ByteView(bytes));
    LST_CHECK(decoded.ok());
    LST_EQ(decoded.value().sessionTag, 0xAABBCCDDu);
    LST_EQ(decoded.value().packetSeq, 12345u);
    LST_EQ(decoded.value().frameId, 678u);
    LST_EQ(decoded.value().fragIndex, 1);
    LST_EQ(decoded.value().fragCount, 3);
    LST_EQ(static_cast<int>(decoded.value().payloadType()), static_cast<int>(PayloadType::H265));
    LST_CHECK(decoded.value().keyframe());
    LST_CHECK(decoded.value().retransmit());
    LST_CHECK(!decoded.value().marker());
    LST_BYTES_EQ(decoded.value().encode(), bytes);

    Bytes badMagic = bytes;
    badMagic[0] = 0;
    LST_STATUS(MediaHeader::decode(ByteView(badMagic)).status(), Status::BadMagic);

    Bytes badVersion = bytes;
    badVersion[2] = 9;
    LST_STATUS(MediaHeader::decode(ByteView(badVersion)).status(), Status::BadVersion);

    // payloadType=0（保留）必须拒绝
    Bytes badType = bytes;
    badType[3] = static_cast<std::uint8_t>(badType[3] & 0x1F);
    LST_STATUS(MediaHeader::decode(ByteView(badType)).status(), Status::BadType);

    // fragCount=0
    MediaHeader invalid = headerFor(1, 1, 1, 0, 1, PayloadType::H264, 0);
    invalid.fragCount = 0;
    LST_STATUS(MediaHeader::decode(ByteView(invalid.encode())).status(), Status::BadLength);

    // fragIndex >= fragCount
    invalid = headerFor(1, 1, 1, 0, 3, PayloadType::H264, 0);
    invalid.fragIndex = 3;
    LST_STATUS(MediaHeader::decode(ByteView(invalid.encode())).status(), Status::BadLength);

    // MARKER 只允许出现在最后一片
    invalid = headerFor(1, 1, 1, 0, 3, PayloadType::H264, 0);
    invalid.flags = static_cast<std::uint8_t>(invalid.flags | kMediaMarker);
    LST_STATUS(MediaHeader::decode(ByteView(invalid.encode())).status(), Status::BadLength);
}

LST_TEST(media_fragment_frame) {
    Bytes frame = fixedBytes(2500, 0xAB);
    auto fragments =
        fragmentFrame(7, 100, 55, PayloadType::H264, kMediaKeyframe, ByteView(frame), 123456);
    LST_CHECK(fragments.ok());
    LST_EQ(fragments.value().size(), static_cast<std::size_t>(3));
    LST_EQ(fragments.value()[0].payload.size(), kMaxFragmentPayload);
    LST_EQ(fragments.value()[1].payload.size(), kMaxFragmentPayload);
    LST_EQ(fragments.value()[2].payload.size(), static_cast<std::size_t>(180));
    LST_EQ(fragments.value()[0].header.packetSeq, 100u);
    LST_EQ(fragments.value()[1].header.packetSeq, 101u);
    LST_EQ(fragments.value()[2].header.packetSeq, 102u);
    LST_CHECK(!fragments.value()[0].header.marker());
    LST_CHECK(!fragments.value()[1].header.marker());
    LST_CHECK(fragments.value()[2].header.marker());
    LST_CHECK(fragments.value()[0].header.keyframe());
    LST_EQ(fragments.value()[0].header.fragCount, 3);

    // 拼回原始帧
    Bytes rebuilt;
    for (const auto &fragment : fragments.value())
        rebuilt.insert(rebuilt.end(), fragment.payload.begin(), fragment.payload.end());
    LST_BYTES_EQ(rebuilt, frame);

    // 边界与非法输入
    LST_STATUS(fragmentFrame(7, 1, 1, PayloadType::H264, 0, ByteView(), 0).status(),
               Status::OutOfRange);
    LST_STATUS(
        fragmentFrame(7, 1, 1, PayloadType::H264, kMediaEncrypted, ByteView(frame), 0).status(),
        Status::OutOfRange);
    LST_STATUS(
        fragmentFrame(7, 1, 1, static_cast<PayloadType>(0), 0, ByteView(frame), 0).status(),
        Status::BadType);

    Bytes tooBig(kMaxFrameBytes + 1, 0x01);
    LST_STATUS(fragmentFrame(7, 1, 1, PayloadType::H264, 0, ByteView(tooBig), 0).status(),
               Status::OutOfRange);
}

LST_TEST(media_config_packet) {
    const Bytes config = fixedBytes(120, 0x67);
    auto packet = makeConfigPacket(9, 42, 3, PayloadType::H265, ByteView(config), 777);
    LST_CHECK(packet.ok());
    LST_CHECK(packet.value().header.config());
    LST_CHECK(packet.value().header.keyframe());
    LST_CHECK(packet.value().header.marker());
    LST_EQ(packet.value().header.fragCount, 1);
    LST_EQ(packet.value().header.fragIndex, 0);
    LST_BYTES_EQ(packet.value().payload, config);

    // 三次相同 packetSeq 的重复发送由发送端负责；这里只校验构造稳定
    auto again = makeConfigPacket(9, 42, 3, PayloadType::H265, ByteView(config), 777);
    LST_CHECK(again.ok());
    LST_BYTES_EQ(again.value().header.encode(), packet.value().header.encode());

    Bytes tooBig(kMaxFragmentPayload + 1, 0x01);
    LST_STATUS(makeConfigPacket(9, 42, 3, PayloadType::H265, ByteView(tooBig), 0).status(),
               Status::OutOfRange);
    LST_STATUS(makeConfigPacket(9, 42, 3, PayloadType::H265, ByteView(), 0).status(),
               Status::OutOfRange);
}

LST_TEST(media_seal_open_roundtrip) {
    const Bytes key = fixedBytes(32, 0x11);
    const Bytes salt = Bytes{0x21, 0x22, 0x23, 0x24};
    Bytes frame = fixedBytes(2000, 0x5A);
    auto fragments =
        fragmentFrame(77, 1, 10, PayloadType::H264, kMediaKeyframe, ByteView(frame), 1000);
    LST_CHECK(fragments.ok());

    for (const auto &fragment : fragments.value()) {
        auto sealed =
            sealMediaPacket(fragment.header, ByteView(fragment.payload), ByteView(key), ByteView(salt));
        LST_CHECK(sealed.ok());
        LST_EQ(sealed.value().size(), kMediaHeaderSize + fragment.payload.size() + kGcmTagSize);
        LST_CHECK(sealed.value().size() <= kMaxDatagramSize);

        MediaHeader outHeader;
        auto opened =
            openMediaPacket(ByteView(sealed.value()), ByteView(key), ByteView(salt), outHeader);
        LST_CHECK(opened.ok());
        LST_BYTES_EQ(opened.value(), fragment.payload);
        LST_CHECK(outHeader.encrypted());
        LST_EQ(outHeader.packetSeq, fragment.header.packetSeq);
        LST_EQ(outHeader.fragIndex, fragment.header.fragIndex);
    }

    // 篡改 tag → AuthFailed
    auto sealed = sealMediaPacket(fragments.value()[0].header,
                                  ByteView(fragments.value()[0].payload), ByteView(key),
                                  ByteView(salt));
    Bytes tampered = sealed.value();
    tampered.back() ^= 0x01;
    MediaHeader outHeader;
    LST_STATUS(
        openMediaPacket(ByteView(tampered), ByteView(key), ByteView(salt), outHeader).status(),
        Status::AuthFailed);

    // 错误 salt → AuthFailed（nonce 不同）
    LST_STATUS(openMediaPacket(ByteView(sealed.value()), ByteView(key), ByteView(Bytes{1, 2, 3, 4}),
                               outHeader)
                   .status(),
               Status::AuthFailed);

    // 未加密包不允许走 openMediaPacket
    Bytes headerOnly = fragments.value()[0].header.encode();
    LST_STATUS(
        openMediaPacket(ByteView(headerOnly), ByteView(key), ByteView(salt), outHeader).status(),
        Status::Unsupported);
}

LST_TEST(media_replay_window_basic) {
    MediaReplayFilter filter(8);
    LST_CHECK(!filter.hasSession());
    LST_CHECK(std::string(replayKindName(ReplayKind::Accept)) == "Accept");

    // 未开始会话：旧 tag
    LST_CHECK(filter.check(5, 1, 1, 0, false, false, nullptr) == ReplayKind::DropOldSession);
    filter.beginSession(5);
    LST_CHECK(filter.hasSession());
    LST_EQ(filter.sessionTag(), 5u);

    auto acceptAndCommit = [&](std::uint32_t tag, std::uint32_t seq) {
        const ReplayKind kind = filter.check(tag, seq, 1, 0, false, false, nullptr);
        if (kind == ReplayKind::Accept) filter.commit(seq);
        return kind;
    };

    LST_CHECK(acceptAndCommit(5, 1) == ReplayKind::Accept);
    LST_CHECK(acceptAndCommit(5, 2) == ReplayKind::Accept);
    // 重复
    LST_CHECK(filter.check(5, 2, 1, 0, false, false, nullptr) == ReplayKind::DropDuplicate);
    // 乱序但在窗口内
    LST_CHECK(acceptAndCommit(5, 5) == ReplayKind::Accept);
    LST_CHECK(acceptAndCommit(5, 3) == ReplayKind::Accept);
    // 推进到 20 后，seq=1 距离 19 >= 8 → 窗口外
    LST_CHECK(acceptAndCommit(5, 20) == ReplayKind::Accept);
    LST_CHECK(filter.check(5, 1, 1, 0, false, false, nullptr) == ReplayKind::DropOutOfWindow);
    // 旧会话
    LST_CHECK(filter.check(6, 21, 1, 0, false, false, nullptr) == ReplayKind::DropOldSession);
    // 新 sessionTag 重置窗口
    filter.beginSession(6);
    LST_CHECK(acceptAndCommit(6, 1) == ReplayKind::Accept);
}

LST_TEST(media_replay_retransmit_rule) {
    // 构造“分片仍缺失但 seq 已见过”的场景：首包通过解密/窗口但未进入组装
    //（例如上层因缺片丢弃了该分片），随后带 RETRANSMIT 的同一 seq 到达。
    MediaReplayFilter filter(kDefaultVideoReplayWindow);
    filter.beginSession(42);
    FrameAssembler assembler;

    auto fragments = fragmentFrame(42, 100, 7, PayloadType::H264, kMediaKeyframe,
                                   fixedBytes(3000, 0x33), 0);
    LST_CHECK(fragments.ok());
    LST_EQ(fragments.value().size(), static_cast<std::size_t>(3));
    const std::uint32_t seq11 = fragments.value()[1].header.packetSeq;

    // 只把第 0 片交给组装，第 1 片“已见但缺失”
    AssembledFrame completed;
    LST_CHECK(assembler.push(fragments.value()[0].header, ByteView(fragments.value()[0].payload),
                             &completed) == FrameAssembler::PushResult::NeedMore);
    LST_CHECK(filter.check(42, seq11, 7, 1, false, false, &assembler) == ReplayKind::Accept);
    filter.commit(seq11);
    LST_CHECK(filter.check(42, seq11, 7, 1, false, false, &assembler) ==
              ReplayKind::DropDuplicate);
    LST_CHECK(filter.check(42, seq11, 7, 1, true, false, &assembler) ==
              ReplayKind::AcceptRetransmit);
    LST_CHECK(filter.check(42, seq11, 7, 1, false, true, &assembler) ==
              ReplayKind::AcceptRetransmit);

    // 补齐缺失分片后，再重传不再接受
    LST_CHECK(assembler.push(fragments.value()[1].header, ByteView(fragments.value()[1].payload),
                             &completed) == FrameAssembler::PushResult::NeedMore);
    LST_CHECK(filter.check(42, seq11, 7, 1, true, false, &assembler) ==
              ReplayKind::DropDuplicate);

    // 帧不在组装中（已完成/已逐出）→ 不接受
    LST_CHECK(filter.check(42, seq11, 99, 1, true, false, &assembler) ==
              ReplayKind::DropDuplicate);
}

LST_TEST(media_frame_assembler) {
    FrameAssembler assembler;
    Bytes frame = fixedBytes(2500, 0x77);
    auto fragments = fragmentFrame(1, 10, 5, PayloadType::H264, kMediaKeyframe, ByteView(frame), 0);
    LST_CHECK(fragments.ok());

    AssembledFrame completed;
    // 乱序投递：2,0,1
    LST_CHECK(assembler.push(fragments.value()[2].header, ByteView(fragments.value()[2].payload),
                             &completed) == FrameAssembler::PushResult::NeedMore);
    LST_CHECK(assembler.push(fragments.value()[0].header, ByteView(fragments.value()[0].payload),
                             &completed) == FrameAssembler::PushResult::NeedMore);
    LST_CHECK(assembler.isFragmentMissing(5, 1));
    LST_CHECK(!assembler.isFragmentMissing(5, 0));
    LST_CHECK(assembler.push(fragments.value()[1].header, ByteView(fragments.value()[1].payload),
                             &completed) == FrameAssembler::PushResult::Complete);
    LST_BYTES_EQ(completed.data, frame);
    LST_CHECK(completed.keyframe);
    LST_EQ(completed.frameId, 5u);
    LST_EQ(assembler.highestFrameId(), 5u);

    // 已完成帧的分片再次到达 → 新建帧，重复分片
    LST_CHECK(assembler.push(fragments.value()[0].header, ByteView(fragments.value()[0].payload),
                             &completed) == FrameAssembler::PushResult::NeedMore);
    LST_CHECK(assembler.push(fragments.value()[0].header, ByteView(fragments.value()[0].payload),
                             &completed) == FrameAssembler::PushResult::DuplicateFragment);

    // fragCount 不一致 → Invalid
    MediaHeader mismatched = fragments.value()[1].header;
    mismatched.fragCount = 4;
    LST_CHECK(assembler.push(mismatched, ByteView(fragments.value()[1].payload), &completed) ==
              FrameAssembler::PushResult::Invalid);

    // 窗口外旧帧 → TooOld（窗口 4）
    FrameAssembler small(4);
    auto oldFragments = fragmentFrame(1, 1, 1, PayloadType::H264, 0, fixedBytes(10, 1), 0);
    auto newFragments = fragmentFrame(1, 2, 10, PayloadType::H264, 0, fixedBytes(10, 2), 0);
    LST_CHECK(oldFragments.ok() && newFragments.ok());
    LST_CHECK(small.push(newFragments.value()[0].header, ByteView(newFragments.value()[0].payload),
                         &completed) == FrameAssembler::PushResult::Complete);
    LST_CHECK(small.push(oldFragments.value()[0].header, ByteView(oldFragments.value()[0].payload),
                         &completed) == FrameAssembler::PushResult::TooOld);
}

LST_TEST(media_payload_type_helpers) {
    for (auto type : {PayloadType::H264, PayloadType::H265, PayloadType::Opus}) {
        const std::uint8_t flags =
            mediaFlagsWithPayloadType(kMediaKeyframe | kMediaRetransmit, type);
        LST_EQ(static_cast<int>(mediaPayloadType(flags)), static_cast<int>(type));
        LST_CHECK((flags & kMediaKeyframe) != 0);
        LST_CHECK((flags & kMediaRetransmit) != 0);
        LST_CHECK(isValidPayloadType(type));
    }
    LST_CHECK(!isValidPayloadType(static_cast<PayloadType>(0)));
    LST_CHECK(!isValidPayloadType(static_cast<PayloadType>(4)));
}
