/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */
#include "LibplaceboTargetFrameBuilder.h"

#include "LibplaceboFELCapability.h"

#include "cores/VideoPlayer/VideoColorRenderExecution.h"
#include "cores/VideoPlayer/VideoOutputSemanticTypes.h"

#include <cmath>
#include <optional>

namespace KODI::VIDEO::LIBPLACEBO
{
namespace
{
bool IsQualifiedColorProcessorExecution(const KODI::VIDEO::VideoColorRenderRequest& request)
{
  using namespace KODI::VIDEO;
  return (request.disposition == PolicyDisposition::SUPPORTED &&
          request.execution == ColorExecutionDisposition::QUALIFIED &&
          request.safeFallbackExecution == SafeFallbackExecution::NONE) ||
         (request.disposition == PolicyDisposition::SAFE_FALLBACK &&
          request.execution == ColorExecutionDisposition::SAFE_FALLBACK &&
          request.safeFallbackExecution == SafeFallbackExecution::QUALIFIED_PROCESSING);
}

bool HasCompatibleHdr10Base(const KODI::VIDEO::VideoColorRenderRequest& request)
{
  using namespace KODI::VIDEO;
  return request.source.dolbyVision &&
         request.source.dolbyVision->baseLayerCompatibility ==
             DolbyVisionBaseLayerCompatibility::HDR10_COMPATIBLE &&
         (request.source.classification == VideoSourceClassification::DOLBY_VISION_PROFILE_7 ||
          request.source.classification == VideoSourceClassification::DOLBY_VISION_PROFILE_8_1 ||
          request.source.classification == VideoSourceClassification::DOLBY_VISION_UNSUPPORTED ||
          (request.source.classification == VideoSourceClassification::DOLBY_VISION_PROFILE_10 &&
           request.source.dolbyVision->compatibilityId == 1));
}

bool HasCompatibleHlgBase(const KODI::VIDEO::VideoColorRenderRequest& request)
{
  using namespace KODI::VIDEO;
  return request.source.dolbyVision &&
         request.source.dolbyVision->baseLayerCompatibility ==
             DolbyVisionBaseLayerCompatibility::HLG_COMPATIBLE &&
         (request.source.classification == VideoSourceClassification::DOLBY_VISION_PROFILE_8_4 ||
          (request.source.classification == VideoSourceClassification::DOLBY_VISION_PROFILE_10 &&
           request.source.dolbyVision->compatibilityId == 4));
}

bool RequiresUsableDolbyVisionRpu(KODI::VIDEO::VideoSourceClassification classification)
{
  return classification != KODI::VIDEO::VideoSourceClassification::DOLBY_VISION_UNSUPPORTED;
}

bool IsSupportedSourceScanMode(KODI::VIDEO::SourceScanMode scanMode)
{
  return scanMode == KODI::VIDEO::SourceScanMode::PROGRESSIVE ||
         scanMode == KODI::VIDEO::SourceScanMode::INTERLACED;
}

bool ResolveTargetTransfer(const KODI::VIDEO::VideoOutputColorState& output,
                           enum pl_color_transfer& transfer)
{
  using namespace KODI::VIDEO;
  enum pl_color_transfer encodedTransfer{};
  switch (output.encoding)
  {
    case OutputEncoding::SDR_BT709:
      encodedTransfer = PL_COLOR_TRC_BT_1886;
      break;
    case OutputEncoding::PQ_BT2020:
      encodedTransfer = PL_COLOR_TRC_PQ;
      break;
    default:
      return false;
  }

