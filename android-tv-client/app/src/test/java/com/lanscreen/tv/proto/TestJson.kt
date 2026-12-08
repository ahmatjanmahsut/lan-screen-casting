package com.lanscreen.tv.proto

/**
 * 测试专用极简 JSON 解析器（不引入第三方依赖）。
 * 只覆盖 conformance 向量用到的 JSON 子集：对象/数组/字符串/数字/布尔/null。
 */
object TestJson {

    sealed class J {
        data class Obj(val v: Map<String, J>) : J()
        data class Arr(val v: List<J>) : J()
        data class Str(val v: String) : J()
        data class Num(val v: Double) : J()
        data object True : J()
        data object False : J()
        data object Null : J()
    }

    fun parse(text: String): J {
        val p = Parser(text)
        p.skipWs()
        val v = p.value()
        p.skipWs()
        require(p.i >= text.length) { "JSON 尾部有多余内容" }
        return v
    }

    private class Parser(val s: String) {
        var i = 0
        fun skipWs() { while (i < s.length && s[i].isWhitespace()) i++ }
        fun value(): J {
            skipWs()
            return when (s[i]) {
                '{' -> obj()
                '[' -> arr()
                '"' -> J.Str(str())
                't' -> { expect("true"); J.True }
                'f' -> { expect("false"); J.False }
                'n' -> { expect("null"); J.Null }
                else -> num()
            }
        }
        fun obj(): J {
            i++ // {
            val m = LinkedHashMap<String, J>()
            skipWs()
            if (s[i] == '}') { i++; return J.Obj(m) }
            while (true) {
                skipWs()
                val k = str()
                skipWs(); i++ // :
                m[k] = value()
                skipWs()
                if (s[i] == ',') { i++; continue }
                if (s[i] == '}') { i++; break }
                error("对象解析失败 @$i")
            }
            return J.Obj(m)
        }
        fun arr(): J {
            i++ // [
            val l = ArrayList<J>()
            skipWs()
            if (s[i] == ']') { i++; return J.Arr(l) }
            while (true) {
                l.add(value())
                skipWs()
                if (s[i] == ',') { i++; continue }
                if (s[i] == ']') { i++; break }
                error("数组解析失败 @$i")
            }
            return J.Arr(l)
        }
        fun str(): String {
            i++ // "
            val sb = StringBuilder()
            while (s[i] != '"') {
                if (s[i] == '\\') {
                    i++
                    when (s[i]) {
                        '"' -> sb.append('"'); '\\' -> sb.append('\\'); '/' -> sb.append('/')
                        'b' -> sb.append('\b'); 'f' -> sb.append('\u000C'); 'n' -> sb.append('\n')
                        'r' -> sb.append('\r'); 't' -> sb.append('\t')
                        'u' -> { sb.append(s.substring(i + 1, i + 5).toInt(16).toChar()); i += 4 }
                        else -> error("非法转义")
                    }
                    i++
                } else sb.append(s[i++])
            }
            i++ // "
            return sb.toString()
        }
        fun num(): J {
            val start = i
            if (s[i] == '-') i++
            while (i < s.length && (s[i].isDigit() || s[i] == '.' || s[i] == 'e' || s[i] == 'E' || s[i] == '+' || s[i] == '-')) i++
            return J.Num(s.substring(start, i).toDouble())
        }
        fun expect(w: String) {
            require(s.startsWith(w, i)) { "期望 $w @$i" }
            i += w.length
        }
    }

    // ---- 访问器 ----
    fun J.obj(): Map<String, J> = (this as J.Obj).v
    fun J.arr(): List<J> = (this as J.Arr).v
    fun J.str(): String = (this as J.Str).v
    fun J.int(): Int = (this as J.Num).v.toInt()
    fun J.bool(): Boolean = when (this) { J.True -> true; J.False -> false; else -> error("不是布尔") }
    fun J.hex(): ByteArray = Crypto.fromHex(str())
    fun J.at(key: String): J = obj()[key] ?: error("缺少字段 $key")
}
