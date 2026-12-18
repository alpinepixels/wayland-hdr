#include "rendering/vulkan/wayland/VulkanWaylandOutputRealization.h"

#include "rendering/vulkan/VulkanWaylandSwapchain.h"

#include <array>
#include <cmath>
#include <span>

namespace KODI::RENDERING::VULKAN
{
namespace
{
using namespace KODI::VIDEO;

bool HasFormatWithColorSpace(const VulkanWaylandSurfaceSnapshot& surface,
                             VkFormat format,
                             VkColorSpaceKHR colorSpace)
{
  for (const auto& candidate : surface.formats)
  {
    if (candidate.format == format && candidate.colorSpace == colorSpace)
      return true;
  }
  return false;
}

bool HasColorSpace(const VulkanWaylandSurfaceSnapshot& surface, VkColorSpaceKHR colorSpace)
{
  for (const auto& candidate : surface.formats)
  {
    if (candidate.colorSpace == colorSpace)
      return true;
  }
  return false;
}

//! Map an authority resolution onto the realization status vocabulary. Returns nullopt when the
//! authority is Kodi-owned and realization may proceed with its paired colour space.
std::optional<VulkanWaylandOutputRealizationStatus> AuthorityRejection(
    const VulkanWaylandWsiColorAuthorityResolution& resolution)
{
  switch (resolution.status)
  {
    case VulkanWaylandWsiColorAuthorityStatus::INCONSISTENT_SURFACE_FACTS:
      return VulkanWaylandOutputRealizationStatus::SURFACE_FACTS_INVALID;
    case VulkanWaylandWsiColorAuthorityStatus::PASS_THROUGH_UNAVAILABLE:
      return VulkanWaylandOutputRealizationStatus::PASS_THROUGH_UNAVAILABLE;
    case VulkanWaylandWsiColorAuthorityStatus::RESOLVED:
      break;
  }
  if (!resolution.authority || !KodiOwnedVulkanWaylandColorSpace(*resolution.authority))
    return VulkanWaylandOutputRealizationStatus::WSI_COLOR_MANAGED_UNQUALIFIED;
  return std::nullopt;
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

bool HasEightBitFormat(const VulkanWaylandSurfaceSnapshot& surface)
{
  return HasFormat(surface, VK_FORMAT_B8G8R8A8_UNORM) ||
         HasFormat(surface, VK_FORMAT_R8G8B8A8_UNORM);
}

bool IsGuiOnlySdrContract(const VulkanOutputTransformContract& contract) noexcept
{
  return contract.runtimeOutputRequest && contract.runtimeOutputRequest->IsValid() &&
         contract.runtimeOutputRequest->domain == KODI::WINDOWING::RuntimeOutputDomain::SDR &&
         contract.runtimeOutputRequest->participants ==
             KODI::WINDOWING::RuntimeOutputParticipants::GUI_ONLY &&
         !contract.videoProvenance && contract.IsValid() &&
         contract.surfaceEncoding == OutputSurfaceEncoding::SDR &&
         contract.primaries == OutputColorPrimaries::BT709 &&
         contract.transfer == OutputColorTransfer::SDR &&
         contract.encoding == OutputEncoding::SDR_BT709 &&
         (contract.channelDepth == 8 ||
          contract.MatchesSdrOutputFormat(VK_FORMAT_R16G16B16A16_SFLOAT)) &&
         contract.inputMode == VulkanCompositionWorkingMode::SDR_LINEAR_BT709 &&
         contract.targetFormat == VideoRenderTargetFormat::RGBA16_FLOAT_OR_BETTER &&
         !contract.minimumLuminanceNits && !contract.peakLuminanceNits &&
         contract.luminanceSource == HdrOutputLuminanceSource::NONE;
}

bool IsNativeSdrVideoContract(const VulkanOutputTransformContract& contract) noexcept
{
  if (!contract.nativeSdrVideoPreparation)
    return false;
  const auto& output = contract.nativeSdrVideoPreparation->presentationIdentity.output;
  return contract.runtimeOutputRequest && contract.runtimeOutputRequest->IsValid() &&
         contract.runtimeOutputRequest->domain == KODI::WINDOWING::RuntimeOutputDomain::SDR &&
         contract.runtimeOutputRequest->participants ==
             KODI::WINDOWING::RuntimeOutputParticipants::VIDEO_GUI &&
         !contract.videoProvenance && contract.nativeSdrVideoPreparation &&
         contract.nativeSdrVideoPreparation->IsValid() && contract.IsValid() &&
         output.surfaceEncoding == contract.surfaceEncoding &&
         output.primaries == contract.primaries && output.transfer == contract.transfer &&
         output.range == contract.range && output.targetEncoding == contract.encoding &&
         contract.surfaceEncoding == OutputSurfaceEncoding::SDR &&
         contract.primaries == OutputColorPrimaries::BT709 &&
         contract.transfer == OutputColorTransfer::SDR &&
         contract.encoding == OutputEncoding::SDR_BT709 &&
         (contract.channelDepth == 8 ||
          contract.MatchesSdrOutputFormat(VK_FORMAT_R16G16B16A16_SFLOAT)) &&
         contract.inputMode == VulkanCompositionWorkingMode::SDR_LINEAR_BT709 &&
         contract.targetFormat == VideoRenderTargetFormat::RGBA16_FLOAT_OR_BETTER &&
         !contract.minimumLuminanceNits && !contract.peakLuminanceNits &&
         contract.luminanceSource == HdrOutputLuminanceSource::NONE;
}

std::optional<VkFormat> SelectFormat(const VulkanWaylandSurfaceSnapshot& surface,
                                     std::span<const VkFormat> preferences,
                                     VkColorSpaceKHR colorSpace,
                                     bool& pairMissing)
{
  pairMissing = false;
  for (const auto format : preferences)
  {
    if (HasFormatWithColorSpace(surface, format, colorSpace))
      return format;
    if (HasFormat(surface, format))
      pairMissing = true;
  }
  return std::nullopt;
}
} // namespace

VulkanWaylandNamedPqTransportObservation ObserveVulkanWaylandNamedPqTransport(
    const VulkanWaylandSurfaceSnapshot& surface) noexcept
{
  VulkanWaylandNamedPqTransportObservation result;
  if (!surface.IsValid())
    return result;
  if (surface.colorSpaceExtension != VulkanSwapchainColorSpaceExtension::ENABLED)
  {
    result.status = VulkanWaylandNamedPqTransportStatus::COLORSPACE_EXTENSION_UNAVAILABLE;
    return result;
  }
  if (!HasFormatWithColorSpace(surface, VK_FORMAT_A2B10G10R10_UNORM_PACK32,
                               VK_COLOR_SPACE_HDR10_ST2084_EXT))
  {
    result.status = VulkanWaylandNamedPqTransportStatus::HDR10_PAIR_UNAVAILABLE;
    return result;
  }
  if (!HasVulkanSurfaceUsage(surface.capabilities, VK_IMAGE_USAGE_TRANSFER_DST_BIT))
  {
    result.status = VulkanWaylandNamedPqTransportStatus::TRANSFER_DESTINATION_UNSUPPORTED;
    return result;
  }
  if ((surface.capabilities.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR) == 0)
  {
    result.status = VulkanWaylandNamedPqTransportStatus::OPAQUE_COMPOSITE_UNSUPPORTED;
    return result;
  }
  result.status = VulkanWaylandNamedPqTransportStatus::VALID;
  result.surfaceGeneration = surface.generation;
  result.format = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
  result.colorSpace = VK_COLOR_SPACE_HDR10_ST2084_EXT;
  return result;
}

bool IsVulkanWaylandNamedPqTransportCurrent(
    const VulkanWaylandNamedPqTransportObservation& observed,
    const VulkanWaylandSurfaceSnapshot& current) noexcept
{
  if (!observed.IsValid() || !current.IsValid() ||
      observed.surfaceGeneration != current.generation)
    return false;
  const auto refreshed = ObserveVulkanWaylandNamedPqTransport(current);
  return refreshed.IsValid() && refreshed.surfaceGeneration == observed.surfaceGeneration &&
         refreshed.format == observed.format && refreshed.colorSpace == observed.colorSpace;
}


VulkanGamescopePqAuthorityDecision ResolveVulkanGamescopePqAuthorityCandidate(
    const VulkanWaylandSurfaceSnapshot& surface,
    const VulkanGamescopePqTargetIdentity& target,
    const VulkanGamescopeHdrControlSnapshot& control) noexcept
{
  VulkanGamescopePqAuthorityDecision result;
  if (!target.IsValid())
    return result;
  if (!control.bound || control.globalName == 0 || control.bindingGeneration == 0)
  {
    result.status = VulkanGamescopePqAuthorityStatus::CONTROL_NOT_BOUND;
    return result;
  }
  if (!control.IsLive())
  {
    result.status = VulkanGamescopePqAuthorityStatus::CONTROL_REPORT_UNAVAILABLE;
    return result;
  }
  if (control.connectionGeneration != target.connectionGeneration)
  {
    result.status = VulkanGamescopePqAuthorityStatus::CONTROL_CONNECTION_MISMATCH;
    return result;
  }
  if (control.outputGeneration != target.outputGeneration)
  {
    result.status = VulkanGamescopePqAuthorityStatus::CONTROL_OUTPUT_MISMATCH;
    return result;
  }
  if (!control.hdrSupported)
  {
    result.status = VulkanGamescopePqAuthorityStatus::HDR_NOT_SUPPORTED;
    return result;
  }
  if (!control.waylandColorAuthorityKnown)
  {
    result.status = VulkanGamescopePqAuthorityStatus::WAYLAND_COLOR_AUTHORITY_UNDETERMINED;
    return result;
  }
  if (control.waylandColorAuthorityAvailable)
  {
    result.status = VulkanGamescopePqAuthorityStatus::WAYLAND_COLOR_AUTHORITY_PREFERRED;
    return result;
  }
  const auto transport = ObserveVulkanWaylandNamedPqTransport(surface);
  if (!transport.IsValid())
  {
    result.status = VulkanGamescopePqAuthorityStatus::NAMED_PQ_TRANSPORT_UNAVAILABLE;
    return result;
  }
  result.status = VulkanGamescopePqAuthorityStatus::QUALIFIED_CANDIDATE;
  result.candidate = VulkanGamescopePqAuthorityCandidate{target, control, transport};
  return result;
}

bool IsVulkanGamescopePqAuthorityCandidateCurrent(
    const VulkanGamescopePqAuthorityCandidate& candidate,
    const VulkanWaylandSurfaceSnapshot& currentSurface,
    const VulkanGamescopePqTargetIdentity& currentTarget,
    const VulkanGamescopeHdrControlSnapshot& currentControl) noexcept
{
  if (!candidate.IsValid() || candidate.target != currentTarget ||
      candidate.control != currentControl ||
      !IsVulkanWaylandNamedPqTransportCurrent(candidate.transport, currentSurface))
    return false;
  const auto resolved =
      ResolveVulkanGamescopePqAuthorityCandidate(currentSurface, currentTarget, currentControl);
  return resolved.Qualified() && *resolved.candidate == candidate;
}

VulkanWaylandWsiColorAuthorityResolution ResolveVulkanWaylandWsiColorAuthority(
    const VulkanWaylandSurfaceSnapshot& surface) noexcept
{
  VulkanWaylandWsiColorAuthorityResolution result;
  if (!surface.IsValid())
  {
    result.status = VulkanWaylandWsiColorAuthorityStatus::INCONSISTENT_SURFACE_FACTS;
    return result;
  }
  bool onlySrgbNonlinear = true;
  for (const auto& candidate : surface.formats)
    onlySrgbNonlinear = onlySrgbNonlinear &&
                        candidate.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
  const bool passThrough = HasColorSpace(surface, VK_COLOR_SPACE_PASS_THROUGH_EXT);

  switch (surface.colorSpaceExtension)
  {
    case VulkanSwapchainColorSpaceExtension::ABSENT:
      // An observed pass-through pairing is trusted as before. Otherwise, without the extension,
      // the WSI may only report SRGB_NONLINEAR; any other colour space means the recorded
      // extension state does not describe the instance that produced these facts.
      if (passThrough)
      {
        result.status = VulkanWaylandWsiColorAuthorityStatus::RESOLVED;
        result.authority = VulkanWaylandWsiColorAuthority::PASS_THROUGH_NONE;
        return result;
      }
      if (!onlySrgbNonlinear)
      {
        result.status = VulkanWaylandWsiColorAuthorityStatus::INCONSISTENT_SURFACE_FACTS;
        return result;
      }
      result.status = VulkanWaylandWsiColorAuthorityStatus::RESOLVED;
      result.authority = VulkanWaylandWsiColorAuthority::SRGB_UNMANAGED_NONE;
      return result;
    case VulkanSwapchainColorSpaceExtension::ENABLED:
      if (passThrough)
      {
        result.status = VulkanWaylandWsiColorAuthorityStatus::RESOLVED;
        result.authority = VulkanWaylandWsiColorAuthority::PASS_THROUGH_NONE;
        return result;
      }
      if (HasColorSpace(surface, VK_COLOR_SPACE_HDR10_ST2084_EXT))
      {
        result.status = VulkanWaylandWsiColorAuthorityStatus::RESOLVED;
        result.authority = VulkanWaylandWsiColorAuthority::WSI_MANAGED;
        return result;
      }
      // Extension enabled but neither pass-through nor WSI HDR signalling: the WSI cannot carry
      // Kodi's colour semantics (e.g. a compositor without colour management).
      result.status = VulkanWaylandWsiColorAuthorityStatus::PASS_THROUGH_UNAVAILABLE;
      return result;
    case VulkanSwapchainColorSpaceExtension::UNKNOWN:
      break;
  }
  // Historical qualification: only an observed pass-through pairing is trusted.
  if (passThrough)
  {
    result.status = VulkanWaylandWsiColorAuthorityStatus::RESOLVED;
    result.authority = VulkanWaylandWsiColorAuthority::PASS_THROUGH_NONE;
  }
  return result;
}

VulkanWaylandOutputRealizationResult ResolveVulkanWaylandOutputRealization(
    const VulkanOutputTransformContract& contract,
    const VulkanWaylandSurfaceSnapshot& surface) noexcept
{
  VulkanWaylandOutputRealizationResult result;
  const bool guiOnlySdr = IsGuiOnlySdrContract(contract);
  const bool nativeSdrVideo = IsNativeSdrVideoContract(contract);
  if (!contract.IsValid() ||
      (!contract.HasValidVideoProvenance() && !guiOnlySdr && !nativeSdrVideo))
  {
    result.status = VulkanWaylandOutputRealizationStatus::INVALID_CONTRACT;
    return result;
  }
  if (!surface.IsValid())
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
  // A linear request is exact and never silently falls back to nonlinear storage. Surface
  // facts establish a transport candidate only; they cannot authorize compositor colour state.
  if (contract.sdrPixelTransfer == VulkanSdrPixelTransfer::LINEAR)
  {
    if (!contract.MatchesSdrOutputFormat(VK_FORMAT_R16G16B16A16_SFLOAT))
      return result;
    const auto authority = ResolveVulkanWaylandWsiColorAuthority(surface);
    if (const auto rejection = AuthorityRejection(authority))
    {
      result.status = *rejection;
      return result;
    }
    if (authority.authority != VulkanWaylandWsiColorAuthority::PASS_THROUGH_NONE ||
        !HasFormatWithColorSpace(surface, VK_FORMAT_R16G16B16A16_SFLOAT,
                                 VK_COLOR_SPACE_PASS_THROUGH_EXT))
    {
      result.status = VulkanWaylandOutputRealizationStatus::NO_COMPATIBLE_FORMAT;
      return result;
    }
    if (!HasVulkanSurfaceUsage(surface.capabilities, VK_IMAGE_USAGE_TRANSFER_DST_BIT))
    {
      result.status = VulkanWaylandOutputRealizationStatus::TRANSFER_DESTINATION_UNSUPPORTED;
      return result;
    }
    if (!(surface.capabilities.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR))
    {
      result.status = VulkanWaylandOutputRealizationStatus::NO_COMPATIBLE_FORMAT;
      return result;
    }
    VulkanWaylandOutputRealization realization;
    realization.format = VK_FORMAT_R16G16B16A16_SFLOAT;
    realization.colorSpace = VK_COLOR_SPACE_PASS_THROUGH_EXT;
    realization.storagePrecision = VulkanWaylandStoragePrecision::FLOAT16;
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
    if (contract.videoProvenance)
      realization.generations = *contract.videoProvenance;
    realization.quantisationOwner = VulkanWaylandQuantisationOwner::VULKAN_FLOAT_ATTACHMENT;
    realization.ditherPolicy = VulkanWaylandDitherPolicy::NONE;
    realization.sdrPixelTransfer = VulkanSdrPixelTransfer::LINEAR;
    if (!realization.IsLinearSdrStorage())
      return result;
    result.status = VulkanWaylandOutputRealizationStatus::VALID;
    result.realization = std::move(realization);
    return result;
  }
  if (contract.channelDepth != 8 && contract.channelDepth != 10)
  {
    result.status = VulkanWaylandOutputRealizationStatus::UNSUPPORTED_CHANNEL_DEPTH;
    return result;
  }

  const bool pq = contract.encoding == OutputEncoding::PQ_BT2020 ||
                  contract.transfer == OutputColorTransfer::PQ;
  if (!pq && !contract.HasValidVideoProvenance() && !guiOnlySdr && !nativeSdrVideo)
  {
    result.status = VulkanWaylandOutputRealizationStatus::INVALID_CONTRACT;
    return result;
  }
  const auto requiredUsage = pq ? VK_IMAGE_USAGE_TRANSFER_DST_BIT
                                : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
  if (!HasVulkanSurfaceUsage(surface.capabilities, requiredUsage))
  {
    result.status = pq ? VulkanWaylandOutputRealizationStatus::TRANSFER_DESTINATION_UNSUPPORTED
                       : VulkanWaylandOutputRealizationStatus::SURFACE_FACTS_INVALID;
    return result;
  }

  if (pq)
  {
    return ResolveVulkanWaylandPqOutputRealization(
        contract.range, contract.channelDepth, contract.inputExecutionContext, surface);
  }

  constexpr std::array packed10Preferences{
      VK_FORMAT_A2B10G10R10_UNORM_PACK32,
      VK_FORMAT_A2R10G10B10_UNORM_PACK32};
  constexpr std::array unorm8Preferences{
      VK_FORMAT_B8G8R8A8_UNORM,
      VK_FORMAT_R8G8B8A8_UNORM};

  const auto& preferences = contract.channelDepth == 10 ? packed10Preferences : unorm8Preferences;
  const auto authority = ResolveVulkanWaylandWsiColorAuthority(surface);
  if (const auto rejection = AuthorityRejection(authority))
  {
    // Preserve the historical distinction: with no qualified authority, a surface that offers
    // none of the preferred formats at all is reported as having no compatible format.
    bool anyPreferred = false;
    for (const auto format : preferences)
      anyPreferred = anyPreferred || HasFormat(surface, format);
    result.status = *rejection == VulkanWaylandOutputRealizationStatus::PASS_THROUGH_UNAVAILABLE &&
                            !anyPreferred
                        ? VulkanWaylandOutputRealizationStatus::NO_COMPATIBLE_FORMAT
                        : *rejection;
    return result;
  }
  const auto colorSpace = *KodiOwnedVulkanWaylandColorSpace(*authority.authority);
  bool pairMissing{false};
  const auto selected = SelectFormat(surface, preferences, colorSpace, pairMissing);
  if (!selected)
  {
    result.status =
        pairMissing && *authority.authority == VulkanWaylandWsiColorAuthority::PASS_THROUGH_NONE
            ? VulkanWaylandOutputRealizationStatus::PASS_THROUGH_UNAVAILABLE
            : VulkanWaylandOutputRealizationStatus::NO_COMPATIBLE_FORMAT;
    return result;
  }

  VulkanWaylandOutputRealization realization;
  realization.format = *selected;
  realization.colorSpace = colorSpace;
  realization.wsiColorAuthority = *authority.authority;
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
  if (contract.videoProvenance)
    realization.generations = *contract.videoProvenance;
  result.status = VulkanWaylandOutputRealizationStatus::VALID;
  result.realization = std::move(realization);
  return result;
}

VulkanWaylandOutputRealizationResult ResolveVulkanWaylandPqOutputRealization(
    OutputColorRange range,
    uint8_t channelDepth,
    const GraphicsExecutionContextIdentity& executionContext,
    const VulkanWaylandSurfaceSnapshot& surface) noexcept
{
  VulkanWaylandOutputRealizationResult result;
  if (!surface.IsValid())
  {
    result.status = VulkanWaylandOutputRealizationStatus::SURFACE_FACTS_INVALID;
    return result;
  }
  if (channelDepth != 10 ||
      (range != OutputColorRange::FULL && range != OutputColorRange::LIMITED) ||
      !executionContext.IsValid())
  {
    result.status = VulkanWaylandOutputRealizationStatus::INVALID_CONTRACT;
    return result;
  }
  if (!HasVulkanSurfaceUsage(surface.capabilities, VK_IMAGE_USAGE_TRANSFER_DST_BIT))
  {
    result.status = VulkanWaylandOutputRealizationStatus::TRANSFER_DESTINATION_UNSUPPORTED;
    return result;
  }

  const auto authority = ResolveVulkanWaylandWsiColorAuthority(surface);
  const auto rejection = AuthorityRejection(authority);
  if (rejection && *rejection != VulkanWaylandOutputRealizationStatus::PASS_THROUGH_UNAVAILABLE)
  {
    result.status = *rejection;
    return result;
  }
  const auto colorSpace =
      rejection ? VK_COLOR_SPACE_PASS_THROUGH_EXT
                : *KodiOwnedVulkanWaylandColorSpace(*authority.authority);
  const bool exact =
      !rejection &&
      HasFormatWithColorSpace(surface, VK_FORMAT_A2B10G10R10_UNORM_PACK32, colorSpace);
  if (!exact)
  {
    if (HasFormat(surface, VK_FORMAT_A2B10G10R10_UNORM_PACK32))
      result.status = rejection || *authority.authority ==
                                       VulkanWaylandWsiColorAuthority::PASS_THROUGH_NONE
                          ? VulkanWaylandOutputRealizationStatus::PASS_THROUGH_UNAVAILABLE
                          : VulkanWaylandOutputRealizationStatus::PQ_PACKED10_UNAVAILABLE;
    else if (HasFormat(surface, VK_FORMAT_A2R10G10B10_UNORM_PACK32))
      result.status = VulkanWaylandOutputRealizationStatus::PQ_ALTERNATE_FORMAT_UNQUALIFIED;
    else if (HasEightBitFormat(surface))
      result.status = VulkanWaylandOutputRealizationStatus::PQ_PACKED10_UNAVAILABLE;
    else
      result.status = VulkanWaylandOutputRealizationStatus::PQ_PACKED10_UNAVAILABLE;
    return result;
  }

  VulkanWaylandOutputRealization realization;
  realization.format = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
  realization.colorSpace = colorSpace;
  realization.storagePrecision = VulkanWaylandStoragePrecision::PACKED_UNORM10;
  realization.channelDepth = 10;
  realization.surfaceEncoding = OutputSurfaceEncoding::PQ;
  realization.primaries = OutputColorPrimaries::BT2020;
  realization.transfer = OutputColorTransfer::PQ;
  realization.range = range;
  realization.executionContext = executionContext;
  realization.wsiColorAuthority = *authority.authority;
  realization.explicitTransfer = true;
  realization.explicitRange = true;
  realization.opaqueAlpha = true;
  result.status = VulkanWaylandOutputRealizationStatus::VALID;
  result.realization = std::move(realization);
  return result;
}

VulkanWaylandOutputRealizationResult ResolveVulkanWaylandLinearHdrOutputRealization(
    OutputColorRange range,
    const GraphicsExecutionContextIdentity& executionContext,
    const VulkanWaylandSurfaceSnapshot& surface) noexcept
{
  VulkanWaylandOutputRealizationResult result;
  if (!surface.IsValid())
  {
    result.status = VulkanWaylandOutputRealizationStatus::SURFACE_FACTS_INVALID;
    return result;
  }
  if (range != OutputColorRange::FULL || !executionContext.IsValid())
    return result;
  const auto authority = ResolveVulkanWaylandWsiColorAuthority(surface);
  if (const auto rejection = AuthorityRejection(authority))
  {
    result.status = *rejection;
    return result;
  }
  if (authority.authority != VulkanWaylandWsiColorAuthority::PASS_THROUGH_NONE)
  {
    result.status = VulkanWaylandOutputRealizationStatus::PASS_THROUGH_UNAVAILABLE;
    return result;
  }
  if (!HasFormatWithColorSpace(surface, VK_FORMAT_R16G16B16A16_SFLOAT,
                               VK_COLOR_SPACE_PASS_THROUGH_EXT) ||
      (surface.capabilities.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR) == 0)
  {
    result.status = VulkanWaylandOutputRealizationStatus::NO_COMPATIBLE_FORMAT;
    return result;
  }
  if (!HasVulkanSurfaceUsage(surface.capabilities, VK_IMAGE_USAGE_TRANSFER_DST_BIT))
  {
    result.status = VulkanWaylandOutputRealizationStatus::TRANSFER_DESTINATION_UNSUPPORTED;
    return result;
  }
  VulkanWaylandOutputRealization realization;
  realization.format = VK_FORMAT_R16G16B16A16_SFLOAT;
  realization.colorSpace = VK_COLOR_SPACE_PASS_THROUGH_EXT;
  realization.storagePrecision = VulkanWaylandStoragePrecision::FLOAT16;
  realization.channelDepth = 16;
  realization.surfaceEncoding = OutputSurfaceEncoding::PQ;
  realization.primaries = OutputColorPrimaries::BT2020;
  realization.transfer = OutputColorTransfer::PQ;
  realization.range = range;
  realization.executionContext = executionContext;
  realization.wsiColorAuthority = *authority.authority;
  realization.quantisationOwner = VulkanWaylandQuantisationOwner::VULKAN_FLOAT_ATTACHMENT;
  realization.ditherPolicy = VulkanWaylandDitherPolicy::NONE;
  realization.hdrPixelTransfer = VulkanHdrPixelTransfer::LINEAR;
  if (!realization.IsLinearHdrStorage())
    return result;
  result.status = VulkanWaylandOutputRealizationStatus::VALID;
  result.realization = std::move(realization);
  return result;
}

VulkanWaylandOutputRealizationResult ResolveVulkanWaylandGamescopePqOutputRealization(
    OutputColorRange range,
    uint8_t channelDepth,
    const GraphicsExecutionContextIdentity& executionContext,
    const VulkanWaylandSurfaceSnapshot& surface,
    const VulkanGamescopePqAuthorityCandidate& authority) noexcept
{
  VulkanWaylandOutputRealizationResult result;
  result.status = VulkanWaylandOutputRealizationStatus::GAMESCOPE_AUTHORITY_UNQUALIFIED;
  if (!authority.IsValid() || !executionContext.IsValid() ||
      authority.target.executionContext != executionContext ||
      !surface.IsValid() || authority.transport.surfaceGeneration != surface.generation)
    return result;
  if (!IsVulkanWaylandNamedPqTransportCurrent(authority.transport, surface))
  {
    result.status = VulkanWaylandOutputRealizationStatus::GAMESCOPE_PQ_TRANSPORT_STALE;
    return result;
  }
  if (range != OutputColorRange::FULL && range != OutputColorRange::LIMITED)
  {
    result.status = VulkanWaylandOutputRealizationStatus::INVALID_CONTRACT;
    return result;
  }
  if (channelDepth != 10)
  {
    result.status = VulkanWaylandOutputRealizationStatus::UNSUPPORTED_CHANNEL_DEPTH;
    return result;
  }
  VulkanWaylandOutputRealization realization;
  realization.format = authority.transport.format;
  realization.colorSpace = authority.transport.colorSpace;
  realization.storagePrecision = VulkanWaylandStoragePrecision::PACKED_UNORM10;
  realization.channelDepth = 10;
  realization.surfaceEncoding = OutputSurfaceEncoding::PQ;
  realization.primaries = OutputColorPrimaries::BT2020;
  realization.transfer = OutputColorTransfer::PQ;
  realization.range = range;
  realization.executionContext = executionContext;
  realization.semanticAuthority = VulkanWaylandSemanticAuthority::GAMESCOPE_WSI_HDR10;
  realization.wsiColorAuthority = VulkanWaylandWsiColorAuthority::GAMESCOPE_HDR10_PQ;
  realization.explicitTransfer = true;
  realization.explicitRange = true;
  realization.opaqueAlpha = true;
  const auto presentation = MakeVulkanWaylandPresentationFormatContract(realization);
  if (!presentation.IsValidFor(realization.format, realization.colorSpace))
  {
    result.status = VulkanWaylandOutputRealizationStatus::INVALID_CONTRACT;
    return result;
  }
  result.status = VulkanWaylandOutputRealizationStatus::VALID;
  result.realization = realization;
  return result;
}

VulkanWaylandPresentationFormatContract MakeVulkanWaylandPresentationFormatContract(
    const VulkanWaylandOutputRealization& realization) noexcept
{
  VulkanWaylandPresentationFormatContract contract;
  contract.signal = realization.IsLinearHdrStorage()
                        ? VulkanWaylandPresentationSignal::HDR_LINEAR
                        : realization.sdrPixelTransfer == VulkanSdrPixelTransfer::LINEAR
                        ? VulkanWaylandPresentationSignal::SDR_LINEAR
                        : realization.transfer == OutputColorTransfer::PQ
                              ? VulkanWaylandPresentationSignal::PQ
                              : VulkanWaylandPresentationSignal::SDR;
  contract.surfaceEncoding = realization.surfaceEncoding;
  contract.primaries = realization.primaries;
  contract.transfer = realization.transfer;
  contract.range = realization.range;
  contract.channelDepth = realization.channelDepth;
  contract.alphaOpaque = realization.opaqueAlpha;
  contract.requireOpaqueComposite = contract.signal != VulkanWaylandPresentationSignal::SDR;
  contract.wsiColorAuthority = realization.wsiColorAuthority;
  return contract;
}

VulkanWaylandPqRepresentationCurrentness ValidateVulkanWaylandPqRepresentationCurrentness(
    const VulkanWaylandPresentationRepresentation& representation,
    const VulkanWaylandSurfaceSnapshot& currentSurface) noexcept
{
  // Both physical storages of the logical PQ output are revalidated by the same owner: packed
  // ST 2084 and native linear FP16 differ only in their exact format pair.
  const bool linearHdr =
      representation.signal.signal == VulkanWaylandPresentationSignal::HDR_LINEAR;
  if (!representation.IsValid() ||
      (representation.signal.signal != VulkanWaylandPresentationSignal::PQ && !linearHdr) ||
      !currentSurface.IsValid())
    return VulkanWaylandPqRepresentationCurrentness::INVALID_REPRESENTATION;
  // A recreated or re-queried surface must keep the exact colour authority the representation was
  // prepared for; switching between Kodi-owned and WSI-owned colour is never a silent reuse.
  if (representation.signal.wsiColorAuthority ==
      VulkanWaylandWsiColorAuthority::GAMESCOPE_HDR10_PQ)
  {
    // The named pair must remain present even if the same WSI additionally
    // enumerates PASS_THROUGH for Kodi-owned SDR. Actual HDR authority is a
    // separate connection/output/runtime check at the commit boundary.
    if (!ObserveVulkanWaylandNamedPqTransport(currentSurface).IsValid())
      return VulkanWaylandPqRepresentationCurrentness::WSI_COLOR_AUTHORITY_CHANGED;
  }
  else
  {
    const auto authority = ResolveVulkanWaylandWsiColorAuthority(currentSurface);
    if (authority.status != VulkanWaylandWsiColorAuthorityStatus::RESOLVED ||
        authority.authority != representation.signal.wsiColorAuthority)
      return VulkanWaylandPqRepresentationCurrentness::WSI_COLOR_AUTHORITY_CHANGED;
  }
  if (!HasFormatWithColorSpace(currentSurface,
                               linearHdr ? VK_FORMAT_R16G16B16A16_SFLOAT
                                         : VK_FORMAT_A2B10G10R10_UNORM_PACK32,
                               representation.colorSpace))
    return VulkanWaylandPqRepresentationCurrentness::FORMAT_PAIR_DISAPPEARED;
  if (!HasVulkanSurfaceUsage(currentSurface.capabilities, representation.imageUsage))
    return VulkanWaylandPqRepresentationCurrentness::TRANSFER_DESTINATION_UNSUPPORTED;
  if ((currentSurface.capabilities.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR) ==
      0)
    return VulkanWaylandPqRepresentationCurrentness::OPAQUE_COMPOSITE_UNSUPPORTED;
  if (IsFixedVulkanSurfaceExtent(currentSurface.capabilities))
  {
    if (currentSurface.capabilities.currentExtent.width != representation.extent.width ||
        currentSurface.capabilities.currentExtent.height != representation.extent.height)
      return VulkanWaylandPqRepresentationCurrentness::EXTENT_CHANGED;
  }
  else if (representation.extent.width < currentSurface.capabilities.minImageExtent.width ||
           representation.extent.width > currentSurface.capabilities.maxImageExtent.width ||
           representation.extent.height < currentSurface.capabilities.minImageExtent.height ||
           representation.extent.height > currentSurface.capabilities.maxImageExtent.height)
    return VulkanWaylandPqRepresentationCurrentness::EXTENT_CHANGED;
  if (ResolveVulkanWaylandSwapchainImageCount(currentSurface.capabilities) !=
      representation.imageCount)
    return VulkanWaylandPqRepresentationCurrentness::IMAGE_COUNT_CHANGED;
  return VulkanWaylandPqRepresentationCurrentness::CURRENT;
}
} // namespace KODI::RENDERING::VULKAN
