cmake_minimum_required(VERSION 3.21)
project(LanScreenWindowsClient VERSION 1.7.0 LANGUAGES CXX)

# ---------------------------------------------------------------------------
# LanScreen Windows 客户端（Qt 6 + CMake + vcpkg）
#
# 构建（本机已验证的变量）：
#   cmake -S . -B build -G "Visual Studio 17 2022" -A x64 ^
#         -DCMAKE_PREFIX_PATH="D:/本机项目/dev-tools/Qt/6.7.2/msvc2019_64" ^
#         -DLSC_FFMPEG_ROOT="D:/本机项目/dev-tools/ffmpeg"
#   cmake --build build --config Release
#
# FFmpeg 后端可选：LSC_WITH_FFMPEG=ON 时若找到 avcodec/avutil 则编译，
# 否则只编译 Media Foundation 后端（零第三方依赖，含硬件 MFT）。
# ---------------------------------------------------------------------------

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_INCLUDE_CURRENT_DIR ON)

option(LSC_WITH_FFMPEG "Build the FFmpeg encoder backend" ON)
option(LSC_BUILD_SELFTEST "Build lsc_selftest console tool" ON)
set(LSC_FFMPEG_ROOT "" CACHE PATH "FFmpeg SDK root (include/ and lib/)")

find_package(Qt6 6.5 REQUIRED COMPONENTS Core Gui Widgets Network)

add_compile_definitions(NOMINMAX _CRT_SECURE_NO_WARNINGS)
if(MSVC)
    add_compile_options(/W3 /utf-8 /MP)
endif()

# ---------------------------------------------------------------------------
# 源文件
# ---------------------------------------------------------------------------
set(LSC_CORE_SOURCES
    src/core/Types.cpp
    src/core/DeviceRegistry.cpp
    src/core/LayoutModel.cpp
    src/core/SourceSupervisor.cpp
    src/core/ScreenTargetManager.cpp
    src/core/WindowsVirtualDisplayProvider.cpp
    src/core/SessionOrchestrator.cpp

    src/protocol/Protocol.cpp

    src/security/Crypto.cpp
    src/security/TrustStore.cpp

    src/capture/CaptureEngine.cpp
    src/capture/DxgiDisplaySource.cpp
    src/capture/GdiDisplaySource.cpp
    src/capture/FramePipeline.cpp

    src/encode/AnnexB.cpp
    src/encode/EncoderManager.cpp
    src/encode/EncoderWorker.cpp
    src/encode/MfEncoder.cpp

    src/audio/AudioPcm.cpp
    src/audio/WasapiLoopbackCapture.cpp
    src/audio/OpusAudioEncoder.cpp
    src/audio/AudioEngine.cpp
    src/audio/AacAudioEncoder.cpp
    src/audio/DlnaAudioStream.cpp

    src/net/ControlServer.cpp
    src/net/DiscoveryResponder.cpp
    src/net/FeedbackReceiver.cpp
    src/net/StreamSender.cpp
    src/net/AudioStreamSender.cpp
    src/net/CastDiscovery.cpp

    src/dlna/MpegTsMuxer.cpp
    src/dlna/HttpLiveServer.cpp
    src/dlna/DlnaControl.cpp
    src/dlna/DlnaCastSession.cpp

    src/ui/Theme.cpp
    src/ui/Icons.cpp
    src/ui/Widgets.cpp
    src/ui/CardList.cpp
    src/ui/OverlayDialog.cpp
    src/ui/Dialogs.cpp
    src/ui/CastOptionsDialog.cpp
    src/ui/DevicePanelDialog.cpp
    src/ui/Fingerprint.cpp
    src/ui/WindowChrome.cpp
    src/ui/PlatformSettings.cpp
    src/ui/MainWindow.cpp
    src/ui/ConsentDialog.cpp
    src/ui/ConsentUiGate.cpp

    src/update/UpdateChecker.h
    src/update/UpdateChecker.cpp
    src/update/UpdateDownloader.h
    src/update/UpdateDownloader.cpp
)

