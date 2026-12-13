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
// The acquire semaphore wait and the first acquired-image layout transition must
// share an execution stage. Generic layout intents alone do not express WSI acquisition.
inline constexpr VkPipelineStageFlags VULKAN_WSI_COPY_ACQUIRE_WAIT_STAGE =
    VK_PIPELINE_STAGE_TRANSFER_BIT;

[[nodiscard]] bool GetVulkanAcquiredImageCopyBarrierIntent(
    VkImageLayout oldLayout, VulkanImageLayoutBarrierIntent& intent) noexcept;
} // namespace KODI::RENDERING::VULKAN
