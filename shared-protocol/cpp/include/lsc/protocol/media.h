// LanScreen 协议库 — 媒体包、分片、加解密、重放窗口与帧组装（spec/protocol.md §7）
#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <vector>

#include "lsc/protocol/bytes.h"
#include "lsc/protocol/types.h"

namespace lsc::protocol {

inline constexpr std::size_t kMediaHeaderSize = 24;
inline constexpr std::size_t kMaxDatagramSize = 1200;
inline constexpr std::size_t kMaxFragmentPayload = 1160;
inline constexpr std::size_t kMaxFrameBytes = 8u * 1024u * 1024u;
inline constexpr std::uint16_t kMaxFragCount = 8192;
inline constexpr std::uint32_t kDefaultVideoReplayWindow = 8192;
inline constexpr std::uint32_t kDefaultAudioReplayWindow = 2048;
inline constexpr std::uint32_t kFrameAssemblerWindow = 64;

enum class PayloadType : std::uint8_t { H264 = 1, H265 = 2, Opus = 3 };

enum MediaFlag : std::uint8_t {
    kMediaKeyframe = 0x01,
    kMediaConfig = 0x02,
    kMediaMarker = 0x04,
    kMediaRetransmit = 0x08,
    kMediaEncrypted = 0x10,
    kMediaFec = 0x80,
};

inline constexpr unsigned kMediaPayloadTypeShift = 5;

inline std::uint8_t mediaFlagsWithPayloadType(std::uint8_t flags, PayloadType type) {
    return static_cast<std::uint8_t>((flags & 0x9F) |
                                     (static_cast<std::uint8_t>(type) << kMediaPayloadTypeShift));
}

inline PayloadType mediaPayloadType(std::uint8_t flags) {
    return static_cast<PayloadType>((flags >> kMediaPayloadTypeShift) & 0x03);
}

inline bool isValidPayloadType(PayloadType type) {
    return type == PayloadType::H264 || type == PayloadType::H265 || type == PayloadType::Opus;
}

struct MediaHeader {
    std::uint8_t version = kProtocolVersion;
    std::uint8_t flags = 0;
    std::uint32_t sessionTag = 0;
    std::uint32_t packetSeq = 0;
    std::uint32_t frameId = 0;
    std::uint16_t fragIndex = 0;
    std::uint16_t fragCount = 0;
    std::uint32_t sendTsUs = 0;

    bool keyframe() const noexcept { return (flags & kMediaKeyframe) != 0; }
    bool config() const noexcept { return (flags & kMediaConfig) != 0; }
    bool marker() const noexcept { return (flags & kMediaMarker) != 0; }
    bool retransmit() const noexcept { return (flags & kMediaRetransmit) != 0; }
    bool encrypted() const noexcept { return (flags & kMediaEncrypted) != 0; }
    bool fec() const noexcept { return (flags & kMediaFec) != 0; }
    PayloadType payloadType() const noexcept { return mediaPayloadType(flags); }

