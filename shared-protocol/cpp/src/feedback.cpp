// LanScreen 协议库 — UDP 反馈通道实现
#include "lsc/protocol/feedback.h"

#include "lsc/protocol/crypto.h"

namespace lsc::protocol {

const char *feedbackTypeName(FeedbackType type) noexcept {
    switch (type) {
        case FeedbackType::Nack: return "NACK";
        case FeedbackType::KeyframeRequest: return "KEYFRAME_REQ";
        case FeedbackType::StatsFast: return "STATS_FAST";
    }
    return "UNKNOWN";
}

std::size_t bitmapBytesForFragments(std::uint16_t fragCount) {
    return (static_cast<std::size_t>(fragCount) + 7) / 8;
}

bool bitmapBit(ByteView bitmap, std::uint16_t index) {
    const std::size_t byte = index / 8;
    if (byte >= bitmap.size()) return false;
    return (bitmap[byte] & (1u << (index % 8))) != 0;
}

void setBitmapBit(Bytes &bitmap, std::uint16_t index) {
    const std::size_t byte = index / 8;
    if (byte >= bitmap.size()) return;
    bitmap[byte] = static_cast<std::uint8_t>(bitmap[byte] | (1u << (index % 8)));
}

Result<Bytes> encodeFeedbackPacket(const FeedbackPacket &packet, ByteView hmacKey) {
    if (packet.version != kProtocolVersion && packet.version != kProtocolVersionV2)
        return Status::BadVersion;
    if (packet.bitmap.size() > kFeedbackMaxBitmapLen) return Status::OutOfRange;
    const bool isNack = packet.type == FeedbackType::Nack;
    if (isNack && packet.bitmap.empty()) return Status::OutOfRange;
    if (packet.type == FeedbackType::KeyframeRequest && !packet.bitmap.empty())
        return Status::OutOfRange;
    if (packet.type == FeedbackType::StatsFast && !packet.bitmap.empty() &&
        packet.bitmap.size() != 18)
        return Status::BadLength;
    // spec §8：NACK reason 填 0；KEYFRAME_REQ reason ∈ 1..5
    if (isNack && packet.reason != 0) return Status::OutOfRange;
    if (packet.type == FeedbackType::KeyframeRequest && (packet.reason < 1 || packet.reason > 5)) {
        return Status::OutOfRange;
    }
    if (kFeedbackHeaderSize + packet.bitmap.size() + kFeedbackHmacSize > kFeedbackMaxSize) {
        return Status::BadLength;
    }

    Bytes out;
    out.reserve(kFeedbackHeaderSize + packet.bitmap.size() + kFeedbackHmacSize);
    writeU16(out, kFeedbackMagic);
    writeU8(out, packet.version);
    writeU8(out, static_cast<std::uint8_t>(packet.type));
    writeU32(out, packet.sessionTag);
    writeU32(out, packet.feedbackSeq);
    writeU32(out, packet.frameId);
    writeU16(out, static_cast<std::uint16_t>(packet.bitmap.size()));
    writeU16(out, packet.reason);
    writeBytes(out, packet.bitmap);

    Bytes mac = crypto::hmacSha256(hmacKey, out);
    if (mac.size() != crypto::kHmacSha256Size) return Status::CryptoFailed;
    out.insert(out.end(), mac.begin(), mac.begin() + static_cast<std::ptrdiff_t>(kFeedbackHmacSize));
    return out;
}

Result<FeedbackPacket> decodeFeedbackPacket(ByteView datagram, ByteView hmacKey) {
    if (datagram.size() < kFeedbackHeaderSize + kFeedbackHmacSize) return Status::Truncated;
    if (datagram.size() > kFeedbackMaxSize) return Status::BadLength;

    const ByteView header = datagram.first(kFeedbackHeaderSize);
    const ByteView mac = datagram.subspan(datagram.size() - kFeedbackHmacSize);
    const ByteView body = datagram.subspan(kFeedbackHeaderSize,
                                           datagram.size() - kFeedbackHeaderSize - kFeedbackHmacSize);

    Bytes expected = crypto::hmacSha256(hmacKey, datagram.first(datagram.size() - kFeedbackHmacSize));
    if (expected.size() != crypto::kHmacSha256Size) return Status::CryptoFailed;
    if (!crypto::constantTimeEqualsPrefix(expected, mac, kFeedbackHmacSize))
        return Status::AuthFailed;

    ByteReader reader(header);
    std::uint16_t magic = 0;
    std::uint8_t version = 0;
    std::uint8_t type = 0;
    std::uint32_t sessionTag = 0;
    std::uint32_t feedbackSeq = 0;
    std::uint32_t frameId = 0;
    std::uint16_t bitmapLen = 0;
    std::uint16_t reason = 0;
    if (!reader.readU16(magic) || magic != kFeedbackMagic) return Status::BadMagic;
    if (!reader.readU8(version) ||
        (version != kProtocolVersion && version != kProtocolVersionV2))
        return Status::BadVersion;
    if (!reader.readU8(type)) return Status::Truncated;
    if (type < 1 || type > 3) return Status::BadType;
    if (!reader.readU32(sessionTag) || !reader.readU32(feedbackSeq) || !reader.readU32(frameId))
        return Status::Truncated;
    if (!reader.readU16(bitmapLen) || !reader.readU16(reason)) return Status::Truncated;
    if (bitmapLen != body.size()) return Status::BadLength;
    if (bitmapLen > kFeedbackMaxBitmapLen) return Status::BadLength;

    FeedbackPacket packet;
    packet.type = static_cast<FeedbackType>(type);
    packet.sessionTag = sessionTag;
    packet.feedbackSeq = feedbackSeq;
    packet.frameId = frameId;
    packet.reason = reason;
    packet.bitmap.assign(body.begin(), body.end());
    packet.version = version;

    if (packet.type == FeedbackType::Nack && packet.bitmap.empty()) return Status::BadLength;
    if (packet.type == FeedbackType::KeyframeRequest && !packet.bitmap.empty())
        return Status::BadLength;
    if (packet.type == FeedbackType::StatsFast && !packet.bitmap.empty() &&
        packet.bitmap.size() != 18)
        return Status::BadLength;
    return packet;
}

}  // namespace lsc::protocol
