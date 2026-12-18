package com.lanscreen.tv.receiver

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 副屏接收发现协议（CastProtocol）JVM 单测：
 * 构造/解析 probe/info/cast/ack 往返、转义、未知字段、非法/超长/坏 UTF-8 安全失败。
 */
class CastProtocolTest {

    // ================= probe =================

    @Test
    fun probe_roundTrip() {
        val json = CastProtocol.buildInfo(
            nonce = "abcd", deviceName = "客厅电视", model = "TCL 75QI0G",
            deviceIdHex = "0123456789abcdef0123456789abcdef",
            appVersion = "1.1.6",
        )
        assertTrue(json!!.contains("\"lsc\":\"tv-info\""))
        // 用手写解析器反向解析回来看字段完整
        val f = parseFields(json)
        assertEquals(1, f["v"])
        assertEquals("abcd", f["nonce"])
        assertEquals("客厅电视", f["name"])
        assertEquals("TCL 75QI0G", f["model"])
        assertEquals("0123456789abcdef0123456789abcdef", f["deviceId"])
        assertEquals("1.1.6", f["appVersion"])
        assertEquals(47825, f["receiverPort"])
    }

    @Test
    fun probe_parse_valid() {
        val msg = CastProtocol.parse("""{"lsc":"tv-probe","v":1,"nonce":"deadbeef"}""")
        assertTrue(msg is CastProtocol.CastMessage.Probe)
        assertEquals("deadbeef", (msg as CastProtocol.CastMessage.Probe).nonce)
    }

    @Test
    fun probe_parse_ignores_unknown_fields() {
        val msg = CastProtocol.parse(
            """{"lsc":"tv-probe","v":1,"nonce":"aa","extra":"ignored","n2":42}""")
        assertTrue(msg is CastProtocol.CastMessage.Probe)
    }

    @Test
    fun probe_parse_missing_nonce_fails() {
        assertNull(CastProtocol.parse("""{"lsc":"tv-probe","v":1}"""))
    }

    @Test
    fun probe_parse_empty_nonce_fails() {
        assertNull(CastProtocol.parse("""{"lsc":"tv-probe","v":1,"nonce":""}"""))
    }

    // ================= info 构造 =================

    @Test
    fun info_escapes_special_chars() {
        val json = CastProtocol.buildInfo(
            nonce = "n1", deviceName = "带\"引号\"与\\反斜杠\n换行", model = "m",
            deviceIdHex = "aa", appVersion = "1.0")
        val f = parseFields(json!!)
        assertEquals("带\"引号\"与\\反斜杠\n换行", f["name"])
    }

    @Test
    fun info_json_shape_exact() {
        val json = CastProtocol.buildInfo("abc", "TV", "M", "dd", "2.0")
        // 字段顺序与格式逐字校验（PC 端解析不依赖顺序，但回归测试锁定形状）
        assertEquals(
            "{\"lsc\":\"tv-info\",\"v\":1,\"nonce\":\"abc\",\"name\":\"TV\"," +
                "\"model\":\"M\",\"deviceId\":\"dd\",\"appVersion\":\"2.0\",\"receiverPort\":47825}",
            json)
    }

    // ================= cast =================

    @Test
    fun cast_parse_valid() {
        val msg = CastProtocol.parse(
            """{"lsc":"tv-cast","v":1,"nonce":"ff01","host":"192.168.100.104","port":47821,""" +
                """"name":"书房电脑","id":"0123456789abcdef0123456789abcdef"}""")
        val c = msg as CastProtocol.CastMessage.Cast
        assertEquals("ff01", c.nonce)
        assertEquals("192.168.100.104", c.host)
        assertEquals(47821, c.port)
        assertEquals("书房电脑", c.name)
        assertEquals("0123456789abcdef0123456789abcdef", c.id)
    }

    @Test
    fun cast_parse_name_and_id_optional() {
        val msg = CastProtocol.parse(
            """{"lsc":"tv-cast","v":1,"nonce":"ff02","host":"10.0.0.2","port":47821}""")
        val c = msg as CastProtocol.CastMessage.Cast
        assertEquals("", c.name)
        assertEquals("", c.id)
    }

    @Test
    fun cast_parse_rejects_bad_ipv4() {
        assertNull(CastProtocol.parse(
            """{"lsc":"tv-cast","v":1,"nonce":"a","host":"999.1.1.1","port":47821}"""))
        assertNull(CastProtocol.parse(
            """{"lsc":"tv-cast","v":1,"nonce":"a","host":"not-an-ip","port":47821}"""))
        assertNull(CastProtocol.parse(
            """{"lsc":"tv-cast","v":1,"nonce":"a","host":"01.2.3.4","port":47821}"""))
    }

