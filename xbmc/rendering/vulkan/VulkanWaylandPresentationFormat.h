#pragma once

#include "cores/VideoPlayer/VideoColorPolicy.h"
#include "cores/VideoPlayer/VideoOutputSemanticTypes.h"

#include <cstdint>
#include <optional>
#include <vulkan/vulkan.h>

namespace KODI::RENDERING::VULKAN
{
//! Who carries colour signalling for the Wayland surface, resolved from observed WSI capability
//! (never from vendor identity). Kodi's ColorManager image description is the sole colour
//! authority for the two Kodi-owned variants; the WSI must not describe the surface.
enum class VulkanWaylandWsiColorAuthority
{
  //! VK_EXT_swapchain_colorspace offers VK_COLOR_SPACE_PASS_THROUGH_EXT: the WSI explicitly
  //! leaves colour to the application (Mesa with Wayland colour management).
  PASS_THROUGH_NONE,
  //! VK_EXT_swapchain_colorspace is not enabled, so SRGB_NONLINEAR is the only colour space and
  //! the application has no way to ask the WSI for colour signalling. Kodi never enables
  //! VK_EXT_hdr_metadata, so the WSI has no reason to describe the surface either.
  SRGB_UNMANAGED_NONE,
  //! The WSI offers named HDR colour spaces (e.g. HDR10_ST2084) but no pass-through: colour is
  //! signalled by the WSI itself (a Gamescope-style layer). Kodi must not attach its own image
  //! description; this route is recognised but not yet qualified for activation.
  WSI_MANAGED,
};

//! The swapchain colour space a Kodi-owned authority pairs with, or none when the WSI owns colour.
[[nodiscard]] constexpr std::optional<VkColorSpaceKHR> KodiOwnedVulkanWaylandColorSpace(
    VulkanWaylandWsiColorAuthority authority) noexcept
{
  switch (authority)
  {
    case VulkanWaylandWsiColorAuthority::PASS_THROUGH_NONE:
      return VK_COLOR_SPACE_PASS_THROUGH_EXT;
    case VulkanWaylandWsiColorAuthority::SRGB_UNMANAGED_NONE:
      return VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    case VulkanWaylandWsiColorAuthority::WSI_MANAGED:
      return std::nullopt;
  }
  return std::nullopt;
}

enum class VulkanWaylandPresentationSignal
{
  SDR,
  PQ,
};

//! Typed signal/format pairing required before a Vulkan swapchain may be used by a renderer.
//! The Vulkan colour space is only the WSI pairing selected by wsiColorAuthority; the signal
//! semantics come from these fields and Kodi's image description.
struct VulkanWaylandPresentationFormatContract
{
  VulkanWaylandPresentationSignal signal{VulkanWaylandPresentationSignal::SDR};
  KODI::VIDEO::OutputSurfaceEncoding surfaceEncoding{KODI::VIDEO::OutputSurfaceEncoding::SDR};
  KODI::VIDEO::OutputColorPrimaries primaries{KODI::VIDEO::OutputColorPrimaries::BT709};
  KODI::VIDEO::OutputColorTransfer transfer{KODI::VIDEO::OutputColorTransfer::SDR};
  KODI::VIDEO::OutputColorRange range{KODI::VIDEO::OutputColorRange::FULL};
  uint8_t channelDepth{8};
  VkImageUsageFlags requiredImageUsage{VK_IMAGE_USAGE_TRANSFER_DST_BIT};
  bool alphaOpaque{true};
  bool requireOpaqueComposite{};
  VulkanWaylandWsiColorAuthority wsiColorAuthority{
      VulkanWaylandWsiColorAuthority::PASS_THROUGH_NONE};

  [[nodiscard]] bool IsValidFor(VkFormat format, VkColorSpaceKHR colorSpace) const noexcept
  {
    const auto pairedColorSpace = KodiOwnedVulkanWaylandColorSpace(wsiColorAuthority);
    if (!pairedColorSpace || colorSpace != *pairedColorSpace || !alphaOpaque ||
        requiredImageUsage != VK_IMAGE_USAGE_TRANSFER_DST_BIT)
      return false;

    if (signal == VulkanWaylandPresentationSignal::SDR)
    {
      return surfaceEncoding == KODI::VIDEO::OutputSurfaceEncoding::SDR &&
             primaries == KODI::VIDEO::OutputColorPrimaries::BT709 &&
             transfer == KODI::VIDEO::OutputColorTransfer::SDR && channelDepth == 8 &&
             (range == KODI::VIDEO::OutputColorRange::FULL ||
              range == KODI::VIDEO::OutputColorRange::LIMITED) &&
             (format == VK_FORMAT_B8G8R8A8_UNORM || format == VK_FORMAT_R8G8B8A8_UNORM) &&
             !requireOpaqueComposite;
    }

    return signal == VulkanWaylandPresentationSignal::PQ &&
           surfaceEncoding == KODI::VIDEO::OutputSurfaceEncoding::PQ &&
           primaries == KODI::VIDEO::OutputColorPrimaries::BT2020 &&
           transfer == KODI::VIDEO::OutputColorTransfer::PQ && channelDepth == 10 &&
           (range == KODI::VIDEO::OutputColorRange::FULL ||
            range == KODI::VIDEO::OutputColorRange::LIMITED) &&
           format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 && requireOpaqueComposite;
  }

  friend bool operator==(const VulkanWaylandPresentationFormatContract&,
                         const VulkanWaylandPresentationFormatContract&) = default;
};

//! Candidate-local, immutable WSI creation parameters. Runtime owners retain surface, drawable,
//! device/queue, policy and image-description identities separately; this value captures only
//! the exact physical presentation representation derived for those authorities.
struct VulkanWaylandPresentationRepresentation
{
  VulkanWaylandPresentationFormatContract signal;
  VkFormat format{VK_FORMAT_UNDEFINED};
  VkColorSpaceKHR colorSpace{VK_COLOR_SPACE_MAX_ENUM_KHR};
  VkExtent2D extent{};
  VkImageUsageFlags imageUsage{};
  uint32_t imageCount{};
  VkCompositeAlphaFlagBitsKHR compositeAlpha{VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return signal.IsValidFor(format, colorSpace) && extent.width != 0 && extent.height != 0 &&
           imageUsage == signal.requiredImageUsage && imageCount != 0 &&
           (!signal.requireOpaqueComposite ||
            compositeAlpha == VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR);
  }

  friend bool operator==(const VulkanWaylandPresentationRepresentation& lhs,
                         const VulkanWaylandPresentationRepresentation& rhs) noexcept
  {
    return lhs.signal == rhs.signal && lhs.format == rhs.format &&
           lhs.colorSpace == rhs.colorSpace && lhs.extent.width == rhs.extent.width &&
           lhs.extent.height == rhs.extent.height && lhs.imageUsage == rhs.imageUsage &&
           lhs.imageCount == rhs.imageCount && lhs.compositeAlpha == rhs.compositeAlpha;
  }
};
} // namespace KODI::RENDERING::VULKAN
