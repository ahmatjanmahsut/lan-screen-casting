// LanScreen 协议库 — 发现协议：UDP 47820 报文 + mDNS/NSD 记录（spec/protocol.md §9）
package com.lanscreen.protocol

// ---------- UDP 发现报文 ----------

enum class DiscoveryType(val code: Int) {
    PROBE(1), ANNOUNCE(2), BYE(3);

    companion object {
        fun fromCode(code: Int): DiscoveryType? = entries.firstOrNull { it.code == code }
    }
}

const val DISCOVERY_HEADER_SIZE = 12
const val DISCOVERY_MAX_ALIAS = 32

data class DiscoveryMessage(
    val type: DiscoveryType,
    val requestId: Long,
    val protoMin: Int = 1,
    val protoMax: Int = Protocol.VERSION,
    val serverId: ByteArray = ByteArray(0),
    val alias: String = "",
    val tcpPort: Int = Protocol.DEFAULT_CONTROL_PORT,
    val fingerprint: ByteArray = ByteArray(0),
    val consentRequired: Boolean = false,
)

fun encodeDiscovery(msg: DiscoveryMessage): ByteArray {
    val writer = TlvWriter()
    writer.putU16(Tag.PROTO_MIN, msg.protoMin)
    writer.putU16(Tag.PROTO_MAX, msg.protoMax)
    if (msg.serverId.isNotEmpty()) writer.putBytes(Tag.DEVICE_ID, msg.serverId)
    if (msg.alias.isNotEmpty()) writer.putString(Tag.DEVICE_NAME, msg.alias)
    if (msg.type == DiscoveryType.ANNOUNCE) {
        writer.putU16(Tag.MEDIA_PORT, msg.tcpPort)
        writer.putBytes(Tag.FINGERPRINT, msg.fingerprint)
        writer.putBool(Tag.CONSENT, msg.consentRequired)
    }
    val body = writer.toByteArray()
    if (body.size > 0xFFFF) fail(Status.BAD_LENGTH)

    val header = ByteWriter()
    header.u32(Protocol.DISCOVERY_MAGIC)
    header.u8(Protocol.VERSION)
    header.u8(msg.type.code)
    header.u16(body.size)
    header.u32(msg.requestId)
    return concat(header.toByteArray(), body)
}

fun decodeDiscovery(datagram: ByteArray): DiscoveryMessage {
    if (datagram.size < DISCOVERY_HEADER_SIZE) fail(Status.TRUNCATED)
    val reader = ByteReader(datagram)
    if (reader.u32() != Protocol.DISCOVERY_MAGIC) fail(Status.BAD_MAGIC)
    if (reader.u8() != Protocol.VERSION) fail(Status.BAD_VERSION)
    val type = DiscoveryType.fromCode(reader.u8()) ?: fail(Status.BAD_TYPE)
    val bodyLen = reader.u16()
    val requestId = reader.u32()
    if (bodyLen != reader.remaining) fail(Status.BAD_LENGTH)

    val body = TlvReader(reader.rest())
    val serverId = body.bytes(Tag.DEVICE_ID, 16)?.also {
        if (it.size != 16) fail(Status.BAD_LENGTH)
    } ?: ByteArray(0)
    val fingerprint = body.bytes(Tag.FINGERPRINT, 32)?.also {
        if (it.size != 32) fail(Status.BAD_LENGTH)
    } ?: ByteArray(0)
    val consent = body.u8(Tag.CONSENT)?.also {
        if (it > 1) fail(Status.INVALID_ENCODING)
    } ?: 0

    return DiscoveryMessage(
        type = type,
        requestId = requestId,
        protoMin = body.u16(Tag.PROTO_MIN) ?: 1,
        protoMax = body.u16(Tag.PROTO_MAX) ?: Protocol.VERSION,
        serverId = serverId,
        alias = body.string(Tag.DEVICE_NAME, DISCOVERY_MAX_ALIAS) ?: "",
        tcpPort = body.u16(Tag.MEDIA_PORT) ?: Protocol.DEFAULT_CONTROL_PORT,
        fingerprint = fingerprint,
        consentRequired = consent == 1,
    )
}

fun isCompleteAnnounce(msg: DiscoveryMessage): Boolean =
    msg.type == DiscoveryType.ANNOUNCE && msg.serverId.size == 16 && msg.fingerprint.size == 32 &&
        msg.tcpPort != 0 && msg.alias.isNotEmpty()

object DiscoverySchedule {
    val PROBE_RETRY_DELAYS_MS = intArrayOf(0, 200, 500, 1000)
    const val SUBNET_SCAN_START_DELAY_MS = 1200
    const val SUBNET_SCAN_MAX_DURATION_MS = 10000
    const val SUBNET_SCAN_CONCURRENCY = 32
    const val SUBNET_SCAN_TIMEOUT_MS = 30

