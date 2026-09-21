#pragma once

#include "VulkanOutputTransformContract.h"
#include "VulkanWaylandSurfaceFacts.h"

#include <cstdint>
#include <optional>
#include <vector>

namespace KODI::RENDERING::VULKAN
{
struct VulkanWaylandSurfaceFactsNativeApi
{
  PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR getCapabilities{
      vkGetPhysicalDeviceSurfaceCapabilitiesKHR};
  PFN_vkGetPhysicalDeviceSurfaceFormatsKHR getFormats{vkGetPhysicalDeviceSurfaceFormatsKHR};
};

enum class VulkanWaylandOutputRealizationStatus
{
  VALID,
  INVALID_CONTRACT,
  SURFACE_FACTS_INVALID,
  PASS_THROUGH_UNAVAILABLE,
  NO_COMPATIBLE_FORMAT,
  UNSUPPORTED_OUTPUT_ENCODING,
  UNSUPPORTED_CHANNEL_DEPTH,
  HLG_NUMERICAL_POLICY_UNRESOLVED,
};

enum class VulkanWaylandStoragePrecision
{
  UNORM8,
  PACKED_UNORM10,
};

enum class VulkanWaylandTransferOwner
{
  O1B2_EXPLICIT,
};

enum class VulkanWaylandRangeOwner
{
  O1B2_EXPLICIT,
};

enum class VulkanWaylandQuantisationOwner
{
  VULKAN_UNORM_ATTACHMENT,
};

enum class VulkanWaylandDitherPolicy
{
  REQUIRED_OR_ELIGIBLE,
};

enum class VulkanWaylandSemanticAuthority
{
  KODI_WAYLAND_IMAGE_DESCRIPTION,
};

enum class VulkanWaylandWsiColorAuthority
{
  PASS_THROUGH_NONE,
};

struct VulkanWaylandSurfaceSnapshot
{
  uint64_t generation{0};
  VkSurfaceCapabilitiesKHR capabilities{};
  std::vector<VkSurfaceFormatKHR> formats;

  [[nodiscard]] bool IsValid() const noexcept
  {
    return generation != 0 && !formats.empty();
  }
};

struct VulkanWaylandOutputRealization
{
  VkFormat format{VK_FORMAT_UNDEFINED};
  VkColorSpaceKHR colorSpace{VK_COLOR_SPACE_MAX_ENUM_KHR};
  VulkanWaylandStoragePrecision storagePrecision{VulkanWaylandStoragePrecision::UNORM8};
  uint8_t channelDepth{0};
  KODI::VIDEO::OutputSurfaceEncoding surfaceEncoding{
      KODI::VIDEO::OutputSurfaceEncoding::SDR};
  KODI::VIDEO::OutputColorPrimaries primaries{KODI::VIDEO::OutputColorPrimaries::BT709};
  KODI::VIDEO::OutputColorTransfer transfer{KODI::VIDEO::OutputColorTransfer::SDR};
  KODI::VIDEO::OutputColorRange range{KODI::VIDEO::OutputColorRange::FULL};
  float sdrReferenceWhiteNits{0.0F};
  std::optional<float> minimumLuminanceNits;
  std::optional<float> peakLuminanceNits;
  KODI::VIDEO::HdrOutputLuminanceSource luminanceSource{
      KODI::VIDEO::HdrOutputLuminanceSource::NONE};
  GraphicsExecutionContextIdentity executionContext;
  KODI::VIDEO::VideoOutputContractGenerations generations;
  VulkanWaylandTransferOwner transferOwner{VulkanWaylandTransferOwner::O1B2_EXPLICIT};
  VulkanWaylandRangeOwner rangeOwner{VulkanWaylandRangeOwner::O1B2_EXPLICIT};
  VulkanWaylandQuantisationOwner quantisationOwner{
      VulkanWaylandQuantisationOwner::VULKAN_UNORM_ATTACHMENT};
  VulkanWaylandDitherPolicy ditherPolicy{
      VulkanWaylandDitherPolicy::REQUIRED_OR_ELIGIBLE};
  VulkanWaylandSemanticAuthority semanticAuthority{
      VulkanWaylandSemanticAuthority::KODI_WAYLAND_IMAGE_DESCRIPTION};
  VulkanWaylandWsiColorAuthority wsiColorAuthority{
      VulkanWaylandWsiColorAuthority::PASS_THROUGH_NONE};
  bool explicitTransfer{true};
  bool explicitRange{true};
  bool opaqueAlpha{true};

  friend bool operator==(const VulkanWaylandOutputRealization&,
                         const VulkanWaylandOutputRealization&) = default;
};

struct VulkanWaylandOutputRealizationResult
{
  VulkanWaylandOutputRealizationStatus status{
      VulkanWaylandOutputRealizationStatus::INVALID_CONTRACT};
  std::optional<VulkanWaylandOutputRealization> realization;

  [[nodiscard]] bool IsValid() const noexcept
  {
    return status == VulkanWaylandOutputRealizationStatus::VALID && realization.has_value();
  }
};

[[nodiscard]] VulkanWaylandOutputRealizationResult ResolveVulkanWaylandOutputRealization(
    const VulkanOutputTransformContract& contract,
    const VulkanWaylandSurfaceSnapshot& surface) noexcept;
} // namespace KODI::RENDERING::VULKAN
