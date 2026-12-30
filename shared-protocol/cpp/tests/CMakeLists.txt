cmake_minimum_required(VERSION 3.20)

add_executable(lsc_protocol_tests
    test_main.cpp
    test_bytes.cpp
    test_tlv.cpp
    test_codec.cpp
    test_crypto.cpp
    test_handshake.cpp
    test_media.cpp
    test_feedback.cpp
    test_discovery.cpp
    test_vectors.cpp
    test_fec.cpp
    test_v2.cpp
)

target_link_libraries(lsc_protocol_tests PRIVATE lsc_protocol)
if(WIN32)
    # CommandLineToArgvW（正确处理非 ASCII 路径参数）
    target_link_libraries(lsc_protocol_tests PRIVATE shell32)
endif()
target_include_directories(lsc_protocol_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(lsc_protocol_tests PRIVATE cxx_std_20)

# 向量目录：shared-protocol/vectors（tests/ 上两级；此前误写 ../vectors 指向 cpp/vectors，
# ctest 从未在 CI 跑过所以未暴露——2026-12-25 门禁落地时修正）。
target_compile_definitions(lsc_protocol_tests PRIVATE
    LSC_VECTORS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../../vectors")

if(MSVC)
    target_compile_options(lsc_protocol_tests PRIVATE /utf-8 /W4 /permissive- /Zc:__cplusplus)
    target_compile_definitions(lsc_protocol_tests PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX)
endif()

# 每个测试文件作为独立 ctest 条目，便于定位失败。
# 源码路径可能含非 ASCII 字符：ctest/CMake 的 -E 工具在中文路径下会失败。
# 默认按源码树相对路径传参；非 ASCII 检出路径可用 -DLSC_VECTORS_DIR=<ASCII 路径>
# 指定一个指向 vectors 的 ASCII 路径（例如目录联接）。
set(LSC_VECTORS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../vectors"
    CACHE PATH "测试向量目录（必须能被测试进程以原生路径访问）")
set(LSC_VECTORS_ARG "--vectors=${LSC_VECTORS_DIR}")

foreach(_group bytes tlv codec crypto handshake media feedback discovery vectors fec v2)
    add_test(NAME protocol_${_group}
             COMMAND lsc_protocol_tests --filter=${_group} ${LSC_VECTORS_ARG})
endforeach()

add_test(NAME protocol_all COMMAND lsc_protocol_tests ${LSC_VECTORS_ARG})
