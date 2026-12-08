// 测试支撑：极简 JSON 解析 + 向量加载 + 断言辅助（仅测试源码集）
package com.lanscreen.protocol

import java.io.File
import kotlin.test.assertEquals
import kotlin.test.assertTrue

object TestJson {
    fun parse(text: String): Any? {
        val parser = Parser(text)
        val value = parser.parseValue()
        parser.skipWhitespace()
        require(parser.pos == text.length) { "JSON 末尾有多余字符" }
        return value
    }

    private class Parser(private val text: String) {
        var pos = 0

        fun skipWhitespace() {
            while (pos < text.length && text[pos].isWhitespace()) pos++
        }

        fun parseValue(): Any? {
            skipWhitespace()
            require(pos < text.length) { "JSON 意外结束" }
            return when (val c = text[pos]) {
                '{' -> parseObject()
                '[' -> parseArray()
                '"' -> parseString()
                't' -> {
                    expect("true"); true
                }
                'f' -> {
                    expect("false"); false
                }
                'n' -> {
                    expect("null"); null
                }
                else -> {
                    require(c == '-' || c.isDigit()) { "非法 JSON 值" }
                    parseNumber()
                }
            }
        }

        private fun expect(literal: String) {
            require(text.startsWith(literal, pos)) { "期望 $literal" }
            pos += literal.length
        }

        private fun parseNumber(): Double {
            val start = pos
            if (text[pos] == '-') pos++
            while (pos < text.length && (text[pos].isDigit() || text[pos] in ".eE+-")) pos++
            return text.substring(start, pos).toDouble()
        }

        private fun parseString(): String {
            require(text[pos] == '"') { "期望字符串" }
            pos++
            val builder = StringBuilder()
            while (true) {
                val c = text[pos++]
                when {
                    c == '"' -> return builder.toString()
                    c == '\\' -> {
                        when (val esc = text[pos++]) {
                            '"' -> builder.append('"')
                            '\\' -> builder.append('\\')
                            '/' -> builder.append('/')
                            'b' -> builder.append('\b')
                            'f' -> builder.append('\u000C')
                            'n' -> builder.append('\n')
                            'r' -> builder.append('\r')
                            't' -> builder.append('\t')
                            'u' -> {
                                val hex = text.substring(pos, pos + 4)
                                pos += 4
                                builder.append(hex.toInt(16).toChar())
                            }
                            else -> error("非法转义 $esc")
                        }
                    }
                    else -> builder.append(c)
                }
            }
        }

        private fun parseArray(): List<Any?> {
            expect("[")
            val out = ArrayList<Any?>()
            skipWhitespace()
            if (text[pos] == ']') {
                pos++
                return out
            }
            while (true) {
                out.add(parseValue())
                skipWhitespace()
                when (text[pos++]) {
                    ']' -> return out
                    ',' -> Unit
                    else -> error("数组缺少逗号")
                }
            }
        }

        private fun parseObject(): Map<String, Any?> {
            expect("{")
            val out = LinkedHashMap<String, Any?>()
            skipWhitespace()
            if (text[pos] == '}') {
                pos++
                return out
            }
            while (true) {
                skipWhitespace()
                val key = parseString()
                skipWhitespace()
                require(text[pos++] == ':') { "对象缺少冒号" }
                out[key] = parseValue()
                skipWhitespace()
                when (text[pos++]) {
                    '}' -> return out
                    ',' -> Unit
                    else -> error("对象缺少逗号")
                }
            }
        }
    }
}

@Suppress("UNCHECKED_CAST")
fun Any?.asMap(): Map<String, Any?> = this as? Map<String, Any?> ?: error("不是 JSON 对象: $this")

@Suppress("UNCHECKED_CAST")
fun Any?.asList(): List<Any?> = this as? List<Any?> ?: error("不是 JSON 数组: $this")

fun Any?.asText(): String = this as? String ?: error("不是 JSON 字符串: $this")

fun Any?.asLong(): Long = (this as? Number)?.toLong() ?: error("不是 JSON 数字: $this")

fun Any?.asBool(): Boolean = this as? Boolean ?: error("不是 JSON 布尔: $this")

fun Any?.hexBytes(): ByteArray = unhex(asText()) ?: error("非法十六进制: $this")

fun Map<String, Any?>.obj(key: String): Map<String, Any?> = get(key).asMap()
fun Map<String, Any?>.arr(key: String): List<Any?> = get(key).asList()
fun Map<String, Any?>.text(key: String): String = get(key).asText()
fun Map<String, Any?>.num(key: String): Long = get(key).asLong()
fun Map<String, Any?>.flag(key: String): Boolean = get(key).asBool()
fun Map<String, Any?>.hexField(key: String): ByteArray = get(key).hexBytes()

object Vectors {
    val dir: File by lazy {
        File(System.getProperty("lsc.vectors.dir") ?: "../vectors")
    }

    fun load(name: String): Map<String, Any?> {
        val file = File(dir, name)
        check(file.isFile) { "找不到向量文件: ${file.absolutePath}（用 -Dlsc.vectors.dir 指定）" }
        return TestJson.parse(file.readText(Charsets.UTF_8)).asMap()
    }
}

fun assertBytesEquals(expected: ByteArray, actual: ByteArray, message: String = "") {
    assertTrue(
        expected.contentEquals(actual),
        "$message\n  expected: ${hex(expected)}\n  actual:   ${hex(actual)}",
    )
}

fun assertThrowsStatus(status: Status, block: () -> Unit) {
    try {
        block()
    } catch (ex: ProtocolException) {
        assertEquals(status, ex.status, "异常状态不符：${ex.message}")
        return
    }
    throw AssertionError("期望抛出 ProtocolException($status)，但调用成功")
}

fun assertBytesNotEquals(unexpected: ByteArray, actual: ByteArray) {
    assertTrue(!unexpected.contentEquals(actual), "字节不应相同: ${hex(actual)}")
}