  switch (output.renderTarget.mode)
  {
    case VideoRenderTargetColorState::TargetMode::LEGACY_ENCODED_OUTPUT:
      transfer = encodedTransfer;
      return true;
    case VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT:
      transfer = PL_COLOR_TRC_LINEAR;
      return true;
  }
  return false;
}


// libplacebo reads min_luma == 0 as "unknown". The HDR composition target is
// handed over with a linear transfer, which libplacebo classes as SDR, so an
// unknown black would default to max_luma / PL_COLOR_SDR_CONTRAST (1 nit for a
// 1000-nit panel) instead of the HDR black that a PQ target gets. The target
// is a PQ display, so state the HDR black explicitly, as the GL translation
// already does.
[[nodiscard]] float ResolveHdrTargetMinimumLuminance(const std::optional<float>& minimumNits)
{
  return minimumNits && *minimumNits > 0.0F ? *minimumNits : PL_COLOR_HDR_BLACK;
}

} // namespace

bool IsS06SdrProcessingAdmitted(const KODI::VIDEO::VideoColorRenderRequest& request)
{
  using namespace KODI::VIDEO;
  return request.source.classification == VideoSourceClassification::SDR &&
         request.desiredOutput.encoding == OutputEncoding::SDR_BT709 &&
         request.desiredOutput.mode == VideoOutputMode::SDR &&
         request.disposition == PolicyDisposition::SUPPORTED &&
         request.execution == ColorExecutionDisposition::QUALIFIED &&
         request.safeFallbackExecution == SafeFallbackExecution::NONE &&
         request.processing.path == ProcessingPath::COLOR_PROCESSOR &&
         request.processing.dolbyVisionReshape == DolbyVisionReshapeMode::NONE &&
         request.processing.toneMap == ToneMapMode::NONE &&
         request.processing.dynamicMetadata == DynamicMetadataMode::NONE &&
         request.processing.colorMap.mode == VideoColorMapMode::LIBPLACEBO_DEFAULTS &&
         request.processing.colorMap.peakDetection == VideoPeakDetectionMode::DISABLED &&
         IsSupportedSourceScanMode(request.scanMode) && !request.displayPeakLuminanceNits;
}

bool IsS081StaticProcessingAdmitted(const KODI::VIDEO::VideoColorRenderRequest& request)
{
  using namespace KODI::VIDEO;
  if (!request.IsGenerationQualified() || !IsVideoColorProcessingStateValid(request.processing) ||
      !IsVideoColorOutputStateValid(request.desiredOutput) ||
      !IsQualifiedColorProcessorExecution(request) ||
      request.processing.path != ProcessingPath::COLOR_PROCESSOR ||
      request.processing.dynamicMetadata != DynamicMetadataMode::NONE ||
      !IsSupportedSourceScanMode(request.scanMode))
    return false;

  if (IsSdrToPqReferenceWhiteProcessingQualified(request))
    return true;

  const bool sdrToneMapped = request.desiredOutput.encoding == OutputEncoding::SDR_BT709 &&
                              request.desiredOutput.mode == VideoOutputMode::SDR &&
                              request.processing.toneMap == ToneMapMode::HDR_TO_SDR &&
                              request.processing.colorMap.mode ==
                                  VideoColorMapMode::EXPLICIT_TONE_MAP;
  const bool pqPeakDetected = request.desiredOutput.encoding == OutputEncoding::PQ_BT2020 &&
                              request.desiredOutput.mode == VideoOutputMode::HDR_PQ &&
                              request.processing.toneMap == ToneMapMode::NONE &&
                              request.processing.colorMap.mode ==
                                  VideoColorMapMode::DISPLAY_PEAK_ADAPTATION &&
                              IsVideoColorPeakDetectionQualified(request);
  return IsS06SdrProcessingAdmitted(request) ||
         (request.source.classification == VideoSourceClassification::HDR10 &&
          request.processing.dolbyVisionReshape == DolbyVisionReshapeMode::NONE &&
          (sdrToneMapped || pqPeakDetected)) ||
         (HasCompatibleHdr10Base(request) &&
          request.execution == ColorExecutionDisposition::SAFE_FALLBACK &&
          request.processing.dolbyVisionReshape != DolbyVisionReshapeMode::REQUIRED &&
          request.processing.dolbyVisionReshape != DolbyVisionReshapeMode::OPTIONAL_APPLY &&
          sdrToneMapped);
}

bool IsS082Hdr10PlusOrHlgProcessingAdmitted(
    const KODI::VIDEO::VideoColorRenderRequest& request)
{
  using namespace KODI::VIDEO;
  if (IsS081StaticProcessingAdmitted(request))
    return true;
  if (!request.IsGenerationQualified() || !IsVideoColorProcessingStateValid(request.processing) ||
      !IsVideoColorOutputStateValid(request.desiredOutput) ||
      !IsQualifiedColorProcessorExecution(request) ||
      request.processing.path != ProcessingPath::COLOR_PROCESSOR ||
      !IsSupportedSourceScanMode(request.scanMode))
    return false;

  const bool sdrTarget = request.desiredOutput.encoding == OutputEncoding::SDR_BT709 &&
                         request.desiredOutput.mode == VideoOutputMode::SDR;
  const bool pqTarget = request.desiredOutput.encoding == OutputEncoding::PQ_BT2020 &&
                        request.desiredOutput.mode == VideoOutputMode::HDR_PQ;
  const bool explicitToneMap =
      request.processing.colorMap.mode == VideoColorMapMode::EXPLICIT_TONE_MAP;
  const bool displayPeak =
      request.processing.colorMap.mode == VideoColorMapMode::DISPLAY_PEAK_ADAPTATION;

  if (request.source.classification == VideoSourceClassification::HDR10_PLUS &&
      request.processing.dynamicMetadata == DynamicMetadataMode::PROCESS)
    return (sdrTarget && request.processing.toneMap == ToneMapMode::HDR_TO_SDR && explicitToneMap) ||
           (pqTarget && request.processing.toneMap == ToneMapMode::NONE && displayPeak);

  if ((request.source.classification == VideoSourceClassification::HLG &&
       request.processing.dynamicMetadata == DynamicMetadataMode::NONE) ||
      (HasCompatibleHlgBase(request) &&
       request.execution == ColorExecutionDisposition::SAFE_FALLBACK &&
       request.processing.dolbyVisionReshape == DolbyVisionReshapeMode::OPTIONAL_SKIP &&
       request.processing.dynamicMetadata == DynamicMetadataMode::RETAIN_ONLY))
    return (sdrTarget && request.processing.toneMap == ToneMapMode::HLG_TO_SDR && explicitToneMap) ||
           (pqTarget && request.processing.toneMap == ToneMapMode::HLG_TO_PQ && displayPeak);

  return false;
}

bool IsS083DolbyVisionProcessingAdmitted(const KODI::VIDEO::VideoColorRenderRequest& request)
{
  using namespace KODI::VIDEO;
  const bool profile7NeutralNlq =
      request.source.classification == VideoSourceClassification::DOLBY_VISION_PROFILE_7 &&
      !RequiresDolbyVisionResidualReconstruction(request.source.dolbyVisionReshape);
  if (IsS082Hdr10PlusOrHlgProcessingAdmitted(request))
    return true;
  if (!request.IsGenerationQualified() || !request.source.IsStructurallyValid() ||
      !IsVideoColorProcessingStateValid(request.processing) ||
      !IsVideoColorOutputStateValid(request.desiredOutput) ||
      !IsQualifiedColorProcessorExecution(request) ||
      request.processing.path != ProcessingPath::COLOR_PROCESSOR ||
      request.processing.dynamicMetadata != DynamicMetadataMode::PROCESS ||
      !IsSupportedSourceScanMode(request.scanMode) ||
      (request.processing.dolbyVisionReshape != DolbyVisionReshapeMode::REQUIRED &&
       request.processing.dolbyVisionReshape != DolbyVisionReshapeMode::OPTIONAL_APPLY) ||
      (RequiresUsableDolbyVisionRpu(request.source.classification) &&
       !request.source.dynamicMetadata.dolbyVisionRpu.HasUsableDynamicMetadata()) ||
      !request.source.dolbyVision ||
      request.source.dolbyVision->residualRequirement != DolbyVisionResidualRequirement::NONE ||
      !request.source.dolbyVisionReshape.IsComplete() ||
      (!profile7NeutralNlq && (request.source.dolbyVisionReshape.hasNlq ||
                               !request.source.dolbyVisionReshape.residualDisabled)) ||
      !request.source.dolbyVisionLuminance.present ||
      !request.source.dolbyVisionLuminance.IsStructurallyValid())
    return false;

  const bool sdrTarget = request.desiredOutput.encoding == OutputEncoding::SDR_BT709 &&
                         request.desiredOutput.mode == VideoOutputMode::SDR &&
                         request.processing.toneMap == ToneMapMode::HDR_TO_SDR &&
                         request.processing.colorMap.mode == VideoColorMapMode::EXPLICIT_TONE_MAP;
  const bool pqTarget = request.desiredOutput.encoding == OutputEncoding::PQ_BT2020 &&
                        request.desiredOutput.mode == VideoOutputMode::HDR_PQ &&
                        request.processing.toneMap == ToneMapMode::NONE &&
                        request.processing.colorMap.mode == VideoColorMapMode::DISPLAY_PEAK_ADAPTATION;
  return sdrTarget || pqTarget;
}

bool IsS084DolbyVisionFelProcessingAdmitted(
    const KODI::VIDEO::VideoColorRenderRequest& request)
{
#if PL_API_VER >= 367 && defined(PL_HAVE_DOVI)
  using namespace KODI::VIDEO;
  if (!request.IsGenerationQualified() || !request.source.IsStructurallyValid() ||
      !IsVideoColorProcessingStateValid(request.processing) ||
      !IsVideoColorOutputStateValid(request.desiredOutput) ||
      !IsQualifiedColorProcessorExecution(request) ||
      request.source.classification != VideoSourceClassification::DOLBY_VISION_PROFILE_7 ||
      request.processing.path != ProcessingPath::COLOR_PROCESSOR ||
      request.processing.dynamicMetadata != DynamicMetadataMode::PROCESS ||
      request.processing.dolbyVisionReshape != DolbyVisionReshapeMode::REQUIRED ||
      !IsSupportedSourceScanMode(request.scanMode) ||
      !request.source.dynamicMetadata.dolbyVisionRpu.HasUsableDynamicMetadata() ||
      !request.source.dolbyVision || request.source.dolbyVision->profile != 7 ||
      !request.source.dolbyVision->baseLayerPresent ||
      !request.source.dolbyVision->enhancementLayerPresent ||
      request.source.dolbyVision->residualRequirement != DolbyVisionResidualRequirement::REQUIRED ||
      !request.source.dolbyVisionReshape.IsComplete() ||
      !RequiresDolbyVisionResidualReconstruction(request.source.dolbyVisionReshape) ||
      !request.source.dolbyVisionLuminance.present ||
      !request.source.dolbyVisionLuminance.IsStructurallyValid())
    return false;

  const bool sdrTarget = request.desiredOutput.encoding == OutputEncoding::SDR_BT709 &&
                         request.desiredOutput.mode == VideoOutputMode::SDR &&
                         request.processing.toneMap == ToneMapMode::HDR_TO_SDR &&
                         request.processing.colorMap.mode == VideoColorMapMode::EXPLICIT_TONE_MAP;
  const bool pqTarget = request.desiredOutput.encoding == OutputEncoding::PQ_BT2020 &&
                        request.desiredOutput.mode == VideoOutputMode::HDR_PQ &&
                        request.processing.toneMap == ToneMapMode::NONE &&
                        request.processing.colorMap.mode ==
                            VideoColorMapMode::DISPLAY_PEAK_ADAPTATION;
  return sdrTarget || pqTarget;
#else
  static_cast<void>(request);
  return false;
#endif
}

bool IsJoinedNativePqProcessingAdmitted(const KODI::VIDEO::VideoColorRenderRequest& request)
{
  using namespace KODI::VIDEO;
  const bool qualifiedPq = request.desiredOutput.encoding == OutputEncoding::PQ_BT2020 &&
                           request.execution == ColorExecutionDisposition::QUALIFIED &&
                           request.disposition == PolicyDisposition::SUPPORTED &&
                           request.safeFallbackExecution == SafeFallbackExecution::NONE;
  if (!qualifiedPq)
    return false;
  switch (request.source.classification)
  {
    case VideoSourceClassification::HDR10:
      // The qualified F13 R3 HDR10 joined admission, unchanged.
      return true;
    case VideoSourceClassification::HDR10_PLUS:
    case VideoSourceClassification::HLG:
    case VideoSourceClassification::DOLBY_VISION_PROFILE_5:
    case VideoSourceClassification::DOLBY_VISION_PROFILE_7:
    case VideoSourceClassification::DOLBY_VISION_PROFILE_8_1:
      // Dynamic-metadata, HLG and Dolby Vision sources join only through the executor's own
      // S082/S083 (single layer) or S084 (FEL) processing contracts. A safe-fallback, direct
      // or otherwise unqualified shape keeps conventional rendering.
      return request.desiredOutput.mode == VideoOutputMode::HDR_PQ &&
             request.processing.path == ProcessingPath::COLOR_PROCESSOR &&
             (IsS083DolbyVisionProcessingAdmitted(request) ||
              IsS084DolbyVisionFelProcessingAdmitted(request));
    default:
      return false;
  }
}

LibplaceboTargetFrameBuildResult CLibplaceboTargetFrameBuilder::Build(
    LibplaceboRenderTargetBorrow borrow, const KODI::VIDEO::VideoColorRenderRequest& request) const
{
  if (!borrow.IsValid() || !borrow.View().IsStructurallyValid())
    return {LibplaceboTargetFrameBuildStatus::INVALID_TARGET, std::nullopt};
  if (!request.IsGenerationQualified() || !IsVideoColorProcessingStateValid(request.processing))
    return {LibplaceboTargetFrameBuildStatus::INVALID_QUALIFIED_REQUEST, std::nullopt};
  const auto& view = borrow.View();
  if (!IsLibplaceboRenderTargetTextureCompatible(view.descriptor.format, view.texture))
    return {LibplaceboTargetFrameBuildStatus::INVALID_TARGET, std::nullopt};

  pl_frame frame{};
  frame.num_planes = 1;
  frame.planes[0].texture = view.texture;
  frame.planes[0].components = 4;
  frame.planes[0].component_mapping[0] = PL_CHANNEL_R;
  frame.planes[0].component_mapping[1] = PL_CHANNEL_G;
  frame.planes[0].component_mapping[2] = PL_CHANNEL_B;
  frame.planes[0].component_mapping[3] = PL_CHANNEL_A;
  frame.repr.sys = PL_COLOR_SYSTEM_RGB;
  frame.repr.levels = PL_COLOR_LEVELS_FULL;
  frame.repr.alpha = PL_ALPHA_INDEPENDENT;
  frame.repr.bits.sample_depth = view.texture->params.format->component_depth[0];
  frame.repr.bits.color_depth = view.texture->params.format->component_depth[0];
  enum pl_color_transfer targetTransfer{};
  if (!ResolveTargetTransfer(request.desiredOutput, targetTransfer))
    return {LibplaceboTargetFrameBuildStatus::UNSUPPORTED_PROCESSING, std::nullopt};
  const bool linear = targetTransfer == PL_COLOR_TRC_LINEAR;
  if (linear && (!request.outputEnvironment ||
                 !request.outputEnvironment->HasAuthoritativeGuiFacts() ||
                 !request.outputEnvironment->IsValidForDisplay(request.displayGeneration)))
    return {LibplaceboTargetFrameBuildStatus::INVALID_TARGET_LUMINANCE, std::nullopt};
  switch (request.desiredOutput.encoding)
  {
    case KODI::VIDEO::OutputEncoding::SDR_BT709:
      if (request.desiredOutput.mode != KODI::VIDEO::VideoOutputMode::SDR ||
          !IsVideoColorOutputStateValid(request.desiredOutput))
        return {LibplaceboTargetFrameBuildStatus::INVALID_QUALIFIED_REQUEST, std::nullopt};
      if (!IsLibplaceboRenderTargetFormatSupportedForOutput(view.descriptor.format,
                                                            request.desiredOutput.encoding))
        return {LibplaceboTargetFrameBuildStatus::UNSUPPORTED_PROCESSING, std::nullopt};
      frame.color.primaries = PL_COLOR_PRIM_BT_709;
      frame.color.transfer = targetTransfer;
      // The Kodi SDR linear working unit and libplacebo PL_HDR_NORM both define 1.0 as
      // 203 nits. State that standard SDR white explicitly so tone mapping does not depend on
      // an implicit metadata default. The SDR output pass applies BT.1886 exactly once.
      static_assert(KODI::VIDEO::HdrLinearWorkingScale::NITS_PER_UNIT == PL_COLOR_SDR_WHITE);
      frame.color.hdr.max_luma = PL_COLOR_SDR_WHITE;
      frame.color.hdr.min_luma = PL_COLOR_SDR_WHITE / PL_COLOR_SDR_CONTRAST;
      break;
    case KODI::VIDEO::OutputEncoding::PQ_BT2020:
    {
      if (request.desiredOutput.mode != KODI::VIDEO::VideoOutputMode::HDR_PQ)
        return {LibplaceboTargetFrameBuildStatus::INVALID_QUALIFIED_REQUEST, std::nullopt};
      if (!IsLibplaceboRenderTargetFormatSupportedForOutput(view.descriptor.format,
                                                            request.desiredOutput.encoding))
        return {LibplaceboTargetFrameBuildStatus::UNSUPPORTED_PROCESSING, std::nullopt};
      const auto& target = request.desiredOutput.renderTarget;
      if (!target.peakLuminanceNits || !std::isfinite(*target.peakLuminanceNits) ||
          *target.peakLuminanceNits <= 0.0F ||
          target.luminanceSource == KODI::VIDEO::HdrOutputLuminanceSource::NONE ||
          (target.minimumLuminanceNits &&
           (!std::isfinite(*target.minimumLuminanceNits) || *target.minimumLuminanceNits < 0.0F ||
            *target.minimumLuminanceNits > *target.peakLuminanceNits)))
        return {LibplaceboTargetFrameBuildStatus::INVALID_TARGET_LUMINANCE, std::nullopt};
      frame.color.primaries = PL_COLOR_PRIM_BT_2020;
      frame.color.transfer = targetTransfer;
      frame.color.hdr.min_luma = ResolveHdrTargetMinimumLuminance(target.minimumLuminanceNits);
      frame.color.hdr.max_luma = *target.peakLuminanceNits;
      if (!IsVideoColorOutputStateValid(request.desiredOutput))
        return {LibplaceboTargetFrameBuildStatus::INVALID_QUALIFIED_REQUEST, std::nullopt};
      break;
    }
    default:
      return {LibplaceboTargetFrameBuildStatus::UNSUPPORTED_PROCESSING, std::nullopt};
  }
  frame.crop = {0.0f, 0.0f, static_cast<float>(view.descriptor.width),
                static_cast<float>(view.descriptor.height)};
  frame.rotation = PL_ROTATION_0;
  frame.acquire = nullptr;
  frame.release = nullptr;
  return {LibplaceboTargetFrameBuildStatus::SUCCESS,
          LibplaceboPreparedTargetFrame{std::move(borrow), frame}};
}

LibplaceboTargetFrameBuildResult CLibplaceboTargetFrameBuilder::BuildDirect(
    LibplaceboRenderTargetBorrow borrow,
    const KODI::VIDEO::DirectVideoExecutionAuthorization& authorization) const
{
  if (!borrow.IsValid() || !borrow.View().IsStructurallyValid())
    return {LibplaceboTargetFrameBuildStatus::INVALID_TARGET, std::nullopt};
  if (!authorization.IsGenerationQualified())
    return {LibplaceboTargetFrameBuildStatus::INVALID_QUALIFIED_REQUEST, std::nullopt};
  const auto& view = borrow.View();
  if (!IsLibplaceboRenderTargetTextureCompatible(view.descriptor.format, view.texture))
    return {LibplaceboTargetFrameBuildStatus::INVALID_TARGET, std::nullopt};

  pl_frame frame{};
  frame.num_planes = 1;
  frame.planes[0].texture = view.texture;
  frame.planes[0].components = 4;
  frame.planes[0].component_mapping[0] = PL_CHANNEL_R;
  frame.planes[0].component_mapping[1] = PL_CHANNEL_G;
  frame.planes[0].component_mapping[2] = PL_CHANNEL_B;
  frame.planes[0].component_mapping[3] = PL_CHANNEL_A;
  frame.repr.sys = PL_COLOR_SYSTEM_RGB;
  frame.repr.levels = PL_COLOR_LEVELS_FULL;
  frame.repr.alpha = PL_ALPHA_INDEPENDENT;
  frame.repr.bits.sample_depth = view.texture->params.format->component_depth[0];
  frame.repr.bits.color_depth = view.texture->params.format->component_depth[0];
  const auto& output = authorization.desiredOutput;
  enum pl_color_transfer targetTransfer{};
  if (!ResolveTargetTransfer(output, targetTransfer))
    return {LibplaceboTargetFrameBuildStatus::UNSUPPORTED_PROCESSING, std::nullopt};
  switch (output.encoding)
  {
    case KODI::VIDEO::OutputEncoding::SDR_BT709:
      if (output.mode != KODI::VIDEO::VideoOutputMode::SDR)
        return {LibplaceboTargetFrameBuildStatus::INVALID_QUALIFIED_REQUEST, std::nullopt};
      if (!IsLibplaceboRenderTargetFormatSupportedForOutput(view.descriptor.format,
                                                            output.encoding))
        return {LibplaceboTargetFrameBuildStatus::UNSUPPORTED_PROCESSING, std::nullopt};
      frame.color.primaries = PL_COLOR_PRIM_BT_709;
      frame.color.transfer = targetTransfer;
      static_assert(KODI::VIDEO::HdrLinearWorkingScale::NITS_PER_UNIT == PL_COLOR_SDR_WHITE);
      frame.color.hdr.max_luma = PL_COLOR_SDR_WHITE;
      frame.color.hdr.min_luma = PL_COLOR_SDR_WHITE / PL_COLOR_SDR_CONTRAST;
      break;
    case KODI::VIDEO::OutputEncoding::PQ_BT2020:
    {
      if (output.mode != KODI::VIDEO::VideoOutputMode::HDR_PQ ||
          !output.renderTarget.peakLuminanceNits ||
          !std::isfinite(*output.renderTarget.peakLuminanceNits) ||
          *output.renderTarget.peakLuminanceNits <= 0.0F)
      {
        return {LibplaceboTargetFrameBuildStatus::INVALID_TARGET_LUMINANCE, std::nullopt};
      }
      if (!IsLibplaceboRenderTargetFormatSupportedForOutput(view.descriptor.format,
                                                            output.encoding))
        return {LibplaceboTargetFrameBuildStatus::UNSUPPORTED_PROCESSING, std::nullopt};
      frame.color.primaries = PL_COLOR_PRIM_BT_2020;
      frame.color.transfer = targetTransfer;
      frame.color.hdr.min_luma =
          ResolveHdrTargetMinimumLuminance(output.renderTarget.minimumLuminanceNits);
      frame.color.hdr.max_luma = *output.renderTarget.peakLuminanceNits;
      break;
    }
    default:
      return {LibplaceboTargetFrameBuildStatus::UNSUPPORTED_PROCESSING, std::nullopt};
  }
  frame.crop = {0.0f, 0.0f, static_cast<float>(view.descriptor.width),
                static_cast<float>(view.descriptor.height)};
  frame.rotation = PL_ROTATION_0;
  frame.acquire = nullptr;
  frame.release = nullptr;
  return {LibplaceboTargetFrameBuildStatus::SUCCESS,
          LibplaceboPreparedTargetFrame{std::move(borrow), frame}};
}
} // namespace KODI::VIDEO::LIBPLACEBO
