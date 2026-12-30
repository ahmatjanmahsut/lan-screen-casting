cmake_minimum_required(VERSION 3.20)

project(lsc_protocol VERSION 1.1.0 LANGUAGES CXX)

# 独立构建时默认启用测试；作为 windows-client 的子目录时默认关闭。
if(PROJECT_IS_TOP_LEVEL)
    set(_lsc_tests_default ON)
else()
    set(_lsc_tests_default OFF)
endif()
option(LSC_PROTOCOL_BUILD_TESTS "构建 lsc_protocol 单元测试" ${_lsc_tests_default})

add_library(lsc_protocol STATIC
    src/bytes.cpp
    src/tlv.cpp
    src/codec.cpp
    src/media.cpp
    src/feedback.cpp
    src/discovery.cpp
    src/crypto_cng.cpp
    src/handshake.cpp
    src/fec.cpp
)

target_include_directories(lsc_protocol PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)

target_compile_features(lsc_protocol PUBLIC cxx_std_20)

if(MSVC)
    # /utf-8：源码为 UTF-8（含中文注释），避免代码页 936 下误解析。
    target_compile_options(lsc_protocol PRIVATE /utf-8 /W4 /permissive- /Zc:__cplusplus)
    target_compile_definitions(lsc_protocol PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN)
    # CNG/BCrypt 属于 Windows 系统组件。
    target_link_libraries(lsc_protocol PUBLIC bcrypt)
else()
    message(FATAL_ERROR "lsc_protocol 当前只提供 Windows CNG 实现（spec/licensing.md）。")
endif()

if(LSC_PROTOCOL_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
