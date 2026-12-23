package com.lanscreen.tv.receiver

import java.util.Locale

/**
 * 副屏接收发现协议（PC 主动投送；与 Windows 端 `副屏接收发现 v1` 约定逐字一致）。
 *
 * 传输：UDP 47825，UTF-8 JSON，单报文最大 [MAX_PACKET_BYTES] 字节。
 * 报文不加密、不鉴权（仅局域网发现信令）：字段全部限长限值，任何异常一律安全丢弃，
 * 解析/构造永不抛出（返回 null），调用方不需要 try/catch。
 *
 * 消息流：
 *   PC → TV  {"lsc":"tv-probe","v":1,"nonce":"<hex>"}
 *   TV → PC  {"lsc":"tv-info", ...,"receiverPort":47825}   （单播回 PC 发包地址）
 *   PC → TV  {"lsc":"tv-cast","v":1,"nonce":"<hex>","host":"<PC IPv4>","port":<TCP>,
 *             "name":"<别名>","id":"<serverId 32hex>"}
 *   TV → PC  {"lsc":"tv-cast-ack","v":1,"nonce":"<相同>","ok":true[, "error":"..."]}
 *
 * 设计约束（可单测）：
 * - 本文件为纯 JVM object，不 import 任何 android.* —— 服务/socket 在 CastReceiverService。
 * - 解析器是手写最小 JSON 子集（对象 + 字符串 + 数字 + true/false/null），不依赖 org.json；
 *   未知字段忽略、重复键取首值、非法 JSON / 版本不支持 / 超长返回 null。
 */
object CastProtocol {

    /** 监听端口：常量唯一声明处（与 PC 端一致） */
    const val RECEIVER_PORT: Int = 47825

    /** 协议版本 */
    const val VERSION: Int = 1

    /** 单报文最大字节数（超出直接丢弃） */
    const val MAX_PACKET_BYTES: Int = 2048

    // ---- 报文类型标记（"lsc" 字段值） ----
    const val MSG_TV_PROBE = "tv-probe"
    const val MSG_TV_INFO = "tv-info"
    const val MSG_TV_CAST = "tv-cast"
    const val MSG_TV_CAST_ACK = "tv-cast-ack"

    // ---- 字段名（避免各处硬编码字符串） ----
    private const val F_LSC = "lsc"
    private const val F_V = "v"
    private const val F_NONCE = "nonce"
    private const val F_NAME = "name"
    private const val F_MODEL = "model"
    private const val F_DEVICE_ID = "deviceId"
    private const val F_APP_VERSION = "appVersion"
    private const val F_RECEIVER_PORT = "receiverPort"
    private const val F_HOST = "host"
    private const val F_PORT = "port"
    private const val F_ID = "id"
    private const val F_OK = "ok"
    private const val F_ERROR = "error"

    // ---- 字段限长 / 限值 ----
    const val MAX_NONCE_HEX = 128
    const val MAX_HOST_LEN = 64
    const val MAX_NAME_LEN = 128
    const val MAX_ID_HEX = 64
    const val MAX_ERROR_LEN = 256
    /** tv-cast 的 TCP 控制端口合法范围 */
    const val MIN_CAST_PORT = 1
    const val MAX_CAST_PORT = 65535

    // ================= 解析入口 =================

    /** 解析字节数组（按 UTF-8 解码；解码失败即丢弃，不抛异常） */
    fun parse(data: ByteArray): CastMessage? = parse(String(data, Charsets.UTF_8))

    /**
     * 解析 JSON 文本。任何失败（非法 JSON / 非对象 / 超长 / 字段非法 / 版本不支持）
     * 都返回 null —— 上层直接丢弃，绝不能因一个坏报文崩溃。
     */
    fun parse(text: String): CastMessage? {
        if (text.length > MAX_PACKET_BYTES) return null
        val fields = try { MiniJson.parseObject(text) } catch (_: Exception) { return null }
        val lsc = fields.stringOrNull(F_LSC) ?: return null
        val v = fields.intOrNull(F_V) ?: return null
        if (v != VERSION) return null   // 版本不支持：安全丢弃
        return when (lsc) {
            MSG_TV_PROBE -> parseProbe(fields)
            MSG_TV_CAST -> parseCast(fields)
            else -> null   // tv-info / tv-cast-ack 是 TV 发出的；收到不认识的类型一律丢弃
        }
    }

    private fun parseProbe(f: MiniJson.Fields): CastMessage? {
        val nonce = f.stringOrNull(F_NONCE) ?: return null
        if (nonce.isEmpty() || nonce.length > MAX_NONCE_HEX) return null
        return CastMessage.Probe(nonce)
    }

