// 发现协议与 mDNS 测试
package com.lanscreen.protocol

import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertFalse
import kotlin.test.assertNotNull
import kotlin.test.assertNull
import kotlin.test.assertTrue

class DiscoveryTest {
    private fun fixed(count: Int, value: Int) = ByteArray(count) { value.toByte() }

    private fun sampleAnnounce() = DiscoveryMessage(
        type = DiscoveryType.ANNOUNCE,
        requestId = 0xDEADBEEFL,
        serverId = fixed(16, 0x12),
        alias = "PC-ABC123",
        tcpPort = 47821,
        fingerprint = fixed(32, 0x34),
        consentRequired = true,
    )

    @Test
    fun probeRoundtrip() {
        val probe = DiscoveryMessage(DiscoveryType.PROBE, 1234)
        val datagram = encodeDiscovery(probe)
        val decoded = decodeDiscovery(datagram)
        assertEquals(DiscoveryType.PROBE, decoded.type)
        assertEquals(1234L, decoded.requestId)
        assertEquals(0, decoded.serverId.size)
        assertFalse(isCompleteAnnounce(decoded))
    }

    @Test
    fun announceRoundtrip() {
        val announce = sampleAnnounce()
        val datagram = encodeDiscovery(announce)
        val decoded = decodeDiscovery(datagram)
        assertEquals(DiscoveryType.ANNOUNCE, decoded.type)
        assertEquals(0xDEADBEEFL, decoded.requestId)
        assertBytesEquals(announce.serverId, decoded.serverId)
        assertEquals(announce.alias, decoded.alias)
        assertEquals(47821, decoded.tcpPort)
        assertBytesEquals(announce.fingerprint, decoded.fingerprint)
        assertTrue(decoded.consentRequired)
        assertTrue(isCompleteAnnounce(decoded))
        assertBytesEquals(datagram, encodeDiscovery(decoded))

        // ANNOUNCE 不得携带型号/版本/完整 caps
        val body = TlvReader(datagram.copyOfRange(DISCOVERY_HEADER_SIZE, datagram.size))
        assertFalse(body.has(Tag.MODEL))
        assertFalse(body.has(Tag.APP_VERSION))
        assertFalse(body.has(Tag.CAPS))
        assertTrue(body.has(Tag.DEVICE_NAME))
    }

    @Test
    fun byeAndHeaderValidation() {
        val bye = DiscoveryMessage(DiscoveryType.BYE, 7, serverId = fixed(16, 0x55))
        val datagram = encodeDiscovery(bye)
        val decoded = decodeDiscovery(datagram)
        assertEquals(DiscoveryType.BYE, decoded.type)
        assertBytesEquals(bye.serverId, decoded.serverId)

        assertThrowsStatus(Status.BAD_MAGIC) {
            decodeDiscovery(datagram.copyOf().also { it[0] = 0 })
        }
        assertThrowsStatus(Status.BAD_VERSION) {
            decodeDiscovery(datagram.copyOf().also { it[4] = 2 })
        }
        assertThrowsStatus(Status.BAD_TYPE) {
            decodeDiscovery(datagram.copyOf().also { it[5] = 9 })
        }
        assertThrowsStatus(Status.BAD_LENGTH) {
            decodeDiscovery(datagram.copyOf().also { it[6] = (it[6] + 1).toByte() })
        }
        assertThrowsStatus(Status.TRUNCATED) { decodeDiscovery(datagram.copyOf(11)) }
    }

    @Test
    fun fieldValidation() {
        fun wrap(body: ByteArray): ByteArray {
            val header = ByteWriter()
            header.u32(Protocol.DISCOVERY_MAGIC)
            header.u8(Protocol.VERSION)
            header.u8(DiscoveryType.ANNOUNCE.code)
            header.u16(body.size)
            header.u32(1)
            return concat(header.toByteArray(), body)
        }

        val shortId = TlvWriter().apply {
            putU16(Tag.PROTO_MIN, 1)
            putU16(Tag.PROTO_MAX, 1)
            putBytes(Tag.DEVICE_ID, fixed(8, 1))
        }.toByteArray()
        assertThrowsStatus(Status.BAD_LENGTH) { decodeDiscovery(wrap(shortId)) }

        val longAlias = TlvWriter().apply { putString(Tag.DEVICE_NAME, "a".repeat(40)) }.toByteArray()
        assertThrowsStatus(Status.BAD_LENGTH) { decodeDiscovery(wrap(longAlias)) }

        val badConsent = TlvWriter().apply { putU8(Tag.CONSENT, 2) }.toByteArray()
        assertThrowsStatus(Status.INVALID_ENCODING) { decodeDiscovery(wrap(badConsent)) }
    }

    @Test
    fun schedule() {
        assertFalse(DiscoverySchedule.shouldStartSubnetScan(0))
        assertFalse(DiscoverySchedule.shouldStartSubnetScan(1199))
        assertTrue(DiscoverySchedule.shouldStartSubnetScan(1200))
        assertTrue(DiscoverySchedule.PROBE_RETRY_DELAYS_MS.contentEquals(intArrayOf(0, 200, 500, 1000)))
        assertEquals(1200, DiscoverySchedule.SUBNET_SCAN_START_DELAY_MS)
    }

    @Test
    fun instanceLabel() {
        val info = Mdns.ServiceInfo(
            serverId = ByteArray(16) { it.toByte() },
            fingerprint = fixed(32, 0),
            port = 47821,
        )
        assertEquals("LanScreen-0001020304050607", Mdns.instanceLabel(info))
    }