    Bytes encode() const;
    static Result<MediaHeader> decode(ByteView data);
};

struct MediaFragment {
    MediaHeader header;
    Bytes payload;  // 明文分片（≤1160 B）
};

// 把一帧切成若干分片；packetSeq 从 firstPacketSeq 递增，最后一片置 MARKER。
// extraFlags 只允许 KEYFRAME / CONFIG（其余由本函数负责）。
Result<std::vector<MediaFragment>> fragmentFrame(std::uint32_t sessionTag,
                                                 std::uint32_t firstPacketSeq,
                                                 std::uint32_t frameId, PayloadType type,
                                                 std::uint8_t extraFlags, ByteView frame,
                                                 std::uint32_t sendTsUs,
                                                 std::uint8_t version = kProtocolVersion);

// 构造一个 CONFIG 包（Annex-B 的 VPS/SPS/PPS）：CONFIG|KEYFRAME|MARKER，单包。
Result<MediaFragment> makeConfigPacket(std::uint32_t sessionTag, std::uint32_t packetSeq,
                                       std::uint32_t frameId, PayloadType type,
                                       ByteView config, std::uint32_t sendTsUs,
                                       std::uint8_t version = kProtocolVersion);

// 加密封装：返回 24B 头 || 密文 || 16B tag；nonce = salt4 || u64(packetSeq) LE。
// AAD = 24B 头；header.version >= 2 时 AAD 副本的 flags 字节清除 bit3 RETRANSMIT。
Result<Bytes> sealMediaPacket(const MediaHeader &header, ByteView plaintext, ByteView key,
                              ByteView salt4);

// 解封：校验头、解密；headerOut 为解密后的头（含 ENCRYPTED 标志）。
// header.version >= 2 时 AAD 副本的 flags 字节清除 bit3 RETRANSMIT。
Result<Bytes> openMediaPacket(ByteView datagram, ByteView key, ByteView salt4,
                              MediaHeader &headerOut);

// ---------- 帧组装 ----------

struct AssembledFrame {
    std::uint32_t frameId = 0;
    PayloadType type = PayloadType::H264;
    bool keyframe = false;
    bool config = false;
    Bytes data;
};

// 组装窗口内的分片；窗口 64 帧（60 fps ≈ 1.07 s）。
class FrameAssembler {
public:
    explicit FrameAssembler(std::uint32_t frameWindow = kFrameAssemblerWindow);

    enum class PushResult {
        NeedMore,
        Complete,
        DuplicateFragment,
        TooOld,
        Invalid,
    };

    PushResult push(const MediaHeader &header, ByteView payload, AssembledFrame *completeOut);

    bool isFragmentMissing(std::uint32_t frameId, std::uint16_t fragIndex) const;
    std::uint32_t highestFrameId() const noexcept { return highestFrameId_; }
    bool hasFrame(std::uint32_t frameId) const;
    void drop(std::uint32_t frameId);
    void reset();

private:
    struct FrameState {
        std::uint16_t fragCount = 0;
        PayloadType type = PayloadType::H264;
        bool keyframe = false;
        bool config = false;
        std::vector<std::uint8_t> received;
        std::vector<Bytes> parts;
        std::uint16_t receivedCount = 0;
    };

    void evictOld();

    std::map<std::uint32_t, FrameState> frames_;
    std::uint32_t highestFrameId_ = 0;
    std::uint32_t window_;
};

// ---------- 重放窗口 ----------

enum class ReplayKind {
    Accept,
    AcceptRetransmit,  // 带 RETRANSMIT/CONFIG 且分片仍缺失：接受并去重
    DropDuplicate,
    DropOutOfWindow,
    DropOldSession,
};

const char *replayKindName(ReplayKind kind) noexcept;

// 每个 payloadType 一个实例（视频窗口 8192，音频 2048）。
// 用法：check() → 解密/验 tag → commit()。未 commit 的包不推进窗口。
class MediaReplayFilter {
public:
    explicit MediaReplayFilter(std::uint32_t windowSize);

    bool hasSession() const noexcept { return hasSession_; }
    std::uint32_t sessionTag() const noexcept { return sessionTag_; }
    void beginSession(std::uint32_t sessionTag);

    ReplayKind check(std::uint32_t sessionTag, std::uint32_t seq, std::uint32_t frameId,
                     std::uint16_t fragIndex, bool retransmit, bool config,
                     const FrameAssembler *assembler) const;

    void commit(std::uint32_t seq);
    std::uint32_t highestSeq() const noexcept { return highestSeq_; }
    bool anySeen() const noexcept { return anySeen_; }

private:
    std::uint32_t window_;
    std::uint32_t sessionTag_ = 0;
    bool hasSession_ = false;
    std::uint32_t highestSeq_ = 0;
    bool anySeen_ = false;
    // 用 64 位槽位记录 seq，空槽 = 2^32（超出 u32 范围），
    // 避免旧的 0xFFFFFFFF sentinel 与真实 packetSeq == 0xFFFFFFFF 冲突。
    static constexpr std::uint64_t kEmptySlot = 0x100000000ULL;
    std::vector<std::uint64_t> slots_;
};

}  // namespace lsc::protocol
