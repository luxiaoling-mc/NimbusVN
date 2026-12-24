cmake_minimum_required(VERSION 3.28)

#
# 0. 内核选择
#
# NimbusVN：多内核集成项目（krkr + artemis + onscripter）。
#   engine/krkr    — Kirikiri SDL3（XP3/TJS）
#   engine/artemis — Artemis 系视觉小说引擎（PFS/Artemis）
#   engine/onscripter  — ONScripter 的 SDL3 移植（NScripter 脚本 + nsa/sar）
#
# 三个内核都是 git 子模块；桌面/Android/WASM/OHOS/iOS 默认全部构建。
# 启动器按游戏类型自动识别内核（OHOS/iOS 各有一套类似 Android 的游戏管理页）。
option(ENGINE_KRKR "Build the krkr (XP3/TJS) engine" ON)
option(ENGINE_ARTEMIS "Build the artemis (PFS/Artemis) engine" ON)
option(ENGINE_ONSCRIPTER "Build the ONScripter (NScripter) engine" ON)

# 每个引擎是一层目录：engine/<name>/{src(子模块), docs, cmake, tests}。
# 本文件只负责统合与平台选择；各引擎的源码清单/目标接线在 engine/<name>/cmake。
set(KRKR_DIR ${CMAKE_CURRENT_SOURCE_DIR}/engine/krkr)
set(KRKR_ROOT ${KRKR_DIR}/src)
set(ARTEMIS_DIR ${CMAKE_CURRENT_SOURCE_DIR}/engine/artemis)
set(ARTEMIS_ROOT ${ARTEMIS_DIR}/src)
set(ONSCRIPTER_DIR ${CMAKE_CURRENT_SOURCE_DIR}/engine/onscripter)
set(ONSCRIPTER_ROOT ${ONSCRIPTER_DIR}/src)

#
# 1. 准备阶段
#

# 使用vcpkg进行包管理
if(ANDROID)
    if (ANDROID_ABI MATCHES "arm64-v8a")
        set(VCPKG_TARGET_TRIPLET "arm64-android" CACHE STRING "" FORCE)
    elseif(ANDROID_ABI MATCHES "armeabi-v7a")
        set(VCPKG_TARGET_TRIPLET "arm-android" CACHE STRING "" FORCE)
    elseif(ANDROID_ABI MATCHES "x86_64")
        set(VCPKG_TARGET_TRIPLET "x64-android" CACHE STRING "" FORCE)
    else()
        message(FATAL_ERROR "安卓当前仅支持arm64-v8a、armeabi-v7a和x86_64架构")
    endif()
    set(CMAKE_ANDROID_NDK $ENV{ANDROID_NDK_HOME})
    set(VCPKG_CHAINLOAD_TOOLCHAIN_FILE $ENV{ANDROID_NDK_HOME}/build/cmake/android.toolchain.cmake)
elseif(LINUX)
    set(VCPKG_TARGET_TRIPLET "x64-linux-release")
elseif(EMSCRIPTEN)
    set(VCPKG_TARGET_TRIPLET "wasm32-emscripten")
elseif(WINDOWS OR WIN32)
    if(NOT DEFINED VCPKG_TARGET_TRIPLET)
        if(MSVC OR CMAKE_GENERATOR MATCHES "Visual Studio")
            add_compile_options("$<$<CXX_COMPILER_ID:MSVC>:/utf-8>")
            if(CMAKE_GENERATOR_PLATFORM STREQUAL "x64")
                set(VCPKG_TARGET_TRIPLET "x64-windows")
            elseif(CMAKE_GENERATOR_PLATFORM STREQUAL "Win32")
                set(VCPKG_TARGET_TRIPLET "x86-windows")
            endif()
        else()
            set(VCPKG_TARGET_TRIPLET "x64-mingw-dynamic")
        endif()
    else()
        if(MSVC OR CMAKE_GENERATOR MATCHES "Visual Studio")
            add_compile_options("$<$<CXX_COMPILER_ID:MSVC>:/utf-8>")
        endif()
    endif()
