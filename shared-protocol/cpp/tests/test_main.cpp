// 测试运行器：支持 --filter=<前缀>、--vectors=<目录>、--list 与退出码。
//
// Windows 下 argv 经 CRT 转换会丢失非 ASCII 路径（系统代码页 936），
// 因此这里直接用 CommandLineToArgvW 取 UTF-16 命令行并转成 UTF-8。
#include <algorithm>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

#include "test_framework.h"
#include "util/vector_loader.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#endif

namespace lstest {

std::vector<Case> &registry() {
    static std::vector<Case> cases;
    return cases;
}

void registerCase(const std::string &name, std::function<void()> fn) {
    registry().push_back(Case{name, std::move(fn)});
}

void check(bool condition, const char *expression, const char *file, int line) {
    if (condition) return;
    std::ostringstream os;
    os << file << ":" << line << ": 断言失败: " << expression;
    throw Failure(os.str());
}

void checkBytesEqual(ByteView actual, ByteView expected, const char *expression, const char *file,
                     int line) {
    if (actual.size() == expected.size() &&
        std::equal(actual.begin(), actual.end(), expected.begin()))
        return;
    std::ostringstream os;
    os << file << ":" << line << ": 字节不等，断言 " << expression << "\n  actual:   "
       << lsc::protocol::toHex(actual) << "\n  expected: " << lsc::protocol::toHex(expected);
    throw Failure(os.str());
}

void checkBytesEqual(const Bytes &actual, const Bytes &expected, const char *expression,
                     const char *file, int line) {
    checkBytesEqual(ByteView(actual), ByteView(expected), expression, file, line);
}

void reportStatus(const std::string &name, const lsc::protocol::Status &actual,
                  const lsc::protocol::Status &expected, const char *expression, const char *file,
                  int line) {
    if (actual == expected) return;
    std::ostringstream os;
    os << file << ":" << line << ": 状态不符 " << expression << "（" << name << "）"
       << "\n  actual:   " << lsc::protocol::statusName(actual)
       << "\n  expected: " << lsc::protocol::statusName(expected);
    throw Failure(os.str());
}

}  // namespace lstest

namespace {

std::vector<std::string> collectArgs(int argc, char **argv) {
#ifdef _WIN32
    int wideCount = 0;
    LPWSTR *wide = CommandLineToArgvW(GetCommandLineW(), &wideCount);
    if (wide) {
        std::vector<std::string> args;
        args.reserve(static_cast<std::size_t>(wideCount));
        for (int i = 0; i < wideCount; ++i) {
            const int length = WideCharToMultiByte(CP_UTF8, 0, wide[i], -1, nullptr, 0, nullptr,
                                                   nullptr);
            std::string text(length > 1 ? static_cast<std::size_t>(length - 1) : 0, '\0');
            if (length > 1) {
                WideCharToMultiByte(CP_UTF8, 0, wide[i], -1, text.data(), length, nullptr,
                                    nullptr);
            }
            args.push_back(std::move(text));
        }
        LocalFree(wide);
        return args;
    }
#endif
    std::vector<std::string> args;
    for (int i = 0; i < argc; ++i) args.emplace_back(argv[i]);
    return args;
}

}  // namespace

int main(int argc, char **argv) {
    const std::vector<std::string> args = collectArgs(argc, argv);
    std::string filter;
    bool list = false;
    for (std::size_t i = 1; i < args.size(); ++i) {
        const std::string &arg = args[i];
        if (arg.rfind("--filter=", 0) == 0) {
            filter = arg.substr(9);
        } else if (arg.rfind("--vectors=", 0) == 0) {
            try {
                vectest::configure(arg.substr(10));
            } catch (const std::exception &ex) {
                std::cerr << "向量目录不可用: " << ex.what() << "\n";
            }
        } else if (arg == "--list") {
            list = true;
        }
    }

    int passed = 0;
    int failed = 0;
    for (const auto &test : lstest::registry()) {
        // 前缀匹配：--filter=media 只跑 media_*，不会误中 vectors_media_*。
        if (!filter.empty() && test.name.rfind(filter, 0) != 0) continue;
        if (list) {
            std::cout << test.name << "\n";
            continue;
        }
        try {
            test.fn();
            ++passed;
        } catch (const std::exception &ex) {
            ++failed;
            std::cout << "FAIL " << test.name << "\n  " << ex.what() << "\n";
        }
    }
    if (list) return 0;
    std::cout << (failed == 0 ? "PASSED" : "FAILED") << "：" << passed << " 通过, " << failed
              << " 失败（共 " << lstest::registry().size() << " 个用例）\n";
    return failed == 0 ? 0 : 1;
}
