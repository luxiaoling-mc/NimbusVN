#pragma once

#include "TVPCompositor.h"
#include <vulkan/vulkan.h>

//---------------------------------------------------------------------------
// Vulkan 渲染后端（扁平直绘 + 2D 网格）
//
// 编译条件：_KRKR_USE_VULKAN（CMake 中检测到 Vulkan 时定义）。
// 不支持的平台（Emscripten/OHOS）不会编译本文件，也不会注册 "vulkan" 后端。
//
// 所有窗口绘制（DrawDeviceD3D / BasicDrawDevice / overlay）都直接画进当前
// swapchain 图像（GetScreenTarget 暴露为 Target），没有整屏 CompositeTarget
// 或独立窗口合成管线；离屏 Target 仅用于转场快照、截屏、蒙版与 emote 中间结果。
//
// 实现要点：
//   - 窗口表面：经宿主 Vulkan 表面/实例扩展助手创建
//   - 纹理：UMA 走 LINEAR 直写，独显走 OPTIMAL + 上传暂存环
//   - 呈现：FIFO（vsync）/ MAILBOX / IMMEDIATE，随 -vsync 配置切换；
//     交换链在窗口尺寸变化或呈现返回 OUT_OF_DATE 时重建
//   - 着色器：嵌入 SPIR-V（shader/vk2d_*，经 glslc 编译）
//---------------------------------------------------------------------------
namespace krkr
{
iTVPRenderBackend* CreateVulkanRenderBackend(VkInstance _instance, VkSurfaceKHR _surface);
bool VulkanRenderBackendAvailable();
} // namespace krkr