    fun shouldStartSubnetScan(elapsedMs: Long): Boolean = elapsedMs >= SUBNET_SCAN_START_DELAY_MS
}

// ---------- mDNS / DNS-SD ----------

object Mdns {
    const val SERVICE_TYPE = "_lanscreen._tcp.local."
    const val INSTANCE_PREFIX = "LanScreen-"
    const val TTL_SECONDS = 120

    data class ServiceInfo(
        val serverId: ByteArray,
        val alias: String = "",
        val fingerprint: ByteArray,
        val port: Int = Protocol.DEFAULT_CONTROL_PORT,
        val consentRequired: Boolean = false,
        val version: Int = 1,
    )

    enum class DnsType(val code: Int) {
        A(1), PTR(12), TXT(16), AAAA(28), SRV(33), ANY(255);
    }

    fun instanceLabel(info: ServiceInfo): String {
        val take = minOf(8, info.serverId.size)
        return INSTANCE_PREFIX + hex(info.serverId.copyOfRange(0, take))
    }

    fun toTxtRecords(info: ServiceInfo): List<Pair<String, String>> = listOf(
        "v" to info.version.toString(),
        "id" to hex(info.serverId),
        "alias" to truncateUtf8(info.alias, DISCOVERY_MAX_ALIAS),
        "fp" to hex(info.fingerprint),
        "port" to info.port.toString(),
        "consent" to if (info.consentRequired) "1" else "0",
    )

    fun fromTxtRecords(records: List<Pair<String, String>>): ServiceInfo? {
        var serverId: ByteArray? = null
        var fingerprint: ByteArray? = null
        var port: Int? = null
        var alias = ""
        var consent = false
        for ((rawKey, value) in records) {
            when (rawKey.lowercase()) {
                "v" -> {
                    if (value != "1") return null
                }
                "id" -> {
                    val id = unhex(value) ?: return null
                    if (id.size != 16) return null
                    serverId = id
                }
                "alias" -> alias = value
                "fp" -> {
                    val fp = unhex(value) ?: return null
                    if (fp.size != 32) return null
                    fingerprint = fp
                }
                "port" -> {
                    val parsed = value.toIntOrNull() ?: return null
                    if (parsed !in 1..65535) return null
                    port = parsed
                }
                "consent" -> {
                    if (value != "0" && value != "1") return null
                    consent = value == "1"
                }
                else -> Unit  // 未知键忽略
            }
        }
        val id = serverId ?: return null
        val fp = fingerprint ?: return null
        val tcpPort = port ?: return null
        return ServiceInfo(id, alias, fp, tcpPort, consent)
    }

    /** TXT rdata：1 字节长度 + "k=v"。 */
    fun encodeTxtRdata(records: List<Pair<String, String>>): ByteArray {
        val writer = ByteWriter()
        for ((key, value) in records) {
            val item = Utf8.encode("$key=$value")
            if (item.isEmpty() || item.size > 255) fail(Status.OUT_OF_RANGE)
            writer.u8(item.size)
            writer.bytes(item)
        }
        return writer.toByteArray()
    }

    fun decodeTxtRdata(rdata: ByteArray): List<Pair<String, String>> {
        val out = ArrayList<Pair<String, String>>()
        val reader = ByteReader(rdata)
        while (!reader.atEnd()) {
            val length = reader.u8()
            if (length == 0) continue
            val item = Utf8.decode(reader.bytes(length))
            val eq = item.indexOf('=')
            if (eq < 0) {
                out.add(item.lowercase() to "")
            } else {
                out.add(item.substring(0, eq).lowercase() to item.substring(eq + 1))
            }
        }
        return out
    }

    fun encodeDnsName(name: String): ByteArray {
        val writer = ByteWriter()
        for (label in name.split('.')) {
            if (label.isEmpty()) continue
            val bytes = Utf8.encode(label)
            if (bytes.size > 63) fail(Status.OUT_OF_RANGE)
            writer.u8(bytes.size)
            writer.bytes(bytes)
        }
        writer.u8(0)
        val out = writer.toByteArray()
        if (out.size > 255) fail(Status.OUT_OF_RANGE)
        return out
    }