elseif(MACOS)
    if(NOT DEFINED VCPKG_TARGET_TRIPLET)
        if(CMAKE_OSX_ARCHITECTURES MATCHES "x86_64" AND NOT CMAKE_OSX_ARCHITECTURES MATCHES "arm64")
            set(VCPKG_TARGET_TRIPLET "x64-osx" CACHE STRING "" FORCE)
        else()
            set(VCPKG_TARGET_TRIPLET "arm64-osx" CACHE STRING "" FORCE)
        endif()
    endif()
elseif(IOS)
    set(CMAKE_SYSTEM_NAME iOS CACHE STRING "" FORCE)
    if(NOT DEFINED VCPKG_TARGET_TRIPLET)
        if(CMAKE_OSX_SYSROOT MATCHES "iphonesimulator")
            if(CMAKE_OSX_ARCHITECTURES MATCHES "x86_64")
                set(VCPKG_TARGET_TRIPLET "x64-ios-simulator" CACHE STRING "" FORCE)
            else()
                set(VCPKG_TARGET_TRIPLET "arm64-ios-simulator" CACHE STRING "" FORCE)
            endif()
        else()
            set(VCPKG_TARGET_TRIPLET "arm64-ios" CACHE STRING "" FORCE)
        endif()
    endif()
endif()
if(OHOS)
    # OHOS: 预先编译第三方依赖库
    set(OHOS_DEPS_SCRIPT "${CMAKE_SOURCE_DIR}/platform/ohos/build-ohos.ps1")
    set(OHOS_DEPS_STAMP "${CMAKE_SOURCE_DIR}/out/ohos/deps/install/${OHOS_ARCH}/.stamp")
    if(NOT EXISTS "${OHOS_DEPS_STAMP}")
        message(STATUS "OHOS: Building dependencies (one-time)...")
        execute_process(
            COMMAND powershell -ExecutionPolicy Bypass -File "${OHOS_DEPS_SCRIPT}" deps -Arch ${OHOS_ARCH}
            WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
            RESULT_VARIABLE _ohos_deps_rc
        )
        if(NOT _ohos_deps_rc EQUAL 0)
            message(WARNING "OHOS deps build returned ${_ohos_deps_rc}")
        endif()
    endif()
else()
    set(CMAKE_TOOLCHAIN_FILE $ENV{VCPKG_ROOT}/scripts/buildsystems/vcpkg.cmake)
endif()

# 离屏自动化测试宿主（AutoTest / -offscreen / -silent / -frames / -dump / -at_harness）
# 关掉后所有入口在头文件里内联成空实现，主循环与送显路径不留任何调用开销
option(ENABLE_AUTOTEST "Build the offscreen AutoTest host (tests/autotest.md)" ON)
# 视频解码后端: ON=FFmpeg, OFF=系统API(MediaFoundation/MediaCodec)
# 感觉没必要禁用，OFF的实现基本没用༼ ༎ຶ ෴ ༎ຶ༽
option(USE_FFMPEG "Use FFmpeg for video/audio decoding" ON)
# 额外的独立视频解码后端：libtheora（不经过 FFmpeg 的解码器接入示范）
option(USE_THEORA_DECODER "Build the standalone libtheora movie backend" OFF)
# 图形后端编译选项
option(USE_RENDER_GL "OpenGL 3.3+/OpenGLES 3.0+ backend" ON)
option(USE_RENDER_VK "Vulkan backend" ON)
# ASan 构建（clang/llvm-mingw 自带运行时）
option(TJS2_ASAN "Build with AddressSanitizer" OFF)
# libFuzzer 目标（源解析与字节码加载）
option(TJS2_FUZZERS "Build libFuzzer targets for tjs2" OFF)
# artemis 内核的宿主/测试/工具开关（桌面构建）
option(OA_ENABLE_TESTS "Build artemis unit + real-asset tests" OFF)
option(OA_BUILD_TOOLS "Build artemis command-line tools" OFF)
option(OA_ENABLE_ASAN "Build artemis with AddressSanitizer" OFF)
option(OA_ENABLE_FUZZ "Build the artemis parser fuzzers + monkey" OFF)

