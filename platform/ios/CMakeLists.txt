# ---------------------------------------------------------------------------
# iOS 统一管理页应用（NimbusVN.app）
#
# 管理页是原生 UIKit 应用；三个引擎都以静态库链入，仍使用 SDL3 渲染/输入/音频。
# 三个引擎各自只暴露一个 EngineAdapter，窗口/事件/触摸手势/循环/退出统一由
# common/platform 的 PlatformHost 管理；NimbusEngineHost 只做引擎表与 run_engine 分发。
# 引擎在主线程运行，SDL 在活动 UIWindowScene 上创建全屏窗口，退出后回到管理页。
# ---------------------------------------------------------------------------
set(NIMBUS_IOS_DIR ${CMAKE_CURRENT_LIST_DIR})

configure_file(${NIMBUS_IOS_DIR}/Info.plist.in ${CMAKE_BINARY_DIR}/Info.plist @ONLY)

add_executable(NimbusVN MACOSX_BUNDLE
    ${NIMBUS_IOS_DIR}/src/main.mm
    ${NIMBUS_IOS_DIR}/src/NimbusAppDelegate.mm
    ${NIMBUS_IOS_DIR}/src/NimbusSceneDelegate.mm
    ${NIMBUS_IOS_DIR}/src/NimbusGameLibrary.mm
    ${NIMBUS_IOS_DIR}/src/NimbusLauncherViewController.mm
    ${NIMBUS_IOS_DIR}/src/NimbusGameDetailViewController.mm
    ${NIMBUS_IOS_DIR}/src/NimbusGameViewController.mm
    ${NIMBUS_IOS_DIR}/src/NimbusEngineHost.mm)

target_include_directories(NimbusVN PRIVATE ${NIMBUS_IOS_DIR}/src)
target_link_libraries(NimbusVN PRIVATE nimbus_platform)

if(TARGET krkr)
    target_link_libraries(NimbusVN PRIVATE krkr)
    target_compile_definitions(NimbusVN PRIVATE NIMBUS_HAS_KRKR=1)
endif()
if(TARGET libartemis)
    target_link_libraries(NimbusVN PRIVATE libartemis)
    target_compile_definitions(NimbusVN PRIVATE NIMBUS_HAS_ARTEMIS=1)
endif()
if(TARGET onscripter)
    target_link_libraries(NimbusVN PRIVATE onscripter)
    target_compile_definitions(NimbusVN PRIVATE NIMBUS_HAS_ONSCRIPTER=1)
endif()

target_link_libraries(NimbusVN PRIVATE
    "-framework UIKit"
    "-framework Foundation"
    "-framework CoreGraphics"
    "-framework QuartzCore"
    "-framework AVFoundation"
    "-framework AudioToolbox"
    "-framework GameController"
    "-framework Metal"
    "-framework OpenGLES")

set_target_properties(NimbusVN PROPERTIES
    MACOSX_BUNDLE TRUE
    MACOSX_BUNDLE_INFO_PLIST "${CMAKE_BINARY_DIR}/Info.plist"
    XCODE_ATTRIBUTE_PRODUCT_BUNDLE_IDENTIFIER "org.nimbusvn"
    XCODE_ATTRIBUTE_INFOPLIST_FILE "${CMAKE_BINARY_DIR}/Info.plist"
    XCODE_ATTRIBUTE_GENERATE_INFOPLIST_FILE "NO"
    XCODE_ATTRIBUTE_TARGETED_DEVICE_FAMILY "1,2"
    XCODE_ATTRIBUTE_CODE_SIGNING_ALLOWED "NO"
    XCODE_ATTRIBUTE_CLANG_ENABLE_OBJC_ARC "YES"
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON)

# 方案资源（krkr 的 Res/ 字体等）放入 bundle 的 Resources/Res。
file(GLOB NIMBUS_IOS_RES_FILES "${CMAKE_SOURCE_DIR}/Res/*")
foreach(_res IN LISTS NIMBUS_IOS_RES_FILES)
    target_sources(NimbusVN PRIVATE "${_res}")
    set_source_files_properties("${_res}" PROPERTIES MACOSX_PACKAGE_LOCATION "Resources/Res")
endforeach()
