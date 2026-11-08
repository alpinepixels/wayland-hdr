#include "VulkanWaylandOutputRealization.h"

#include "VulkanWaylandSwapchain.h"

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
         contract.encoding == OutputEncoding::SDR_BT709 && contract.channelDepth == 8 &&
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
         contract.encoding == OutputEncoding::SDR_BT709 && contract.channelDepth == 8 &&
         contract.inputMode == VulkanCompositionWorkingMode::SDR_LINEAR_BT709 &&
         contract.targetFormat == VideoRenderTargetFormat::RGBA16_FLOAT_OR_BETTER &&
         !contract.minimumLuminanceNits && !contract.peakLuminanceNits &&
         contract.luminanceSource == HdrOutputLuminanceSource::NONE;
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

  const bool exact = HasFormatAndPassThrough(surface, VK_FORMAT_A2B10G10R10_UNORM_PACK32);
  if (!exact)
  {
    if (HasFormat(surface, VK_FORMAT_A2B10G10R10_UNORM_PACK32))
      result.status = VulkanWaylandOutputRealizationStatus::PASS_THROUGH_UNAVAILABLE;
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
  realization.colorSpace = VK_COLOR_SPACE_PASS_THROUGH_EXT;
  realization.storagePrecision = VulkanWaylandStoragePrecision::PACKED_UNORM10;
  realization.channelDepth = 10;
  realization.surfaceEncoding = OutputSurfaceEncoding::PQ;
  realization.primaries = OutputColorPrimaries::BT2020;
  realization.transfer = OutputColorTransfer::PQ;
  realization.range = range;
  realization.executionContext = executionContext;
  realization.wsiColorAuthority = VulkanWaylandWsiColorAuthority::PASS_THROUGH_NONE;
  realization.explicitTransfer = true;
  realization.explicitRange = true;
  realization.opaqueAlpha = true;
  result.status = VulkanWaylandOutputRealizationStatus::VALID;
  result.realization = std::move(realization);
  return result;
}

VulkanWaylandPresentationFormatContract MakeVulkanWaylandPresentationFormatContract(
    const VulkanWaylandOutputRealization& realization) noexcept
{
  VulkanWaylandPresentationFormatContract contract;
  contract.signal = realization.transfer == OutputColorTransfer::PQ
                        ? VulkanWaylandPresentationSignal::PQ
                        : VulkanWaylandPresentationSignal::SDR;
  contract.surfaceEncoding = realization.surfaceEncoding;
  contract.primaries = realization.primaries;
  contract.transfer = realization.transfer;
  contract.range = realization.range;
  contract.channelDepth = realization.channelDepth;
  contract.alphaOpaque = realization.opaqueAlpha;
  contract.requireOpaqueComposite = contract.signal == VulkanWaylandPresentationSignal::PQ;
  return contract;
}

VulkanWaylandPqRepresentationCurrentness ValidateVulkanWaylandPqRepresentationCurrentness(
    const VulkanWaylandPresentationRepresentation& representation,
    const VulkanWaylandSurfaceSnapshot& currentSurface) noexcept
{
  if (!representation.IsValid() || representation.signal.signal !=
                                       VulkanWaylandPresentationSignal::PQ ||
      !currentSurface.IsValid())
    return VulkanWaylandPqRepresentationCurrentness::INVALID_REPRESENTATION;
  if (!HasFormatAndPassThrough(currentSurface, VK_FORMAT_A2B10G10R10_UNORM_PACK32))
    return VulkanWaylandPqRepresentationCurrentness::FORMAT_PAIR_DISAPPEARED;
  if (!HasVulkanSurfaceUsage(currentSurface.capabilities, VK_IMAGE_USAGE_TRANSFER_DST_BIT))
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
