#include "VulkanQueueSelection.h"

#include <algorithm>

namespace KODI::RENDERING::VULKAN
{
VulkanQueueSelection SelectQueueFamilies(const std::vector<VulkanQueueFamilyCandidate>& candidates)
{
  VulkanQueueSelection result;
  std::vector<const VulkanQueueFamilyCandidate*> valid;
  for (const auto& candidate : candidates)
  {
    if (candidate.queueCount != 0)
      valid.push_back(&candidate);
  }

  const auto combined = std::min_element(
      valid.begin(), valid.end(), [](const auto* lhs, const auto* rhs) {
        const bool lhsCombined = (lhs->flags & VK_QUEUE_GRAPHICS_BIT) && lhs->waylandPresentSupported;
        const bool rhsCombined = (rhs->flags & VK_QUEUE_GRAPHICS_BIT) && rhs->waylandPresentSupported;
        if (lhsCombined != rhsCombined)
          return lhsCombined > rhsCombined;
        return lhs->index < rhs->index;
      });
  if (combined != valid.end() && ((*combined)->flags & VK_QUEUE_GRAPHICS_BIT) &&
      (*combined)->waylandPresentSupported)
  {
    result.status = VulkanQueueSelectionStatus::SUCCESS_COMBINED_GRAPHICS_PRESENT;
    result.graphicsFamily = (*combined)->index;
    result.presentFamily = (*combined)->index;
    return result;
  }

  const auto graphics = std::min_element(valid.begin(), valid.end(), [](const auto* lhs, const auto* rhs) {
    const bool lhsGraphics = lhs->flags & VK_QUEUE_GRAPHICS_BIT;
    const bool rhsGraphics = rhs->flags & VK_QUEUE_GRAPHICS_BIT;
    if (lhsGraphics != rhsGraphics)
      return lhsGraphics > rhsGraphics;
    return lhs->index < rhs->index;
  });
  if (graphics == valid.end() || !((*graphics)->flags & VK_QUEUE_GRAPHICS_BIT))
  {
    result.status = VulkanQueueSelectionStatus::NO_GRAPHICS_QUEUE;
    return result;
  }
  const auto present = std::min_element(valid.begin(), valid.end(), [](const auto* lhs, const auto* rhs) {
    if (lhs->waylandPresentSupported != rhs->waylandPresentSupported)
      return lhs->waylandPresentSupported > rhs->waylandPresentSupported;
    return lhs->index < rhs->index;
  });
  if (present == valid.end() || !(*present)->waylandPresentSupported)
  {
    result.status = VulkanQueueSelectionStatus::NO_WAYLAND_PRESENT_QUEUE;
    return result;
  }
  result.status = VulkanQueueSelectionStatus::SUCCESS_SPLIT_GRAPHICS_PRESENT;
  result.graphicsFamily = (*graphics)->index;
  result.presentFamily = (*present)->index;
  return result;
}
} // namespace KODI::RENDERING::VULKAN
