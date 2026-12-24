# x86-mingw-dynamic（项目 overlay triplet）：同 x64-mingw-dynamic.cmake，
# PATH 透传但不计入 ABI（库存 triplet 的 `VCPKG_ENV_PASSTHROUGH PATH` 会让
# 依赖 ABI 随调用环境的 PATH 变化而失效缓存，触发 ffmpeg 等包重编）。
set(VCPKG_TARGET_ARCHITECTURE x86)
set(VCPKG_CRT_LINKAGE dynamic)
set(VCPKG_LIBRARY_LINKAGE dynamic)
set(VCPKG_ENV_PASSTHROUGH_UNTRACKED PATH)

set(VCPKG_CMAKE_SYSTEM_NAME MinGW)
set(VCPKG_POLICY_DLLS_WITHOUT_LIBS enabled)
