// 极简 JSON 解析器（仅测试使用）：对象/数组/字符串/数字/布尔/null。
// 支持 \uXXXX 与代理对；不追求流式或性能。
#pragma once

#include <cstddef>
#include <cstdlib>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace jsonmin {

struct Value {
    enum class Type { Null, Bool, Number, String, Array, Object };

    Type type = Type::Null;
    bool boolean = false;
    double number = 0;
    std::string string;
    std::vector<Value> array;
    std::vector<std::pair<std::string, Value>> object;

    bool isNull() const { return type == Type::Null; }
    bool isObject() const { return type == Type::Object; }
    bool isArray() const { return type == Type::Array; }

    const Value *find(std::string_view key) const {
        for (const auto &kv : object) {
            if (kv.first == key) return &kv.second;
        }
        return nullptr;
    }

    const Value &at(std::string_view key) const {
        const Value *v = find(key);
        if (!v) throw std::runtime_error("JSON 缺少字段: " + std::string(key));
        return *v;
    }

    const std::vector<Value> &items() const {
        if (type != Type::Array) throw std::runtime_error("JSON 节点不是数组");
        return array;
    }

    std::string asString() const {
        if (type != Type::String) throw std::runtime_error("JSON 节点不是字符串");
        return string;
    }

    long long asInt() const {
        if (type != Type::Number) throw std::runtime_error("JSON 节点不是数字");
        return static_cast<long long>(number);
    }

    bool asBool() const {
        if (type != Type::Bool) throw std::runtime_error("JSON 节点不是布尔");
        return boolean;
    }
};

namespace detail {

inline void appendUtf8(std::string &out, unsigned codePoint) {
    if (codePoint <= 0x7F) {
        out.push_back(static_cast<char>(codePoint));
    } else if (codePoint <= 0x7FF) {
        out.push_back(static_cast<char>(0xC0 | (codePoint >> 6)));
        out.push_back(static_cast<char>(0x80 | (codePoint & 0x3F)));
    } else if (codePoint <= 0xFFFF) {
        out.push_back(static_cast<char>(0xE0 | (codePoint >> 12)));
        out.push_back(static_cast<char>(0x80 | ((codePoint >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (codePoint & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (codePoint >> 18)));
        out.push_back(static_cast<char>(0x80 | ((codePoint >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((codePoint >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (codePoint & 0x3F)));
    }
}

class Parser {
public:
    explicit Parser(std::string_view text) : text_(text) {}

    Value parseDocument() {
        skipWhitespace();
        Value value = parseValue();
        skipWhitespace();
        if (pos_ != text_.size()) throw std::runtime_error("JSON 末尾有多余字符");
        return value;
    }

private:
    void skipWhitespace() {
        while (pos_ < text_.size()) {
            const char c = text_[pos_];
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
                ++pos_;
            } else {
                break;
            }
        }
    }

    char peek() const {
        if (pos_ >= text_.size()) throw std::runtime_error("JSON 意外结束");
        return text_[pos_];
    }

    char take() {
        const char c = peek();
        ++pos_;
        return c;
    }

    void expect(std::string_view literal) {
        if (text_.substr(pos_, literal.size()) != literal)
            throw std::runtime_error("JSON 期望字面量: " + std::string(literal));
        pos_ += literal.size();
    }

    Value parseValue() {
        skipWhitespace();
        const char c = peek();
        if (c == '{') return parseObject();
        if (c == '[') return parseArray();
        if (c == '"') {
            Value v;
            v.type = Value::Type::String;
            v.string = parseString();
            return v;
        }
        if (c == 't') {
            expect("true");
            Value v;
            v.type = Value::Type::Bool;
            v.boolean = true;
            return v;
        }
        if (c == 'f') {
            expect("false");
            Value v;
            v.type = Value::Type::Bool;
            v.boolean = false;
            return v;
        }
        if (c == 'n') {
            expect("null");
            return Value{};
        }
        if (c == '-' || (c >= '0' && c <= '9')) return parseNumber();
        throw std::runtime_error("JSON 非法值起始字符");
    }

    Value parseNumber() {
        const std::size_t start = pos_;
        if (peek() == '-') ++pos_;
        while (pos_ < text_.size()) {
            const char c = text_[pos_];
            if ((c >= '0' && c <= '9') || c == '.' || c == 'e' || c == 'E' || c == '+' || c == '-') {
                ++pos_;
            } else {
                break;
            }
        }
        Value v;
        v.type = Value::Type::Number;
        v.number = std::strtod(std::string(text_.substr(start, pos_ - start)).c_str(), nullptr);
        return v;
    }

    std::string parseString() {
        if (take() != '"') throw std::runtime_error("JSON 期望字符串");
        std::string out;
        while (true) {
            const char c = take();
            if (c == '"') break;
            if (static_cast<unsigned char>(c) < 0x20) throw std::runtime_error("JSON 字符串含控制字符");
            if (c != '\\') {
                out.push_back(c);
                continue;
            }
            const char esc = take();
            switch (esc) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    unsigned code = parseHex4();
                    if (code >= 0xD800 && code <= 0xDBFF) {
                        if (take() != '\\' || take() != 'u')
                            throw std::runtime_error("JSON 代理对缺失");
                        const unsigned low = parseHex4();
                        if (low < 0xDC00 || low > 0xDFFF) throw std::runtime_error("JSON 代理对非法");
                        code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
                    }
                    appendUtf8(out, code);
                    break;
                }
                default: throw std::runtime_error("JSON 非法转义");
            }
        }
        return out;
    }

    unsigned parseHex4() {
        if (pos_ + 4 > text_.size()) throw std::runtime_error("JSON \\u 截断");
        unsigned value = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = text_[pos_++];
            value <<= 4;
            if (c >= '0' && c <= '9') value |= static_cast<unsigned>(c - '0');
            else if (c >= 'a' && c <= 'f') value |= static_cast<unsigned>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') value |= static_cast<unsigned>(c - 'A' + 10);
            else throw std::runtime_error("JSON \\u 非十六进制");
        }
        return value;
    }

    Value parseArray() {
        Value v;
        v.type = Value::Type::Array;
        expect("[");
        skipWhitespace();
        if (peek() == ']') {
            ++pos_;
            return v;
        }
        while (true) {
            v.array.push_back(parseValue());
            skipWhitespace();
            const char c = take();
            if (c == ']') break;
            if (c != ',') throw std::runtime_error("JSON 数组缺少逗号");
        }
        return v;
    }

    Value parseObject() {
        Value v;
        v.type = Value::Type::Object;
        expect("{");
        skipWhitespace();
        if (peek() == '}') {
            ++pos_;
            return v;
        }
        while (true) {
            skipWhitespace();
            std::string key = parseString();
            skipWhitespace();
            if (take() != ':') throw std::runtime_error("JSON 对象缺少冒号");
            v.object.emplace_back(std::move(key), parseValue());
            skipWhitespace();
            const char c = take();
            if (c == '}') break;
            if (c != ',') throw std::runtime_error("JSON 对象缺少逗号");
        }
        return v;
    }

    std::string_view text_;
    std::size_t pos_ = 0;
};

}  // namespace detail

inline std::optional<Value> parse(std::string_view text) {
    try {
        detail::Parser parser(text);
        return parser.parseDocument();
    } catch (const std::exception &) {
        return std::nullopt;
    }
}

}  // namespace jsonmin
