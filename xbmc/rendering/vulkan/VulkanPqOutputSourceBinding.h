#pragma once

#include "VulkanCompositionTargetPool.h"

namespace KODI::RENDERING::VULKAN
{
struct VulkanPqOutputSourceBinding
{
  VkDescriptorSet set{};
  VulkanCompositionTargetIdentity source;
  VkImageView imageView{};
  VkImageLayout descriptorLayout{VK_IMAGE_LAYOUT_UNDEFINED};

  [[nodiscard]] bool IsValidFor(const VulkanCompositionTargetView& view) const noexcept
  {
    return set != VK_NULL_HANDLE && view.IsStructurallyValid() && source == view.identity &&
           imageView == view.imageView &&
           descriptorLayout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  }
};
} // namespace KODI::RENDERING::VULKAN
