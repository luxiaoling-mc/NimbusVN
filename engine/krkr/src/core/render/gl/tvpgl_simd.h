#pragma once

#include <cstddef>
#include <cstring>

//---------------------------------------------------------------------------
// TVPGL SIMD 后端接入层
//
// render/gl 是软渲染的混色/采样函数库：tvpgl.h 中的全局函数指针是它的
// 公共入口。TVPInitTVPGL() 先把所有入口设为标量 C 实现（tvpgl.cpp +
// blend_function.cpp），再由本模块按 CPU 能力覆盖为对应 ISA 的内核实现。
//
// 每个 ISA 后端（tvpgl_avx2.cpp / tvpgl_neon.cpp）导出一张
// { 函数指针槽地址, 实现地址 } 绑定表；新增内核只需在对应后端文件里
// 加一条 TVPGL_BIND 并实现签名一致的函数，无需改动调用方与标量库。
//---------------------------------------------------------------------------
#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
#define TVPGL_ARCH_X86 1
#endif

#if defined(__aarch64__) || defined(_M_ARM64) || defined(__ARM_NEON) || defined(__ARM_NEON__)
#define TVPGL_ARCH_ARM_NEON 1
#endif

namespace tvpgl_simd
{
struct Binding
{
    void* slot;      // 全局函数指针变量的地址（如 &TVPAlphaBlend）
    void (*value)(); // SIMD 实现函数地址（按槽位签名调用）
};

inline void ApplyBinding(const Binding& b)
{
    // 函数指针与对象指针的表示在本项目目标平台（x86/x64/ARM/AArch64/WASM）上
    // 一致；用 memcpy 写入避免严格别名与对齐问题。
    std::memcpy(b.slot, &b.value, sizeof(b.value));
}
} // namespace tvpgl_simd

// 注册一条绑定：slot 为全局函数指针变量，impl 为签名一致的实现函数
// （impl 允许带模板参数中的逗号，故用可变参数宏包住）。
#define TVPGL_BIND(slot, ...) \
    { reinterpret_cast<void*>(&(slot)), reinterpret_cast<void (*)()>(&(__VA_ARGS__)) }

// 按 CPU 能力（可用环境变量 NIMBUS_TVPGL_BACKEND=c|avx2|neon 强制）选择并
// 应用 SIMD 内核绑定。必须在标量 C 默认值装好之后调用（TVPInitTVPGL 末尾）。
extern "C" void TVPGL_ApplySimdDispatch();
// 当前生效后端名："scalar" / "avx2" / "neon"
extern "C" const char* TVPGL_GetSimdBackendName();

#if defined(TVPGL_ARCH_X86)
extern "C"
{
    extern const tvpgl_simd::Binding TVPGL_AVX2Bindings[];
    extern const size_t TVPGL_AVX2BindingCount;
}
#endif

#if defined(TVPGL_ARCH_ARM_NEON)
extern "C"
{
    extern const tvpgl_simd::Binding TVPGL_NEONBindings[];
    extern const size_t TVPGL_NEONBindingCount;
}
#endif
