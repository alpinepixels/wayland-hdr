#pragma once

#include "VulkanOffscreenTarget.h"

namespace KODI::RENDERING::VULKAN
{
struct VulkanGuiWorkingTargetContract
{
  static constexpr VkFormat FORMAT = VK_FORMAT_R16G16B16A16_SFLOAT;
  static constexpr VkImageUsageFlags USAGE = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                              VK_IMAGE_USAGE_SAMPLED_BIT;
  static constexpr VkFormatFeatureFlags REQUIRED_FORMAT_FEATURES =
      VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT |
      VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
  static constexpr VkClearColorValue CLEAR{{0.0F, 0.0F, 0.0F, 0.0F}};

  [[nodiscard]] static bool Matches(const VulkanOffscreenTarget& target) noexcept
  {
    const auto* image = target.Image();
    return image && image->Format() == FORMAT && (image->Usage() & USAGE) == USAGE;
  }
};
} // namespace KODI::RENDERING::VULKAN
