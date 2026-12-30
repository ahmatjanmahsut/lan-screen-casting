// LanScreen 协议库 — 媒体包、分片、加解密、重放窗口与帧组装（spec/protocol.md §7）
package com.lanscreen.protocol

object MediaFlag {
    const val KEYFRAME = 0x01
    const val CONFIG = 0x02
    const val MARKER = 0x04
    const val RETRANSMIT = 0x08
    const val ENCRYPTED = 0x10
    const val PAYLOAD_TYPE_SHIFT = 5
    const val FEC = 0x80
}

enum class PayloadType(val code: Int) {
    H264(1), H265(2), OPUS(3);

    companion object {
        fun fromCode(code: Int): PayloadType? = entries.firstOrNull { it.code == code }
    }
}

object Media {
    const val HEADER_SIZE = 24
    const val MAX_DATAGRAM = 1200
    const val MAX_FRAGMENT_PAYLOAD = 1160
    const val MAX_FRAME_BYTES = 8 * 1024 * 1024
    const val MAX_FRAG_COUNT = 8192
    const val DEFAULT_VIDEO_REPLAY_WINDOW = 8192
    const val DEFAULT_AUDIO_REPLAY_WINDOW = 2048
    const val FRAME_ASSEMBLER_WINDOW = 64

    fun withPayloadType(flags: Int, type: PayloadType): Int =
        (flags and 0x9F) or (type.code shl MediaFlag.PAYLOAD_TYPE_SHIFT)

    fun payloadType(flags: Int): PayloadType? =
        PayloadType.fromCode((flags shr MediaFlag.PAYLOAD_TYPE_SHIFT) and 0x03)
}

data class MediaHeader(
    val flags: Int,
    val sessionTag: Long,
    val packetSeq: Long,
    val frameId: Long,
    val fragIndex: Int,
    val fragCount: Int,
    val sendTsUs: Long,
    val version: Int = Protocol.VERSION,
) {
    val keyframe: Boolean get() = (flags and MediaFlag.KEYFRAME) != 0
    val config: Boolean get() = (flags and MediaFlag.CONFIG) != 0
    val marker: Boolean get() = (flags and MediaFlag.MARKER) != 0
    val retransmit: Boolean get() = (flags and MediaFlag.RETRANSMIT) != 0
    val encrypted: Boolean get() = (flags and MediaFlag.ENCRYPTED) != 0
    val fec: Boolean get() = (flags and MediaFlag.FEC) != 0
    val payloadType: PayloadType? get() = Media.payloadType(flags)

    fun encode(): ByteArray {
        val writer = ByteWriter()
        writer.u16(Protocol.MEDIA_MAGIC)
        writer.u8(version)
        writer.u8(flags)
        writer.u32(sessionTag)
        writer.u32(packetSeq)
        writer.u32(frameId)
        writer.u16(fragIndex)
        writer.u16(fragCount)
        writer.u32(sendTsUs)
        return writer.toByteArray()
    }

    companion object {
        fun decode(data: ByteArray): MediaHeader {
            if (data.size < Media.HEADER_SIZE) fail(Status.TRUNCATED)
            val reader = ByteReader(data)
            if (reader.u16() != Protocol.MEDIA_MAGIC) fail(Status.BAD_MAGIC)
            val version = reader.u8()
            if (version != Protocol.PROTO_V1 && version != Protocol.PROTO_V2) {
                fail(Status.BAD_VERSION)
            }
            val flags = reader.u8()
            val header = MediaHeader(
                flags = flags,
                sessionTag = reader.u32(),
                packetSeq = reader.u32(),
                frameId = reader.u32(),
                fragIndex = reader.u16(),
                fragCount = reader.u16(),
                sendTsUs = reader.u32(),
                version = version,
            )
            if (header.payloadType == null) fail(Status.BAD_TYPE)
            if (header.fragCount !in 1..Media.MAX_FRAG_COUNT) fail(Status.BAD_LENGTH)
            if (header.fragIndex >= header.fragCount) fail(Status.BAD_LENGTH)
            if (header.marker && header.fragIndex + 1 != header.fragCount) fail(Status.BAD_LENGTH)
            return header
        }
    }
}

