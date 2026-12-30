// 向量加载辅助（测试专用）
#pragma once

#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>

#include "json_min.h"
#include "lsc/protocol/bytes.h"

#ifndef LSC_VECTORS_DIR
#error "编译测试时需要定义 LSC_VECTORS_DIR"
#endif

namespace vectest {

// 运行期可覆盖（ctest 用 --vectors=<绝对路径> 传入，避免编译期非 ASCII 路径被代码页破坏）。
inline std::filesystem::path &configured() {
    static std::filesystem::path value;
    return value;
}

inline void configure(const std::string &utf8Path) {
    configured() = std::filesystem::u8path(utf8Path);
}

inline const std::filesystem::path &dir() {
    if (!configured().empty()) return configured();
    // 源码目录可能含非 ASCII 字符：宏在部分构建系统下会被代码页破坏，
    // 因此先检查宏路径是否真的存在，否则退回当前工作目录。
    static const std::filesystem::path fallback = [] {
        std::error_code ec;
        const std::filesystem::path macro = std::filesystem::u8path(std::string(LSC_VECTORS_DIR));
        if (std::filesystem::exists(macro / "crypto_hkdf.json", ec)) return macro;
        return std::filesystem::current_path();
    }();
    return fallback;
}

inline std::string readFile(const std::string &name) {
    std::ifstream input(dir() / name, std::ios::binary);
    if (!input) throw std::runtime_error("无法打开向量文件（用 --vectors=<目录> 指定）: " + name);
    std::ostringstream buffer;
    buffer << input.rdbuf();
    return buffer.str();
}

inline jsonmin::Value load(const std::string &name) {
    auto document = jsonmin::parse(readFile(name));
    if (!document) throw std::runtime_error("JSON 解析失败: " + name);
    return *document;
}

// V2 向量位于 <vectorsDir>/v2/；若 --vectors 直接指向 v2 目录也能工作。
inline std::filesystem::path v2Dir() {
    std::error_code ec;
    const std::filesystem::path candidate = dir() / "v2";
    if (std::filesystem::exists(candidate / "handshake_v2.json", ec)) return candidate;
    return dir();
}

inline jsonmin::Value loadV2(const std::string &name) {
    std::ifstream input(v2Dir() / name, std::ios::binary);
    if (!input) throw std::runtime_error("无法打开 V2 向量文件（用 --vectors=<目录> 指定）: " + name);
    std::ostringstream buffer;
    buffer << input.rdbuf();
    auto document = jsonmin::parse(buffer.str());
    if (!document) throw std::runtime_error("JSON 解析失败: v2/" + name);
    return *document;
}

inline lsc::protocol::Bytes hexOf(const jsonmin::Value &value) {
    auto parsed = lsc::protocol::fromHex(value.asString());
    if (!parsed) throw std::runtime_error("向量十六进制非法");
    return *parsed;
}

inline lsc::protocol::Bytes hexAt(const jsonmin::Value &object, const std::string &key) {
    return hexOf(object.at(key));
}

}  // namespace vectest
