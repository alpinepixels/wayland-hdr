#pragma once

#include <vulkan/vulkan.h>

namespace KODI::RENDERING::VULKAN
{
struct VulkanImageLayoutBarrierIntent
{
  VkPipelineStageFlags srcStage{};
  VkAccessFlags srcAccess{};
  VkPipelineStageFlags dstStage{};
  VkAccessFlags dstAccess{};
};

[[nodiscard]] bool GetVulkanImageLayoutBarrierIntent(
    VkImageLayout oldLayout,
    VkImageLayout newLayout,
    VulkanImageLayoutBarrierIntent& intent) noexcept;
} // namespace KODI::RENDERING::VULKAN