    @Test
    fun cast_parse_rejects_bad_port() {
        assertNull(CastProtocol.parse(
            """{"lsc":"tv-cast","v":1,"nonce":"a","host":"1.2.3.4","port":0}"""))
        assertNull(CastProtocol.parse(
            """{"lsc":"tv-cast","v":1,"nonce":"a","host":"1.2.3.4","port":70000}"""))
        assertNull(CastProtocol.parse(
            """{"lsc":"tv-cast","v":1,"nonce":"a","host":"1.2.3.4","port":"47821"}"""))  // 字符串端口
        assertNull(CastProtocol.parse(
            """{"lsc":"tv-cast","v":1,"nonce":"a","host":"1.2.3.4","port":47821.5}""")) // 非整数
    }

    @Test
    fun cast_parse_rejects_non_hex_id() {
        assertNull(CastProtocol.parse(
            """{"lsc":"tv-cast","v":1,"nonce":"a","host":"1.2.3.4","port":47821,"id":"xyz!"}"""))
    }

    // ================= ack 构造 =================

    @Test
    fun ack_ok_shape() {
        val json = CastProtocol.buildCastAck("nn", ok = true)
        assertEquals("""{"lsc":"tv-cast-ack","v":1,"nonce":"nn","ok":true}""", json)
    }

    @Test
    fun ack_fail_carries_error() {
        val json = CastProtocol.buildCastAck("nn", ok = false, error = "端口无效")
        assertEquals(
            """{"lsc":"tv-cast-ack","v":1,"nonce":"nn","ok":false,"error":"端口无效"}""", json)
    }

    @Test
    fun ack_ok_has_no_error_field() {
        val json = CastProtocol.buildCastAck("nn", ok = true, error = "不该出现")
        assertFalse(json!!.contains("error"))
    }

    // ================= tv-cast 字段非法 → 可回错误 ack =================

    @Test
    fun castAckError_bad_host_returns_nonce_and_reason() {
        val r = CastProtocol.parseCastForAckError(
            """{"lsc":"tv-cast","v":1,"nonce":"n9","host":"999.1.1.1","port":47821}""")
        assertEquals("n9" to "host 字段缺失或非法（需 IPv4）", r)
    }

    @Test
    fun castAckError_missing_port_returns_nonce_and_reason() {
        val r = CastProtocol.parseCastForAckError(
            """{"lsc":"tv-cast","v":1,"nonce":"n10","host":"1.2.3.4"}""")
        assertEquals("n10", r!!.first)
        assertTrue(r.second.contains("port"))
    }

    @Test
    fun castAckError_valid_cast_returns_null() {
        assertNull(CastProtocol.parseCastForAckError(
            """{"lsc":"tv-cast","v":1,"nonce":"n11","host":"1.2.3.4","port":47821}"""))
    }

    @Test
    fun castAckError_unreadable_envelope_returns_null() {
        assertNull(CastProtocol.parseCastForAckError("garbage"))
        assertNull(CastProtocol.parseCastForAckError("""{"lsc":"tv-probe","v":1,"nonce":"x"}"""))
        assertNull(CastProtocol.parseCastForAckError(
            """{"lsc":"tv-cast","v":1}"""))   // nonce 缺失 → 无法安全回包
    }

    // ================= 安全失败 =================

    @Test
    fun parse_rejects_garbage() {
        assertNull(CastProtocol.parse("not json"))
        assertNull(CastProtocol.parse(""))
        assertNull(CastProtocol.parse("[1,2,3]"))
        assertNull(CastProtocol.parse("""{"lsc":123}"""))
        assertNull(CastProtocol.parse("""{"lsc":"tv-probe","v":"1","nonce":"a"}"""))
        assertNull(CastProtocol.parse("""{"lsc":"tv-probe","v":2,"nonce":"a"}"""))   // 版本不支持
        assertNull(CastProtocol.parse("""{"lsc":"tv-probe","v":1,"nonce":"a"""))     // 未闭合
        assertNull(CastProtocol.parse("""{"lsc":"tv-probe","v":1,"nonce":"a","x":}"""))
        assertNull(CastProtocol.parse("""{lsc:tv-probe}"""))                          // 键无引号
        assertNull(CastProtocol.parse("""{"lsc":"tv-info","v":1,"nonce":"a"}"""))    // 收到自发类型
        assertNull(CastProtocol.parse("""{"lsc":"tv-cast-ack","v":1,"nonce":"a","ok":true}"""))
    }

    @Test
    fun parse_rejects_oversize_text() {
        val long = "x".repeat(CastProtocol.MAX_PACKET_BYTES + 1)
        assertNull(CastProtocol.parse(long))
    }

    @Test
    fun parse_rejects_oversize_nonce() {
        val nonce = "a".repeat(CastProtocol.MAX_NONCE_HEX + 1)
        assertNull(CastProtocol.parse("""{"lsc":"tv-probe","v":1,"nonce":"$nonce"}"""))
    }