    private fun parseCast(f: MiniJson.Fields): CastMessage? {
        val nonce = f.stringOrNull(F_NONCE) ?: return null
        if (nonce.isEmpty() || nonce.length > MAX_NONCE_HEX) return null
        val host = f.stringOrNull(F_HOST) ?: return null
        if (host.isEmpty() || host.length > MAX_HOST_LEN) return null
        if (!isValidIpv4(host)) return null
        val port = f.intOrNull(F_PORT) ?: return null
        if (port < MIN_CAST_PORT || port > MAX_CAST_PORT) return null
        val name = f.stringOrNull(F_NAME) ?: ""
        if (name.length > MAX_NAME_LEN) return null
        val id = f.stringOrNull(F_ID) ?: ""
        if (id.length > MAX_ID_HEX) return null
        // PC serverId 规范为 32 位小写 hex（16 字节）；下发层拿到空串再按需失败
        if (id.isNotEmpty() && !isHex(id)) return null
        return CastMessage.Cast(nonce, host, port, name, id)
    }

    // ================= 构造（全部 try-safe，异常返回 null） =================

    /** tv-info 回复（probe 的应答） */
    fun buildInfo(
        nonce: String,
        deviceName: String,
        model: String,
        deviceIdHex: String,
        appVersion: String,
        receiverPort: Int = RECEIVER_PORT,
    ): String? {
        if (nonce.length > MAX_NONCE_HEX || deviceName.length > MAX_NAME_LEN ||
            model.length > MAX_NAME_LEN || appVersion.length > 32 ||
            deviceIdHex.length > MAX_ID_HEX
        ) return null
        return try {
            StringBuilder(160).apply {
                append("{\"$F_LSC\":\"$MSG_TV_INFO\",\"$F_V\":$VERSION")
                append(",\"$F_NONCE\":").append(MiniJson.quote(nonce))
                append(",\"$F_NAME\":").append(MiniJson.quote(deviceName))
                append(",\"$F_MODEL\":").append(MiniJson.quote(model))
                append(",\"$F_DEVICE_ID\":").append(MiniJson.quote(deviceIdHex))
                append(",\"$F_APP_VERSION\":").append(MiniJson.quote(appVersion))
                append(",\"$F_RECEIVER_PORT\":").append(receiverPort)
                append('}')
            }.toString()
        } catch (_: Exception) { null }
    }

    /** tv-cast-ack 回复（cast 的应答）；error 仅在失败时携带 */
    fun buildCastAck(nonce: String, ok: Boolean, error: String = ""): String? {
        if (nonce.length > MAX_NONCE_HEX) return null
        return try {
            StringBuilder(128).apply {
                append("{\"$F_LSC\":\"$MSG_TV_CAST_ACK\",\"$F_V\":$VERSION")
                append(",\"$F_NONCE\":").append(MiniJson.quote(nonce))
                append(",\"$F_OK\":").append(if (ok) "true" else "false")
                if (!ok && error.isNotEmpty()) {
                    append(",\"$F_ERROR\":").append(
                        MiniJson.quote(if (error.length > MAX_ERROR_LEN) error.take(MAX_ERROR_LEN) else error))
                }
                append('}')
            }.toString()
        } catch (_: Exception) { null }
    }

    // ================= 校验工具（共享，供下发层与服务层复用） =================

    /**
     * 宽松解析 tv-cast（专供"字段非法 → 回 ok:false + error"路径）：
     * 信封可读（lsc=tv-cast、v=1、nonce 非空且不超长）但 host/port/name/id 校验失败时，
     * 返回 (nonce, 错误描述)，服务层用它回 tv-cast-ack ok:false；
     * 信封本身不合法（无法安全回包）或字段全部合法返回 null（后者走正常 parse 通道）。
     * echo 回 nonce 前已经 MiniJson.quote 转义，无注入风险。
     */
    fun parseCastForAckError(text: String): Pair<String, String>? {
        if (text.length > MAX_PACKET_BYTES) return null
        val f = try { MiniJson.parseObject(text) } catch (_: Exception) { return null }
        if (f.stringOrNull(F_LSC) != MSG_TV_CAST) return null
        if (f.intOrNull(F_V) != VERSION) return null
        val nonce = f.stringOrNull(F_NONCE) ?: return null
        if (nonce.isEmpty() || nonce.length > MAX_NONCE_HEX) return null
        val host = f.stringOrNull(F_HOST)
        if (host == null || host.isEmpty() || host.length > MAX_HOST_LEN || !isValidIpv4(host)) {
            return nonce to "host 字段缺失或非法（需 IPv4）"
        }
        val port = f.intOrNull(F_PORT)
            ?: return nonce to "port 字段缺失或非整数"
        if (port < MIN_CAST_PORT || port > MAX_CAST_PORT) {
            return nonce to "port 超出 1..65535"
        }
        val name = f.stringOrNull(F_NAME)
        if (name != null && name.length > MAX_NAME_LEN) {
            return nonce to "name 超长（>$MAX_NAME_LEN）"
        }
        val id = f.stringOrNull(F_ID)
        if (id != null && id.length > MAX_ID_HEX) {
            return nonce to "id 超长（>$MAX_ID_HEX）"
        }
        if (id != null && id.isNotEmpty() && !isHex(id)) {
            return nonce to "id 非 hex"
        }
        return null   // 字段全部合法（不应到达：正常 parse 已处理）
    }