data class MediaFragment(val header: MediaHeader, val payload: ByteArray)

/** 把一帧切成若干分片；packetSeq 从 firstPacketSeq 递增，最后一片置 MARKER。 */
fun fragmentFrame(
    sessionTag: Long,
    firstPacketSeq: Long,
    frameId: Long,
    type: PayloadType,
    extraFlags: Int,
    frame: ByteArray,
    sendTsUs: Long,
    version: Int = Protocol.VERSION,
): List<MediaFragment> {
    if (frame.isEmpty() || frame.size > Media.MAX_FRAME_BYTES) fail(Status.OUT_OF_RANGE)
    if (extraFlags and (MediaFlag.KEYFRAME or MediaFlag.CONFIG).inv() != 0) fail(Status.OUT_OF_RANGE)
    if (version != Protocol.PROTO_V1 && version != Protocol.PROTO_V2) fail(Status.BAD_VERSION)

    val fragCount = (frame.size + Media.MAX_FRAGMENT_PAYLOAD - 1) / Media.MAX_FRAGMENT_PAYLOAD
    if (fragCount == 0 || fragCount > Media.MAX_FRAG_COUNT) fail(Status.OUT_OF_RANGE)
    if (firstPacketSeq > 0xFFFFFFFFL - fragCount) fail(Status.OUT_OF_RANGE)

    val out = ArrayList<MediaFragment>(fragCount)
    for (index in 0 until fragCount) {
        val offset = index * Media.MAX_FRAGMENT_PAYLOAD
        val length = minOf(Media.MAX_FRAGMENT_PAYLOAD, frame.size - offset)
        val flags = Media.withPayloadType(
            extraFlags or if (index + 1 == fragCount) MediaFlag.MARKER else 0,
            type,
        )
        out.add(
            MediaFragment(
                MediaHeader(
                    flags = flags,
                    sessionTag = sessionTag,
                    packetSeq = firstPacketSeq + index,
                    frameId = frameId,
                    fragIndex = index,
                    fragCount = fragCount,
                    sendTsUs = sendTsUs,
                    version = version,
                ),
                frame.copyOfRange(offset, offset + length),
            ),
        )
    }
    return out
}

/** CONFIG 包：CONFIG|KEYFRAME|MARKER，单包（Annex-B 的 VPS/SPS/PPS）。 */
fun makeConfigPacket(
    sessionTag: Long,
    packetSeq: Long,
    frameId: Long,
    type: PayloadType,
    config: ByteArray,
    sendTsUs: Long,
    version: Int = Protocol.VERSION,
): MediaFragment {
    if (config.isEmpty() || config.size > Media.MAX_FRAGMENT_PAYLOAD) fail(Status.OUT_OF_RANGE)
    if (version != Protocol.PROTO_V1 && version != Protocol.PROTO_V2) fail(Status.BAD_VERSION)
    val flags = Media.withPayloadType(MediaFlag.CONFIG or MediaFlag.KEYFRAME or MediaFlag.MARKER, type)
    return MediaFragment(
        MediaHeader(flags, sessionTag, packetSeq, frameId, 0, 1, sendTsUs, version),
        config.copyOf(),
    )
}

/**
 * 加密封装：24B 头 || 密文 || 16B tag；nonce = salt || u64(packetSeq)。
 * version >= 2 时 AAD 副本的 flags 字节清除 bit3 RETRANSMIT（线头仍保留该位）。
 */
