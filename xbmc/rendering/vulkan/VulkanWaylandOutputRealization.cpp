#include "VulkanWaylandOutputRealization.h"

#include <array>
#include <cmath>
#include <span>

namespace KODI::RENDERING::VULKAN
{
namespace
{
using namespace KODI::VIDEO;

bool HasFormatAndPassThrough(const VulkanWaylandSurfaceSnapshot& surface, VkFormat format)
{
  for (const auto& candidate : surface.formats)
  {
    if (candidate.format == format && candidate.colorSpace == VK_COLOR_SPACE_PASS_THROUGH_EXT)
      return true;
  }
  return false;
}

bool HasFormat(const VulkanWaylandSurfaceSnapshot& surface, VkFormat format)
{
  for (const auto& candidate : surface.formats)
  {
    if (candidate.format == format)
      return true;
  }
  return false;
}

std::optional<VkFormat> SelectFormat(const VulkanWaylandSurfaceSnapshot& surface,
                                     std::span<const VkFormat> preferences,
                                     bool& passThroughMissing)
{
  passThroughMissing = false;
  for (const auto format : preferences)
  {
    if (HasFormatAndPassThrough(surface, format))
      return format;
    if (HasFormat(surface, format))
      passThroughMissing = true;
  }
  return std::nullopt;
}
} // namespace

VulkanWaylandOutputRealizationResult ResolveVulkanWaylandOutputRealization(
    const VulkanOutputTransformContract& contract,
    const VulkanWaylandSurfaceSnapshot& surface) noexcept
{
  VulkanWaylandOutputRealizationResult result;
  if (!contract.IsValid())
  {
    result.status = VulkanWaylandOutputRealizationStatus::INVALID_CONTRACT;
    return result;
  }
  if (!surface.IsValid() ||
      surface.generation != contract.generations.surfaceAdapterGeneration ||
      !HasVulkanSurfaceUsage(surface.capabilities, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT))
  {
    result.status = VulkanWaylandOutputRealizationStatus::SURFACE_FACTS_INVALID;
    return result;
  }

  if (contract.encoding == OutputEncoding::NATIVE_DOLBY_VISION)
  {
    result.status = VulkanWaylandOutputRealizationStatus::UNSUPPORTED_OUTPUT_ENCODING;
    return result;
  }
  if (contract.encoding == OutputEncoding::HLG_BT2020 ||
      contract.transfer == OutputColorTransfer::HLG)
  {
    result.status = VulkanWaylandOutputRealizationStatus::HLG_NUMERICAL_POLICY_UNRESOLVED;
    return result;
  }
  if (contract.channelDepth != 8 && contract.channelDepth != 10)
  {
    result.status = VulkanWaylandOutputRealizationStatus::UNSUPPORTED_CHANNEL_DEPTH;
    return result;
  }

  constexpr std::array packed10Preferences{
      VK_FORMAT_A2B10G10R10_UNORM_PACK32,
      VK_FORMAT_A2R10G10B10_UNORM_PACK32};
  constexpr std::array unorm8Preferences{
      VK_FORMAT_B8G8R8A8_UNORM,
      VK_FORMAT_R8G8B8A8_UNORM};

  const auto& preferences = contract.channelDepth == 10 ? packed10Preferences : unorm8Preferences;
  bool passThroughMissing{false};
  const auto selected = SelectFormat(surface, preferences, passThroughMissing);
  if (!selected)
  {
    result.status = passThroughMissing
                        ? VulkanWaylandOutputRealizationStatus::PASS_THROUGH_UNAVAILABLE
                        : VulkanWaylandOutputRealizationStatus::NO_COMPATIBLE_FORMAT;
    return result;
  }

  VulkanWaylandOutputRealization realization;
  realization.format = *selected;
  realization.colorSpace = VK_COLOR_SPACE_PASS_THROUGH_EXT;
  realization.storagePrecision = contract.channelDepth == 10
                                     ? VulkanWaylandStoragePrecision::PACKED_UNORM10
                                     : VulkanWaylandStoragePrecision::UNORM8;
  realization.channelDepth = contract.channelDepth;
  realization.surfaceEncoding = contract.surfaceEncoding;
  realization.primaries = contract.primaries;
  realization.transfer = contract.transfer;
  realization.range = contract.range;
  realization.sdrReferenceWhiteNits = contract.sdrReferenceWhiteNits;
  realization.minimumLuminanceNits = contract.minimumLuminanceNits;
  realization.peakLuminanceNits = contract.peakLuminanceNits;
  realization.luminanceSource = contract.luminanceSource;
  realization.executionContext = contract.inputExecutionContext;
  realization.generations = contract.generations;
  result.status = VulkanWaylandOutputRealizationStatus::VALID;
  result.realization = std::move(realization);
  return result;
}
} // namespace KODI::RENDERING::VULKAN
