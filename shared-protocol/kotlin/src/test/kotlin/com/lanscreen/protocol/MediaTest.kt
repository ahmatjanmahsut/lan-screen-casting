// 媒体包、分片、重放、帧组装与反馈通道测试
package com.lanscreen.protocol

import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertFalse
import kotlin.test.assertTrue

class MediaTest {
    private fun fixed(count: Int, value: Int) = ByteArray(count) { value.toByte() }

    private fun header(
        sessionTag: Long,
        seq: Long,
        frameId: Long,
        index: Int,
        count: Int,
        type: PayloadType,
        extraFlags: Int,
        ts: Long = 1000,
    ): MediaHeader = MediaHeader(
        flags = Media.withPayloadType(
            extraFlags or if (index + 1 == count) MediaFlag.MARKER else 0,
            type,
        ),
        sessionTag = sessionTag,
        packetSeq = seq,
        frameId = frameId,
        fragIndex = index,
        fragCount = count,
        sendTsUs = ts,
    )

    @Test
    fun headerRoundtrip() {
        val h = header(0xAABBCCDDL, 12345, 678, 1, 3, PayloadType.H265,
            MediaFlag.KEYFRAME or MediaFlag.RETRANSMIT)
        val bytes = h.encode()
        assertEquals(24, bytes.size)
        val decoded = MediaHeader.decode(bytes)
        assertEquals(0xAABBCCDDL, decoded.sessionTag)
        assertEquals(12345L, decoded.packetSeq)
        assertEquals(678L, decoded.frameId)
        assertEquals(1, decoded.fragIndex)
        assertEquals(3, decoded.fragCount)
        assertEquals(PayloadType.H265, decoded.payloadType)
        assertTrue(decoded.keyframe)
        assertTrue(decoded.retransmit)
        assertFalse(decoded.marker)
        assertBytesEquals(bytes, decoded.encode())

        assertThrowsStatus(Status.BAD_MAGIC) {
            MediaHeader.decode(bytes.copyOf().also { it[0] = 0 })
        }
        assertThrowsStatus(Status.BAD_VERSION) {
            MediaHeader.decode(bytes.copyOf().also { it[2] = 9 })
        }
        assertThrowsStatus(Status.BAD_TYPE) {
            MediaHeader.decode(bytes.copyOf().also { it[3] = (it[3].toInt() and 0x1F).toByte() })
        }
        assertThrowsStatus(Status.BAD_LENGTH) {
            MediaHeader.decode(header(1, 1, 1, 0, 1, PayloadType.H264, 0)
                .copy(fragCount = 0).encode())
        }
        assertThrowsStatus(Status.BAD_LENGTH) {
            MediaHeader.decode(header(1, 1, 1, 0, 3, PayloadType.H264, 0)
                .copy(fragIndex = 3).encode())
        }
        // MARKER 只能出现在最后一片
        assertThrowsStatus(Status.BAD_LENGTH) {
            val invalid = header(1, 1, 1, 0, 3, PayloadType.H264, 0)
            MediaHeader.decode(invalid.copy(flags = invalid.flags or MediaFlag.MARKER).encode())
        }
    }

    @Test
    fun fragmentation() {
        val frame = fixed(2500, 0xAB)
        val fragments = fragmentFrame(7, 100, 55, PayloadType.H264, MediaFlag.KEYFRAME, frame, 123456)
        assertEquals(3, fragments.size)
        assertEquals(1160, fragments[0].payload.size)
        assertEquals(1160, fragments[1].payload.size)
        assertEquals(180, fragments[2].payload.size)
        assertEquals(100L, fragments[0].header.packetSeq)
        assertEquals(102L, fragments[2].header.packetSeq)
        assertFalse(fragments[0].header.marker)
        assertFalse(fragments[1].header.marker)
        assertTrue(fragments[2].header.marker)
        assertTrue(fragments[0].header.keyframe)
        assertEquals(3, fragments[0].header.fragCount)

        val rebuilt = concat(*fragments.map { it.payload }.toTypedArray())
        assertBytesEquals(frame, rebuilt)

        assertThrowsStatus(Status.OUT_OF_RANGE) {
            fragmentFrame(7, 1, 1, PayloadType.H264, 0, ByteArray(0), 0)
        }
        assertThrowsStatus(Status.OUT_OF_RANGE) {
            fragmentFrame(7, 1, 1, PayloadType.H264, MediaFlag.ENCRYPTED, frame, 0)
        }
        assertThrowsStatus(Status.OUT_OF_RANGE) {
            fragmentFrame(7, 1, 1, PayloadType.H264, 0, ByteArray(Media.MAX_FRAME_BYTES + 1), 0)
        }
    }