fun sealMediaPacket(
    header: MediaHeader,
    plaintext: ByteArray,
    key: ByteArray,
    salt: ByteArray,
): ByteArray {
    if (plaintext.size > Media.MAX_FRAGMENT_PAYLOAD || salt.size != 4) fail(Status.OUT_OF_RANGE)
    val sealedHeader = header.copy(flags = header.flags or MediaFlag.ENCRYPTED)
    val headerBytes = sealedHeader.encode()
    val nonce = concat(salt, u64(sealedHeader.packetSeq))
    val aad = headerBytes.copyOf()
    if (sealedHeader.version >= 2) {
        aad[3] = (aad[3].toInt() and 0xF7).toByte()
    }
    val aead = Crypto.aesGcmEncrypt(key, nonce, aad, plaintext)
    val datagram = concat(headerBytes, aead.ciphertext, aead.tag)
    if (datagram.size > Media.MAX_DATAGRAM) fail(Status.OUT_OF_RANGE)
    return datagram
}

/** 解封：返回 (头, 明文)；解密失败抛 AUTH_FAILED。version >= 2 时 AAD 掩掉 RETRANSMIT 位。 */
fun openMediaPacket(
    datagram: ByteArray,
    key: ByteArray,
    salt: ByteArray,
): Pair<MediaHeader, ByteArray> {
    if (salt.size != 4) fail(Status.OUT_OF_RANGE)
    val header = MediaHeader.decode(datagram)
    if (!header.encrypted) fail(Status.UNSUPPORTED)
    if (datagram.size < Media.HEADER_SIZE + Protocol.GCM_TAG_SIZE) fail(Status.TRUNCATED)

    val ciphertext = datagram.copyOfRange(Media.HEADER_SIZE, datagram.size - Protocol.GCM_TAG_SIZE)
    val tag = datagram.copyOfRange(datagram.size - Protocol.GCM_TAG_SIZE, datagram.size)
    val nonce = concat(salt, u64(header.packetSeq))
    val aad = datagram.copyOfRange(0, Media.HEADER_SIZE)
    if (header.version >= 2) {
        aad[3] = (aad[3].toInt() and 0xF7).toByte()
    }
    val plaintext = Crypto.aesGcmDecrypt(key, nonce, aad, ciphertext, tag)
    return header to plaintext
}

private fun u64(value: Long): ByteArray {
    val writer = ByteWriter()
    writer.u64(value)
    return writer.toByteArray()
}

// ---------- 帧组装 ----------

data class AssembledFrame(
    val frameId: Long,
    val type: PayloadType,
    val keyframe: Boolean,
    val config: Boolean,
    val data: ByteArray,
)

sealed interface PushOutcome {
    data object NeedMore : PushOutcome
    data object DuplicateFragment : PushOutcome
    data object TooOld : PushOutcome
    data object Invalid : PushOutcome
    data class Complete(val frame: AssembledFrame) : PushOutcome
}

class FrameAssembler(private val frameWindow: Int = Media.FRAME_ASSEMBLER_WINDOW) {
    private class FrameState(
        val fragCount: Int,
        val type: PayloadType,
        val keyframe: Boolean,
        val config: Boolean,
    ) {
        val received = BooleanArray(fragCount)
        val parts = arrayOfNulls<ByteArray>(fragCount)
        var receivedCount = 0
    }

    private val frames = HashMap<Long, FrameState>()
    private var highest: Long = 0

    fun highestFrameId(): Long = highest

    fun hasFrame(frameId: Long): Boolean = frames.containsKey(frameId)

    fun isFragmentMissing(frameId: Long, fragIndex: Int): Boolean {
        val state = frames[frameId] ?: return false  // 不在组装中：不认为"仍缺失"
        if (fragIndex !in 0 until state.fragCount) return false
        return !state.received[fragIndex]
    }

    fun drop(frameId: Long) {
        frames.remove(frameId)
    }

    fun reset() {
        frames.clear()
        highest = 0
    }