    /**
     * 严格 IPv4：4 段、每段必须全为数字字符（拒绝正负号/空白等，Kotlin 的
     * toIntOrNull 会接受 "-0"/"+1"）、无前导零、每段 0-255。
     * （语义与 MainActivity.isValidIpv4 一致；MainActivity 旧实现同样接受符号段，
     * 属本地输入容错，不在本协议层放宽。）
     */
    fun isValidIpv4(s: String): Boolean {
        val parts = s.split(".")
        if (parts.size != 4) return false
        return parts.all { part ->
            if (part.isEmpty() || part.length > 3) return false
            if (part.any { it !in '0'..'9' }) return false   // 拒绝 '+','-',' ' 等
            if (part.length > 1 && part.startsWith("0")) return false
            val n = part.toInt()   // 已保证全数字且 ≤3 位，不会溢出
            n in 0..255
        }
    }

    /** 非空小写/大写 hex 且长度为偶数 */
    fun isHex(s: String): Boolean =
        s.isNotEmpty() && s.length % 2 == 0 && s.all { it in '0'..'9' || it in 'a'..'f' || it in 'A'..'F' }

    // ================= 消息模型 =================

    sealed class CastMessage {
        /** {"lsc":"tv-probe","v":1,"nonce":"..."} */
        data class Probe(val nonce: String) : CastMessage()

        /**
         * {"lsc":"tv-cast","v":1,"nonce":"...","host":"<IPv4>","port":<1..65535>,
         *  "name":"...","id":"<32hex 或空>"}
         */
        data class Cast(
            val nonce: String,
            val host: String,
            val port: Int,
            val name: String,
            val id: String,
        ) : CastMessage()
    }
}

/**
 * 手写最小 JSON 对象解析器（仅本协议需要的子集）：
 * 顶层必须是对象；支持字符串（含 \" \\ \/ \b \f \n \r \t \uXXXX）、
 * 数字、true/false/null；未知键忽略（只保留协议关心的键）；重复键取首个。
 * 嵌套对象/数组不属于本协议（所有字段均为标量）：出现即拒绝整条报文。
 * 解析失败抛 IllegalArgumentException —— 由 CastProtocol.parse / parseCastForAckError 统一处理。
 */
internal object MiniJson {

    /** 顶层对象解析结果：只保留关心键的首个值 */
    class Fields(private val m: Map<String, Value>) {
        fun stringOrNull(key: String): String? = (m[key] as? Value.Str)?.v
        fun intOrNull(key: String): Int? = (m[key] as? Value.Num)?.let { n ->
            if (n.isIntegral) n.raw.toIntOrNull() else null
        }
        fun boolOrNull(key: String): Boolean? = when (m[key]) {
            Value.True -> true
            Value.False -> false
            else -> null
        }
    }

    sealed class Value {
        data class Str(val v: String) : Value()
        /** raw 保留原文（整数判定用）；解析出错的数字直接报错 */
        data class Num(val raw: String, val isIntegral: Boolean) : Value()
        object True : Value()
        object False : Value()
        object Null : Value()
    }

    fun parseObject(text: String): Fields {
        val p = P(text)
        p.skipWs()
        val m = p.obj()
        p.skipWs()
        if (p.i < text.length) throw IllegalArgumentException("JSON 尾部有多余内容")
        // 只取协议键；重复键取首个（与多数 JSON 解析器"后值覆盖"不同，取首值更保守，
        // 防止恶意报文用同名键覆盖 nonce 之类关键字段——无论如何语义上只有一个 nonce）
        val keep = listOf("lsc", "v", "nonce", "name", "model", "deviceId", "appVersion",
            "receiverPort", "host", "port", "id", "ok", "error")
        val out = LinkedHashMap<String, Value>()
        for (k in keep) {
            if (!m.containsKey(k)) continue
            out[k] = m[k]!!
        }
        return Fields(out)
    }

