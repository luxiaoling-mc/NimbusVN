# Minimal CMake build for bzip2 (used by platform/ohos/build-ohos.ps1).
cmake_minimum_required(VERSION 3.16)
project(bzip2 C)

set(BZ2_SOURCES
    blocksort.c
    huffman.c
    crctable.c
    randtable.c
    compress.c
    decompress.c
    bzlib.c)

add_library(bz2 STATIC ${BZ2_SOURCES})
target_include_directories(bz2 PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
install(TARGETS bz2 ARCHIVE DESTINATION lib)
install(FILES bzlib.h DESTINATION include)