add_library(lsc_core STATIC ${LSC_CORE_SOURCES})
target_include_directories(lsc_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(lsc_core PUBLIC
    Qt6::Core
    Qt6::Gui
    Qt6::Widgets
    Qt6::Network
    d3d11
    dxgi
    d3dcompiler
    mfplat
    mfuuid
    mf
    bcrypt
    crypt32
    wintrust   # 更新包 Authenticode 验签（UpdateDownloader::verifyAuthenticode）
    ole32
    dwmapi
    ws2_32
)

if(MSVC)
    target_compile_options(lsc_core PUBLIC /Zc:__cplusplus)
endif()
target_compile_definitions(lsc_core PUBLIC LSC_APP_VERSION="${PROJECT_VERSION}")

# ---------------------------------------------------------------------------
# 可选：FFmpeg 编码后端
# ---------------------------------------------------------------------------
set(LSC_FFMPEG_FOUND FALSE)
if(LSC_WITH_FFMPEG)
    find_path(LSC_AVCODEC_INCLUDE_DIR libavcodec/avcodec.h
        HINTS "${LSC_FFMPEG_ROOT}/include" "$ENV{LSC_FFMPEG_ROOT}/include")
    find_library(LSC_AVCODEC_LIBRARY NAMES avcodec
        HINTS "${LSC_FFMPEG_ROOT}/lib" "$ENV{LSC_FFMPEG_ROOT}/lib")
    find_library(LSC_AVUTIL_LIBRARY NAMES avutil
        HINTS "${LSC_FFMPEG_ROOT}/lib" "$ENV{LSC_FFMPEG_ROOT}/lib")
    if(LSC_AVCODEC_INCLUDE_DIR AND LSC_AVCODEC_LIBRARY AND LSC_AVUTIL_LIBRARY)
        set(LSC_FFMPEG_FOUND TRUE)
    endif()
endif()

if(LSC_FFMPEG_FOUND)
    message(STATUS "FFmpeg backend enabled: ${LSC_AVCODEC_INCLUDE_DIR}")
    target_sources(lsc_core PRIVATE src/encode/FfmpegEncoder.cpp)
    target_include_directories(lsc_core PRIVATE ${LSC_AVCODEC_INCLUDE_DIR})
    target_link_libraries(lsc_core PUBLIC ${LSC_AVCODEC_LIBRARY} ${LSC_AVUTIL_LIBRARY})
    target_compile_definitions(lsc_core PUBLIC LSC_WITH_FFMPEG=1)
else()
    message(STATUS "FFmpeg not found; Media Foundation backend only (LSC_WITH_FFMPEG=0)")
    target_compile_definitions(lsc_core PUBLIC LSC_WITH_FFMPEG=0)
endif()

# ---------------------------------------------------------------------------
# 可执行文件
# ---------------------------------------------------------------------------
qt_add_executable(lanscreen WIN32
    src/main.cpp
    src/app/AppShell.cpp
    src/app/TrayController.cpp
)
target_link_libraries(lanscreen PRIVATE lsc_core dbghelp)

# 虚拟显示设备开关辅助服务（无 Qt 依赖，安装器注册为 LocalSystem 服务）：
# 普通用户进程无权禁用/启用 PnP 设备，桌面端通过命名管道请求它开关 Root\MttVDD。
add_executable(lsc_vdd_helper src/vdd_helper/vdd_helper_main.cpp)
target_link_libraries(lsc_vdd_helper PRIVATE setupapi cfgmgr32 advapi32)
set_target_properties(lsc_vdd_helper PROPERTIES
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

if(LSC_BUILD_SELFTEST)
    add_executable(lsc_selftest tests/selftest_main.cpp)
    target_link_libraries(lsc_selftest PRIVATE lsc_core)
    # 共享向量一致性门禁：与 Android VectorsTest / shared-protocol/cpp ctest 同源。
    # 非 ASCII 检出路径可用 --vectors=<ASCII 路径> 覆盖。
    target_compile_definitions(lsc_selftest PRIVATE
        LSC_VECTORS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../shared-protocol/vectors")
endif()

# FFmpeg 运行库拷贝（若使用预编译 shared 版本）
if(LSC_FFMPEG_FOUND AND EXISTS "${LSC_FFMPEG_ROOT}/bin")
    file(GLOB LSC_FFMPEG_DLLS "${LSC_FFMPEG_ROOT}/bin/*.dll")
    foreach(target_name lanscreen lsc_selftest)
        if(TARGET ${target_name})
            foreach(dll ${LSC_FFMPEG_DLLS})
                add_custom_command(TARGET ${target_name} POST_BUILD
                    COMMAND ${CMAKE_COMMAND} -E copy_if_different
                        "${dll}" "$<TARGET_FILE_DIR:${target_name}>")
            endforeach()
        endif()
    endforeach()
endif()

# windeployqt 提示（安装包构建由 installer/ 负责）
install(TARGETS lanscreen lsc_vdd_helper RUNTIME DESTINATION .)