    @Test
    fun parse_rejects_oversize_name() {
        val name = "名".repeat(CastProtocol.MAX_NAME_LEN + 1)
        assertNull(CastProtocol.parse(
            """{"lsc":"tv-cast","v":1,"nonce":"a","host":"1.2.3.4","port":47821,"name":"$name"}"""))
    }

    /** 非法 UTF-8 字节：解码后是替换字符 → 解析失败/字段缺失 → null，绝不抛异常 */
    @Test
    fun parse_bad_utf8_bytes_safe() {
        val bad = byteArrayOf(
            0x7B, 0x22, 0x6C, 0x73, 0x63, 0x22, 0x3A, 0x22, // {"lsc":"
            0x74, 0x76, 0x2D, 0x70, 0x72, 0x6F, 0x62, 0x65, 0x22,    // tv-probe"
            0x2C, 0x22, 0x76, 0x22, 0x3A, 0x31, 0x2C, 0x22,          // ,"v":1,"
            0x6E, 0x6F, 0x6E, 0x63, 0x65, 0x22, 0x3A, 0x22,          // nonce":"
            0xC3.toByte(), 0x28,                                      // 非法 UTF-8 序列
            0x22, 0x7D,                                               // " }
        )
        val parsed = CastProtocol.parse(bad)
        // 替换字符不是 hex 拒绝不了 nonce（nonce 不限 hex），所以这里允许通过：
        // 关键断言是"不抛异常"。字段仍是合法 nonce → Probe。
        assertTrue(parsed is CastProtocol.CastMessage.Probe || parsed == null)
    }

    /** 0xFF 全坏字节 → UTF-8 解码产生替换字符，lsc 匹配不上 → null；不抛异常 */
    @Test
    fun parse_all_invalid_bytes_safe() {
        val bad = ByteArray(64) { 0xFF.toByte() }
        assertNull(CastProtocol.parse(bad))
    }

    // ================= 转义往返 =================

    @Test
    fun json_escape_roundTrip() {
        // 构造 → 解析 → 还原，验证转义正确
        val tricky = "a\"b\\c\nd\te\u0000f\u2028g"
        val json = CastProtocol.buildInfo("n", tricky, "m", "id", "v")
        val parsed = CastProtocol.parse(json!!)   // 不会有解析器吃它；parse 只认 TV 收的类型
        assertNull(parsed)   // tv-info 不是 TV 端可收类型
        // 但用 MiniJson 直接解析验证往返
        val fields = MiniJson.parseObject(json).let { f ->
            f.stringOrNull("name")
        }
        assertEquals(tricky, fields)
    }

    @Test
    fun mini_json_duplicate_key_takes_first() {
        val f = MiniJson.parseObject("""{"nonce":"first","nonce":"second"}""")
        assertEquals("first", f.stringOrNull("nonce"))
    }

    @Test
    fun mini_json_nested_value_dropped() {
        // 嵌套对象/数组不属于本协议：解析整体失败（parse 返回 null）
        assertNull(CastProtocol.parse("""{"lsc":"tv-probe","v":1,"nonce":"a","o":{"k":1}}"""))
        assertNull(CastProtocol.parse("""{"lsc":"tv-probe","v":1,"nonce":"a","arr":[1]}"""))
    }

    @Test
    fun ipv4_validation() {
        assertTrue(CastProtocol.isValidIpv4("192.168.100.104"))
        assertTrue(CastProtocol.isValidIpv4("0.0.0.0"))
        assertFalse(CastProtocol.isValidIpv4("192.168.1"))
        assertFalse(CastProtocol.isValidIpv4("1.2.3.4.5"))
        assertFalse(CastProtocol.isValidIpv4("256.1.1.1"))
        assertFalse(CastProtocol.isValidIpv4("01.2.3.4"))
        assertFalse(CastProtocol.isValidIpv4(""))
        // Kotlin toIntOrNull 会接受符号段：严格 IPv4 必须拒绝（复核修复回归用例）
        assertFalse(CastProtocol.isValidIpv4("-0.1.2.3"))
        assertFalse(CastProtocol.isValidIpv4("+1.2.3.4"))
        assertFalse(CastProtocol.isValidIpv4("1.2.3.-4"))
        assertFalse(CastProtocol.isValidIpv4(" 1.2.3.4"))
        assertFalse(CastProtocol.isValidIpv4("1.2.3.4 "))
    }

    // ================= 测试辅助 =================

    /** 用 MiniJson 解析为 Map（测试自己的视图，不复用 Fields） */
    private fun parseFields(json: String): Map<String, Any?> {
        val f = MiniJson.parseObject(json)
        val out = LinkedHashMap<String, Any?>()
        for (key in listOf("lsc", "nonce", "name", "model", "deviceId", "appVersion")) {
            f.stringOrNull(key)?.let { out[key] = it }
        }
        MiniJson.parseObject(json).intOrNull("v")?.let { out["v"] = it }
        MiniJson.parseObject(json).intOrNull("receiverPort")?.let { out["receiverPort"] = it }
        return out
    }
}
