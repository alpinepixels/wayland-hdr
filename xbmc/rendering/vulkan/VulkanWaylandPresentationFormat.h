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
  //! Not inferred from the surface alone. The exact Stage 2C.1 Gamescope authority
  //! candidate must be revalidated by the owner before a native PQ presentation
  //! representation can be prepared. Never selected by the ordinary resolver.
  GAMESCOPE_HDR10_PQ,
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
    case VulkanWaylandWsiColorAuthority::GAMESCOPE_HDR10_PQ:
      return std::nullopt;
  }
  return std::nullopt;
}

// Copy remains a valid operation on every swapchain. The joined renderer's current
// libplacebo target validation also requires a renderable and sampleable texture.
inline constexpr VkImageUsageFlags VULKAN_WAYLAND_COPY_IMAGE_USAGE =
    VK_IMAGE_USAGE_TRANSFER_DST_BIT;
inline constexpr VkImageUsageFlags VULKAN_WAYLAND_RENDERABLE_IMAGE_USAGE =
    VULKAN_WAYLAND_COPY_IMAGE_USAGE | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
    VK_IMAGE_USAGE_SAMPLED_BIT;

enum class VulkanWaylandPresentationSignal
{
  SDR,
  PQ,
  SDR_LINEAR,
  HDR_LINEAR,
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
  VkImageUsageFlags requiredImageUsage{VULKAN_WAYLAND_COPY_IMAGE_USAGE};
  bool alphaOpaque{true};
  bool requireOpaqueComposite{};
  VulkanWaylandWsiColorAuthority wsiColorAuthority{
      VulkanWaylandWsiColorAuthority::PASS_THROUGH_NONE};

  [[nodiscard]] bool IsValidFor(VkFormat format, VkColorSpaceKHR colorSpace) const noexcept
  {
    // A named PQ pairing is legal only for the explicitly qualified Gamescope
    // WSI route. In particular, WSI_MANAGED remains unqualified, even if it
    // happens to enumerate HDR10. The caller must additionally hold and
    // revalidate its exact output/connection/runtime candidate at commit time.
    const bool gamescopePq = wsiColorAuthority == VulkanWaylandWsiColorAuthority::GAMESCOPE_HDR10_PQ;
    const auto pairedColorSpace = KodiOwnedVulkanWaylandColorSpace(wsiColorAuthority);
    const bool validUsage = requiredImageUsage == VULKAN_WAYLAND_COPY_IMAGE_USAGE ||
        ((signal == VulkanWaylandPresentationSignal::SDR_LINEAR ||
          signal == VulkanWaylandPresentationSignal::HDR_LINEAR ||
          (signal == VulkanWaylandPresentationSignal::PQ && !gamescopePq &&
           range == KODI::VIDEO::OutputColorRange::FULL)) &&
         requiredImageUsage == VULKAN_WAYLAND_RENDERABLE_IMAGE_USAGE);
    if ((!gamescopePq && (!pairedColorSpace || colorSpace != *pairedColorSpace)) ||
        (gamescopePq && colorSpace != VK_COLOR_SPACE_HDR10_ST2084_EXT) ||
        !alphaOpaque || !validUsage ||
        (gamescopePq && signal != VulkanWaylandPresentationSignal::PQ))
      return false;

    // Logical HDR remains PQ; the physical transfer is carried by the
    // explicit presentation signal and must match the attached description.
    if (signal == VulkanWaylandPresentationSignal::HDR_LINEAR)
    {
      return wsiColorAuthority == VulkanWaylandWsiColorAuthority::PASS_THROUGH_NONE &&
             surfaceEncoding == KODI::VIDEO::OutputSurfaceEncoding::PQ &&
             primaries == KODI::VIDEO::OutputColorPrimaries::BT2020 &&
             transfer == KODI::VIDEO::OutputColorTransfer::PQ && channelDepth == 16 &&
             range == KODI::VIDEO::OutputColorRange::FULL &&
             format == VK_FORMAT_R16G16B16A16_SFLOAT && requireOpaqueComposite;
    }

    if (signal == VulkanWaylandPresentationSignal::SDR_LINEAR)
    {
      return wsiColorAuthority == VulkanWaylandWsiColorAuthority::PASS_THROUGH_NONE &&
             surfaceEncoding == KODI::VIDEO::OutputSurfaceEncoding::SDR &&
             primaries == KODI::VIDEO::OutputColorPrimaries::BT709 &&
             transfer == KODI::VIDEO::OutputColorTransfer::SDR && channelDepth == 16 &&
             range == KODI::VIDEO::OutputColorRange::FULL &&
             format == VK_FORMAT_R16G16B16A16_SFLOAT && requireOpaqueComposite;
    }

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

  //! Native HDR direct writes require a full-range Kodi-owned signal.
  [[nodiscard]] bool IsDirectHdrStorage(VkFormat format, VkColorSpaceKHR colorSpace) const noexcept
  {
    return (signal == VulkanWaylandPresentationSignal::HDR_LINEAR ||
            signal == VulkanWaylandPresentationSignal::PQ) &&
           wsiColorAuthority != VulkanWaylandWsiColorAuthority::GAMESCOPE_HDR10_PQ &&
           range == KODI::VIDEO::OutputColorRange::FULL && IsValidFor(format, colorSpace);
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