    @Test
    fun txtRoundtrip() {
        val info = Mdns.ServiceInfo(
            serverId = fixed(16, 0xAA.toByte().toInt()),
            alias = "书房 PC",
            fingerprint = fixed(32, 0xBB.toByte().toInt()),
            port = 47822,
            consentRequired = true,
        )
        val records = Mdns.toTxtRecords(info)
        val txt = Mdns.encodeTxtRdata(records)
        val decodedRecords = Mdns.decodeTxtRdata(txt)
        assertEquals(records.size, decodedRecords.size)

        val parsed = assertNotNull(Mdns.fromTxtRecords(decodedRecords))
        assertBytesEquals(info.serverId, parsed.serverId)
        assertBytesEquals(info.fingerprint, parsed.fingerprint)
        assertEquals(info.alias, parsed.alias)
        assertEquals(47822, parsed.port)
        assertTrue(parsed.consentRequired)

        // 未知键忽略
        assertNotNull(Mdns.fromTxtRecords(decodedRecords + ("x-note" to "hello")))
    }

    @Test
    fun txtValidation() {
        val base = Mdns.toTxtRecords(
            Mdns.ServiceInfo(fixed(16, 1), "", fixed(32, 2), 47821, false),
        )
        assertNull(Mdns.fromTxtRecords(base.filterNot { it.first == "port" }))
        assertNull(Mdns.fromTxtRecords(base.filterNot { it.first == "fp" }))
        assertNull(Mdns.fromTxtRecords(base.map { if (it.first == "v") "v" to "2" else it }))
        assertNull(Mdns.fromTxtRecords(base.map { if (it.first == "fp") "fp" to "zz" else it }))
        assertNull(Mdns.fromTxtRecords(base.map { if (it.first == "consent") "consent" to "yes" else it }))
        // 键大小写不敏感
        assertNotNull(Mdns.fromTxtRecords(base.map { it.first.uppercase() to it.second }))
    }

    @Test
    fun dnsName() {
        val encoded = Mdns.encodeDnsName("_lanscreen._tcp.local.")
        val expected = ByteWriter().apply {
            u8(10); bytes("_lanscreen".toByteArray())
            u8(4); bytes("_tcp".toByteArray())
            u8(5); bytes("local".toByteArray())
            u8(0)
        }.toByteArray()
        assertBytesEquals(expected, encoded)

        val (name, offset) = assertNotNull(Mdns.decodeDnsName(encoded, 0))
        assertEquals("_lanscreen._tcp.local", name)
        assertEquals(encoded.size, offset)

        assertThrowsStatus(Status.OUT_OF_RANGE) { Mdns.encodeDnsName("a".repeat(64)) }
        assertNull(Mdns.decodeDnsName(byteArrayOf(0xFF.toByte()), 0))
    }

    @Test
    fun dnsNameCompression() {
        val packet = ByteWriter().apply {
            u8(5); bytes("local".toByteArray()); u8(0)
            u8(1); bytes("x".toByteArray()); u8(0xC0); u8(0x00)
        }.toByteArray()
        val first = assertNotNull(Mdns.decodeDnsName(packet, 0))
        assertEquals("local", first.first)
        assertEquals(7, first.second)

        val second = assertNotNull(Mdns.decodeDnsName(packet, 7))
        assertEquals("x.local", second.first)

        // 自引用指针必须被深度限制拒绝
        assertNull(Mdns.decodeDnsName(byteArrayOf(0xC0.toByte(), 0x00), 0))
    }

    @Test
    fun dnsMessageParse() {
        val message = ByteWriter().apply {
            u16(0)      // id
            u16be(0x8400)
            u16be(1)    // qd
            u16be(4)    // an
            u16be(0)
            u16be(0)
            bytes(Mdns.encodeDnsName("_lanscreen._tcp.local"))
            u16be(12)
            u16be(1)
        }.toByteArray()

        val service = "_lanscreen._tcp.local"
        val instance = "LanScreen-0001020304050607.$service"
        val host = "pc-alias.local"

        val assembled = concat(
            message,
            Mdns.encodeDnsRecord(service, Mdns.DnsType.PTR, 120, Mdns.encodePtrRdata(instance)),
            Mdns.encodeDnsRecord(instance, Mdns.DnsType.SRV, 120,
                Mdns.encodeSrvRdata(0, 0, 47821, host)),
            Mdns.encodeDnsRecord(instance, Mdns.DnsType.TXT, 120,
                Mdns.encodeTxtRdata(
                    Mdns.toTxtRecords(Mdns.ServiceInfo(fixed(16, 1), "PC-TEST", fixed(32, 2), 47821)),
                )),
            Mdns.encodeDnsRecord(host, Mdns.DnsType.A, 120, Mdns.encodeARdata(192, 168, 1, 5)),
        )

        val records = Mdns.parseDnsMessage(assembled)
        assertEquals(4, records.size)
        assertEquals(service, records[0].name)
        assertEquals(Mdns.DnsType.PTR.code, records[0].type)
        assertEquals(instance, records[0].ptrTarget)
        assertEquals(47821, records[1].srvPort)
        assertEquals(host, records[1].srvTarget)

        val txt = Mdns.fromTxtRecords(Mdns.decodeTxtRdata(records[2].rdata))
        assertNotNull(txt)
        assertEquals(47821, txt!!.port)
        assertEquals("PC-TEST", txt.alias)
        assertBytesEquals(byteArrayOf(192.toByte(), 168.toByte(), 1, 5), records[3].address)

        assertThrowsStatus(Status.TRUNCATED) {
            Mdns.parseDnsMessage(assembled.copyOf(assembled.size - 3))
        }
    }
}
