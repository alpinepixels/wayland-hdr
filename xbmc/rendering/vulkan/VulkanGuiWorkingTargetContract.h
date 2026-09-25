#pragma once

#include "VulkanOffscreenTarget.h"
#include "cores/VideoPlayer/VideoSignalEnvelope.h"

namespace KODI::RENDERING::VULKAN
{
struct VulkanGuiWorkingTargetContract
{
  static constexpr VkFormat FORMAT = VK_FORMAT_R16G16B16A16_SFLOAT;
  static constexpr VkImageUsageFlags USAGE =
      VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
  // Diagnostic capability on the actual GUI target; rendering semantics are unchanged.
  static constexpr VkImageUsageFlags PIXEL_PROBE_USAGE = USAGE | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
  static constexpr VkFormatFeatureFlags REQUIRED_FORMAT_FEATURES =
      VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT |
      VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
  static constexpr VkFormatFeatureFlags PIXEL_PROBE_REQUIRED_FORMAT_FEATURES =
      REQUIRED_FORMAT_FEATURES | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT;
  static constexpr VkClearColorValue CLEAR{{0.0F, 0.0F, 0.0F, 0.0F}};

  [[nodiscard]] static constexpr KODI::VIDEO::LinearSignalEnvelope SignalEnvelope(
      uint64_t targetGeneration)
  {
    if (targetGeneration == 0)
      return KODI::VIDEO::LinearSignalEnvelope::Unknown();
    return KODI::VIDEO::LinearSignalEnvelope::Proven(
        {KODI::VIDEO::GuiColorModel::RGB, KODI::VIDEO::GuiColorPrimaries::BT709,
         KODI::VIDEO::GuiColorTransfer::LINEAR,
         KODI::VIDEO::GuiColorDomainQualification::QUALIFIED},
        0.0F, 1.0F, 203.0F,
        KODI::VIDEO::LinearSignalEnvelopeProvenance::PROVEN_BY_PRODUCER_CONTRACT, targetGeneration);
  }

  [[nodiscard]] static bool Matches(const VulkanOffscreenTarget& target) noexcept
  {
    const auto* image = target.Image();
    return image && image->Format() == FORMAT && (image->Usage() & USAGE) == USAGE;
  }
};
} // namespace KODI::RENDERING::VULKAN
