#pragma once

#include <cstdint>
#include <vector>

#include <vulkan/vulkan.h>

namespace KODI::RENDERING::VULKAN
{
struct VulkanQueueFamilyCandidate
{
  uint32_t index{};
  uint32_t queueCount{};
  VkQueueFlags flags{};
  bool waylandPresentSupported{};
};

enum class VulkanQueueSelectionStatus
{
  SUCCESS_COMBINED_GRAPHICS_PRESENT,
  SUCCESS_SPLIT_GRAPHICS_PRESENT,
  NO_GRAPHICS_QUEUE,
  NO_WAYLAND_PRESENT_QUEUE,
};

struct VulkanQueueSelection
{
  VulkanQueueSelectionStatus status{VulkanQueueSelectionStatus::NO_GRAPHICS_QUEUE};
  uint32_t graphicsFamily{};
  uint32_t presentFamily{};

  [[nodiscard]] bool Succeeded() const noexcept
  {
    return status == VulkanQueueSelectionStatus::SUCCESS_COMBINED_GRAPHICS_PRESENT ||
           status == VulkanQueueSelectionStatus::SUCCESS_SPLIT_GRAPHICS_PRESENT;
  }
};

[[nodiscard]] VulkanQueueSelection SelectQueueFamilies(
    const std::vector<VulkanQueueFamilyCandidate>& candidates);
} // namespace KODI::RENDERING::VULKAN