if(NOT ENGINE_KRKR AND NOT ENGINE_ARTEMIS AND NOT ENGINE_ONSCRIPTER)
    message(FATAL_ERROR "ENGINE_KRKR / ENGINE_ARTEMIS / ENGINE_ONSCRIPTER 至少开启一个")
endif()
if(ENABLE_AUTOTEST)
    add_definitions(-D_KRKR_AUTOTEST=1)
endif()

# ================================================================
#  版本号唯一定义处（Gradle / OHOS 脚本会解析这一行）
#  正式版: "1.2.3"    预发布: "1.2.3-beta.1" / "-rc.2" / "-alpha.3"
# ================================================================
set(NIMBUSVN_VERSION "0.1.0")
if(NOT NIMBUSVN_VERSION MATCHES "^[0-9]+\\.[0-9]+\\.[0-9]+(-(alpha|beta|rc)(\\.[0-9]+)?)?$")
    message(FATAL_ERROR "NIMBUSVN_VERSION 格式必须为 MAJOR.MINOR.PATCH[-alpha|beta|rc[.N]]，当前值: '${NIMBUSVN_VERSION}'")
endif()
string(REGEX MATCH "^[0-9]+\\.[0-9]+\\.[0-9]+" NIMBUSVN_VERSION_CORE "${NIMBUSVN_VERSION}")

# 建立项目（NimbusVN 是统合三个内核的集成项目名；内核目标名保持
# krkr / artemis，Android 原生库与平台入口依赖这些名字）
if(IOS OR MACOS)
    project(NimbusVN VERSION "${NIMBUSVN_VERSION_CORE}" LANGUAGES C CXX OBJC OBJCXX)
else()
    project(NimbusVN VERSION "${NIMBUSVN_VERSION_CORE}" LANGUAGES C CXX)
endif()

set(CMAKE_C_STANDARD 17)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

if(TJS2_ASAN)
    add_compile_options(-fsanitize=address -fno-omit-frame-pointer -g)
    add_link_options(-fsanitize=address)
endif()

if(ANDROID)
    add_definitions(-D_KRKR_ANDROID=1)
elseif(LINUX)
    add_definitions(-D_KRKR_LINUX=1)
elseif(EMSCRIPTEN)
    add_definitions(-D_KRKR_EMSCRIPTEN=1)
elseif(WINDOWS)
    add_definitions(-D_KRKR_WINDOWS=1)
elseif(OHOS)
    add_definitions(-D_KRKR_OHOS=1 -DNIMBUS_OHOS=1)
elseif(MACOS)
    add_definitions(-D_KRKR_MACOS=1)
elseif(IOS)
    add_definitions(-D_KRKR_IOS=1 -DNIMBUS_IOS=1 -DSDL_MAIN_HANDLED=1)
    set(CMAKE_XCODE_ATTRIBUTE_CLANG_ENABLE_OBJC_ARC YES)
else()
    message(FATAL_ERROR "unsupported: ${CMAKE_SYSTEM_NAME}")
endif()
if(USE_RENDER_GL)
    if(ANDROID OR EMSCRIPTEN OR OHOS OR IOS)
        add_definitions(-D_KRKR_GLES=1)
    elseif(LINUX OR WINDOWS OR MACOS)
        add_definitions(-D_KRKR_GL=1)
    endif()
endif()

# artemis/onscripter 的 Emscripten 构建需要全模块 pthread（引擎的解码/音频
# worker 与共享平台层使用 std::thread/std::mutex；模块里每个对象都必须带
# atomics/bulk-memory）。vcpkg 依赖由 vcpkg/triplets/wasm32-emscripten.cmake 用同样的 flag 构建。
if(EMSCRIPTEN AND (ENGINE_ARTEMIS OR ENGINE_ONSCRIPTER))
    add_compile_options(-pthread)
    add_link_options(-pthread)
endif()

