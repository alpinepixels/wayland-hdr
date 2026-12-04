/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "VideoOutputContractBuilder.h"

#include "VideoColorRenderExecution.h"

#include <cmath>
#include <initializer_list>

namespace KODI::VIDEO
{
namespace
{
struct NormalizedOutputDescription
{
  OutputSurfaceEncoding surface;
  OutputColorPrimaries primaries;
  OutputColorTransfer transfer;
  GuiCompositeEncoding gui;
};

std::optional<NormalizedOutputDescription> NormalizeOutputDescription(
    const VideoOutputColorState& output)
{
  switch (output.encoding)
  {
    case OutputEncoding::SDR_BT709:
      if (output.mode == VideoOutputMode::SDR)
        return NormalizedOutputDescription{OutputSurfaceEncoding::SDR, OutputColorPrimaries::BT709,
                                           OutputColorTransfer::SDR,
                                           GuiCompositeEncoding::SDR_DIRECT};
      break;
    case OutputEncoding::PQ_BT2020:
      if (output.mode == VideoOutputMode::HDR_PQ)
        return NormalizedOutputDescription{OutputSurfaceEncoding::PQ, OutputColorPrimaries::BT2020,
                                           OutputColorTransfer::PQ,
                                           GuiCompositeEncoding::SDR_IN_PQ};
      break;
    case OutputEncoding::HLG_BT2020:
      if (output.mode == VideoOutputMode::HDR_HLG)
        return NormalizedOutputDescription{OutputSurfaceEncoding::HLG, OutputColorPrimaries::BT2020,
                                           OutputColorTransfer::HLG,
                                           GuiCompositeEncoding::SDR_IN_HLG};
      break;
    case OutputEncoding::NATIVE_DOLBY_VISION:
    case OutputEncoding::INVALID:
      break;
  }
  return std::nullopt;
}

bool HasStaticMetadata(const VideoStaticHdrMetadata& metadata)
{
  return metadata.masteringDisplay.has_value() || metadata.contentLight.has_value();
}

bool HasSameOutputState(const VideoOutputColorState& left, const VideoOutputColorState& right)
{
  return left.encoding == right.encoding && left.mode == right.mode &&
         left.renderTarget.minimumLuminanceNits == right.renderTarget.minimumLuminanceNits &&
         left.renderTarget.peakLuminanceNits == right.renderTarget.peakLuminanceNits &&
         left.renderTarget.luminanceSource == right.renderTarget.luminanceSource &&
         left.outputSignal.decision == right.outputSignal.decision &&
         left.outputSignal.equivalence == right.outputSignal.equivalence &&
         HasSameStaticHdrMetadata(left.outputSignal.staticMetadata,
                                  right.outputSignal.staticMetadata);
}

template<typename Enum>
bool IsOneOf(Enum value, std::initializer_list<Enum> valid)
{
  for (const auto candidate : valid)
  {
    if (value == candidate)
      return true;
  }
  return false;
}

bool HasValidAdapterEnums(const VideoOutputAdapterPreparation& preparation)
{
  return IsOneOf(
             preparation.surface.encoding,
             {OutputSurfaceEncoding::SDR, OutputSurfaceEncoding::PQ, OutputSurfaceEncoding::HLG}) &&
         IsOneOf(preparation.surface.range, {OutputColorRange::LIMITED, OutputColorRange::FULL}) &&
         IsOneOf(preparation.surface.nativeHlg,
                 {OutputPreparationSupport::UNSUPPORTED, OutputPreparationSupport::SUPPORTED}) &&
         IsOneOf(
             preparation.metadata.encoding,
             {OutputSurfaceEncoding::SDR, OutputSurfaceEncoding::PQ, OutputSurfaceEncoding::HLG}) &&
         IsOneOf(preparation.metadata.primaries,
                 {OutputColorPrimaries::BT709, OutputColorPrimaries::BT2020}) &&
         IsOneOf(preparation.metadata.transfer,
                 {OutputColorTransfer::SDR, OutputColorTransfer::PQ, OutputColorTransfer::HLG}) &&
         IsOneOf(preparation.metadata.range, {OutputColorRange::LIMITED, OutputColorRange::FULL}) &&
         IsOneOf(preparation.metadata.staticMetadata,
                 {OutputPreparationSupport::UNSUPPORTED, OutputPreparationSupport::SUPPORTED}) &&
         IsOneOf(preparation.metadata.nativeHlg,
                 {OutputPreparationSupport::UNSUPPORTED, OutputPreparationSupport::SUPPORTED}) &&
         IsOneOf(preparation.metadata.kind,
                 {OutputMetadataPreparationKind::PREPARED_RESOURCE,
                  OutputMetadataPreparationKind::NATIVE_SDR,
                  OutputMetadataPreparationKind::GAMESCOPE_WSI_HDR10}) &&
         IsOneOf(preparation.target.encoding,
                 {OutputEncoding::SDR_BT709, OutputEncoding::PQ_BT2020, OutputEncoding::HLG_BT2020,
                  OutputEncoding::NATIVE_DOLBY_VISION, OutputEncoding::INVALID}) &&
         IsOneOf(preparation.target.range, {OutputColorRange::LIMITED, OutputColorRange::FULL}) &&
         IsOneOf(preparation.target.format,
                 {VideoRenderTargetFormat::RGBA8, VideoRenderTargetFormat::RGBA16_FLOAT,
                  VideoRenderTargetFormat::RGBA16_FLOAT_OR_BETTER}) &&
         IsOneOf(preparation.target.nativeHlg,
                 {OutputPreparationSupport::UNSUPPORTED, OutputPreparationSupport::SUPPORTED}) &&
         IsOneOf(preparation.gui.encoding,
                 {GuiCompositeEncoding::SDR_DIRECT, GuiCompositeEncoding::SDR_IN_PQ,
                  GuiCompositeEncoding::SDR_IN_HLG}) &&
         IsOneOf(preparation.gui.range, {OutputColorRange::LIMITED, OutputColorRange::FULL}) &&
         IsOneOf(preparation.gui.nativeHlg,
                 {OutputPreparationSupport::UNSUPPORTED, OutputPreparationSupport::SUPPORTED});
}
} // namespace

bool HasSameOutputAdapterEnvironment(const VideoOutputAdapterPreparation& left,
                                     const VideoOutputAdapterPreparation& right)
{
  return left.surface.generation == right.surface.generation &&
         left.surface.encoding == right.surface.encoding &&
         left.surface.channelDepth == right.surface.channelDepth &&
         left.surface.range == right.surface.range &&
         left.surface.nativeHlg == right.surface.nativeHlg &&
         left.metadata.generation == right.metadata.generation &&
         left.metadata.encoding == right.metadata.encoding &&
         left.metadata.primaries == right.metadata.primaries &&
         left.metadata.transfer == right.metadata.transfer &&
         left.metadata.range == right.metadata.range &&
         left.metadata.staticMetadata == right.metadata.staticMetadata &&
         left.metadata.nativeHlg == right.metadata.nativeHlg &&
         left.metadata.preparedResourceGeneration == right.metadata.preparedResourceGeneration &&
         left.metadata.kind == right.metadata.kind &&
         left.metadata.retainedRuntimeMetadata == right.metadata.retainedRuntimeMetadata &&
         left.target.executionContextGeneration == right.target.executionContextGeneration &&
         left.target.encoding == right.target.encoding && left.target.range == right.target.range &&
         left.target.allocationWidth == right.target.allocationWidth &&
         left.target.allocationHeight == right.target.allocationHeight &&
         left.target.format == right.target.format &&
         left.target.nativeHlg == right.target.nativeHlg &&
         left.gui.generation == right.gui.generation && left.gui.encoding == right.gui.encoding &&
         left.gui.sdrReferenceWhiteNits == right.gui.sdrReferenceWhiteNits &&
         left.gui.range == right.gui.range && left.gui.nativeHlg == right.gui.nativeHlg &&
         left.gui.preparedResourceGeneration == right.gui.preparedResourceGeneration;
}

std::optional<OutputImageDescriptionContract> BuildOutputImageDescriptionPreparationContract(
    const VideoOutputColorState& output, OutputColorRange range)
{
  if (!IsVideoColorOutputStateValid(output))
    return std::nullopt;

  const auto normalized = NormalizeOutputDescription(output);
  if (!normalized)
    return std::nullopt;

  return OutputImageDescriptionContract{normalized->surface, normalized->primaries,
                                        normalized->transfer, range,
                                        output.outputSignal.staticMetadata};
}

std::optional<OutputSurfaceEncoding>
ResolveQualifiedOutputSurfaceEncoding(const VideoOutputColorState& output)
{
  if (!IsVideoColorOutputStateValid(output))
    return std::nullopt;

  const auto normalized = NormalizeOutputDescription(output);
  return normalized ? std::optional<OutputSurfaceEncoding>{normalized->surface} : std::nullopt;
}

std::optional<GuiCompositeEncoding> ResolveGuiCompositeEncoding(
    const VideoOutputColorState& output)
{
  if (!IsVideoColorOutputStateValid(output))
    return std::nullopt;

  const auto normalized = NormalizeOutputDescription(output);
  return normalized ? std::optional<GuiCompositeEncoding>{normalized->gui} : std::nullopt;
}

VideoOutputContractBuildResult BuildVideoOutputContracts(
    const VideoOutputPolicyContract& policy, const VideoOutputAdapterPreparation& preparation)
{
  VideoOutputContractBuildResult result;
  result.generations = {policy.rendererGeneration,
                        policy.displayGeneration,
                        policy.settingsGeneration,
                        preparation.surface.generation,
                        preparation.metadata.generation,
                        preparation.metadata.preparedResourceGeneration,
                        preparation.target.generation,
                        preparation.target.executionContextGeneration,
                        preparation.gui.generation,
                        preparation.gui.preparedResourceGeneration};

  if (policy.rendererGeneration == 0 || policy.displayGeneration == 0 ||
      policy.settingsGeneration == 0)
  {
    result.status = VideoOutputContractBuildStatus::INVALID_POLICY_GENERATION;
    return result;
  }
  if (!IsVideoColorOutputStateValid(policy.desiredOutput))
  {
    result.status = VideoOutputContractBuildStatus::INVALID_OUTPUT_STATE;
    return result;
  }
  if (policy.outputEnvironment)
  {
    const auto& environment = *policy.outputEnvironment;
    if (!environment.IsValidForDisplay(policy.displayGeneration) ||
        !environment.HasAuthoritativeGuiFacts())
    {
      result.status = VideoOutputContractBuildStatus::UNAVAILABLE_OUTPUT_ENVIRONMENT;
      return result;
    }
  }
  if (!HasValidAdapterEnums(preparation))
  {
    result.status = VideoOutputContractBuildStatus::INVALID_ADAPTER_FACTS;
    return result;
  }

  const auto normalized = NormalizeOutputDescription(policy.desiredOutput);
  if (!normalized)
  {
    result.status = VideoOutputContractBuildStatus::UNSUPPORTED_OUTPUT_ENCODING;
    return result;
  }
  if (preparation.surface.generation == 0 || preparation.surface.channelDepth == 0)
  {
    result.status = VideoOutputContractBuildStatus::MISSING_SURFACE_FACTS;
    return result;
  }
  // Gamescope's PQ WSI signalling capability is distinct from optional source HDR metadata.
  // Only an explicit OMIT policy may prepare an absent payload; a present payload still
  // requires an equivalent-source decision and complete, structurally valid metadata.
  // This grants no Vulkan swapchain, metadata dispatch or presentation authority.
  const auto& gamescopeSignal = policy.desiredOutput.outputSignal;
  const bool gamescopeMetadataPolicyValid =
      (gamescopeSignal.decision == OutputStaticMetadataDecision::OMIT &&
       gamescopeSignal.equivalence == OutputMetadataEquivalence::NOT_PROVEN &&
       !gamescopeSignal.staticMetadata.masteringDisplay &&
       !gamescopeSignal.staticMetadata.contentLight) ||
      (gamescopeSignal.decision == OutputStaticMetadataDecision::PRESERVE_EQUIVALENT_SOURCE &&
       gamescopeSignal.equivalence != OutputMetadataEquivalence::NOT_PROVEN &&
       gamescopeSignal.staticMetadata.masteringDisplay &&
       gamescopeSignal.staticMetadata.masteringDisplay->primaries &&
       gamescopeSignal.staticMetadata.masteringDisplay->luminance &&
       gamescopeSignal.staticMetadata.contentLight &&
       gamescopeSignal.staticMetadata.IsStructurallyValid());

  if (preparation.metadata.generation == 0 ||
      (preparation.metadata.retainedRuntimeMetadata &&
       (!preparation.metadata.retainedRuntimeMetadata->IsValid() ||
        preparation.metadata.kind != OutputMetadataPreparationKind::PREPARED_RESOURCE ||
        preparation.metadata.encoding != OutputSurfaceEncoding::PQ ||
        policy.desiredOutput.mode != VideoOutputMode::HDR_PQ ||
        policy.desiredOutput.encoding != OutputEncoding::PQ_BT2020)) ||
      (preparation.metadata.kind == OutputMetadataPreparationKind::PREPARED_RESOURCE &&
       preparation.metadata.preparedResourceGeneration == 0) ||
      (preparation.metadata.kind == OutputMetadataPreparationKind::NATIVE_SDR &&
       (preparation.metadata.preparedResourceGeneration != 0 ||
        preparation.metadata.encoding != OutputSurfaceEncoding::SDR ||
        preparation.metadata.primaries != OutputColorPrimaries::BT709 ||
        preparation.metadata.transfer != OutputColorTransfer::SDR ||
        preparation.metadata.staticMetadata != OutputPreparationSupport::UNSUPPORTED ||
        preparation.metadata.nativeHlg != OutputPreparationSupport::UNSUPPORTED)) ||
      (preparation.metadata.kind == OutputMetadataPreparationKind::GAMESCOPE_WSI_HDR10 &&
       (preparation.metadata.preparedResourceGeneration != 0 ||
        preparation.metadata.encoding != OutputSurfaceEncoding::PQ ||
        preparation.metadata.primaries != OutputColorPrimaries::BT2020 ||
        preparation.metadata.transfer != OutputColorTransfer::PQ ||
        preparation.metadata.staticMetadata != OutputPreparationSupport::SUPPORTED ||
        preparation.metadata.nativeHlg != OutputPreparationSupport::UNSUPPORTED ||
        policy.desiredOutput.encoding != OutputEncoding::PQ_BT2020 ||
        policy.desiredOutput.mode != VideoOutputMode::HDR_PQ ||
        !gamescopeMetadataPolicyValid)))
  {
    result.status = VideoOutputContractBuildStatus::MISSING_METADATA_FACTS;
    return result;
  }
  if (preparation.target.generation == 0 || preparation.target.executionContextGeneration == 0 ||
      preparation.target.allocationWidth == 0 || preparation.target.allocationHeight == 0)
  {
    result.status = VideoOutputContractBuildStatus::MISSING_TARGET_FACTS;
    return result;
  }
  if (preparation.gui.generation == 0 || !std::isfinite(preparation.gui.sdrReferenceWhiteNits) ||
      preparation.gui.sdrReferenceWhiteNits <= 0.0F)
  {
    result.status = VideoOutputContractBuildStatus::MISSING_GUI_FACTS;
    return result;
  }

  if (preparation.surface.encoding != normalized->surface ||
      preparation.metadata.encoding != normalized->surface ||
      preparation.metadata.primaries != normalized->primaries ||
      preparation.metadata.transfer != normalized->transfer ||
      preparation.target.encoding != policy.desiredOutput.encoding ||
      preparation.gui.encoding != normalized->gui)
  {
    result.status = VideoOutputContractBuildStatus::UNSUPPORTED_OUTPUT_ENCODING;
    return result;
  }

  if (preparation.surface.range != preparation.metadata.range ||
      preparation.surface.range != preparation.target.range ||
      preparation.surface.range != preparation.gui.range)
  {
    result.status = VideoOutputContractBuildStatus::INCOHERENT_RANGE;
    return result;
  }
  if (policy.outputEnvironment &&
      (preparation.gui.range != *policy.outputEnvironment->range ||
       preparation.gui.sdrReferenceWhiteNits !=
           *policy.outputEnvironment->guiReferenceWhiteNits))
  {
    result.status = VideoOutputContractBuildStatus::INCOHERENT_GUI_ENVIRONMENT;
    return result;
  }

  if (HasStaticMetadata(policy.desiredOutput.outputSignal.staticMetadata) &&
      preparation.metadata.staticMetadata != OutputPreparationSupport::SUPPORTED)
  {
    result.status = VideoOutputContractBuildStatus::STATIC_METADATA_UNSUPPORTED;
    return result;
  }

  if (policy.desiredOutput.encoding == OutputEncoding::HLG_BT2020 &&
      (preparation.surface.nativeHlg != OutputPreparationSupport::SUPPORTED ||
       preparation.metadata.nativeHlg != OutputPreparationSupport::SUPPORTED ||
       preparation.target.nativeHlg != OutputPreparationSupport::SUPPORTED ||
       preparation.gui.nativeHlg != OutputPreparationSupport::SUPPORTED))
  {
    result.status = VideoOutputContractBuildStatus::NATIVE_HLG_PATH_UNPROVEN;
    return result;
  }

  result.contracts.surface = {normalized->surface, preparation.surface.channelDepth,
                              preparation.surface.range};
  result.contracts.metadata = {normalized->surface,
                               normalized->primaries,
                               normalized->transfer,
                               preparation.metadata.range,
                               policy.desiredOutput.outputSignal.staticMetadata};
  result.contracts.target = {policy.desiredOutput.encoding,
                             normalized->primaries,
                             normalized->transfer,
                             preparation.target.range,
                             policy.desiredOutput.renderTarget.minimumLuminanceNits,
                             policy.desiredOutput.renderTarget.peakLuminanceNits,
                             policy.desiredOutput.renderTarget.luminanceSource,
                             preparation.target.allocationWidth,
                             preparation.target.allocationHeight,
                             preparation.target.format,
                             preparation.target.executionContextGeneration};
  result.contracts.gui = {normalized->gui,
                          policy.outputEnvironment
                              ? *policy.outputEnvironment->guiReferenceWhiteNits
                              : preparation.gui.sdrReferenceWhiteNits,
                          policy.outputEnvironment ? *policy.outputEnvironment->range
                                                    : preparation.gui.range};
  result.contracts.participants = OutputParticipantComposition::VIDEO_GUI;
  result.contracts.videoRenderTargetRequired = true;
  result.contracts.outputWidth = preparation.target.allocationWidth;
  result.contracts.outputHeight = preparation.target.allocationHeight;
  result.contracts.executionContextGeneration =
      preparation.target.executionContextGeneration;
  result.status = VideoOutputContractBuildStatus::VALID;
  return result;
}

bool HasSameQualifiedOutputPolicyContract(const VideoOutputPolicyContract& left,
                                          const VideoOutputPolicyContract& right)
{
  if (!HasSameOutputState(left.desiredOutput, right.desiredOutput) ||
      left.rendererGeneration != right.rendererGeneration ||
      left.displayGeneration != right.displayGeneration ||
      left.settingsGeneration != right.settingsGeneration || left.execution != right.execution ||
      left.safeFallbackExecution != right.safeFallbackExecution ||
      left.outputEnvironment.has_value() != right.outputEnvironment.has_value())
  {
    return false;
  }

  return !left.outputEnvironment ||
         HasSameOutputEnvironmentSnapshot(*left.outputEnvironment, *right.outputEnvironment);
}

std::optional<GuiCompositePreparationRequest> BuildGuiCompositePreparationRequest(
    const OutputPresentationAuthorization& authorization, const VideoOutputPolicyContract& policy)
{
  if (!authorization.IsValid() || !policy.outputEnvironment)
    return std::nullopt;

  const auto& environment = *policy.outputEnvironment;
  if (!environment.IsValidForDisplay(policy.displayGeneration) ||
      !environment.HasAuthoritativeGuiFacts())
  {
    return std::nullopt;
  }

  const auto guiEncoding = ResolveGuiCompositeEncoding(policy.desiredOutput);
  if (!guiEncoding || *guiEncoding == GuiCompositeEncoding::SDR_DIRECT)
    return std::nullopt;

  const GuiCompositeContract contract{*guiEncoding, *environment.guiReferenceWhiteNits,
                                      *environment.range};
  GuiCompositePreparationRequest request{authorization, environment, contract};
  return request.IsValid() ? std::optional<GuiCompositePreparationRequest>{std::move(request)}
                           : std::nullopt;
}

std::optional<GuiCompositePreparationRequest> BuildGuiCompositePreparationRequest(
    const OutputPresentationAuthorization& authorization,
    const VideoOutputPolicyContract& policy,
    const VideoOutputAdapterPreparation& preparation)
{
  if (!authorization.IsValid() || !policy.outputEnvironment)
    return std::nullopt;

  const auto contracts = BuildVideoOutputContracts(policy, preparation);
  if (!contracts.IsValid())
    return std::nullopt;

  GuiCompositePreparationRequest request{authorization, *policy.outputEnvironment,
                                         contracts.contracts.gui};
  return request.IsValid() ? std::optional<GuiCompositePreparationRequest>{std::move(request)}
                           : std::nullopt;
}

} // namespace KODI::VIDEO
