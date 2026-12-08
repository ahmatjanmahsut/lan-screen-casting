// 极简测试框架：注册 + 断言 + 过滤运行（不引入第三方依赖）
#pragma once

#include <functional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "lsc/protocol/bytes.h"

namespace lstest {

using lsc::protocol::ByteView;
using lsc::protocol::Bytes;

struct Case {
    std::string name;
    std::function<void()> fn;
};

std::vector<Case> &registry();
void registerCase(const std::string &name, std::function<void()> fn);

class Failure : public std::runtime_error {
public:
    explicit Failure(const std::string &text) : std::runtime_error(text) {}
};

void check(bool condition, const char *expression, const char *file, int line);
void checkBytesEqual(ByteView actual, ByteView expected, const char *expression, const char *file,
                     int line);
void checkBytesEqual(const Bytes &actual, const Bytes &expected, const char *expression,
                     const char *file, int line);

void reportStatus(const std::string &name, const lsc::protocol::Status &actual,
                  const lsc::protocol::Status &expected, const char *expression, const char *file,
                  int line);

struct Registrar {
    Registrar(const char *name, std::function<void()> fn) { registerCase(name, std::move(fn)); }
};

}  // namespace lstest

#define LST_TEST(name)                                                     \
    static void name##_impl();                                             \
    static ::lstest::Registrar name##_registrar(#name, name##_impl);       \
    static void name##_impl()

#define LST_CHECK(cond) ::lstest::check((cond), #cond, __FILE__, __LINE__)

// 值相等（要求类型支持 == 与 <<）。按值保存，避免绑定到临时对象导致悬垂。
#define LST_EQ(actual, expected)                                                    \
    do {                                                                            \
        const auto _a = (actual);                                                   \
        const auto _e = (expected);                                                 \
        if (!(_a == _e)) {                                                          \
            std::ostringstream _os;                                                 \
            _os << #actual " != " #expected << "\n  actual:   " << _a               \
                << "\n  expected: " << _e;                                          \
            throw ::lstest::Failure(_os.str());                                     \
        }                                                                           \
    } while (false)

#define LST_BYTES_EQ(actual, expected) \
    ::lstest::checkBytesEqual((actual), (expected), #actual " == " #expected, __FILE__, __LINE__)

#define LST_STATUS(actual, expected) \
    ::lstest::reportStatus(#actual, (actual), (expected), #actual, __FILE__, __LINE__)
