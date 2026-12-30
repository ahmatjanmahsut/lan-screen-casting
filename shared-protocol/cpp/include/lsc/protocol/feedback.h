// LanScreen 协议库 — UDP 反馈通道（spec/protocol.md §8）
//
// 20 B 定长头 + 可选 bitmap + 8 B HMAC-SHA256 截断。
// 单包 ≤ 512 B ⇒ bitmap ≤ 484 B（约 3872 分片）；更大的帧不逐片 NACK，直接请求关键帧。
#pragma once

#include <cstddef>
#include <cstdint>

#include "lsc/protocol/bytes.h"
#include "lsc/protocol/types.h"

namespace lsc::protocol {

inline constexpr std::size_t kFeedbackHeaderSize = 20;
inline constexpr std::size_t kFeedbackHmacSize = 8;
inline constexpr std::size_t kFeedbackMaxSize = 512;
inline constexpr std::size_t kFeedbackMaxBitmapLen = kFeedbackMaxSize - kFeedbackHeaderSize - kFeedbackHmacSize;

enum class FeedbackType : std::uint8_t {
    Nack = 1,
    KeyframeRequest = 2,
    StatsFast = 3,
};

const char *feedbackTypeName(FeedbackType type) noexcept;

struct FeedbackPacket {
    FeedbackType type = FeedbackType::Nack;
    std::uint32_t sessionTag = 0;
    std::uint32_t feedbackSeq = 0;
    std::uint32_t frameId = 0;
    std::uint16_t reason = 0;
    Bytes bitmap;  // NACK bitmap / STATS_FAST 18B payload（V1 可空）
    std::uint8_t version = kProtocolVersion;
};

// 编码并追加 HMAC（key 为 ctrlKeyC2S）。
Result<Bytes> encodeFeedbackPacket(const FeedbackPacket &packet, ByteView hmacKey);

// 解码并校验 HMAC；失败返回 AuthFailed。
Result<FeedbackPacket> decodeFeedbackPacket(ByteView datagram, ByteView hmacKey);

// NACK bitmap：bit i=1 表示第 i 片缺失。
bool bitmapBit(ByteView bitmap, std::uint16_t index);
void setBitmapBit(Bytes &bitmap, std::uint16_t index);
std::size_t bitmapBytesForFragments(std::uint16_t fragCount);

}  // namespace lsc::protocol