    fun push(header: MediaHeader, payload: ByteArray): PushOutcome {
        if (header.fragCount !in 1..Media.MAX_FRAG_COUNT) return PushOutcome.Invalid
        if (header.fragIndex >= header.fragCount) return PushOutcome.Invalid
        val type = header.payloadType ?: return PushOutcome.Invalid

        if (highest > header.frameId && highest - header.frameId >= frameWindow) {
            return PushOutcome.TooOld
        }

        val state = frames.getOrPut(header.frameId) {
            FrameState(header.fragCount, type, header.keyframe, header.config)
        }
        if (state.fragCount != header.fragCount) return PushOutcome.Invalid
        if (state.received[header.fragIndex]) return PushOutcome.DuplicateFragment

        state.received[header.fragIndex] = true
        state.parts[header.fragIndex] = payload.copyOf()
        state.receivedCount++
        if (header.frameId > highest) highest = header.frameId

        // 逐出窗口外的旧帧
        val iterator = frames.entries.iterator()
        while (iterator.hasNext()) {
            val entry = iterator.next()
            if (highest - entry.key >= frameWindow) iterator.remove()
        }

        if (state.receivedCount < state.fragCount) return PushOutcome.NeedMore

        var total = 0
        for (part in state.parts) total += part?.size ?: 0
        if (total > Media.MAX_FRAME_BYTES) {
            frames.remove(header.frameId)
            return PushOutcome.Invalid
        }
        val data = ByteArray(total)
        var offset = 0
        for (part in state.parts) {
            System.arraycopy(part!!, 0, data, offset, part.size)
            offset += part.size
        }
        frames.remove(header.frameId)
        return PushOutcome.Complete(
            AssembledFrame(header.frameId, state.type, state.keyframe, state.config, data),
        )
    }
}

// ---------- 重放窗口 ----------

enum class ReplayKind { ACCEPT, ACCEPT_RETRANSMIT, DROP_DUPLICATE, DROP_OUT_OF_WINDOW, DROP_OLD_SESSION }

/**
 * 每个 payloadType 一个实例（视频窗口 8192，音频 2048）。
 * 用法：check() → 解密/验 tag → commit()；未 commit 的包不推进窗口。
 */
class MediaReplayFilter(private val windowSize: Int) {
    private var sessionTag: Long = 0
    private var hasSession = false
    private var highest: Long = 0
    private var anySeen = false
    private val slots = LongArray(maxOf(windowSize, 1)) { -1L }

    fun hasSession(): Boolean = hasSession

    fun currentSessionTag(): Long = sessionTag

    fun beginSession(tag: Long) {
        sessionTag = tag
        hasSession = true
        highest = 0
        anySeen = false
        java.util.Arrays.fill(slots, -1L)
    }

    fun check(
        tag: Long,
        seq: Long,
        frameId: Long,
        fragIndex: Int,
        retransmit: Boolean,
        config: Boolean,
        assembler: FrameAssembler?,
    ): ReplayKind {
        if (!hasSession || tag != sessionTag) return ReplayKind.DROP_OLD_SESSION
        if (!anySeen) return ReplayKind.ACCEPT
        if (seq > highest) return ReplayKind.ACCEPT
        val distance = highest - seq
        if (distance >= windowSize) return ReplayKind.DROP_OUT_OF_WINDOW
        if (slots[(seq % windowSize).toInt()] == seq) {
            if ((retransmit || config) && assembler != null &&
                assembler.highestFrameId() >= frameId &&
                assembler.highestFrameId() - frameId <= Media.FRAME_ASSEMBLER_WINDOW &&
                assembler.isFragmentMissing(frameId, fragIndex)
            ) {
                return ReplayKind.ACCEPT_RETRANSMIT
            }
            return ReplayKind.DROP_DUPLICATE
        }
        return ReplayKind.ACCEPT
    }

    fun commit(seq: Long) {
        if (!anySeen) {
            anySeen = true
            highest = seq
            slots[(seq % windowSize).toInt()] = seq
            return
        }
        if (seq > highest) {
            val gap = seq - highest
            if (gap >= windowSize) {
                java.util.Arrays.fill(slots, -1L)
            } else {
                var value = highest + 1
                while (value <= seq) {
                    slots[(value % windowSize).toInt()] = -1L
                    value++
                }
            }
            highest = seq
        }
        slots[(seq % windowSize).toInt()] = seq
    }
}
