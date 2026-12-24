# x64-mingw-dynamic（项目 overlay triplet，优先于 vcpkg 库存 community triplet）。
#
# 与库存 triplet 的唯一差别：PATH 改为「透传但不计入 ABI」。
# 库存写法 `set(VCPKG_ENV_PASSTHROUGH PATH)` 会把调用 vcpkg 时的 PATH 哈希写进
# 每个包的 abi_info（`ENV:PATH`）；换个终端/工具环境再 configure，PATH 一变
# ABI 就变、二进制缓存全部 miss，ffmpeg 这类大包会被反复重编。
# 与 wasm32-emscripten.cmake 保持一致，PATH 只透传、不追踪。
set(VCPKG_TARGET_ARCHITECTURE x64)
set(VCPKG_CRT_LINKAGE dynamic)
set(VCPKG_LIBRARY_LINKAGE dynamic)
set(VCPKG_ENV_PASSTHROUGH_UNTRACKED PATH)

set(VCPKG_CMAKE_SYSTEM_NAME MinGW)
set(VCPKG_POLICY_DLLS_WITHOUT_LIBS enabled)