    @Test
    fun configPacket() {
        val config = fixed(120, 0x67)
        val packet = makeConfigPacket(9, 42, 3, PayloadType.H265, config, 777)
        assertTrue(packet.header.config)
        assertTrue(packet.header.keyframe)
        assertTrue(packet.header.marker)
        assertEquals(1, packet.header.fragCount)
        assertBytesEquals(config, packet.payload)
        assertBytesEquals(
            packet.header.encode(),
            makeConfigPacket(9, 42, 3, PayloadType.H265, config, 777).header.encode(),
        )
        assertThrowsStatus(Status.OUT_OF_RANGE) {
            makeConfigPacket(9, 42, 3, PayloadType.H265, ByteArray(Media.MAX_FRAGMENT_PAYLOAD + 1), 0)
        }
    }

    @Test
    fun sealAndOpen() {
        val key = fixed(32, 0x11)
        val salt = byteArrayOf(0x21, 0x22, 0x23, 0x24)
        val frame = fixed(2000, 0x5A)
        val fragments = fragmentFrame(77, 1, 10, PayloadType.H264, MediaFlag.KEYFRAME, frame, 1000)

        for (fragment in fragments) {
            val datagram = sealMediaPacket(fragment.header, fragment.payload, key, salt)
            assertEquals(24 + fragment.payload.size + 16, datagram.size)
            assertTrue(datagram.size <= Media.MAX_DATAGRAM)
            val (openedHeader, plaintext) = openMediaPacket(datagram, key, salt)
            assertBytesEquals(fragment.payload, plaintext)
            assertTrue(openedHeader.encrypted)
            assertEquals(fragment.header.packetSeq, openedHeader.packetSeq)
        }

        val sealed = sealMediaPacket(fragments[0].header, fragments[0].payload, key, salt)
        val tampered = sealed.copyOf().also { it[it.size - 1] = (it[it.size - 1].toInt() xor 1).toByte() }
        assertThrowsStatus(Status.AUTH_FAILED) { openMediaPacket(tampered, key, salt) }
        assertThrowsStatus(Status.AUTH_FAILED) {
            openMediaPacket(sealed, key, byteArrayOf(1, 2, 3, 4))
        }
        assertThrowsStatus(Status.UNSUPPORTED) {
            openMediaPacket(fragments[0].header.encode(), key, salt)
        }
    }

    @Test
    fun replayWindow() {
        val filter = MediaReplayFilter(8)
        assertFalse(filter.hasSession())
        assertEquals(ReplayKind.DROP_OLD_SESSION, filter.check(5, 1, 1, 0, false, false, null))
        filter.beginSession(5)
        assertTrue(filter.hasSession())

        fun acceptAndCommit(seq: Long): ReplayKind {
            val kind = filter.check(5, seq, 1, 0, false, false, null)
            if (kind == ReplayKind.ACCEPT) filter.commit(seq)
            return kind
        }
        assertEquals(ReplayKind.ACCEPT, acceptAndCommit(1))
        assertEquals(ReplayKind.ACCEPT, acceptAndCommit(2))
        assertEquals(ReplayKind.DROP_DUPLICATE, filter.check(5, 2, 1, 0, false, false, null))
        assertEquals(ReplayKind.ACCEPT, acceptAndCommit(5))
        assertEquals(ReplayKind.ACCEPT, acceptAndCommit(3))
        assertEquals(ReplayKind.ACCEPT, acceptAndCommit(20))
        assertEquals(ReplayKind.DROP_OUT_OF_WINDOW, filter.check(5, 1, 1, 0, false, false, null))
        assertEquals(ReplayKind.DROP_OLD_SESSION, filter.check(6, 21, 1, 0, false, false, null))
        filter.beginSession(6)
        assertEquals(ReplayKind.ACCEPT, filter.check(6, 1, 1, 0, false, false, null))
    }

