# Minimal CMake build for libtheora's decoder (used by platform/ohos/build-ohos.ps1).
# Upstream libtheora only ships autotools; this builds a static theoradec for OHOS.
cmake_minimum_required(VERSION 3.16)
project(theora_dec C)

set(OGG_INCLUDE_DIR "" CACHE PATH "libogg include dir")
set(OGG_LIBRARY "" CACHE FILEPATH "libogg static library")

set(THEORA_COMMON
    lib/apiwrapper.c
    lib/bitpack.c
    lib/dequant.c
    lib/fragment.c
    lib/idct.c
    lib/info.c
    lib/internal.c
    lib/state.c
    lib/quant.c)
set(THEORA_DEC
    lib/decapiwrapper.c
    lib/decinfo.c
    lib/decode.c
    lib/huffdec.c)

add_library(theoradec STATIC ${THEORA_COMMON} ${THEORA_DEC})
target_include_directories(theoradec PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
    "$<BUILD_INTERFACE:${OGG_INCLUDE_DIR}>")
if(OGG_LIBRARY)
    target_link_libraries(theoradec PUBLIC "${OGG_LIBRARY}")
endif()
install(TARGETS theoradec ARCHIVE DESTINATION lib)
install(DIRECTORY include/theora DESTINATION include)