# Windows / Android：把 FFmpeg 的 7 个静态库整体链接成一个动态库
# (ffmpeg.dll / libffmpeg.so)，三个内核都只链接这一份，发布时也只需带一个
# FFmpeg 动态库。其他平台维持原有的静态/系统链接方式。
function(nimbus_ensure_ffmpeg_bundle)
    if(TARGET nimbus_ffmpeg)
        return()
    endif()
    set(_components avdevice avfilter avformat avcodec swresample swscale avutil)
    set(_release_libs)
    set(_debug_libs)
    set(_component_paths)
    foreach(_component IN LISTS _components)
        set(_release "${FFMPEG_lib${_component}_LIBRARY_RELEASE}")
        set(_debug "${FFMPEG_lib${_component}_LIBRARY_DEBUG}")
        if(_release)
            list(APPEND _release_libs "${_release}")
            list(APPEND _component_paths "${_release}")
        endif()
        if(_debug)
            list(APPEND _debug_libs "${_debug}")
            list(APPEND _component_paths "${_debug}")
        else()
            list(APPEND _debug_libs "${_release}")
        endif()
    endforeach()
    if(NOT _release_libs)
        message(FATAL_ERROR "nimbus_ffmpeg: FFmpeg component libraries not found")
    endif()
    add_library(nimbus_ffmpeg SHARED
        "${CMAKE_SOURCE_DIR}/engine/common/ffmpeg/ffmpeg_bundle.c")
    set_target_properties(nimbus_ffmpeg PROPERTIES OUTPUT_NAME "ffmpeg")
    if(WIN32)
        set_target_properties(nimbus_ffmpeg PROPERTIES PREFIX "")
        if(NOT MSVC)
            set_target_properties(nimbus_ffmpeg PROPERTIES
                WINDOWS_EXPORT_ALL_SYMBOLS ON)
        endif()
    endif()
    target_link_libraries(nimbus_ffmpeg PRIVATE
        "$<$<CONFIG:Debug>:$<LINK_LIBRARY:WHOLE_ARCHIVE,${_debug_libs}>>"
        "$<$<NOT:$<CONFIG:Debug>>:$<LINK_LIBRARY:WHOLE_ARCHIVE,${_release_libs}>>")
    # FFmpeg 静态库之间有少量同名内部符号（如 half2float 同时编进
    # libavcodec.a / libswscale.a）；整体链接时保留首个定义即可。
    if(MSVC)
        target_link_options(nimbus_ffmpeg PRIVATE /FORCE:MULTIPLE)
        # MSVC 的 WINDOWS_EXPORT_ALL_SYMBOLS 只扫描目标自身源文件，不会
        # 处理 whole-archive 链接进来的静态库；从静态库提取公开 API 符号
        # (av*/sws*/swr*) 生成 .def 显式导出。
        get_filename_component(_linker_dir "${CMAKE_LINKER}" DIRECTORY)
        find_program(NIMBUS_DUMPBIN dumpbin HINTS "${_linker_dir}")
        if(NOT NIMBUS_DUMPBIN)
            message(FATAL_ERROR "nimbus_ffmpeg: dumpbin not found next to MSVC linker")
        endif()
        set(_ffmpeg_symbols)
        foreach(_lib IN LISTS _release_libs)
            if(NOT EXISTS "${_lib}")
                continue()
            endif()
            execute_process(
                COMMAND "${NIMBUS_DUMPBIN}" /linkermember:1 "${_lib}"
                OUTPUT_VARIABLE _symbol_dump
                ERROR_QUIET
                RESULT_VARIABLE _dump_rc)
            if(NOT _dump_rc EQUAL 0)
                continue()
            endif()
            string(REGEX MATCHALL "[ \t]+[0-9A-Fa-f]+[ \t]+[^ \t\r\n]+"
                _symbol_hits "${_symbol_dump}")
            foreach(_hit IN LISTS _symbol_hits)
                string(REGEX REPLACE "^.*[ \t]" "" _symbol "${_hit}")
                if(CMAKE_SIZEOF_VOID_P EQUAL 4)
                    string(REGEX REPLACE "^_" "" _symbol "${_symbol}")
                endif()
                if(_symbol MATCHES "^(av|sws|swr)")
                    list(APPEND _ffmpeg_symbols "${_symbol}")
                endif()
            endforeach()
        endforeach()
        list(REMOVE_DUPLICATES _ffmpeg_symbols)
        list(SORT _ffmpeg_symbols)
        set(_def_text "EXPORTS\n")
        foreach(_symbol IN LISTS _ffmpeg_symbols)
            string(APPEND _def_text "    ${_symbol}\n")
        endforeach()
        set(_def_file "${CMAKE_CURRENT_BINARY_DIR}/ffmpeg_bundle.def")
        file(WRITE "${_def_file}" "${_def_text}")
        target_sources(nimbus_ffmpeg PRIVATE "${_def_file}")
    else()
        target_link_options(nimbus_ffmpeg PRIVATE
            "-Wl,--allow-multiple-definition")
    endif()
    set(_ffmpeg_extra)
    foreach(_item IN LISTS FFMPEG_LIBRARIES)
        if(_item STREQUAL "optimized" OR _item STREQUAL "debug")
            continue()
        endif()
        list(FIND _component_paths "${_item}" _idx)
        if(_idx GREATER_EQUAL 0)
            continue()
        endif()
        list(APPEND _ffmpeg_extra "${_item}")
    endforeach()
    if(_ffmpeg_extra)
        target_link_libraries(nimbus_ffmpeg PUBLIC ${_ffmpeg_extra})
    endif()