    /** 名字解码（支持压缩指针）：返回 (名字, 新偏移)；名字不含末尾点。 */
    fun decodeDnsName(message: ByteArray, offset: Int, depth: Int = 0): Pair<String, Int>? {
        if (depth > 8) return null
        var pos = offset
        var jumped = false
        var consumed = offset
        val name = StringBuilder()
        while (true) {
            if (pos >= message.size) return null
            val length = message[pos].toInt() and 0xFF
            if (length == 0) {
                pos++
                if (!jumped) consumed = pos
                break
            }
            if (length and 0xC0 == 0xC0) {
                if (pos + 1 >= message.size) return null
                val pointer = ((length and 0x3F) shl 8) or (message[pos + 1].toInt() and 0xFF)
                if (!jumped) consumed = pos + 2
                jumped = true
                val rest = decodeDnsName(message, pointer, depth + 1) ?: return null
                if (name.isNotEmpty() && rest.first.isNotEmpty()) name.append('.')
                name.append(rest.first)
                break
            }
            if (length and 0xC0 != 0) return null
            if (pos + 1 + length > message.size) return null
            if (name.isNotEmpty()) name.append('.')
            name.append(Utf8.decode(message.copyOfRange(pos + 1, pos + 1 + length)))
            pos += 1 + length
            if (!jumped) consumed = pos
        }
        return name.toString() to consumed
    }

    fun encodePtrRdata(target: String): ByteArray = encodeDnsName(target)

    fun encodeSrvRdata(priority: Int, weight: Int, port: Int, target: String): ByteArray {
        val writer = ByteWriter()
        writer.u16be(priority)
        writer.u16be(weight)
        writer.u16be(port)
        writer.bytes(encodeDnsName(target))
        return writer.toByteArray()
    }

    fun encodeARdata(a: Int, b: Int, c: Int, d: Int): ByteArray =
        byteArrayOf(a.toByte(), b.toByte(), c.toByte(), d.toByte())

    fun encodeDnsRecord(name: String, type: DnsType, ttl: Long, rdata: ByteArray): ByteArray {
        val writer = ByteWriter()
        writer.bytes(encodeDnsName(name))
        writer.u16be(type.code)
        writer.u16be(1)  // class IN
        writer.u32be(ttl)
        writer.u16be(rdata.size)
        writer.bytes(rdata)
        return writer.toByteArray()
    }

    data class DnsRecordView(
        val name: String,
        val type: Int,
        val klass: Int,
        val ttl: Long,
        val rdata: ByteArray,
        val ptrTarget: String? = null,
        val srvTarget: String? = null,
        val srvPort: Int? = null,
        val address: ByteArray = ByteArray(0),
    )

    fun parseDnsMessage(message: ByteArray): List<DnsRecordView> {
        if (message.size < 12) fail(Status.TRUNCATED)
        val reader = ByteReader(message)
        reader.u16be()  // id（DNS 头全部是大端）
        reader.u16be()  // flags（QR/TC/RD/RA 等）
        val questionCount = reader.u16be()
        val answerCount = reader.u16be()
        val authorityCount = reader.u16be()
        val additionalCount = reader.u16be()
        // 上限保护：防止畸形报文让解析循环做 O(n) 次名字解码（温和的 CPU 放大）
        if (questionCount > 64 || answerCount + authorityCount + additionalCount > 512) fail(Status.OUT_OF_RANGE)

        repeat(questionCount) {
            val offset = reader.pos
            val (_, next) = decodeDnsName(message, offset) ?: fail(Status.TRUNCATED)
            reader.seek(next)
            reader.u16be()
            reader.u16be()
        }

        val out = ArrayList<DnsRecordView>()
        repeat(answerCount + authorityCount + additionalCount) {
            val offset = reader.pos
            val (name, next) = decodeDnsName(message, offset) ?: fail(Status.TRUNCATED)
            reader.seek(next)
            val type = reader.u16be()
            val klass = reader.u16be()
            val ttl = reader.u32be()
            val rdlen = reader.u16be()
            val rdata = reader.bytes(rdlen)
            val rdataOffset = reader.pos - rdlen

            var ptrTarget: String? = null
            var srvTarget: String? = null
            var srvPort: Int? = null
            var address = ByteArray(0)
            when (type) {
                DnsType.PTR.code -> ptrTarget = decodeDnsName(message, rdataOffset)?.first
                DnsType.SRV.code -> {
                    val srv = ByteReader(rdata)
                    srv.u16be()
                    srv.u16be()
                    srvPort = srv.u16be()
                    srvTarget = decodeDnsName(message, rdataOffset + 6)?.first
                }
                DnsType.A.code, DnsType.AAAA.code -> address = rdata
            }
            out.add(DnsRecordView(name, type, klass, ttl, rdata, ptrTarget, srvTarget, srvPort, address))
        }
        return out
    }
}

// 按 UTF-8 边界截断
private fun truncateUtf8(text: String, maxBytes: Int): String {
    val bytes = Utf8.encode(text)
    if (bytes.size <= maxBytes) return text
    var cut = maxBytes
    while (cut > 0 && (bytes[cut].toInt() and 0xC0) == 0x80) cut--
    return Utf8.decode(bytes.copyOfRange(0, cut))
}
