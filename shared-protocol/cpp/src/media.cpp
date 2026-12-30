// LanScreen 协议库 — 媒体包、分片、加解密、重放窗口与帧组装实现
#include "lsc/protocol/media.h"

#include <algorithm>
#include <cstring>
#include <limits>

#include "lsc/protocol/crypto.h"

namespace lsc::protocol {

// ---------- 媒体头 ----------

Bytes MediaHeader::encode() const {
    Bytes out;
    out.reserve(kMediaHeaderSize);
    writeU16(out, kMediaMagic);
    writeU8(out, version);
    writeU8(out, flags);
    writeU32(out, sessionTag);
    writeU32(out, packetSeq);
    writeU32(out, frameId);
    writeU16(out, fragIndex);
    writeU16(out, fragCount);
    writeU32(out, sendTsUs);
    return out;
}

Result<MediaHeader> MediaHeader::decode(ByteView data) {
    if (data.size() < kMediaHeaderSize) return Status::Truncated;
    ByteReader reader(data);
    std::uint16_t magic = 0;
    MediaHeader header;
    if (!reader.readU16(magic) || magic != kMediaMagic) return Status::BadMagic;
    if (!reader.readU8(header.version)) return Status::Truncated;
    if (header.version != kProtocolVersion && header.version != kProtocolVersionV2)
        return Status::BadVersion;
    if (!reader.readU8(header.flags)) return Status::Truncated;
    if (!reader.readU32(header.sessionTag)) return Status::Truncated;
    if (!reader.readU32(header.packetSeq)) return Status::Truncated;
    if (!reader.readU32(header.frameId)) return Status::Truncated;
    if (!reader.readU16(header.fragIndex)) return Status::Truncated;
    if (!reader.readU16(header.fragCount)) return Status::Truncated;
    if (!reader.readU32(header.sendTsUs)) return Status::Truncated;

    if (!isValidPayloadType(header.payloadType())) return Status::BadType;
    if (header.fragCount == 0 || header.fragCount > kMaxFragCount) return Status::BadLength;
    if (header.fragIndex >= header.fragCount) return Status::BadLength;
    if (header.marker() && header.fragIndex + 1 != header.fragCount) return Status::BadLength;
    return header;
}

// ---------- 分片 ----------

Result<std::vector<MediaFragment>> fragmentFrame(std::uint32_t sessionTag,
                                                 std::uint32_t firstPacketSeq,
                                                 std::uint32_t frameId, PayloadType type,
                                                 std::uint8_t extraFlags, ByteView frame,
                                                 std::uint32_t sendTsUs, std::uint8_t version) {
    if (!isValidPayloadType(type)) return Status::BadType;
    if (version != kProtocolVersion && version != kProtocolVersionV2)
        return Status::BadVersion;
    if (frame.empty() || frame.size() > kMaxFrameBytes) return Status::OutOfRange;
    if ((extraFlags & ~(kMediaKeyframe | kMediaConfig)) != 0) return Status::OutOfRange;

    const std::size_t fragCount =
        (frame.size() + kMaxFragmentPayload - 1) / kMaxFragmentPayload;
    if (fragCount == 0 || fragCount > kMaxFragCount) return Status::OutOfRange;
    if (firstPacketSeq > std::numeric_limits<std::uint32_t>::max() - fragCount)
        return Status::OutOfRange;

    std::vector<MediaFragment> out;
    out.reserve(fragCount);
    for (std::size_t i = 0; i < fragCount; ++i) {
        const std::size_t offset = i * kMaxFragmentPayload;
        const std::size_t length = std::min(kMaxFragmentPayload, frame.size() - offset);
        MediaFragment fragment;
        fragment.header.version = version;
        fragment.header.flags = mediaFlagsWithPayloadType(
            static_cast<std::uint8_t>(extraFlags |
                                      (i + 1 == fragCount ? kMediaMarker : 0)),
            type);
        fragment.header.sessionTag = sessionTag;
        fragment.header.packetSeq = firstPacketSeq + static_cast<std::uint32_t>(i);
        fragment.header.frameId = frameId;
        fragment.header.fragIndex = static_cast<std::uint16_t>(i);
        fragment.header.fragCount = static_cast<std::uint16_t>(fragCount);
        fragment.header.sendTsUs = sendTsUs;
        fragment.payload.assign(frame.begin() + static_cast<std::ptrdiff_t>(offset),
                                frame.begin() + static_cast<std::ptrdiff_t>(offset + length));
        out.push_back(std::move(fragment));
    }
    return out;
}

Result<MediaFragment> makeConfigPacket(std::uint32_t sessionTag, std::uint32_t packetSeq,
                                       std::uint32_t frameId, PayloadType type,
                                       ByteView config, std::uint32_t sendTsUs,
                                       std::uint8_t version) {
    if (!isValidPayloadType(type)) return Status::BadType;
    if (version != kProtocolVersion && version != kProtocolVersionV2)
        return Status::BadVersion;
    if (config.empty() || config.size() > kMaxFragmentPayload) return Status::OutOfRange;
    MediaFragment fragment;
    fragment.header.version = version;
    fragment.header.flags =
        mediaFlagsWithPayloadType(kMediaConfig | kMediaKeyframe | kMediaMarker, type);
    fragment.header.sessionTag = sessionTag;
    fragment.header.packetSeq = packetSeq;
    fragment.header.frameId = frameId;
    fragment.header.fragIndex = 0;
    fragment.header.fragCount = 1;
    fragment.header.sendTsUs = sendTsUs;
    fragment.payload.assign(config.begin(), config.end());
    return fragment;
}

// ---------- 加解密 ----------

Bytes makeMediaNonce(ByteView salt4, std::uint32_t packetSeq) {
    Bytes nonce;
    nonce.reserve(kNonceSize);
    nonce.insert(nonce.end(), salt4.begin(), salt4.end());
    writeU64(nonce, static_cast<std::uint64_t>(packetSeq));
    return nonce;
}

Result<Bytes> sealMediaPacket(const MediaHeader &header, ByteView plaintext, ByteView key,
                              ByteView salt4) {
    if (plaintext.size() > kMaxFragmentPayload || salt4.size() != 4)
        return Status::OutOfRange;
    MediaHeader sealed = header;
    sealed.flags = static_cast<std::uint8_t>(sealed.flags | kMediaEncrypted);
    const Bytes headerBytes = sealed.encode();
    const Bytes nonce = makeMediaNonce(salt4, sealed.packetSeq);
    Bytes aad = headerBytes;
    if (sealed.version >= 2) {
        // V2：GCM AAD 掩掉 RETRANSMIT 位（线头仍保留真实 RETRANSMIT 位）。
        aad[3] = static_cast<std::uint8_t>(aad[3] & ~static_cast<std::uint8_t>(kMediaRetransmit));
    }

    auto aead = crypto::aesGcmEncrypt(key, nonce, aad, plaintext);
    if (!aead.ok()) return aead.status();

    Bytes out;
    out.reserve(headerBytes.size() + aead.value().ciphertext.size() + aead.value().tag.size());
    out.insert(out.end(), headerBytes.begin(), headerBytes.end());
    out.insert(out.end(), aead.value().ciphertext.begin(), aead.value().ciphertext.end());
    out.insert(out.end(), aead.value().tag.begin(), aead.value().tag.end());
    if (out.size() > kMaxDatagramSize) return Status::OutOfRange;
    return out;
}

Result<Bytes> openMediaPacket(ByteView datagram, ByteView key, ByteView salt4,
                              MediaHeader &headerOut) {
    if (salt4.size() != 4) return Status::OutOfRange;
    auto header = MediaHeader::decode(datagram);
    if (!header.ok()) return header.status();
    if (!header.value().encrypted()) return Status::Unsupported;
    if (datagram.size() < kMediaHeaderSize + kGcmTagSize) return Status::Truncated;

    const ByteView ciphertext = datagram.subspan(kMediaHeaderSize,
                                                datagram.size() - kMediaHeaderSize - kGcmTagSize);
    const ByteView tag = datagram.subspan(datagram.size() - kGcmTagSize);
    const Bytes nonce = makeMediaNonce(salt4, header.value().packetSeq);
    Bytes aad(datagram.begin(), datagram.begin() + static_cast<std::ptrdiff_t>(kMediaHeaderSize));
    if (header.value().version >= 2) {
        aad[3] = static_cast<std::uint8_t>(aad[3] & ~static_cast<std::uint8_t>(kMediaRetransmit));
    }

    auto plaintext = crypto::aesGcmDecrypt(key, nonce, aad, ciphertext, tag);
    if (!plaintext.ok()) return plaintext.status();
    headerOut = header.value();
    return plaintext;
}

// ---------- 帧组装 ----------

FrameAssembler::FrameAssembler(std::uint32_t frameWindow)
    : window_(frameWindow == 0 ? 1 : frameWindow) {}

void FrameAssembler::evictOld() {
    for (auto it = frames_.begin(); it != frames_.end();) {
        if (highestFrameId_ - it->first >= window_) {
            it = frames_.erase(it);
        } else {
            ++it;
        }
    }
}

FrameAssembler::PushResult FrameAssembler::push(const MediaHeader &header, ByteView payload,
                                                AssembledFrame *completeOut) {
    if (header.fragCount == 0 || header.fragCount > kMaxFragCount ||
        header.fragIndex >= header.fragCount)
        return PushResult::Invalid;
    if (!isValidPayloadType(header.payloadType())) return PushResult::Invalid;

    // 过期帧：一旦最高帧号超出 window，就不再组装。
    if (highestFrameId_ > header.frameId && highestFrameId_ - header.frameId >= window_)
        return PushResult::TooOld;

    auto it = frames_.find(header.frameId);
    if (it == frames_.end()) {
        FrameState state;
        state.fragCount = header.fragCount;
        state.type = header.payloadType();
        state.keyframe = header.keyframe();
        state.config = header.config();
        state.received.assign(header.fragCount, 0);
        state.parts.resize(header.fragCount);
        it = frames_.emplace(header.frameId, std::move(state)).first;
    } else if (it->second.fragCount != header.fragCount) {
        return PushResult::Invalid;
    }

    FrameState &state = it->second;
    if (state.received[header.fragIndex] != 0) return PushResult::DuplicateFragment;

    state.received[header.fragIndex] = 1;
    state.parts[header.fragIndex].assign(payload.begin(), payload.end());
    ++state.receivedCount;

    if (header.frameId > highestFrameId_) highestFrameId_ = header.frameId;
    evictOld();

    if (state.receivedCount < state.fragCount) return PushResult::NeedMore;

    // 组装完成
    std::size_t total = 0;
    for (const auto &part : state.parts) total += part.size();
    if (total > kMaxFrameBytes) {
        frames_.erase(header.frameId);
        return PushResult::Invalid;
    }
    AssembledFrame frame;
    frame.frameId = header.frameId;
    frame.type = state.type;
    frame.keyframe = state.keyframe;
    frame.config = state.config;
    frame.data.reserve(total);
    for (auto &part : state.parts) frame.data.insert(frame.data.end(), part.begin(), part.end());
    frames_.erase(header.frameId);
    if (completeOut) *completeOut = std::move(frame);
    return PushResult::Complete;
}

bool FrameAssembler::isFragmentMissing(std::uint32_t frameId, std::uint16_t fragIndex) const {
    auto it = frames_.find(frameId);
    if (it == frames_.end()) return false;  // 帧不在组装中：不认为"仍缺失"
    if (fragIndex >= it->second.fragCount) return false;
    return it->second.received[fragIndex] == 0;
}

bool FrameAssembler::hasFrame(std::uint32_t frameId) const {
    return frames_.find(frameId) != frames_.end();
}

void FrameAssembler::drop(std::uint32_t frameId) { frames_.erase(frameId); }

void FrameAssembler::reset() {
    frames_.clear();
    highestFrameId_ = 0;
}

// ---------- 重放窗口 ----------

const char *replayKindName(ReplayKind kind) noexcept {
    switch (kind) {
        case ReplayKind::Accept: return "Accept";
        case ReplayKind::AcceptRetransmit: return "AcceptRetransmit";
        case ReplayKind::DropDuplicate: return "DropDuplicate";
        case ReplayKind::DropOutOfWindow: return "DropOutOfWindow";
        case ReplayKind::DropOldSession: return "DropOldSession";
    }
    return "Unknown";
}

MediaReplayFilter::MediaReplayFilter(std::uint32_t windowSize)
    : window_(windowSize == 0 ? 1 : windowSize), slots_(window_, kEmptySlot) {}

void MediaReplayFilter::beginSession(std::uint32_t sessionTag) {
    sessionTag_ = sessionTag;
    hasSession_ = true;
    highestSeq_ = 0;
    anySeen_ = false;
    slots_.assign(window_, kEmptySlot);
}

ReplayKind MediaReplayFilter::check(std::uint32_t sessionTag, std::uint32_t seq,
                                    std::uint32_t frameId, std::uint16_t fragIndex,
                                    bool retransmit, bool config,
                                    const FrameAssembler *assembler) const {
    if (!hasSession_ || sessionTag != sessionTag_) return ReplayKind::DropOldSession;
    if (!anySeen_) return ReplayKind::Accept;
    if (seq > highestSeq_) return ReplayKind::Accept;

    const std::uint32_t distance = highestSeq_ - seq;
    if (distance >= window_) return ReplayKind::DropOutOfWindow;

    if (slots_[seq % window_] == seq) {
        // 已见过：只有"重传/配置 + 分片仍缺失 + 帧在窗口内"才接受并去重。
        if ((retransmit || config) && assembler && assembler->highestFrameId() >= frameId &&
            assembler->highestFrameId() - frameId <= kFrameAssemblerWindow &&
            assembler->isFragmentMissing(frameId, fragIndex)) {
            return ReplayKind::AcceptRetransmit;
        }
        return ReplayKind::DropDuplicate;
    }
    return ReplayKind::Accept;
}

void MediaReplayFilter::commit(std::uint32_t seq) {
    if (!anySeen_) {
        anySeen_ = true;
        highestSeq_ = seq;
        slots_[seq % window_] = seq;
        return;
    }
    if (seq > highestSeq_) {
        const std::uint64_t gap = static_cast<std::uint64_t>(seq) - highestSeq_;
        if (gap >= window_) {
            std::fill(slots_.begin(), slots_.end(), kEmptySlot);
        } else {
            for (std::uint32_t s = highestSeq_ + 1; s <= seq; ++s) slots_[s % window_] = kEmptySlot;
        }
        highestSeq_ = seq;
    }
    slots_[seq % window_] = seq;
}

}  // namespace lsc::protocol
