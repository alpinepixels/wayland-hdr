#include "VulkanOutputTransformContract.h"

#include "VulkanGuiWorkingTargetContract.h"
#include "VulkanRuntimePqOutputContract.h"
#include "cores/VideoPlayer/VideoColorPolicy.h"

#include <cmath>
#include <utility>

namespace KODI::RENDERING::VULKAN
{
namespace
{
using namespace KODI::VIDEO;

bool ValidGenerations(const VideoOutputContractGenerations& generations) noexcept
{
  return generations.policyRendererGeneration != 0 && generations.policyDisplayGeneration != 0 &&
         generations.policySettingsGeneration != 0 && generations.surfaceAdapterGeneration != 0 &&
         generations.metadataAdapterGeneration != 0 &&
         generations.renderTargetAdapterGeneration != 0 &&
         generations.executionContextGeneration != 0 && generations.guiAdapterGeneration != 0;
}

bool CoherentOutput(const VideoOutputContracts& contracts) noexcept
{
  const auto expectedSurface =
      contracts.target.encoding == OutputEncoding::SDR_BT709
          ? OutputSurfaceEncoding::SDR
          : contracts.target.encoding == OutputEncoding::PQ_BT2020
                ? OutputSurfaceEncoding::PQ
                : contracts.target.encoding == OutputEncoding::HLG_BT2020
                      ? OutputSurfaceEncoding::HLG
                      : static_cast<OutputSurfaceEncoding>(-1);
  return contracts.surface.encoding == contracts.metadata.encoding &&
         contracts.surface.encoding == expectedSurface &&
         contracts.surface.range == contracts.metadata.range &&
         contracts.surface.range == contracts.target.range &&
         contracts.surface.range == contracts.gui.range &&
         contracts.metadata.primaries == contracts.target.primaries &&
         contracts.metadata.transfer == contracts.target.transfer;
}

bool AdmitsMode(VulkanCompositionWorkingMode mode, const VideoOutputContracts& contracts) noexcept
{
  if (mode == VulkanCompositionWorkingMode::SDR_LINEAR_BT709)
    return contracts.surface.encoding == OutputSurfaceEncoding::SDR &&
           contracts.target.encoding == OutputEncoding::SDR_BT709 &&
           contracts.metadata.primaries == OutputColorPrimaries::BT709 &&
           contracts.metadata.transfer == OutputColorTransfer::SDR;
  if (mode == VulkanCompositionWorkingMode::HDR_LINEAR_BT2020)
    return contracts.surface.encoding == OutputSurfaceEncoding::PQ ||
           contracts.surface.encoding == OutputSurfaceEncoding::HLG;
  return false;
}
bool SameVideoContractGenerations(
    const std::optional<KODI::VIDEO::VideoOutputContractGenerations>& left,
    const std::optional<KODI::VIDEO::VideoOutputContractGenerations>& right) noexcept
{
  if (left.has_value() != right.has_value())
    return false;
  if (!left)
    return true;
  return left->policyRendererGeneration == right->policyRendererGeneration &&
         left->policyDisplayGeneration == right->policyDisplayGeneration &&
         left->policySettingsGeneration == right->policySettingsGeneration &&
         left->surfaceAdapterGeneration == right->surfaceAdapterGeneration &&
         left->metadataAdapterGeneration == right->metadataAdapterGeneration &&
         left->metadataPreparedResourceGeneration == right->metadataPreparedResourceGeneration &&
         left->renderTargetAdapterGeneration == right->renderTargetAdapterGeneration &&
         left->executionContextGeneration == right->executionContextGeneration &&
         left->guiAdapterGeneration == right->guiAdapterGeneration &&
         left->guiPreparedResourceGeneration == right->guiPreparedResourceGeneration;
}

} // namespace

bool SameOutputTransform(const VulkanOutputTransformContract& left,
                         const VulkanOutputTransformContract& right) noexcept
{
  return left.inputTarget == right.inputTarget &&
         left.inputExecutionContext == right.inputExecutionContext &&
         left.inputExtent.width == right.inputExtent.width &&
         left.inputExtent.height == right.inputExtent.height &&
         left.inputFormat == right.inputFormat && left.inputLayout == right.inputLayout &&
         left.inputMode == right.inputMode &&
         left.inputReferenceWhiteIsSdr == right.inputReferenceWhiteIsSdr &&
         left.inputPremultipliedAlpha == right.inputPremultipliedAlpha &&
         left.logicalComposition == right.logicalComposition &&
         left.surfaceEncoding == right.surfaceEncoding && left.primaries == right.primaries &&
         left.transfer == right.transfer && left.range == right.range &&
         left.channelDepth == right.channelDepth && left.encoding == right.encoding &&
         left.outputWidth == right.outputWidth && left.outputHeight == right.outputHeight &&
         left.targetFormat == right.targetFormat &&
         left.minimumLuminanceNits == right.minimumLuminanceNits &&
         left.peakLuminanceNits == right.peakLuminanceNits &&
         left.luminanceSource == right.luminanceSource &&
         left.sdrReferenceWhiteNits == right.sdrReferenceWhiteNits &&
         SameVideoContractGenerations(left.videoProvenance, right.videoProvenance) &&
         left.runtimeOutputRequest == right.runtimeOutputRequest &&
         left.nativeSdrVideoPreparation == right.nativeSdrVideoPreparation &&
         left.sdrPixelTransfer == right.sdrPixelTransfer &&
         left.hdrPixelTransfer == right.hdrPixelTransfer &&
         left.nativePqPolicy == right.nativePqPolicy;
}

bool VulkanLogicalCompositionContract::IsValid() const noexcept
{
  return executionContext.IsValid() && extent.width != 0 && extent.height != 0 &&
         inputFormat == VulkanGuiWorkingTargetContract::FORMAT && referenceWhiteIsSdr &&
         premultipliedAlpha &&
         (workingMode == VulkanCompositionWorkingMode::SDR_LINEAR_BT709 ||
          workingMode == VulkanCompositionWorkingMode::HDR_LINEAR_BT2020);
}

bool operator==(const VulkanLogicalCompositionContract& lhs,
                const VulkanLogicalCompositionContract& rhs) noexcept
{
  return lhs.executionContext == rhs.executionContext &&
         lhs.extent.width == rhs.extent.width && lhs.extent.height == rhs.extent.height &&
         lhs.inputFormat == rhs.inputFormat && lhs.workingMode == rhs.workingMode &&
         lhs.referenceWhiteIsSdr == rhs.referenceWhiteIsSdr &&
         lhs.premultipliedAlpha == rhs.premultipliedAlpha;
}

bool VulkanOutputTransformContract::IsValid() const noexcept
{
  const bool outputRangeValid = range == KODI::VIDEO::OutputColorRange::FULL ||
                                range == KODI::VIDEO::OutputColorRange::LIMITED;
  const bool sdrOutput = encoding == KODI::VIDEO::OutputEncoding::SDR_BT709 &&
                         surfaceEncoding == KODI::VIDEO::OutputSurfaceEncoding::SDR &&
                         primaries == KODI::VIDEO::OutputColorPrimaries::BT709 &&
                         transfer == KODI::VIDEO::OutputColorTransfer::SDR;
  const bool guiOnlyRequest =
      (!runtimeOutputRequest && !nativeSdrVideoPreparation) ||
      (runtimeOutputRequest && runtimeOutputRequest->IsValid() &&
       runtimeOutputRequest->participants == KODI::WINDOWING::RuntimeOutputParticipants::GUI_ONLY &&
       runtimeOutputRequest->domain == KODI::WINDOWING::RuntimeOutputDomain::SDR &&
       !videoProvenance && !nativeSdrVideoPreparation && sdrOutput);
  const bool nativeSdrVideoRequest =
      runtimeOutputRequest && runtimeOutputRequest->IsValid() &&
      runtimeOutputRequest->participants == KODI::WINDOWING::RuntimeOutputParticipants::VIDEO_GUI &&
      runtimeOutputRequest->domain == KODI::WINDOWING::RuntimeOutputDomain::SDR &&
      !videoProvenance && nativeSdrVideoPreparation && nativeSdrVideoPreparation->IsValid() &&
      sdrOutput;
  const bool physicalComposition = !logicalComposition && inputTarget.IsValid() &&
                                   inputExecutionContext.IsValid() &&
                                   inputTarget.executionContext == inputExecutionContext &&
                                   inputExtent.width != 0 && inputExtent.height != 0 &&
                                   inputFormat == VulkanGuiWorkingTargetContract::FORMAT &&
                                   inputLayout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL &&
                                   inputReferenceWhiteIsSdr && inputPremultipliedAlpha;
  const bool fusedComposition = logicalComposition && logicalComposition->IsValid() &&
                               inputTarget == VulkanCompositionTargetIdentity{} &&
                               inputExecutionContext == logicalComposition->executionContext &&
                               inputExtent.width == logicalComposition->extent.width &&
                               inputExtent.height == logicalComposition->extent.height &&
                               inputFormat == logicalComposition->inputFormat &&
                               inputLayout == VK_IMAGE_LAYOUT_UNDEFINED &&
                               inputMode == logicalComposition->workingMode &&
                               inputReferenceWhiteIsSdr ==
                                   logicalComposition->referenceWhiteIsSdr &&
                               inputPremultipliedAlpha ==
                                   logicalComposition->premultipliedAlpha;
  const bool fusedOutputDomainMatches =
      (inputMode == VulkanCompositionWorkingMode::SDR_LINEAR_BT709 && sdrOutput) ||
      (inputMode == VulkanCompositionWorkingMode::HDR_LINEAR_BT2020 &&
       (encoding == KODI::VIDEO::OutputEncoding::PQ_BT2020 ||
        encoding == KODI::VIDEO::OutputEncoding::HLG_BT2020));
  const bool pixelTransferValid =
      sdrPixelTransfer == VulkanSdrPixelTransfer::BT1886 ||
      (sdrPixelTransfer == VulkanSdrPixelTransfer::LINEAR && sdrOutput && fusedComposition &&
       inputMode == VulkanCompositionWorkingMode::SDR_LINEAR_BT709 &&
       range == KODI::VIDEO::OutputColorRange::FULL && channelDepth == 16);
  const bool hdrPixelTransferValid =
      hdrPixelTransfer == VulkanHdrPixelTransfer::PQ ||
      (hdrPixelTransfer == VulkanHdrPixelTransfer::LINEAR && nativePqPolicy && fusedComposition &&
       inputMode == VulkanCompositionWorkingMode::HDR_LINEAR_BT2020 &&
       sdrPixelTransfer == VulkanSdrPixelTransfer::BT1886 &&
       range == KODI::VIDEO::OutputColorRange::FULL);
  const bool nativePqPolicyValid = !nativePqPolicy ||
      (nativePqPolicy->IsValid() && !videoProvenance && !runtimeOutputRequest &&
       !nativeSdrVideoPreparation && !minimumLuminanceNits && !peakLuminanceNits &&
       luminanceSource == KODI::VIDEO::HdrOutputLuminanceSource::NONE && fusedComposition &&
       inputMode == VulkanCompositionWorkingMode::HDR_LINEAR_BT2020 &&
       surfaceEncoding == OutputSurfaceEncoding::PQ && primaries == OutputColorPrimaries::BT2020 &&
       transfer == OutputColorTransfer::PQ && encoding == OutputEncoding::PQ_BT2020 &&
       range == KODI::VIDEO::OutputColorRange::FULL &&
       channelDepth == VulkanHdrOutputChannelDepth(hdrPixelTransfer));
  return nativePqPolicyValid && pixelTransferValid && hdrPixelTransferValid && (physicalComposition || fusedComposition) && outputRangeValid &&
         outputWidth != 0 && outputHeight != 0 &&
         channelDepth != 0 && encoding != KODI::VIDEO::OutputEncoding::INVALID &&
         targetFormat != KODI::VIDEO::VideoRenderTargetFormat::RGBA8 &&
         (!logicalComposition || fusedOutputDomainMatches) &&
         (guiOnlyRequest || nativeSdrVideoRequest) && std::isfinite(sdrReferenceWhiteNits) &&
         sdrReferenceWhiteNits > 0.0F && (!videoProvenance || ValidGenerations(*videoProvenance));
}

bool VulkanOutputTransformContract::MatchesSdrOutputFormat(VkFormat format) const noexcept
{
  if (!IsValid() || surfaceEncoding != KODI::VIDEO::OutputSurfaceEncoding::SDR ||
      transfer != KODI::VIDEO::OutputColorTransfer::SDR ||
      primaries != KODI::VIDEO::OutputColorPrimaries::BT709 ||
      encoding != KODI::VIDEO::OutputEncoding::SDR_BT709)
    return false;
  if (sdrPixelTransfer == VulkanSdrPixelTransfer::LINEAR)
    return format == VK_FORMAT_R16G16B16A16_SFLOAT;
  return channelDepth == 8 &&
         (format == VK_FORMAT_R8G8B8A8_UNORM || format == VK_FORMAT_B8G8R8A8_UNORM);
}

bool VulkanOutputTransformContract::MatchesHdrOutputFormat(VkFormat format) const noexcept
{
  return IsValid() && surfaceEncoding == KODI::VIDEO::OutputSurfaceEncoding::PQ &&
         transfer == KODI::VIDEO::OutputColorTransfer::PQ &&
         primaries == KODI::VIDEO::OutputColorPrimaries::BT2020 &&
         encoding == KODI::VIDEO::OutputEncoding::PQ_BT2020 &&
         channelDepth == VulkanHdrOutputChannelDepth(hdrPixelTransfer) &&
         format == VulkanHdrOutputFormat(hdrPixelTransfer);
}

bool VulkanOutputTransformContract::HasValidVideoProvenance() const noexcept
{
  return videoProvenance && ValidGenerations(*videoProvenance);
}

std::optional<VulkanOutputTransformContract> BindOutputTransformToLogicalComposition(
    const VulkanOutputTransformContract& output,
    const VulkanLogicalCompositionContract& composition) noexcept
{
  if (!output.IsValid() || !composition.IsValid() || output.logicalComposition ||
      output.inputExecutionContext != composition.executionContext ||
      output.inputExtent.width != composition.extent.width ||
      output.inputExtent.height != composition.extent.height ||
      output.inputMode != composition.workingMode ||
      output.inputFormat != composition.inputFormat ||
      output.inputReferenceWhiteIsSdr != composition.referenceWhiteIsSdr ||
      output.inputPremultipliedAlpha != composition.premultipliedAlpha)
    return std::nullopt;

  auto bound = output;
  bound.inputTarget = {};
  bound.inputLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  bound.logicalComposition = composition;
  return bound.IsValid() ? std::optional{std::move(bound)} : std::nullopt;
}

VulkanOutputTransformResolveResult ResolveVulkanOutputTransformContract(
    const VulkanOutputTransformInput& input,
    const KODI::VIDEO::VideoOutputContractBuildResult& output) noexcept
{
  VulkanOutputTransformResolveResult result;
  if (!input.target.IsValid() || !input.executionContext.IsValid() || input.extent.width == 0 ||
      input.extent.height == 0 || input.format != VulkanGuiWorkingTargetContract::FORMAT ||
      input.layout != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL)
  {
    result.status = VulkanOutputTransformResolveStatus::INVALID_COMPOSITION_TARGET;
    return result;
  }
  if (!output.IsValid())
  {
    result.status = VulkanOutputTransformResolveStatus::INVALID_OUTPUT_CONTRACT;
    return result;
  }
  if (output.contracts.target.encoding == OutputEncoding::NATIVE_DOLBY_VISION ||
      output.contracts.target.encoding == OutputEncoding::INVALID)
  {
    result.status = VulkanOutputTransformResolveStatus::UNSUPPORTED_OUTPUT_ENCODING;
    return result;
  }
  if (!CoherentOutput(output.contracts))
  {
    result.status = VulkanOutputTransformResolveStatus::INVALID_OUTPUT_CONTRACT;
    return result;
  }
  if (!ValidGenerations(output.generations))
  {
    result.status = VulkanOutputTransformResolveStatus::INVALID_GENERATIONS;
    return result;
  }
  if (input.executionContext != input.target.executionContext ||
      input.executionContext.contextGeneration != output.contracts.target.executionContextGeneration ||
      output.generations.executionContextGeneration !=
          output.contracts.target.executionContextGeneration)
  {
    result.status = VulkanOutputTransformResolveStatus::EXECUTION_MISMATCH;
    return result;
  }
  if (input.extent.width != output.contracts.target.width ||
      input.extent.height != output.contracts.target.height)
  {
    result.status = VulkanOutputTransformResolveStatus::EXTENT_MISMATCH;
    return result;
  }
  if (!input.referenceWhiteIsSdr || !input.premultipliedAlpha ||
      !std::isfinite(output.contracts.gui.sdrReferenceWhiteNits) ||
      output.contracts.gui.sdrReferenceWhiteNits <= 0.0F)
  {
    result.status = VulkanOutputTransformResolveStatus::REFERENCE_WHITE_UNQUALIFIED;
    return result;
  }
  if (!AdmitsMode(input.mode, output.contracts))
  {
    result.status = VulkanOutputTransformResolveStatus::WORKING_MODE_MISMATCH;
    return result;
  }
  if (output.contracts.target.format == VideoRenderTargetFormat::RGBA8)
  {
    result.status = VulkanOutputTransformResolveStatus::UNSUPPORTED_TARGET_FORMAT;
    return result;
  }

  VulkanOutputTransformContract contract;
  contract.inputTarget = input.target;
  contract.inputExecutionContext = input.executionContext;
  contract.inputExtent = input.extent;
  contract.inputFormat = input.format;
  contract.inputLayout = input.layout;
  contract.inputMode = input.mode;
  contract.inputReferenceWhiteIsSdr = input.referenceWhiteIsSdr;
  contract.inputPremultipliedAlpha = input.premultipliedAlpha;
  contract.surfaceEncoding = output.contracts.surface.encoding;
  contract.primaries = output.contracts.metadata.primaries;
  contract.transfer = output.contracts.metadata.transfer;
  contract.range = output.contracts.surface.range;
  contract.channelDepth = output.contracts.surface.channelDepth;
  contract.encoding = output.contracts.target.encoding;
  contract.outputWidth = output.contracts.target.width;
  contract.outputHeight = output.contracts.target.height;
  contract.targetFormat = output.contracts.target.format;
  contract.minimumLuminanceNits = output.contracts.target.minimumLuminanceNits;
  contract.peakLuminanceNits = output.contracts.target.peakLuminanceNits;
  contract.luminanceSource = output.contracts.target.luminanceSource;
  contract.sdrReferenceWhiteNits = output.contracts.gui.sdrReferenceWhiteNits;
  contract.videoProvenance = output.generations;
  result.status = VulkanOutputTransformResolveStatus::VALID;
  result.contract = std::move(contract);
  return result;
}

VulkanOutputTransformResolveResult ResolveVulkanOutputTransformContract(
    const VulkanLogicalCompositionPreparation& input,
    const KODI::VIDEO::VideoOutputContractBuildResult& output) noexcept
{
  VulkanOutputTransformResolveResult result;
  if (!input.IsValid())
  {
    result.status = VulkanOutputTransformResolveStatus::INVALID_COMPOSITION_TARGET;
    return result;
  }
  if (!output.IsValid())
  {
    result.status = VulkanOutputTransformResolveStatus::INVALID_OUTPUT_CONTRACT;
    return result;
  }
  if (output.contracts.target.encoding == OutputEncoding::NATIVE_DOLBY_VISION ||
      output.contracts.target.encoding == OutputEncoding::INVALID)
  {
    result.status = VulkanOutputTransformResolveStatus::UNSUPPORTED_OUTPUT_ENCODING;
    return result;
  }
  if (!CoherentOutput(output.contracts))
  {
    result.status = VulkanOutputTransformResolveStatus::INVALID_OUTPUT_CONTRACT;
    return result;
  }
  if (!ValidGenerations(output.generations))
  {
    result.status = VulkanOutputTransformResolveStatus::INVALID_GENERATIONS;
    return result;
  }
  if (input.executionContext.contextGeneration !=
          output.contracts.target.executionContextGeneration ||
      output.generations.executionContextGeneration !=
          output.contracts.target.executionContextGeneration)
  {
    result.status = VulkanOutputTransformResolveStatus::EXECUTION_MISMATCH;
    return result;
  }
  if (input.extent.width != output.contracts.target.width ||
      input.extent.height != output.contracts.target.height)
  {
    result.status = VulkanOutputTransformResolveStatus::EXTENT_MISMATCH;
    return result;
  }
  if (!std::isfinite(output.contracts.gui.sdrReferenceWhiteNits) ||
      output.contracts.gui.sdrReferenceWhiteNits <= 0.0F)
  {
    result.status = VulkanOutputTransformResolveStatus::REFERENCE_WHITE_UNQUALIFIED;
    return result;
  }
  if (!AdmitsMode(input.workingDomain.mode, output.contracts))
  {
    result.status = VulkanOutputTransformResolveStatus::WORKING_MODE_MISMATCH;
    return result;
  }
  if (output.contracts.target.format == VideoRenderTargetFormat::RGBA8)
  {
    result.status = VulkanOutputTransformResolveStatus::UNSUPPORTED_TARGET_FORMAT;
    return result;
  }

  VulkanOutputTransformContract contract;
  contract.inputExecutionContext = input.executionContext;
  contract.inputExtent = input.extent;
  contract.inputFormat = VulkanGuiWorkingTargetContract::FORMAT;
  contract.inputLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  contract.inputMode = input.workingDomain.mode;
  contract.inputReferenceWhiteIsSdr = true;
  contract.inputPremultipliedAlpha = true;
  contract.logicalComposition = VulkanLogicalCompositionContract{
      input.executionContext, input.extent, VulkanGuiWorkingTargetContract::FORMAT,
      input.workingDomain.mode, true, true};
  contract.surfaceEncoding = output.contracts.surface.encoding;
  contract.primaries = output.contracts.metadata.primaries;
  contract.transfer = output.contracts.metadata.transfer;
  contract.range = output.contracts.surface.range;
  contract.channelDepth = output.contracts.surface.channelDepth;
  contract.encoding = output.contracts.target.encoding;
  contract.outputWidth = output.contracts.target.width;
  contract.outputHeight = output.contracts.target.height;
  contract.targetFormat = output.contracts.target.format;
  contract.minimumLuminanceNits = output.contracts.target.minimumLuminanceNits;
  contract.peakLuminanceNits = output.contracts.target.peakLuminanceNits;
  contract.luminanceSource = output.contracts.target.luminanceSource;
  contract.sdrReferenceWhiteNits = output.contracts.gui.sdrReferenceWhiteNits;
  contract.videoProvenance = output.generations;
  if (!contract.IsValid())
  {
    result.status = VulkanOutputTransformResolveStatus::INVALID_OUTPUT_CONTRACT;
    return result;
  }
  result.status = VulkanOutputTransformResolveStatus::VALID;
  result.contract = std::move(contract);
  return result;
}

VulkanOutputTransformResolveResult ResolveVulkanGuiOnlyPqOutputTransformContract(
    const VulkanRuntimePqOutputContract& output,
    const KODI::VIDEO::OutputEnvironmentSnapshot& environment) noexcept
{
  VulkanOutputTransformResolveResult result;
  if (!output.IsValid())
  {
    result.status = VulkanOutputTransformResolveStatus::INVALID_OUTPUT_CONTRACT;
    return result;
  }
  if (!environment.Identity().IsValid() || !environment.HasAuthoritativeGuiFacts() ||
      !environment.guiReferenceWhiteNits ||
      !std::isfinite(*environment.guiReferenceWhiteNits) ||
      *environment.guiReferenceWhiteNits <= 0.0F)
  {
    result.status = VulkanOutputTransformResolveStatus::REFERENCE_WHITE_UNQUALIFIED;
    return result;
  }

  const auto& input = output.input;
  if (input.workingDomain.policy != output.intent.policy)
  {
    result.status = VulkanOutputTransformResolveStatus::INVALID_OUTPUT_CONTRACT;
    return result;
  }
  VulkanOutputTransformContract contract;
  contract.inputExecutionContext = input.executionContext;
  contract.inputExtent = input.extent;
  contract.inputFormat = VulkanGuiWorkingTargetContract::FORMAT;
  contract.inputLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  contract.inputMode = input.workingDomain.mode;
  contract.inputReferenceWhiteIsSdr = true;
  contract.inputPremultipliedAlpha = true;
  contract.logicalComposition = VulkanLogicalCompositionContract{
      input.executionContext, input.extent, VulkanGuiWorkingTargetContract::FORMAT,
      input.workingDomain.mode, true, true};
  contract.surfaceEncoding = KODI::VIDEO::OutputSurfaceEncoding::PQ;
  contract.primaries = *output.intent.outputPrimaries;
  contract.transfer = output.intent.transfer;
  contract.range = output.range;
  contract.channelDepth = output.channelDepth;
  contract.hdrPixelTransfer = output.hdrPixelTransfer;
  contract.encoding = KODI::VIDEO::OutputEncoding::PQ_BT2020;
  contract.outputWidth = input.extent.width;
  contract.outputHeight = input.extent.height;
  contract.targetFormat = KODI::VIDEO::VideoRenderTargetFormat::RGBA16_FLOAT_OR_BETTER;
  contract.sdrReferenceWhiteNits = *environment.guiReferenceWhiteNits;
  // The candidate's packed target generation is carried separately by the
  // runtime output contract; no video-generation tuple is fabricated here.
  contract.nativePqPolicy = output.intent.policy;
  if (!contract.IsValid())
  {
    result.status = VulkanOutputTransformResolveStatus::INVALID_OUTPUT_CONTRACT;
    return result;
  }

  result.status = VulkanOutputTransformResolveStatus::VALID;
  result.contract = std::move(contract);
  return result;
}

VulkanOutputTransformResolveResult ResolveVulkanGuiOnlySdrOutputTransformContract(
    const VulkanOutputTransformInput& input,
    const KODI::VIDEO::OutputRealizationIntent& intent,
    KODI::VIDEO::OutputColorRange range,
    const KODI::VIDEO::OutputEnvironmentSnapshot& environment,
    const KODI::WINDOWING::RuntimeOutputRequest& request) noexcept
{
  using namespace KODI::VIDEO;
  VulkanOutputTransformResolveResult result;
  if (!input.target.IsValid() || !input.executionContext.IsValid() ||
      input.target.executionContext != input.executionContext || input.extent.width == 0 ||
      input.extent.height == 0 || input.format != VulkanGuiWorkingTargetContract::FORMAT ||
      input.layout != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL ||
      input.mode != VulkanCompositionWorkingMode::SDR_LINEAR_BT709 ||
      !input.referenceWhiteIsSdr || !input.premultipliedAlpha)
  {
    result.status = VulkanOutputTransformResolveStatus::INVALID_COMPOSITION_TARGET;
    return result;
  }
  if (!request.IsValid() || request.domain != KODI::WINDOWING::RuntimeOutputDomain::SDR ||
      request.participants != KODI::WINDOWING::RuntimeOutputParticipants::GUI_ONLY ||
      !intent.IsValid() || intent.transfer != OutputColorTransfer::SDR ||
      intent.outputPrimaries != OutputColorPrimaries::BT709 || !intent.referenceWhiteNits ||
      !std::isfinite(*intent.referenceWhiteNits) || *intent.referenceWhiteNits <= 0.0F ||
      !environment.Identity().IsValid() || !environment.HasAuthoritativeGuiFacts() ||
      !environment.range || *environment.range != range ||
      !environment.guiReferenceWhiteNits ||
      *environment.guiReferenceWhiteNits != *intent.referenceWhiteNits)
  {
    result.status = VulkanOutputTransformResolveStatus::REFERENCE_WHITE_UNQUALIFIED;
    return result;
  }

  VulkanOutputTransformContract contract;
  contract.inputTarget = input.target;
  contract.inputExecutionContext = input.executionContext;
  contract.inputExtent = input.extent;
  contract.inputFormat = input.format;
  contract.inputLayout = input.layout;
  contract.inputMode = input.mode;
  contract.inputReferenceWhiteIsSdr = true;
  contract.inputPremultipliedAlpha = true;
  contract.surfaceEncoding = OutputSurfaceEncoding::SDR;
  contract.primaries = OutputColorPrimaries::BT709;
  contract.transfer = OutputColorTransfer::SDR;
  contract.range = range;
  contract.channelDepth = 8;
  contract.encoding = OutputEncoding::SDR_BT709;
  contract.outputWidth = input.extent.width;
  contract.outputHeight = input.extent.height;
  contract.targetFormat = VideoRenderTargetFormat::RGBA16_FLOAT_OR_BETTER;
  contract.sdrReferenceWhiteNits = *intent.referenceWhiteNits;
  contract.runtimeOutputRequest = request;
  if (!contract.IsValid())
  {
    result.status = VulkanOutputTransformResolveStatus::INVALID_OUTPUT_CONTRACT;
    return result;
  }
  result.status = VulkanOutputTransformResolveStatus::VALID;
  result.contract = std::move(contract);
  return result;
}

VulkanOutputTransformResolveResult ResolveVulkanGuiOnlySdrOutputTransformContract(
    const VulkanLogicalCompositionPreparation& input,
    const KODI::VIDEO::OutputRealizationIntent& intent,
    KODI::VIDEO::OutputColorRange range,
    const KODI::VIDEO::OutputEnvironmentSnapshot& environment,
    const KODI::WINDOWING::RuntimeOutputRequest& request) noexcept
{
  using namespace KODI::VIDEO;
  VulkanOutputTransformResolveResult result;
  if (!input.IsValid() ||
      input.workingDomain.mode != VulkanCompositionWorkingMode::SDR_LINEAR_BT709 ||
      input.workingDomain.policy != intent.policy)
  {
    result.status = VulkanOutputTransformResolveStatus::INVALID_COMPOSITION_TARGET;
    return result;
  }
  if (!request.IsValid() || request.domain != KODI::WINDOWING::RuntimeOutputDomain::SDR ||
      request.participants != KODI::WINDOWING::RuntimeOutputParticipants::GUI_ONLY ||
      !intent.IsValid() || intent.transfer != OutputColorTransfer::SDR ||
      intent.outputPrimaries != OutputColorPrimaries::BT709 || !intent.referenceWhiteNits ||
      !std::isfinite(*intent.referenceWhiteNits) || *intent.referenceWhiteNits <= 0.0F ||
      !environment.Identity().IsValid() || !environment.HasAuthoritativeGuiFacts() ||
      !environment.range || *environment.range != range || !environment.guiReferenceWhiteNits ||
      *environment.guiReferenceWhiteNits != *intent.referenceWhiteNits)
  {
    result.status = VulkanOutputTransformResolveStatus::REFERENCE_WHITE_UNQUALIFIED;
    return result;
  }

  VulkanOutputTransformContract contract;
  contract.inputExecutionContext = input.executionContext;
  contract.inputExtent = input.extent;
  contract.inputFormat = VulkanGuiWorkingTargetContract::FORMAT;
  contract.inputLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  contract.inputMode = input.workingDomain.mode;
  contract.inputReferenceWhiteIsSdr = true;
  contract.inputPremultipliedAlpha = true;
  contract.logicalComposition = VulkanLogicalCompositionContract{
      input.executionContext, input.extent, VulkanGuiWorkingTargetContract::FORMAT,
      input.workingDomain.mode, true, true};
  contract.surfaceEncoding = OutputSurfaceEncoding::SDR;
  contract.primaries = OutputColorPrimaries::BT709;
  contract.transfer = OutputColorTransfer::SDR;
  contract.range = range;
  contract.channelDepth = 8;
  contract.encoding = OutputEncoding::SDR_BT709;
  contract.outputWidth = input.extent.width;
  contract.outputHeight = input.extent.height;
  contract.targetFormat = VideoRenderTargetFormat::RGBA16_FLOAT_OR_BETTER;
  contract.sdrReferenceWhiteNits = *intent.referenceWhiteNits;
  contract.runtimeOutputRequest = request;
  if (!contract.IsValid())
  {
    result.status = VulkanOutputTransformResolveStatus::INVALID_OUTPUT_CONTRACT;
    return result;
  }
  result.status = VulkanOutputTransformResolveStatus::VALID;
  result.contract = std::move(contract);
  return result;
}

VulkanOutputTransformResolveResult ResolveVulkanNativeSdrVideoOutputTransformContract(
    const VulkanOutputTransformInput& input,
    const KODI::VIDEO::OutputRealizationIntent& intent,
    KODI::VIDEO::OutputColorRange range,
    const KODI::VIDEO::OutputEnvironmentSnapshot& environment,
    const KODI::WINDOWING::RuntimeOutputRequest& request,
    const VulkanNativeSdrVideoPreparationIdentity& preparation) noexcept
{
  using namespace KODI::VIDEO;
  VulkanOutputTransformResolveResult result;
  if (!input.target.IsValid() || !input.executionContext.IsValid() ||
      input.target.executionContext != input.executionContext || input.extent.width == 0 ||
      input.extent.height == 0 || input.format != VulkanGuiWorkingTargetContract::FORMAT ||
      input.layout != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL ||
      input.mode != VulkanCompositionWorkingMode::SDR_LINEAR_BT709 ||
      !input.referenceWhiteIsSdr || !input.premultipliedAlpha)
  {
    result.status = VulkanOutputTransformResolveStatus::INVALID_COMPOSITION_TARGET;
    return result;
  }
  if (!request.IsValid() || request.domain != KODI::WINDOWING::RuntimeOutputDomain::SDR ||
      request.participants != KODI::WINDOWING::RuntimeOutputParticipants::VIDEO_GUI ||
      !preparation.IsValid() || !intent.IsValid() ||
      intent.transfer != OutputColorTransfer::SDR ||
      intent.outputPrimaries != OutputColorPrimaries::BT709 || !intent.referenceWhiteNits ||
      !std::isfinite(*intent.referenceWhiteNits) || *intent.referenceWhiteNits <= 0.0F ||
      !environment.Identity().IsValid() || !environment.HasAuthoritativeGuiFacts() ||
      !environment.range || *environment.range != range || !environment.guiReferenceWhiteNits ||
      *environment.guiReferenceWhiteNits != *intent.referenceWhiteNits ||
      preparation.presentationIdentity.output.surfaceEncoding != OutputSurfaceEncoding::SDR ||
      preparation.presentationIdentity.output.primaries != OutputColorPrimaries::BT709 ||
      preparation.presentationIdentity.output.transfer != OutputColorTransfer::SDR ||
      preparation.presentationIdentity.output.range != range ||
      preparation.presentationIdentity.output.targetEncoding != OutputEncoding::SDR_BT709)
  {
    result.status = VulkanOutputTransformResolveStatus::REFERENCE_WHITE_UNQUALIFIED;
    return result;
  }

  VulkanOutputTransformContract contract;
  contract.inputTarget = input.target;
  contract.inputExecutionContext = input.executionContext;
  contract.inputExtent = input.extent;
  contract.inputFormat = input.format;
  contract.inputLayout = input.layout;
  contract.inputMode = input.mode;
  contract.inputReferenceWhiteIsSdr = true;
  contract.inputPremultipliedAlpha = true;
  contract.surfaceEncoding = OutputSurfaceEncoding::SDR;
  contract.primaries = OutputColorPrimaries::BT709;
  contract.transfer = OutputColorTransfer::SDR;
  contract.range = range;
  contract.channelDepth = 8;
  contract.encoding = OutputEncoding::SDR_BT709;
  contract.outputWidth = input.extent.width;
  contract.outputHeight = input.extent.height;
  contract.targetFormat = VideoRenderTargetFormat::RGBA16_FLOAT_OR_BETTER;
  contract.sdrReferenceWhiteNits = *intent.referenceWhiteNits;
  contract.runtimeOutputRequest = request;
  contract.nativeSdrVideoPreparation = preparation;
  if (!contract.IsValid())
  {
    result.status = VulkanOutputTransformResolveStatus::INVALID_OUTPUT_CONTRACT;
    return result;
  }
  result.status = VulkanOutputTransformResolveStatus::VALID;
  result.contract = std::move(contract);
  return result;
}

VulkanOutputTransformResolveResult ResolveVulkanNativeSdrVideoOutputTransformContract(
    const VulkanLogicalCompositionPreparation& input,
    const KODI::VIDEO::OutputRealizationIntent& intent,
    KODI::VIDEO::OutputColorRange range,
    const KODI::VIDEO::OutputEnvironmentSnapshot& environment,
    const KODI::WINDOWING::RuntimeOutputRequest& request,
    const VulkanNativeSdrVideoPreparationIdentity& preparation) noexcept
{
  using namespace KODI::VIDEO;
  VulkanOutputTransformResolveResult result;
  if (!input.IsValid() ||
      input.workingDomain.mode != VulkanCompositionWorkingMode::SDR_LINEAR_BT709 ||
      input.workingDomain.policy != intent.policy || !preparation.IsValid() ||
      preparation.outputPolicy != input.workingDomain.policy)
  {
    result.status = VulkanOutputTransformResolveStatus::INVALID_COMPOSITION_TARGET;
    return result;
  }
  if (!request.IsValid() || request.domain != KODI::WINDOWING::RuntimeOutputDomain::SDR ||
      request.participants != KODI::WINDOWING::RuntimeOutputParticipants::VIDEO_GUI ||
      !intent.IsValid() || intent.transfer != OutputColorTransfer::SDR ||
      intent.outputPrimaries != OutputColorPrimaries::BT709 || !intent.referenceWhiteNits ||
      !std::isfinite(*intent.referenceWhiteNits) || *intent.referenceWhiteNits <= 0.0F ||
      !environment.Identity().IsValid() || !environment.HasAuthoritativeGuiFacts() ||
      !environment.range || *environment.range != range || !environment.guiReferenceWhiteNits ||
      *environment.guiReferenceWhiteNits != *intent.referenceWhiteNits ||
      preparation.presentationIdentity.output.surfaceEncoding != OutputSurfaceEncoding::SDR ||
      preparation.presentationIdentity.output.primaries != OutputColorPrimaries::BT709 ||
      preparation.presentationIdentity.output.transfer != OutputColorTransfer::SDR ||
      preparation.presentationIdentity.output.range != range ||
      preparation.presentationIdentity.output.targetEncoding != OutputEncoding::SDR_BT709)
  {
    result.status = VulkanOutputTransformResolveStatus::REFERENCE_WHITE_UNQUALIFIED;
    return result;
  }

  VulkanOutputTransformContract contract;
  contract.inputExecutionContext = input.executionContext;
  contract.inputExtent = input.extent;
  contract.inputFormat = VulkanGuiWorkingTargetContract::FORMAT;
  contract.inputLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  contract.inputMode = input.workingDomain.mode;
  contract.inputReferenceWhiteIsSdr = true;
  contract.inputPremultipliedAlpha = true;
  contract.logicalComposition = VulkanLogicalCompositionContract{
      input.executionContext, input.extent, VulkanGuiWorkingTargetContract::FORMAT,
      input.workingDomain.mode, true, true};
  contract.surfaceEncoding = OutputSurfaceEncoding::SDR;
  contract.primaries = OutputColorPrimaries::BT709;
  contract.transfer = OutputColorTransfer::SDR;
  contract.range = range;
  contract.channelDepth = 8;
  contract.encoding = OutputEncoding::SDR_BT709;
  contract.outputWidth = input.extent.width;
  contract.outputHeight = input.extent.height;
  contract.targetFormat = VideoRenderTargetFormat::RGBA16_FLOAT_OR_BETTER;
  contract.sdrReferenceWhiteNits = *intent.referenceWhiteNits;
  contract.runtimeOutputRequest = request;
  contract.nativeSdrVideoPreparation = preparation;
  if (!contract.IsValid())
  {
    result.status = VulkanOutputTransformResolveStatus::INVALID_OUTPUT_CONTRACT;
    return result;
  }
  result.status = VulkanOutputTransformResolveStatus::VALID;
  result.contract = std::move(contract);
  return result;
}
} // namespace KODI::RENDERING::VULKAN