endfunction()

function(nimbus_link_ffmpeg target)
    if(WIN32 OR ANDROID)
        nimbus_ensure_ffmpeg_bundle()
        target_link_libraries(${target} PRIVATE nimbus_ffmpeg)
        return()
    endif()
    target_link_libraries(${target} PRIVATE ${FFMPEG_LIBRARIES})
endfunction()

#
# 2. 区分编译
#

# 共享 E-mote 核心：krkr 与 artemis 都链接这一份实现
if(ENGINE_KRKR OR ENGINE_ARTEMIS)
    include(${CMAKE_CURRENT_SOURCE_DIR}/engine/common/emote/cmake_emote.txt)
endif()
# 共享平台壳：文件层 / 触摸手势 / GL 表面 / 音频输出（各平台后端见 engine/common/platform）
if(ENGINE_KRKR OR ENGINE_ARTEMIS OR ENGINE_ONSCRIPTER)
    include(${CMAKE_CURRENT_SOURCE_DIR}/engine/common/platform/cmake_platform.txt)
endif()
if(ENGINE_KRKR)
    include(${KRKR_DIR}/cmake/cmake_main.txt)
endif()
if(ENGINE_ARTEMIS)
    include(${ARTEMIS_DIR}/cmake/cmake_main.txt)
endif()
if(ENGINE_ONSCRIPTER)
    include(${ONSCRIPTER_DIR}/cmake/cmake_main.txt)
endif()
if(IOS)
    include(${CMAKE_CURRENT_SOURCE_DIR}/platform/ios/CMakeLists.txt)
endif()
if(EMSCRIPTEN)
    # 三个内核模块共用同一个页面壳；复制到 web/<Config>/index.html
    # （与 web/<Config>/engines/<name>/ 同级）。用独立目标避免并行构建重复写同一文件。
    add_custom_target(nimbus_web_launcher
        COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_BINARY_DIR}/web/$<CONFIG>"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_SOURCE_DIR}/platform/emscripten/index.html"
                "${CMAKE_BINARY_DIR}/web/$<CONFIG>/index.html"
        COMMENT "Copying unified WebAssembly launcher"
        VERBATIM)
    foreach(_nimbus_web_target krkr artemis onscripter)
        if(TARGET ${_nimbus_web_target})
            add_dependencies(${_nimbus_web_target} nimbus_web_launcher)
        endif()
    endforeach()
endif()

if(TJS2_FUZZERS)
    include(${KRKR_DIR}/cmake/cmake_fuzz.txt)
endif()