    @Test
    fun retransmitRule() {
        val filter = MediaReplayFilter(Media.DEFAULT_VIDEO_REPLAY_WINDOW)
        filter.beginSession(42)
        val assembler = FrameAssembler()
        val fragments = fragmentFrame(42, 100, 7, PayloadType.H264, MediaFlag.KEYFRAME,
            fixed(3000, 0x33), 0)
        assertEquals(3, fragments.size)
        val seq11 = fragments[1].header.packetSeq

        // 只把第 0 片交给组装；seq11 标记为已见但分片缺失
        assertEquals(PushOutcome.NeedMore, assembler.push(fragments[0].header, fragments[0].payload))
        assertEquals(ReplayKind.ACCEPT, filter.check(42, seq11, 7, 1, false, false, assembler))
        filter.commit(seq11)
        assertEquals(ReplayKind.DROP_DUPLICATE, filter.check(42, seq11, 7, 1, false, false, assembler))
        assertEquals(ReplayKind.ACCEPT_RETRANSMIT, filter.check(42, seq11, 7, 1, true, false, assembler))
        assertEquals(ReplayKind.ACCEPT_RETRANSMIT, filter.check(42, seq11, 7, 1, false, true, assembler))

        assertEquals(PushOutcome.NeedMore, assembler.push(fragments[1].header, fragments[1].payload))
        assertEquals(ReplayKind.DROP_DUPLICATE, filter.check(42, seq11, 7, 1, true, false, assembler))
        assertEquals(ReplayKind.DROP_DUPLICATE, filter.check(42, seq11, 99, 1, true, false, assembler))
    }

    @Test
    fun frameAssembler() {
        val assembler = FrameAssembler()
        val frame = fixed(2500, 0x77)
        val fragments = fragmentFrame(1, 10, 5, PayloadType.H264, MediaFlag.KEYFRAME, frame, 0)

        assertEquals(PushOutcome.NeedMore, assembler.push(fragments[2].header, fragments[2].payload))
        assertEquals(PushOutcome.NeedMore, assembler.push(fragments[0].header, fragments[0].payload))
        assertTrue(assembler.isFragmentMissing(5, 1))
        assertFalse(assembler.isFragmentMissing(5, 0))

        val complete = assembler.push(fragments[1].header, fragments[1].payload)
        assertTrue(complete is PushOutcome.Complete)
        val assembled = (complete as PushOutcome.Complete).frame
        assertBytesEquals(frame, assembled.data)
        assertTrue(assembled.keyframe)
        assertEquals(5L, assembler.highestFrameId())

        // 已完成帧的分片再次到达 → 新建帧，重复分片
        assertEquals(PushOutcome.NeedMore, assembler.push(fragments[0].header, fragments[0].payload))
        assertEquals(PushOutcome.DuplicateFragment, assembler.push(fragments[0].header, fragments[0].payload))

        val mismatched = fragments[1].header.copy(fragCount = 4)
        assertEquals(PushOutcome.Invalid, assembler.push(mismatched, fragments[1].payload))

        val small = FrameAssembler(4)
        val oldFragments = fragmentFrame(1, 1, 1, PayloadType.H264, 0, fixed(10, 1), 0)
        val newFragments = fragmentFrame(1, 2, 10, PayloadType.H264, 0, fixed(10, 2), 0)
        assertTrue(small.push(newFragments[0].header, newFragments[0].payload) is PushOutcome.Complete)
        assertEquals(PushOutcome.TooOld, small.push(oldFragments[0].header, oldFragments[0].payload))
    }