    /** 把字符串编码为 JSON 字符串字面量（含转义；控制字符一律 \uXXXX） */
    fun quote(s: String): String {
        val sb = StringBuilder(s.length + 8)
        sb.append('"')
        for (ch in s) {
            when (ch) {
                '"' -> sb.append("\\\"")
                '\\' -> sb.append("\\\\")
                '\n' -> sb.append("\\n")
                '\r' -> sb.append("\\r")
                '\t' -> sb.append("\\t")
                '\b' -> sb.append("\\b")
                '\u000C' -> sb.append("\\f")
                else -> if (ch < ' ') sb.append("\\u").append(String.format(Locale.ROOT, "%04x", ch.code)) else sb.append(ch)
            }
        }
        sb.append('"')
        return sb.toString()
    }

    private class P(val s: String) {
        var i = 0

        fun skipWs() {
            while (i < s.length && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) i++
        }

        fun obj(): LinkedHashMap<String, Value> {
            expect('{')
            val m = LinkedHashMap<String, Value>()
            skipWs()
            if (i < s.length && s[i] == '}') { i++; return m }
            while (true) {
                skipWs()
                val k = str()
                skipWs()
                expect(':')
                skipWs()
                val v = value(0)
                if (!m.containsKey(k)) m[k] = v   // 重复键取首值
                skipWs()
                when {
                    i < s.length && s[i] == ',' -> i++
                    i < s.length && s[i] == '}' -> { i++; return m }
                    else -> throw IllegalArgumentException("对象结构错误 @$i")
                }
            }
        }

        fun value(depth: Int): Value {
            if (depth > 2) throw IllegalArgumentException("嵌套过深")
            skipWs()
            if (i >= s.length) throw IllegalArgumentException("JSON 提前结束")
            return when (val c = s[i]) {
                '"' -> Value.Str(str())
                't' -> { expect("true"); Value.True }
                'f' -> { expect("false"); Value.False }
                'n' -> { expect("null"); Value.Null }
                // 本协议所有字段都是标量：嵌套对象/数组视为畸形报文，直接拒绝整条
                '{' -> throw IllegalArgumentException("嵌套对象不属于本协议 @$i")
                '[' -> throw IllegalArgumentException("数组不属于本协议 @$i")
                else -> if (c == '-' || c in '0'..'9') num() else throw IllegalArgumentException("非法字符 @$i")
            }
        }

        fun arr() {
            // 本协议无数组：顶层数组直接拒绝（顶层数组在 parseObject 的 obj() expect('{') 处已拒绝；
            // 这里只为类型完备保留，同样拒绝）
            throw IllegalArgumentException("数组不属于本协议")
        }

        fun str(): String {
            expect('"')
            val sb = StringBuilder()
            while (true) {
                if (i >= s.length) throw IllegalArgumentException("字符串未闭合")
                val c = s[i]
                when {
                    c == '"' -> { i++; return sb.toString() }
                    c == '\\' -> {
                        i++
                        if (i >= s.length) throw IllegalArgumentException("转义未闭合")
                        when (val e = s[i]) {
                            '"' -> sb.append('"')
                            '\\' -> sb.append('\\')
                            '/' -> sb.append('/')
                            'b' -> sb.append('\b')
                            'f' -> sb.append('\u000C')
                            'n' -> sb.append('\n')
                            'r' -> sb.append('\r')
                            't' -> sb.append('\t')
                            'u' -> {
                                if (i + 4 >= s.length) throw IllegalArgumentException("\\u 截断")
                                sb.append(s.substring(i + 1, i + 5).toInt(16).toChar())
                                i += 4
                            }
                            else -> throw IllegalArgumentException("非法转义 \\$e @$i")
                        }
                        i++
                    }
                    c < ' ' -> throw IllegalArgumentException("字符串含控制字符 @$i")
                    else -> sb.append(c).also { i++ }
                }
            }
        }

        fun num(): Value.Num {
            val start = i
            if (i < s.length && s[i] == '-') i++
            var sawDigit = false
            var sawDotOrExp = false
            while (i < s.length) {
                val c = s[i]
                when {
                    c in '0'..'9' -> { sawDigit = true; i++ }
                    c == '.' || c == 'e' || c == 'E' || c == '+' -> { sawDotOrExp = true; i++ }
                    else -> break
                }
            }
            if (!sawDigit) throw IllegalArgumentException("非法数字 @$start")
            val raw = s.substring(start, i)
            return Value.Num(raw, isIntegral = !sawDotOrExp)
        }

        fun expect(c: Char) {
            if (i >= s.length || s[i] != c) throw IllegalArgumentException("期望 '$c' @$i")
            i++
        }

        fun expect(w: String) {
            if (!s.startsWith(w, i)) throw IllegalArgumentException("期望 $w @$i")
            i += w.length
        }
    }
}
