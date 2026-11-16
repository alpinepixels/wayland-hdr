#pragma once

#include "VulkanOutputTransformContract.h"
#include "VulkanWaylandPresentationFormat.h"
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
  PQ_ALTERNATE_FORMAT_UNQUALIFIED,
  PQ_PACKED10_UNAVAILABLE,
  TRANSFER_DESTINATION_UNSUPPORTED,
  STALE_SURFACE,
  //! The WSI owns colour signalling (no pass-through, named HDR colour spaces offered). Kodi's
  //! activation requires its own image description, so this route fails closed for now.
  WSI_COLOR_MANAGED_UNQUALIFIED,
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

//! Whether VK_EXT_swapchain_colorspace was enabled on the instance that queried the surface.
//! UNKNOWN keeps the historical pass-through-only qualification.
enum class VulkanSwapchainColorSpaceExtension
{
  UNKNOWN,
  ABSENT,
  ENABLED,
};

struct VulkanWaylandSurfaceSnapshot
{
  uint64_t generation{0};
  VkSurfaceCapabilitiesKHR capabilities{};
  std::vector<VkSurfaceFormatKHR> formats;
  VulkanSwapchainColorSpaceExtension colorSpaceExtension{
      VulkanSwapchainColorSpaceExtension::UNKNOWN};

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

enum class VulkanWaylandWsiColorAuthorityStatus
{
  RESOLVED,
  //! No pass-through, and no capability set that establishes another authority.
  PASS_THROUGH_UNAVAILABLE,
  //! Reported colour spaces contradict the recorded extension state.
  INCONSISTENT_SURFACE_FACTS,
};

struct VulkanWaylandWsiColorAuthorityResolution
{
  VulkanWaylandWsiColorAuthorityStatus status{
      VulkanWaylandWsiColorAuthorityStatus::PASS_THROUGH_UNAVAILABLE};
  std::optional<VulkanWaylandWsiColorAuthority> authority;
};

//! Pure: select the surface's colour authority from observed WSI capability. One authority is
//! resolved per surface snapshot, so SDR and PQ realizations on the same surface always agree.
[[nodiscard]] VulkanWaylandWsiColorAuthorityResolution ResolveVulkanWaylandWsiColorAuthority(
    const VulkanWaylandSurfaceSnapshot& surface) noexcept;

enum class VulkanWaylandPqRepresentationCurrentness
{
  CURRENT,
  INVALID_REPRESENTATION,
  FORMAT_PAIR_DISAPPEARED,
  TRANSFER_DESTINATION_UNSUPPORTED,
  OPAQUE_COMPOSITE_UNSUPPORTED,
  EXTENT_CHANGED,
  IMAGE_COUNT_CHANGED,
  WSI_COLOR_AUTHORITY_CHANGED,
};

[[nodiscard]] VulkanWaylandOutputRealizationResult ResolveVulkanWaylandOutputRealization(
    const VulkanOutputTransformContract& contract,
    const VulkanWaylandSurfaceSnapshot& surface) noexcept;

//! Resolve the format-only portion for the already-qualified internal PQ contract.
//! It selects only A2B10G10R10 paired with the surface's Kodi-owned colour authority and never
//! attaches it.
[[nodiscard]] VulkanWaylandOutputRealizationResult ResolveVulkanWaylandPqOutputRealization(
    KODI::VIDEO::OutputColorRange range,
    uint8_t channelDepth,
    const GraphicsExecutionContextIdentity& executionContext,
    const VulkanWaylandSurfaceSnapshot& surface) noexcept;

[[nodiscard]] VulkanWaylandPresentationFormatContract MakeVulkanWaylandPresentationFormatContract(
    const VulkanWaylandOutputRealization& realization) noexcept;

[[nodiscard]] VulkanWaylandPqRepresentationCurrentness
ValidateVulkanWaylandPqRepresentationCurrentness(
    const VulkanWaylandPresentationRepresentation& representation,
    const VulkanWaylandSurfaceSnapshot& currentSurface) noexcept;
} // namespace KODI::RENDERING::VULKAN