    @Test
    fun feedbackRoundtrip() {
        val key = fixed(32, 0x3C)
        val packet = FeedbackPacket(FeedbackType.NACK, 0x11223344L, 9, 777, 0,
            byteArrayOf(0x05, 0x80.toByte()))
        val datagram = encodeFeedbackPacket(packet, key)
        assertEquals(Feedback.HEADER_SIZE + 2 + Feedback.HMAC_SIZE, datagram.size)
        assertEquals(0x46, datagram[0].toInt() and 0xFF)
        assertEquals(0x4C, datagram[1].toInt() and 0xFF)

        val decoded = decodeFeedbackPacket(datagram, key)
        assertEquals(0x11223344L, decoded.sessionTag)
        assertEquals(9L, decoded.feedbackSeq)
        assertEquals(777L, decoded.frameId)
        assertBytesEquals(packet.bitmap, decoded.bitmap)
        assertBytesEquals(datagram, encodeFeedbackPacket(decoded, key))

        val keyframe = FeedbackPacket(FeedbackType.KEYFRAME_REQUEST, 5, 1, 42, 2)
        val keyframeDatagram = encodeFeedbackPacket(keyframe, key)
        assertEquals(Feedback.HEADER_SIZE + Feedback.HMAC_SIZE, keyframeDatagram.size)
        assertEquals(FeedbackType.KEYFRAME_REQUEST, decodeFeedbackPacket(keyframeDatagram, key).type)
    }

    @Test
    fun feedbackTamperAndLimits() {
        val key = fixed(32, 0x3C)
        val packet = FeedbackPacket(FeedbackType.NACK, 1, 2, 3, 0, byteArrayOf(0xFF.toByte(), 0x00))
        val datagram = encodeFeedbackPacket(packet, key)

        val tampered = datagram.copyOf().also { it[Feedback.HEADER_SIZE] = (it[Feedback.HEADER_SIZE].toInt() xor 1).toByte() }
        assertThrowsStatus(Status.AUTH_FAILED) { decodeFeedbackPacket(tampered, key) }
        assertThrowsStatus(Status.AUTH_FAILED) { decodeFeedbackPacket(datagram, fixed(32, 1)) }

        val truncated = datagram.copyOf(datagram.size - 1)
        assertThrowsStatus(Status.AUTH_FAILED) { decodeFeedbackPacket(truncated, key) }
        assertThrowsStatus(Status.TRUNCATED) { decodeFeedbackPacket(datagram.copyOf(10), key) }

        assertThrowsStatus(Status.OUT_OF_RANGE) {
            encodeFeedbackPacket(packet.copy(bitmap = ByteArray(Feedback.MAX_BITMAP_LEN + 1)), key)
        }
        assertThrowsStatus(Status.OUT_OF_RANGE) {
            encodeFeedbackPacket(FeedbackPacket(FeedbackType.KEYFRAME_REQUEST, 1, 1, 1, 0, byteArrayOf(1)), key)
        }
        assertThrowsStatus(Status.OUT_OF_RANGE) {
            encodeFeedbackPacket(FeedbackPacket(FeedbackType.NACK, 1, 1, 1), key)
        }

        val maxBitmap = encodeFeedbackPacket(
            FeedbackPacket(FeedbackType.NACK, 1, 1, 1, 0, ByteArray(Feedback.MAX_BITMAP_LEN)),
            key,
        )
        assertEquals(Feedback.MAX_SIZE, maxBitmap.size)
    }

    @Test
    fun feedbackBitmapHelpers() {
        assertEquals(1, bitmapBytesForFragments(1))
        assertEquals(1, bitmapBytesForFragments(8))
        assertEquals(2, bitmapBytesForFragments(9))
        assertEquals(1024, bitmapBytesForFragments(8192))

        val bitmap = ByteArray(2)
        setBitmapBit(bitmap, 0)
        setBitmapBit(bitmap, 9)
        assertTrue(bitmapBit(bitmap, 0))
        assertFalse(bitmapBit(bitmap, 1))
        assertTrue(bitmapBit(bitmap, 9))
        assertFalse(bitmapBit(bitmap, 10))
        assertEquals(0b00000001, bitmap[0].toInt() and 0xFF)
        assertEquals(0b00000010, bitmap[1].toInt() and 0xFF)
        setBitmapBit(bitmap, 100)
        assertBytesEquals(byteArrayOf(1, 2), bitmap)
    }
}
