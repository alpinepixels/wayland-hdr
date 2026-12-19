/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "VideoColorPolicy.h"

#include "utils/HDRCapabilities.h"

#include <cmath>
#include <utility>

namespace KODI::VIDEO
{

bool IsVideoToneMapMethodSupported(const RendererColorCapabilities& renderer,
                                  VideoToneMapMethod method) noexcept
{
  if (method == VideoToneMapMethod::OFF)
    return true;
  // A declared executor offers tone-map methods only if it admits an SDR tone-map operation.
  if (renderer.qualifiedOperations && !AdmitsSdrToneMap(*renderer.qualifiedOperations))
    return false;

  // The absent refinement preserves the established shared capability contract. Backends
  // with a known processor publish an explicit set so policy and settings use the same facts.
  if (!renderer.toneMapMethods)
    return method == VideoToneMapMethod::REINHARD || method == VideoToneMapMethod::HABLE;

  switch (method)
  {
    case VideoToneMapMethod::REINHARD:
      return HasToneMapMethodCapability(*renderer.toneMapMethods,
                                        VideoToneMapMethodCapability::REINHARD);
    case VideoToneMapMethod::HABLE:
      return HasToneMapMethodCapability(*renderer.toneMapMethods,
                                        VideoToneMapMethodCapability::HABLE);
    case VideoToneMapMethod::SPLINE:
      return HasToneMapMethodCapability(*renderer.toneMapMethods,
                                        VideoToneMapMethodCapability::SPLINE);
    case VideoToneMapMethod::BT2390:
      return HasToneMapMethodCapability(*renderer.toneMapMethods,
                                        VideoToneMapMethodCapability::BT2390);
    case VideoToneMapMethod::OFF:
    case VideoToneMapMethod::ACES:
      return false;
  }
  return false;
}

bool IsVideoToneMapParameterValid(VideoToneMapMethod method, double parameter) noexcept
{
  if (!std::isfinite(parameter))
    return false;

  switch (method)
  {
    case VideoToneMapMethod::OFF:
    case VideoToneMapMethod::HABLE:
    // Spline and BT.2390 execute with libplacebo's default curve constants.
    case VideoToneMapMethod::SPLINE:
    case VideoToneMapMethod::BT2390:
      return parameter == 1.0;
    case VideoToneMapMethod::REINHARD:
      return parameter >= VIDEO_REINHARD_CONTRAST_MIN &&
             parameter <= VIDEO_REINHARD_CONTRAST_MAX;
    case VideoToneMapMethod::ACES:
      return false;
  }
  return false;
}

double GetDefaultVideoToneMapParameter(VideoToneMapMethod method) noexcept
{
  return method == VideoToneMapMethod::REINHARD ? VIDEO_REINHARD_CONTRAST_DEFAULT : 1.0;
}

bool IsVideoToneMapSelectionSupported(const RendererColorCapabilities& renderer,
                                     VideoToneMapMethod method,
                                     float parameter) noexcept
{
  return IsVideoToneMapMethodSupported(renderer, method) &&
         IsVideoToneMapParameterValid(method, parameter);
}

bool HasSupportedVideoToneMapMethod(const RendererColorCapabilities& renderer) noexcept
{
  return IsVideoToneMapMethodSupported(renderer, VideoToneMapMethod::REINHARD) ||
         IsVideoToneMapMethodSupported(renderer, VideoToneMapMethod::HABLE) ||
         IsVideoToneMapMethodSupported(renderer, VideoToneMapMethod::SPLINE) ||
         IsVideoToneMapMethodSupported(renderer, VideoToneMapMethod::BT2390);
}

DolbyVisionReshapePreference ParseP81RouteOverride(std::string_view value) noexcept
{
  if (value == "auto")
    return DolbyVisionReshapePreference::AUTO;
  if (value == "base")
    return DolbyVisionReshapePreference::SKIP;
  if (value == "rpu")
    return DolbyVisionReshapePreference::APPLY;
  return DolbyVisionReshapePreference::INVALID;
}

namespace
{
constexpr VideoColorFallbackTrigger ALL_EXECUTION_FAILURES =
    VideoColorFallbackTrigger::SOURCE_IMPORT_FAILURE |
    VideoColorFallbackTrigger::METADATA_MAPPING_FAILURE |
    VideoColorFallbackTrigger::RENDER_FAILURE | VideoColorFallbackTrigger::TARGET_RESOURCE_FAILURE;

// An internal route probe can ask whether the decoded source and renderer have a PQ route
// before the compositor exposes active HDR luminance. It is not a display observation and
// must never escape as a VideoColorPolicyResult. Normal presentation retains every check.
struct PolicyRouteDisplay : DisplayColorCapabilities
{
  bool prospectiveNativeConfiguration{false};
};

bool HasPqRouteLuminancePrerequisite(const PolicyRouteDisplay& display)
{
  if (display.prospectiveNativeConfiguration)
    return true;
  return display.peakLuminanceNits && std::isfinite(*display.peakLuminanceNits) &&
         *display.peakLuminanceNits > 0.0F &&
         (!display.minimumLuminanceNits ||
          (std::isfinite(*display.minimumLuminanceNits) && *display.minimumLuminanceNits >= 0.0F &&
           *display.minimumLuminanceNits <= *display.peakLuminanceNits)) &&
         display.luminanceSource != HdrOutputLuminanceSource::NONE;
}

VideoOutputMode OutputMode(OutputEncoding encoding)
{
  switch (encoding)
  {
    case OutputEncoding::SDR_BT709:
      return VideoOutputMode::SDR;
    case OutputEncoding::PQ_BT2020:
      return VideoOutputMode::HDR_PQ;
    case OutputEncoding::HLG_BT2020:
      return VideoOutputMode::HDR_HLG;
    case OutputEncoding::NATIVE_DOLBY_VISION:
      return VideoOutputMode::NATIVE_DOLBY_VISION;
    case OutputEncoding::INVALID:
      return VideoOutputMode::INVALID;
  }
  return VideoOutputMode::INVALID;
}

bool PeakDetectionRequested(const VideoColorPolicySettings& settings);
bool WantsSdr(const DisplayColorCapabilities& display, const VideoColorPolicySettings& settings);
bool CanUseColorProcessor(const VideoColorPolicySettings& settings);

VideoColorPolicyResult Result(const VideoSourceColorState& source,
                              const RendererColorCapabilities& renderer,
                              const DisplayColorCapabilities& display,
                              const VideoColorPolicySettings& settings,
                              PolicyDisposition disposition,
                              ColorExecutionDisposition execution,
                              SafeFallbackExecution safeFallbackExecution,
                              PolicyReason reason,
                              VideoProcessingColorState processing = {},
                              OutputEncoding output = OutputEncoding::INVALID)
{
  VideoColorPolicyResult result;
  result.disposition = disposition;
  result.execution = execution;
  result.safeFallbackExecution = safeFallbackExecution;
  result.reason = reason;
  result.processing = processing;
  result.sdrOutputRouteRequired = WantsSdr(display, settings);
  result.colorProcessorAllowed = CanUseColorProcessor(settings);
  result.hdrOutputPreference = settings.hdrOutputPreference;
  result.hdrOutputRouteEnabled = display.hdrOutputRouteEnabled;
  result.toneMapPreference = settings.toneMapMethod;
  result.toneMapPreferenceParameter = settings.toneMapParameter;
  const bool qualifiedExecution =
      execution == ColorExecutionDisposition::QUALIFIED ||
      (execution == ColorExecutionDisposition::SAFE_FALLBACK &&
       safeFallbackExecution == SafeFallbackExecution::QUALIFIED_PROCESSING);
  if (qualifiedExecution && output == OutputEncoding::PQ_BT2020)
    result.processing.colorMap.mode = VideoColorMapMode::DISPLAY_PEAK_ADAPTATION;
  else if (qualifiedExecution && result.processing.toneMap != ToneMapMode::NONE)
  {
    result.processing.colorMap.mode = VideoColorMapMode::EXPLICIT_TONE_MAP;
    result.processing.colorMap.toneMapMethod = settings.toneMapMethod;
    result.processing.colorMap.toneMapParameter = settings.toneMapParameter;
    // HLG to SDR is not the user's tone map: the setting is HDR10's and its control is hidden for
    // HLG. It runs the ITU-R BT.2390 EETF wherever the renderer executes it. A renderer that
    // cannot keeps its established selection.
    if (result.processing.toneMap == ToneMapMode::HLG_TO_SDR &&
        IsVideoToneMapSelectionSupported(renderer, VideoToneMapMethod::BT2390, 1.0F))
    {
      result.processing.colorMap.toneMapMethod = VideoToneMapMethod::BT2390;
      result.processing.colorMap.toneMapParameter = 1.0;
    }
  }
  else
    result.processing.colorMap.mode = VideoColorMapMode::LIBPLACEBO_DEFAULTS;
  if (qualifiedExecution && output == OutputEncoding::PQ_BT2020 &&
      source.classification == VideoSourceClassification::HDR10 &&
      PeakDetectionRequested(settings) && renderer.peakDetection && renderer.pqToneMapping &&
      processing.path == ProcessingPath::COLOR_PROCESSOR &&
      processing.dolbyVisionReshape == DolbyVisionReshapeMode::NONE &&
      processing.toneMap == ToneMapMode::NONE &&
      processing.dynamicMetadata == DynamicMetadataMode::NONE &&
      result.processing.colorMap.mode == VideoColorMapMode::DISPLAY_PEAK_ADAPTATION &&
      RendererAdmitsOperation(renderer, {QualifiedColorOperationKind::HDR10_TO_PQ, true}))
  {
    result.processing.colorMap.peakDetection = VideoPeakDetectionMode::ENABLED;
  }
  // The same per-scene source measurement drives an explicit HDR10-to-SDR tone map: the curve
  // then follows each scene's measured peak instead of the static mastering metadata. Same
  // source safety as the PQ route - plain HDR10, no Dolby Vision reshaping, no dynamic metadata.
  if (qualifiedExecution && output == OutputEncoding::SDR_BT709 &&
      source.classification == VideoSourceClassification::HDR10 &&
      PeakDetectionRequested(settings) && renderer.peakDetection && renderer.pqToneMapping &&
      processing.path == ProcessingPath::COLOR_PROCESSOR &&
      processing.dolbyVisionReshape == DolbyVisionReshapeMode::NONE &&
      processing.toneMap == ToneMapMode::HDR_TO_SDR &&
      processing.dynamicMetadata == DynamicMetadataMode::NONE &&
      result.processing.colorMap.mode == VideoColorMapMode::EXPLICIT_TONE_MAP &&
      RendererAdmitsOperation(renderer, {QualifiedColorOperationKind::HDR10_TO_SDR, true}))
  {
    result.processing.colorMap.peakDetection = VideoPeakDetectionMode::ENABLED;
  }
  // Scaler presets are sample reconstruction, granted on any route the
  // renderer executes itself (not on opaque native-platform presentation).
  if (renderer.scalerPresets && result.processing.path != ProcessingPath::NATIVE_PLATFORM &&
      result.processing.path != ProcessingPath::NONE &&
      IsVideoScalerPresetValid(settings.scalerPreset))
    result.processing.reconstruction.scaler = settings.scalerPreset;
  // Debanding is grain-free smoothing of the decoded samples: reconstruction like the scaler, so
  // granted on the same routes.
  if (renderer.debanding && result.processing.path != ProcessingPath::NATIVE_PLATFORM &&
      result.processing.path != ProcessingPath::NONE &&
      IsVideoDebandPresetValid(settings.debandPreset))
    result.processing.reconstruction.deband = settings.debandPreset;
  // Brightness and contrast are a colour transform on the source-encoded signal, so they execute
  // only where this route already processes colour. DIRECT keeps its no-transform contract.
  result.pictureAdjustmentEligible =
      renderer.pictureAdjustments && qualifiedExecution &&
      result.processing.path == ProcessingPath::COLOR_PROCESSOR &&
      result.processing.dolbyVisionReshape == DolbyVisionReshapeMode::NONE;
  if (result.pictureAdjustmentEligible && settings.pictureAdjustment.IsValid())
    result.processing.pictureAdjustment = ResolveVideoPictureAdjustment(
        settings.pictureAdjustment, source.encoding.transfer == AVCOL_TRC_SMPTE2084 ||
                                        source.encoding.transfer == AVCOL_TRC_ARIB_STD_B67);
  result.desiredOutput.encoding = output;
  result.desiredOutput.mode = OutputMode(output);
  result.desiredOutput.renderTarget.mode = renderer.renderTargetMode;
  if (output == OutputEncoding::PQ_BT2020 || output == OutputEncoding::HLG_BT2020 ||
      output == OutputEncoding::NATIVE_DOLBY_VISION)
  {
    result.desiredOutput.renderTarget.minimumLuminanceNits = display.minimumLuminanceNits;
    result.desiredOutput.renderTarget.peakLuminanceNits = display.peakLuminanceNits;
    result.desiredOutput.renderTarget.luminanceSource = display.luminanceSource;
  }

  const bool directPresentation =
      execution == ColorExecutionDisposition::DIRECT ||
      (execution == ColorExecutionDisposition::SAFE_FALLBACK &&
       safeFallbackExecution == SafeFallbackExecution::DIRECT_PRESENTATION);
  const bool unchangedProcessing =
      processing.path == ProcessingPath::DIRECT && processing.toneMap == ToneMapMode::NONE &&
      processing.dolbyVisionReshape != DolbyVisionReshapeMode::REQUIRED &&
      processing.dolbyVisionReshape != DolbyVisionReshapeMode::OPTIONAL_APPLY &&
      processing.dynamicMetadata != DynamicMetadataMode::PROCESS &&
      processing.colorMap.mode == VideoColorMapMode::LIBPLACEBO_DEFAULTS &&
      processing.colorMap.peakDetection == VideoPeakDetectionMode::DISABLED;
  const bool completeHdr10Signal =
      source.layout.IsStructurallyValid() && source.layout.sampleDepth >= 10 &&
      source.encoding.primaries == AVCOL_PRI_BT2020 &&
      source.encoding.transfer == AVCOL_TRC_SMPTE2084 &&
      source.encoding.matrix == AVCOL_SPC_BT2020_NCL &&
      source.encoding.range != VideoColorRange::UNKNOWN && output == OutputEncoding::PQ_BT2020;
  const bool hasStaticMetadata =
      source.staticMetadata.masteringDisplay || source.staticMetadata.contentLight;
  const bool directHdr10 =
      source.classification == VideoSourceClassification::HDR10 &&
      execution == ColorExecutionDisposition::DIRECT;
  const bool unchangedHdr10PlusBase =
      source.classification == VideoSourceClassification::HDR10_PLUS &&
      execution == ColorExecutionDisposition::SAFE_FALLBACK &&
      safeFallbackExecution == SafeFallbackExecution::DIRECT_PRESENTATION &&
      (processing.dynamicMetadata == DynamicMetadataMode::NONE ||
       processing.dynamicMetadata == DynamicMetadataMode::RETAIN_ONLY);
  if (directPresentation && unchangedProcessing && completeHdr10Signal && hasStaticMetadata &&
      (directHdr10 || unchangedHdr10PlusBase))
  {
    result.desiredOutput.outputSignal.decision =
        OutputStaticMetadataDecision::PRESERVE_EQUIVALENT_SOURCE;
    result.desiredOutput.outputSignal.equivalence =
        directHdr10 ? OutputMetadataEquivalence::PROVEN_SOURCE
                    : OutputMetadataEquivalence::PROVEN_COMPATIBLE_BASE;
    result.desiredOutput.outputSignal.staticMetadata = source.staticMetadata;
  }
  result.rendererGeneration = renderer.generation;
  result.displayGeneration = display.generation;
  result.settingsGeneration = settings.generation;
  return result;
}

VideoColorPolicyResult RejectResult(const VideoSourceColorState& source,
                                    const RendererColorCapabilities& renderer,
                                    const DisplayColorCapabilities& display,
                                    const VideoColorPolicySettings& settings,
                                    PolicyDisposition disposition,
                                    PolicyReason reason)
{
  return Result(source, renderer, display, settings, disposition,
                ColorExecutionDisposition::REJECT, SafeFallbackExecution::NONE, reason);
}

bool IsOpaque(const VideoSourceColorState& source)
{
  return source.layout.kind == VideoSourceLayoutKind::PLATFORM_OPAQUE;
}

bool IsImportable(const RendererColorCapabilities& renderer, SourceScanMode scanMode)
{
  if (scanMode == SourceScanMode::INTERLACED)
    return renderer.sourceImport == SourceImportCapability::FIELD_AWARE_IMPORTABLE;

  return renderer.sourceImport == SourceImportCapability::PROGRESSIVE_IMPORTABLE ||
         renderer.sourceImport == SourceImportCapability::FIELD_AWARE_IMPORTABLE;
}

PolicyReason ImportFailureReason(SourceScanMode scanMode)
{
  return scanMode == SourceScanMode::INTERLACED ? PolicyReason::INTERLACED_PROCESSING_UNAVAILABLE
                                                : PolicyReason::SOURCE_IMPORT_UNAVAILABLE;
}

bool WantsSdr(const DisplayColorCapabilities& display, const VideoColorPolicySettings& settings)
{
  return settings.hdrOutputPreference == HdrOutputPreference::FORCE_SDR || !display.hdrOutputRouteEnabled ||
         display.compositorOutputHdrState == std::optional<bool>{false};
}

bool CanToneMap(const VideoSourceColorState& source,
                const RendererColorCapabilities& renderer,
                SourceScanMode scanMode,
                const VideoColorPolicySettings& settings)
{
  // This capability describes the bounded HDR10 S081 route. ResolvePqOutput is also shared
  // by HDR10+, HLG and Dolby Vision base-layer paths, which must not inherit this admission.
  return source.classification == VideoSourceClassification::HDR10 && !source.dolbyVision &&
         !source.HasUsableDynamicMetadata() && renderer.pqToneMapping &&
         settings.toneMapMethod != VideoToneMapMethod::OFF &&
         HasSupportedVideoToneMapMethod(renderer) &&
         CanUseColorProcessor(settings) &&
         IsImportable(renderer, scanMode);
}

bool CanUseColorProcessor(const VideoColorPolicySettings& settings)
{
  return settings.rendererPreference != RendererPreference::DIRECT &&
         settings.rendererPreference != RendererPreference::NATIVE_PLATFORM;
}

bool PeakDetectionRequested(const VideoColorPolicySettings& settings)
{
  switch (settings.peakDetectionPreference)
  {
    case VideoPeakDetectionPreference::AUTO:
    case VideoPeakDetectionPreference::ON:
      return true;
    case VideoPeakDetectionPreference::OFF:
    default:
      return false;
  }
}

// Peak detection for HDR10 to the given output. A declared executor must admit the peak-detection
// variant of exactly that output's operation: admitting it for SDR says nothing about PQ.
bool CanOfferHdr10PeakDetection(const VideoSourceColorState& source,
                                const RendererColorCapabilities& renderer,
                                const VideoColorPolicySettings& settings,
                                SourceScanMode scanMode,
                                OutputEncoding output)
{
  const auto kind = output == OutputEncoding::SDR_BT709 ? QualifiedColorOperationKind::HDR10_TO_SDR
                                                        : QualifiedColorOperationKind::HDR10_TO_PQ;
  return source.classification == VideoSourceClassification::HDR10 && renderer.peakDetection &&
         renderer.pqToneMapping && IsImportable(renderer, scanMode) &&
         CanUseColorProcessor(settings) && RendererAdmitsOperation(renderer, {kind, true});
}

bool CanUseHdr10PeakDetection(const VideoSourceColorState& source,
                              const RendererColorCapabilities& renderer,
                              const VideoColorPolicySettings& settings,
                              SourceScanMode scanMode)
{
  // AUTO and ON currently share the same qualified execution envelope:
  // plain HDR10 PQ only. ON is an explicit request, but it never bypasses
  // source-safety, importability, renderer capability, or color-processor
  // qualification. Dolby Vision and HDR10+ retain stronger dynamic-metadata
  // authority; HLG and SDR remain outside this qualified path.
  return PeakDetectionRequested(settings) &&
         CanOfferHdr10PeakDetection(source, renderer, settings, scanMode,
                                    OutputEncoding::PQ_BT2020);
}

bool CanUseHdr10SignalContainment(const VideoSourceColorState& source,
                                  const RendererColorCapabilities& renderer,
                                  const VideoColorPolicySettings& settings,
                                  SourceScanMode scanMode)
{
  return source.classification == VideoSourceClassification::HDR10 && !source.dolbyVision &&
         !source.HasUsableDynamicMetadata() && renderer.hdr10SignalContainment &&
         CanUseColorProcessor(settings) && IsImportable(renderer, scanMode);
}

bool NativePresentationAvailable(const RendererColorCapabilities& renderer)
{
  return renderer.nativePlatformPresentation &&
         renderer.dolbyVision == DolbyVisionProcessingCapability::NATIVE_PLATFORM;
}

PolicyReason RpuFailureReason(DynamicMetadataStatus status)
{
  switch (status)
  {
    case DynamicMetadataStatus::ABSENT:
      return PolicyReason::DV_RPU_ABSENT;
    case DynamicMetadataStatus::UNVALIDATED:
      return PolicyReason::DV_RPU_UNVALIDATED;
    case DynamicMetadataStatus::MALFORMED:
      return PolicyReason::DV_RPU_MALFORMED;
    case DynamicMetadataStatus::UNSUPPORTED:
      return PolicyReason::DV_RPU_UNSUPPORTED;
    case DynamicMetadataStatus::VALID:
      return PolicyReason::NONE;
  }
  return PolicyReason::DV_RPU_UNSUPPORTED;
}

bool HasUsableRpu(const VideoSourceColorState& source)
{
  return source.dynamicMetadata.dolbyVisionRpu.HasUsableDynamicMetadata();
}

bool CanExecuteParsedDolbyVisionReshape(const VideoSourceColorState& source,
                                        const RendererColorCapabilities& renderer)
{
  switch (renderer.dolbyVision)
  {
    case DolbyVisionProcessingCapability::RESHAPE_ONLY:
      return source.classification == VideoSourceClassification::DOLBY_VISION_PROFILE_7
                 ? !RequiresDolbyVisionResidualReconstruction(source.dolbyVisionReshape)
                 : !source.dolbyVisionReshape.hasNlq;
    case DolbyVisionProcessingCapability::RESIDUAL_FEL:
      return true;
    case DolbyVisionProcessingCapability::NONE:
    case DolbyVisionProcessingCapability::NATIVE_PLATFORM:
      return false;
  }
  return false;
}

bool CanExecuteProfile7Fel(const VideoSourceColorState& source,
                           const RendererColorCapabilities& renderer)
{
  return renderer.dolbyVision == DolbyVisionProcessingCapability::RESIDUAL_FEL &&
         source.classification == VideoSourceClassification::DOLBY_VISION_PROFILE_7 &&
         source.dolbyVision && source.dolbyVision->profile == 7 &&
         source.dolbyVision->baseLayerPresent && source.dolbyVision->enhancementLayerPresent &&
         source.dolbyVision->residualRequirement == DolbyVisionResidualRequirement::REQUIRED &&
         HasUsableRpu(source) && source.dolbyVisionReshape.IsComplete() &&
         RequiresDolbyVisionResidualReconstruction(source.dolbyVisionReshape) &&
         source.dolbyVisionLuminance.present && source.dolbyVisionLuminance.IsStructurallyValid();
}

bool HasProvenBaseLayer(const VideoSourceColorState& source)
{
  return source.dolbyVision && source.dolbyVision->baseLayerCompatibility ==
                                   DolbyVisionBaseLayerCompatibility::HDR10_COMPATIBLE &&
         (source.classification != VideoSourceClassification::DOLBY_VISION_PROFILE_10 ||
          source.dolbyVision->compatibilityId == 1);
}

bool HasProvenHlgBaseLayer(const VideoSourceColorState& source)
{
  return source.dolbyVision && source.dolbyVision->baseLayerCompatibility ==
                                   DolbyVisionBaseLayerCompatibility::HLG_COMPATIBLE &&
         (source.classification == VideoSourceClassification::DOLBY_VISION_PROFILE_8_4 ||
          (source.classification == VideoSourceClassification::DOLBY_VISION_PROFILE_10 &&
           source.dolbyVision->compatibilityId == 4));
}

bool HasNoQualifiedProcessing(const VideoProcessingColorState& processing)
{
  return processing.dolbyVisionReshape == DolbyVisionReshapeMode::NONE &&
         processing.toneMap == ToneMapMode::NONE &&
         processing.dynamicMetadata == DynamicMetadataMode::NONE &&
         processing.colorMap.mode == VideoColorMapMode::LIBPLACEBO_DEFAULTS &&
         processing.colorMap.toneMapMethod == VideoToneMapMethod::OFF &&
         processing.colorMap.toneMapParameter == 1.0 &&
         processing.colorMap.peakDetection == VideoPeakDetectionMode::DISABLED &&
         processing.fallback.mode == VideoColorFallbackMode::NONE &&
         processing.fallback.allowedTriggers == VideoColorFallbackTrigger::NONE;
}

bool HasNoDirectExecutionFallback(const VideoProcessingColorState& processing)
{
  return processing.toneMap == ToneMapMode::NONE &&
         processing.colorMap.mode == VideoColorMapMode::LIBPLACEBO_DEFAULTS &&
         processing.colorMap.toneMapMethod == VideoToneMapMethod::OFF &&
         processing.colorMap.toneMapParameter == 1.0 &&
         processing.colorMap.peakDetection == VideoPeakDetectionMode::DISABLED &&
         processing.fallback.mode == VideoColorFallbackMode::NONE &&
         processing.fallback.allowedTriggers == VideoColorFallbackTrigger::NONE;
}

bool IsDirectOutputSignalingCoherent(const VideoOutputColorState& output)
{
  if (output.encoding == OutputEncoding::INVALID || output.mode == VideoOutputMode::INVALID ||
      !output.outputSignal.staticMetadata.IsStructurallyValid())
    return false;

  const auto& target = output.renderTarget;
  const auto& signal = output.outputSignal;
  const bool hasStaticMetadata =
      signal.staticMetadata.masteringDisplay || signal.staticMetadata.contentLight;
  if (signal.decision == OutputStaticMetadataDecision::DERIVE ||
      (signal.decision == OutputStaticMetadataDecision::OMIT &&
       (signal.equivalence != OutputMetadataEquivalence::NOT_PROVEN || hasStaticMetadata)) ||
      (signal.decision == OutputStaticMetadataDecision::PRESERVE_EQUIVALENT_SOURCE &&
       (signal.equivalence == OutputMetadataEquivalence::NOT_PROVEN || !hasStaticMetadata)))
    return false;

  const bool hasValidPeak =
      target.peakLuminanceNits && std::isfinite(*target.peakLuminanceNits) &&
      *target.peakLuminanceNits > 0.0F;
  const bool hasValidMinimum =
      !target.minimumLuminanceNits ||
      (std::isfinite(*target.minimumLuminanceNits) && *target.minimumLuminanceNits >= 0.0F &&
       hasValidPeak && *target.minimumLuminanceNits <= *target.peakLuminanceNits);

  if (output.encoding == OutputEncoding::PQ_BT2020)
    return output.mode == VideoOutputMode::HDR_PQ && hasValidPeak && hasValidMinimum &&
           target.luminanceSource != HdrOutputLuminanceSource::NONE;
  if (output.encoding == OutputEncoding::SDR_BT709)
    return output.mode == VideoOutputMode::SDR && !target.minimumLuminanceNits &&
           !target.peakLuminanceNits &&
           target.luminanceSource == HdrOutputLuminanceSource::NONE &&
           signal.decision == OutputStaticMetadataDecision::OMIT && !hasStaticMetadata;
  return hasValidMinimum && (!target.peakLuminanceNits || hasValidPeak);
}

bool IsDirectSignalEquivalent(const VideoSourceColorState& source,
                              const VideoColorPolicyResult& policy)
{
  if (source.classification == VideoSourceClassification::UNKNOWN)
    return false;

  switch (source.classification)
  {
    case VideoSourceClassification::SDR:
      return policy.desiredOutput.encoding == OutputEncoding::SDR_BT709 &&
             policy.desiredOutput.mode == VideoOutputMode::SDR;
    case VideoSourceClassification::HDR10:
      return policy.desiredOutput.encoding == OutputEncoding::PQ_BT2020 &&
             policy.desiredOutput.mode == VideoOutputMode::HDR_PQ;
    case VideoSourceClassification::HLG:
      return policy.desiredOutput.encoding == OutputEncoding::HLG_BT2020 &&
             policy.desiredOutput.mode == VideoOutputMode::HDR_HLG;
    case VideoSourceClassification::DOLBY_VISION_PROFILE_5:
    case VideoSourceClassification::DOLBY_VISION_PROFILE_7:
    case VideoSourceClassification::DOLBY_VISION_PROFILE_8_1:
    case VideoSourceClassification::DOLBY_VISION_PROFILE_8_4:
    case VideoSourceClassification::DOLBY_VISION_UNSUPPORTED:
      return policy.processing.path == ProcessingPath::NATIVE_PLATFORM &&
             policy.desiredOutput.encoding == OutputEncoding::NATIVE_DOLBY_VISION &&
             policy.desiredOutput.mode == VideoOutputMode::NATIVE_DOLBY_VISION;
    case VideoSourceClassification::DOLBY_VISION_PROFILE_10:
      return false;
    case VideoSourceClassification::HDR10_PLUS:
      return policy.processing.path == ProcessingPath::NATIVE_PLATFORM &&
             policy.desiredOutput.encoding == OutputEncoding::PQ_BT2020 &&
             policy.desiredOutput.mode == VideoOutputMode::HDR_PQ;
    case VideoSourceClassification::UNKNOWN:
      break;
    case VideoSourceClassification::CONTRADICTORY:
      return false;
  }
  return false;
}

bool IsSafeFallbackDirectValid(const VideoSourceColorState& source,
                               const VideoColorPolicyResult& policy)
{
  if (policy.processing.path != ProcessingPath::DIRECT ||
      !HasNoDirectExecutionFallback(policy.processing))
    return false;

  switch (source.classification)
  {
    case VideoSourceClassification::UNKNOWN:
      return policy.desiredOutput.encoding == OutputEncoding::SDR_BT709 &&
             policy.desiredOutput.mode == VideoOutputMode::SDR;
    case VideoSourceClassification::HDR10_PLUS:
      return policy.desiredOutput.encoding == OutputEncoding::PQ_BT2020 &&
             policy.desiredOutput.mode == VideoOutputMode::HDR_PQ &&
             (policy.processing.dynamicMetadata == DynamicMetadataMode::NONE ||
              policy.processing.dynamicMetadata == DynamicMetadataMode::RETAIN_ONLY);
    case VideoSourceClassification::DOLBY_VISION_PROFILE_7:
    case VideoSourceClassification::DOLBY_VISION_UNSUPPORTED:
      return policy.desiredOutput.encoding == OutputEncoding::PQ_BT2020 &&
             policy.desiredOutput.mode == VideoOutputMode::HDR_PQ && source.dolbyVision &&
             source.dolbyVision->baseLayerCompatibility ==
                 DolbyVisionBaseLayerCompatibility::HDR10_COMPATIBLE &&
             (policy.processing.dolbyVisionReshape == DolbyVisionReshapeMode::NONE ||
              policy.processing.dolbyVisionReshape == DolbyVisionReshapeMode::OPTIONAL_SKIP) &&
             policy.processing.dynamicMetadata != DynamicMetadataMode::PROCESS;
    case VideoSourceClassification::DOLBY_VISION_PROFILE_8_1:
      return policy.desiredOutput.encoding == OutputEncoding::PQ_BT2020 &&
             policy.desiredOutput.mode == VideoOutputMode::HDR_PQ && source.dolbyVision &&
             source.dolbyVision->profile == 8 && source.dolbyVision->compatibilityId == 1 &&
             source.dolbyVision->baseLayerPresent &&
             !source.dolbyVision->enhancementLayerPresent &&
             source.dolbyVision->residualRequirement == DolbyVisionResidualRequirement::NONE &&
             source.dolbyVision->baseLayerCompatibility ==
                 DolbyVisionBaseLayerCompatibility::HDR10_COMPATIBLE &&
             source.encoding.primaries == AVCOL_PRI_BT2020 &&
             source.encoding.transfer == AVCOL_TRC_SMPTE2084 &&
             source.encoding.matrix == AVCOL_SPC_BT2020_NCL &&
             policy.processing.dolbyVisionReshape == DolbyVisionReshapeMode::OPTIONAL_SKIP &&
             policy.processing.dynamicMetadata == DynamicMetadataMode::NONE;
    case VideoSourceClassification::DOLBY_VISION_PROFILE_8_4:
      return policy.desiredOutput.encoding == OutputEncoding::HLG_BT2020 &&
             policy.desiredOutput.mode == VideoOutputMode::HDR_HLG && source.dolbyVision &&
             source.dolbyVision->baseLayerCompatibility ==
                 DolbyVisionBaseLayerCompatibility::HLG_COMPATIBLE &&
             policy.processing.dolbyVisionReshape == DolbyVisionReshapeMode::OPTIONAL_SKIP &&
             policy.processing.dynamicMetadata != DynamicMetadataMode::PROCESS;
    case VideoSourceClassification::DOLBY_VISION_PROFILE_10:
      if (!source.dolbyVision ||
          (source.dolbyVision->compatibilityId != 1 &&
           source.dolbyVision->compatibilityId != 4))
        return false;
      if (source.dolbyVision->compatibilityId == 1 &&
          source.dolbyVision->baseLayerCompatibility ==
              DolbyVisionBaseLayerCompatibility::HDR10_COMPATIBLE)
        return policy.desiredOutput.encoding == OutputEncoding::PQ_BT2020 &&
               policy.desiredOutput.mode == VideoOutputMode::HDR_PQ &&
               (policy.processing.dolbyVisionReshape == DolbyVisionReshapeMode::NONE ||
                policy.processing.dolbyVisionReshape == DolbyVisionReshapeMode::OPTIONAL_SKIP) &&
               policy.processing.dynamicMetadata != DynamicMetadataMode::PROCESS;
      if (source.dolbyVision->compatibilityId == 4 &&
          source.dolbyVision->baseLayerCompatibility ==
              DolbyVisionBaseLayerCompatibility::HLG_COMPATIBLE)
        return policy.desiredOutput.encoding == OutputEncoding::HLG_BT2020 &&
               policy.desiredOutput.mode == VideoOutputMode::HDR_HLG &&
               policy.processing.dolbyVisionReshape == DolbyVisionReshapeMode::OPTIONAL_SKIP &&
               policy.processing.dynamicMetadata != DynamicMetadataMode::PROCESS;
      return false;
    case VideoSourceClassification::CONTRADICTORY:
    case VideoSourceClassification::SDR:
    case VideoSourceClassification::HDR10:
    case VideoSourceClassification::HLG:
    case VideoSourceClassification::DOLBY_VISION_PROFILE_5:
      return false;
  }
  return false;
}

VideoColorPolicyResult ResolvePqOutput(const VideoSourceColorState& source,
                                       const RendererColorCapabilities& renderer,
                                       const PolicyRouteDisplay& display,
                                       const VideoColorPolicySettings& settings,
                                       SourceScanMode scanMode,
                                       VideoProcessingColorState processing,
                                       PolicyDisposition disposition = PolicyDisposition::SUPPORTED,
                                       PolicyReason reason = PolicyReason::NONE)
{
  // Evaluate once so the decision evidence describes the same eligibility predicate used below.
  // CanToneMap is pure, and moving its evaluation before the output branch does not change the
  // chosen route.
  const bool canToneMap = CanToneMap(source, renderer, scanMode, settings);
  const auto withToneMapEvidence = [canToneMap](VideoColorPolicyResult result)
  {
    result.canToneMapEvaluated = true;
    result.canToneMap = canToneMap;
    return result;
  };
  // A compositor-managed output witnessed SDR still accepts PQ and maps it to SDR itself. Kodi's
  // own HDR-to-SDR route is preferred there; when Kodi will not tone-map, PQ goes to the
  // compositor instead of refusing playback. FORCE_SDR remains a request for Kodi's SDR output.
  const bool compositorToneMapping =
      !canToneMap && display.compositorOutputHdrState == std::optional<bool>{false} &&
      display.hdrOutputRouteEnabled &&
      settings.hdrOutputPreference != HdrOutputPreference::FORCE_SDR;
  if (compositorToneMapping && reason == PolicyReason::NONE)
    reason = PolicyReason::COMPOSITOR_TONE_MAPPING;
  if ((!WantsSdr(display, settings) || compositorToneMapping) && display.pqBt2020 &&
      HasPqRouteLuminancePrerequisite(display))
  {
    if (processing.path == ProcessingPath::NONE)
    {
      if (!IsImportable(renderer, scanMode))
        return withToneMapEvidence(RejectResult(
            source, renderer, display, settings, PolicyDisposition::UNSUPPORTED,
            ImportFailureReason(scanMode)));
      processing.path = (CanUseHdr10PeakDetection(source, renderer, settings, scanMode) ||
                         CanUseHdr10SignalContainment(source, renderer, settings, scanMode))
                            ? ProcessingPath::COLOR_PROCESSOR
                            : ProcessingPath::DIRECT;
    }
    if (disposition == PolicyDisposition::SAFE_FALLBACK)
    {
      auto result = Result(source, renderer, display, settings, disposition,
                           ColorExecutionDisposition::SAFE_FALLBACK,
                           processing.path == ProcessingPath::COLOR_PROCESSOR
                               ? SafeFallbackExecution::QUALIFIED_PROCESSING
                               : SafeFallbackExecution::DIRECT_PRESENTATION,
                           reason, processing, OutputEncoding::PQ_BT2020);
      result.peakDetectionEligible =
          CanOfferHdr10PeakDetection(source, renderer, settings, scanMode,
                                   OutputEncoding::PQ_BT2020);
      return withToneMapEvidence(std::move(result));
    }
    auto result = Result(source, renderer, display, settings, disposition,
                         processing.path == ProcessingPath::COLOR_PROCESSOR
                             ? ColorExecutionDisposition::QUALIFIED
                             : ColorExecutionDisposition::DIRECT,
                         SafeFallbackExecution::NONE, reason, processing,
                         OutputEncoding::PQ_BT2020);
    result.peakDetectionEligible =
        CanOfferHdr10PeakDetection(source, renderer, settings, scanMode,
                                   OutputEncoding::PQ_BT2020);
    return withToneMapEvidence(std::move(result));
  }

  if (canToneMap)
  {
    if (!IsVideoToneMapSelectionSupported(renderer, settings.toneMapMethod,
                                          settings.toneMapParameter))
      return withToneMapEvidence(RejectResult(
          source, renderer, display, settings, PolicyDisposition::UNSUPPORTED,
          PolicyReason::TONE_MAPPING_METHOD_UNSUPPORTED));

    processing.path = ProcessingPath::COLOR_PROCESSOR;
    processing.toneMap = ToneMapMode::HDR_TO_SDR;
    if (processing.fallback.mode == VideoColorFallbackMode::LEGACY_DIRECT)
      processing.fallback = {};
    const PolicyDisposition mappedDisposition =
        disposition == PolicyDisposition::SUPPORTED ? PolicyDisposition::SUPPORTED : disposition;
    auto result = Result(source, renderer, display, settings, mappedDisposition,
                         mappedDisposition == PolicyDisposition::SAFE_FALLBACK
                             ? ColorExecutionDisposition::SAFE_FALLBACK
                             : ColorExecutionDisposition::QUALIFIED,
                         mappedDisposition == PolicyDisposition::SAFE_FALLBACK
                             ? SafeFallbackExecution::QUALIFIED_PROCESSING
                             : SafeFallbackExecution::NONE,
                         reason, processing, OutputEncoding::SDR_BT709);
    // HDR10 tone mapped to SDR can measure scene peaks like the PQ route.
    result.peakDetectionEligible =
        !source.HasUsableDynamicMetadata() &&
        CanOfferHdr10PeakDetection(source, renderer, settings, scanMode,
                                   OutputEncoding::SDR_BT709);
    return withToneMapEvidence(std::move(result));
  }

  const PolicyReason failureReason = WantsSdr(display, settings)
                                         ? PolicyReason::TONE_MAPPING_UNAVAILABLE
                                     : display.pqBt2020 && !HasPqRouteLuminancePrerequisite(display)
                                         ? PolicyReason::HDR_TARGET_LUMINANCE_UNAVAILABLE
                                         : PolicyReason::HDR_DISPLAY_UNAVAILABLE;
  return withToneMapEvidence(RejectResult(source, renderer, display, settings,
                                          PolicyDisposition::UNSUPPORTED, failureReason));
}

VideoColorPolicyResult ResolveBaseLayer(const VideoSourceColorState& source,
                                        const RendererColorCapabilities& renderer,
                                        const PolicyRouteDisplay& display,
                                        const VideoColorPolicySettings& settings,
                                        SourceScanMode scanMode,
                                        DolbyVisionReshapeMode reshape,
                                        PolicyReason reason)
{
  VideoProcessingColorState processing;
  processing.dolbyVisionReshape = reshape;
  return ResolvePqOutput(source, renderer, display, settings, scanMode, processing,
                         PolicyDisposition::SAFE_FALLBACK, reason);
}

VideoColorPolicyResult ResolveHlgBaseLayer(const VideoSourceColorState& source,
                                           const RendererColorCapabilities& renderer,
                                           const PolicyRouteDisplay& display,
                                           const VideoColorPolicySettings& settings,
                                           SourceScanMode scanMode)
{
  if (!HasProvenHlgBaseLayer(source))
    return RejectResult(source, renderer, display, settings, PolicyDisposition::UNSUPPORTED,
                        PolicyReason::DV_BASE_LAYER_NOT_PROVEN);

  if (display.hdrOutputRouteEnabled && display.hlg == HlgOutputCapability::NATIVE_END_TO_END &&
      settings.hdrOutputPreference != HdrOutputPreference::FORCE_SDR)
  {
    if (!IsImportable(renderer, scanMode))
      return RejectResult(source, renderer, display, settings, PolicyDisposition::UNSUPPORTED,
                          ImportFailureReason(scanMode));

    return Result(source, renderer, display, settings, PolicyDisposition::SAFE_FALLBACK,
                  ColorExecutionDisposition::SAFE_FALLBACK,
                  SafeFallbackExecution::DIRECT_PRESENTATION,
                  PolicyReason::DV_BASE_LAYER_FALLBACK,
                  {ProcessingPath::DIRECT, DolbyVisionReshapeMode::OPTIONAL_SKIP,
                   ToneMapMode::NONE, DynamicMetadataMode::RETAIN_ONLY},
                  OutputEncoding::HLG_BT2020);
  }

  if (!IsImportable(renderer, scanMode) || !CanUseColorProcessor(settings))
    return RejectResult(source, renderer, display, settings, PolicyDisposition::UNSUPPORTED,
                        IsImportable(renderer, scanMode)
                            ? PolicyReason::HLG_NATIVE_OUTPUT_UNAVAILABLE
                            : ImportFailureReason(scanMode));

  const bool wantSdr = WantsSdr(display, settings);
  const bool canSdr = renderer.hlg == HlgProcessingCapability::CONVERT_TO_SDR ||
                      renderer.hlg == HlgProcessingCapability::CONVERT_TO_PQ_OR_SDR;
  const bool canPq = renderer.hlg == HlgProcessingCapability::CONVERT_TO_PQ ||
                    renderer.hlg == HlgProcessingCapability::CONVERT_TO_PQ_OR_SDR;

  if (wantSdr && canSdr)
    return Result(source, renderer, display, settings, PolicyDisposition::SAFE_FALLBACK,
                  ColorExecutionDisposition::SAFE_FALLBACK,
                  SafeFallbackExecution::QUALIFIED_PROCESSING,
                  PolicyReason::DV_BASE_LAYER_FALLBACK,
                  {ProcessingPath::COLOR_PROCESSOR, DolbyVisionReshapeMode::OPTIONAL_SKIP,
                   ToneMapMode::HLG_TO_SDR, DynamicMetadataMode::RETAIN_ONLY},
                  OutputEncoding::SDR_BT709);

  if (!wantSdr && display.pqBt2020 && canPq && HasPqRouteLuminancePrerequisite(display))
    return Result(source, renderer, display, settings, PolicyDisposition::SAFE_FALLBACK,
                  ColorExecutionDisposition::SAFE_FALLBACK,
                  SafeFallbackExecution::QUALIFIED_PROCESSING,
                  PolicyReason::DV_BASE_LAYER_FALLBACK,
                  {ProcessingPath::COLOR_PROCESSOR, DolbyVisionReshapeMode::OPTIONAL_SKIP,
                   ToneMapMode::HLG_TO_PQ, DynamicMetadataMode::RETAIN_ONLY},
                  OutputEncoding::PQ_BT2020);

  return RejectResult(source, renderer, display, settings, PolicyDisposition::UNSUPPORTED,
                      wantSdr ? PolicyReason::TONE_MAPPING_UNAVAILABLE
                              : PolicyReason::HLG_NATIVE_OUTPUT_UNAVAILABLE);
}
} // unnamed namespace

ColorPolicyTransportStatus ValidateColorPolicyTransport(
    const VideoSourceColorState& source, const VideoColorPolicyResult& policy)
{
  const auto& signal = policy.desiredOutput.outputSignal;
  const bool sdrToPq = source.classification == VideoSourceClassification::SDR &&
                       policy.desiredOutput.encoding == OutputEncoding::PQ_BT2020 &&
                       policy.desiredOutput.mode == VideoOutputMode::HDR_PQ;
  if (sdrToPq != policy.outputProcessingIntent.has_value())
    return ColorPolicyTransportStatus::INVALID_OUTPUT_EQUIVALENCE;
  if (sdrToPq)
  {
    const auto& intent = *policy.outputProcessingIntent;
    if (!intent.IsValid() || !HasLinearSdrRouteColorimetry(source) ||
        source.staticMetadata.masteringDisplay || source.staticMetadata.contentLight ||
        source.HasUsableDynamicMetadata() ||
        intent.sourceRequirement.rendererPolicyGeneration != policy.rendererGeneration ||
        intent.sourceRequirement.displayPolicyGeneration != policy.displayGeneration ||
        intent.sourceRequirement.settingsPolicyGeneration != policy.settingsGeneration ||
        policy.processing.colorMap.mode != VideoColorMapMode::SDR_TO_PQ_REFERENCE_WHITE ||
        policy.processing.path != ProcessingPath::COLOR_PROCESSOR ||
        policy.processing.dolbyVisionReshape != DolbyVisionReshapeMode::NONE ||
        policy.processing.toneMap != ToneMapMode::NONE ||
        policy.processing.dynamicMetadata != DynamicMetadataMode::NONE ||
        policy.desiredOutput.outputSignal.decision != OutputStaticMetadataDecision::OMIT ||
        policy.desiredOutput.renderTarget.mode !=
            VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT ||
        !policy.desiredOutput.renderTarget.peakLuminanceNits ||
        intent.guiReferenceWhiteNits >
            *policy.desiredOutput.renderTarget.peakLuminanceNits ||
        !policy.outputEnvironment || !policy.outputEnvironment->HasAuthoritativeGuiFacts() ||
        policy.outputEnvironment->Identity() != intent.outputEnvironment ||
        policy.outputEnvironment->range != intent.outputRange ||
        policy.outputEnvironment->guiReferenceWhiteNits != intent.guiReferenceWhiteNits ||
        policy.outputEnvironment->guiReferenceWhiteProvenance !=
            intent.guiReferenceWhiteProvenance)
      return ColorPolicyTransportStatus::INVALID_OUTPUT_EQUIVALENCE;
  }

  if (signal.decision == OutputStaticMetadataDecision::PRESERVE_EQUIVALENT_SOURCE &&
      (!HasSameStaticHdrMetadata(signal.staticMetadata, source.staticMetadata) ||
       (signal.equivalence == OutputMetadataEquivalence::PROVEN_SOURCE &&
        source.classification != VideoSourceClassification::HDR10) ||
       (signal.equivalence == OutputMetadataEquivalence::PROVEN_COMPATIBLE_BASE &&
        source.classification != VideoSourceClassification::HDR10_PLUS)))
    return ColorPolicyTransportStatus::INVALID_OUTPUT_EQUIVALENCE;

  if (policy.execution != ColorExecutionDisposition::REJECT &&
      source.classification == VideoSourceClassification::CONTRADICTORY)
    return ColorPolicyTransportStatus::INVALID_OUTPUT_EQUIVALENCE;
  if (policy.execution != ColorExecutionDisposition::REJECT &&
      !IsDirectOutputSignalingCoherent(policy.desiredOutput))
    return ColorPolicyTransportStatus::INVALID_OUTPUT_EQUIVALENCE;

  switch (policy.execution)
  {
    case ColorExecutionDisposition::DIRECT:
      if (policy.disposition != PolicyDisposition::SUPPORTED ||
          policy.safeFallbackExecution != SafeFallbackExecution::NONE)
        return ColorPolicyTransportStatus::INVALID_SEMANTIC_DISPOSITION;
      if (policy.processing.path != ProcessingPath::DIRECT &&
          policy.processing.path != ProcessingPath::NATIVE_PLATFORM)
        return ColorPolicyTransportStatus::INVALID_PROCESSING_PATH;
      if (policy.processing.path == ProcessingPath::DIRECT &&
          !HasNoQualifiedProcessing(policy.processing))
        return ColorPolicyTransportStatus::MANDATORY_PROCESSING_UNSATISFIED;
      if (policy.processing.path == ProcessingPath::NATIVE_PLATFORM &&
          (!HasNoDirectExecutionFallback(policy.processing) ||
           (policy.processing.dynamicMetadata != DynamicMetadataMode::NONE &&
            policy.processing.dynamicMetadata != DynamicMetadataMode::NATIVE_OUTPUT)))
        return ColorPolicyTransportStatus::MANDATORY_PROCESSING_UNSATISFIED;
      return IsDirectSignalEquivalent(source, policy) &&
                     IsDirectOutputSignalingCoherent(policy.desiredOutput)
                 ? ColorPolicyTransportStatus::VALID_DIRECT
                 : ColorPolicyTransportStatus::INVALID_OUTPUT_EQUIVALENCE;

    case ColorExecutionDisposition::QUALIFIED:
      if (policy.disposition != PolicyDisposition::SUPPORTED ||
          policy.safeFallbackExecution != SafeFallbackExecution::NONE)
        return ColorPolicyTransportStatus::INVALID_SEMANTIC_DISPOSITION;
      return policy.processing.path == ProcessingPath::COLOR_PROCESSOR &&
                     signal.decision == OutputStaticMetadataDecision::OMIT
                 ? ColorPolicyTransportStatus::VALID_QUALIFIED
                 : ColorPolicyTransportStatus::INVALID_PROCESSING_PATH;

    case ColorExecutionDisposition::SAFE_FALLBACK:
      if (policy.disposition != PolicyDisposition::SAFE_FALLBACK)
        return ColorPolicyTransportStatus::INVALID_SEMANTIC_DISPOSITION;
      if (policy.safeFallbackExecution == SafeFallbackExecution::DIRECT_PRESENTATION)
      {
        if (policy.processing.path != ProcessingPath::DIRECT &&
            policy.processing.path != ProcessingPath::NATIVE_PLATFORM)
          return ColorPolicyTransportStatus::INVALID_PROCESSING_PATH;
        return IsSafeFallbackDirectValid(source, policy) &&
                       IsDirectOutputSignalingCoherent(policy.desiredOutput)
                   ? ColorPolicyTransportStatus::VALID_SAFE_FALLBACK_DIRECT
                   : ColorPolicyTransportStatus::INVALID_OUTPUT_EQUIVALENCE;
      }
      if (policy.safeFallbackExecution == SafeFallbackExecution::QUALIFIED_PROCESSING)
      {
        return policy.processing.path == ProcessingPath::COLOR_PROCESSOR &&
                       signal.decision == OutputStaticMetadataDecision::OMIT
                   ? ColorPolicyTransportStatus::VALID_SAFE_FALLBACK_QUALIFIED
                   : ColorPolicyTransportStatus::INVALID_PROCESSING_PATH;
      }
      return ColorPolicyTransportStatus::INVALID_FALLBACK_ROUTE;

    case ColorExecutionDisposition::REJECT:
      if (policy.safeFallbackExecution != SafeFallbackExecution::NONE)
        return ColorPolicyTransportStatus::INVALID_FALLBACK_ROUTE;
      return policy.disposition == PolicyDisposition::UNSUPPORTED ||
                     policy.disposition == PolicyDisposition::INVALID_INPUT
                 ? ColorPolicyTransportStatus::VALID_REJECT
                 : ColorPolicyTransportStatus::INVALID_SEMANTIC_DISPOSITION;
  }
  return ColorPolicyTransportStatus::INVALID_SEMANTIC_DISPOSITION;
}

static VideoColorPolicyResult ResolveVideoColorPolicyRoute(
    const VideoColorPolicyInput& input,
    const RendererColorCapabilities& renderer,
    const PolicyRouteDisplay& display,
    const VideoColorPolicySettings& settings)
{
  const VideoSourceColorState& source = input.source;
  const SourceScanMode scanMode = input.scanMode;
  if (!source.IsStructurallyValid())
    return RejectResult(source, renderer, display, settings, PolicyDisposition::INVALID_INPUT,
                        PolicyReason::INVALID_SOURCE);
  if (renderer.generation == 0 ||
      (!display.prospectiveNativeConfiguration && display.generation == 0))
    return RejectResult(source, renderer, display, settings, PolicyDisposition::INVALID_INPUT,
                        PolicyReason::INVALID_CAPABILITY_GENERATION);
  if (settings.generation == 0 || !std::isfinite(settings.toneMapParameter) ||
      settings.toneMapParameter <= 0.0F)
    return RejectResult(source, renderer, display, settings, PolicyDisposition::INVALID_INPUT,
                        PolicyReason::INVALID_SETTINGS_GENERATION);
  if (!display.prospectiveNativeConfiguration &&
      display.capabilityQueryStatus != DisplayCapabilityQueryStatus::AVAILABLE &&
      display.capabilityQueryStatus != DisplayCapabilityQueryStatus::UNSUPPORTED)
    return RejectResult(source, renderer, display, settings, PolicyDisposition::UNSUPPORTED,
                        PolicyReason::DISPLAY_CAPABILITY_UNKNOWN);

  if (source.classification == VideoSourceClassification::CONTRADICTORY)
    return RejectResult(source, renderer, display, settings, PolicyDisposition::UNSUPPORTED,
                        PolicyReason::CONTRADICTORY_SOURCE);

  const bool opaque = IsOpaque(source);
  if (opaque && !renderer.nativePlatformPresentation)
    return RejectResult(source, renderer, display, settings, PolicyDisposition::UNSUPPORTED,
                        PolicyReason::NATIVE_PLATFORM_REQUIRED);

  switch (source.classification)
  {
    case VideoSourceClassification::UNKNOWN:
      if (opaque || !IsImportable(renderer, scanMode))
        return RejectResult(source, renderer, display, settings, PolicyDisposition::UNSUPPORTED,
                            opaque ? PolicyReason::NATIVE_PLATFORM_REQUIRED
                                   : ImportFailureReason(scanMode));
      return Result(source, renderer, display, settings, PolicyDisposition::SAFE_FALLBACK,
                    ColorExecutionDisposition::SAFE_FALLBACK,
                    SafeFallbackExecution::DIRECT_PRESENTATION, PolicyReason::UNKNOWN_SOURCE,
                    {ProcessingPath::DIRECT}, OutputEncoding::SDR_BT709);

    case VideoSourceClassification::CONTRADICTORY:
      break;

    case VideoSourceClassification::SDR:
      if (!opaque && !IsImportable(renderer, scanMode))
        return RejectResult(source, renderer, display, settings, PolicyDisposition::UNSUPPORTED,
                            ImportFailureReason(scanMode));
      return Result(source, renderer, display, settings, PolicyDisposition::SUPPORTED,
                    ColorExecutionDisposition::DIRECT, SafeFallbackExecution::NONE,
                    PolicyReason::NONE,
                    {opaque ? ProcessingPath::NATIVE_PLATFORM : ProcessingPath::DIRECT},
                    OutputEncoding::SDR_BT709);

    case VideoSourceClassification::HDR10:
      if (opaque)
      {
        if (display.hdrOutputRouteEnabled && display.pqBt2020)
          return Result(source, renderer, display, settings, PolicyDisposition::SUPPORTED,
                        ColorExecutionDisposition::DIRECT, SafeFallbackExecution::NONE,
                        PolicyReason::NONE, {ProcessingPath::NATIVE_PLATFORM},
                        OutputEncoding::PQ_BT2020);
        return RejectResult(source, renderer, display, settings, PolicyDisposition::UNSUPPORTED,
                            PolicyReason::HDR_DISPLAY_UNAVAILABLE);
      }
      {
        VideoProcessingColorState processing;
        return ResolvePqOutput(source, renderer, display, settings, scanMode, processing);
      }

    case VideoSourceClassification::HDR10_PLUS:
    {
      if (opaque)
      {
        if (renderer.hdr10Plus == Hdr10PlusCapability::NATIVE_OUTPUT && display.hdrOutputRouteEnabled &&
            display.pqBt2020 && display.hdr10Plus)
          return Result(source, renderer, display, settings, PolicyDisposition::SUPPORTED,
                        ColorExecutionDisposition::DIRECT, SafeFallbackExecution::NONE,
                        PolicyReason::NONE,
                        {ProcessingPath::NATIVE_PLATFORM, DolbyVisionReshapeMode::NONE,
                         ToneMapMode::NONE, DynamicMetadataMode::NATIVE_OUTPUT},
                        OutputEncoding::PQ_BT2020);
        return RejectResult(source, renderer, display, settings, PolicyDisposition::UNSUPPORTED,
                            PolicyReason::HDR10_PLUS_OUTPUT_UNAVAILABLE);
      }

      if (renderer.hdr10Plus == Hdr10PlusCapability::NATIVE_OUTPUT && display.hdrOutputRouteEnabled &&
          display.pqBt2020 && display.hdr10Plus && renderer.nativePlatformPresentation)
        return Result(source, renderer, display, settings, PolicyDisposition::SUPPORTED,
                      ColorExecutionDisposition::DIRECT, SafeFallbackExecution::NONE,
                      PolicyReason::NONE,
                      {ProcessingPath::NATIVE_PLATFORM, DolbyVisionReshapeMode::NONE,
                       ToneMapMode::NONE, DynamicMetadataMode::NATIVE_OUTPUT},
                      OutputEncoding::PQ_BT2020);

      if (renderer.hdr10Plus == Hdr10PlusCapability::PROCESS && IsImportable(renderer, scanMode) &&
          CanUseColorProcessor(settings))
      {
        VideoProcessingColorState processing{ProcessingPath::COLOR_PROCESSOR,
                                             DolbyVisionReshapeMode::NONE, ToneMapMode::NONE,
                                             DynamicMetadataMode::PROCESS};
        processing.fallback = {VideoColorFallbackMode::STATIC_HDR10, ALL_EXECUTION_FAILURES};
        return ResolvePqOutput(source, renderer, display, settings, scanMode, processing);
      }

      VideoProcessingColorState processing;
      processing.dynamicMetadata = renderer.hdr10Plus == Hdr10PlusCapability::RETAIN_ONLY
                                       ? DynamicMetadataMode::RETAIN_ONLY
                                       : DynamicMetadataMode::NONE;
      const PolicyReason reason = display.hdrOutputRouteEnabled && display.pqBt2020 && !display.hdr10Plus
                                      ? PolicyReason::HDR10_PLUS_OUTPUT_UNAVAILABLE
                                      : PolicyReason::HDR10_PLUS_PROCESSING_UNAVAILABLE;
      return ResolvePqOutput(source, renderer, display, settings, scanMode, processing,
                             PolicyDisposition::SAFE_FALLBACK, reason);
    }

    case VideoSourceClassification::HLG:
    {
      if (opaque)
      {
        if (display.hdrOutputRouteEnabled && display.hlg == HlgOutputCapability::NATIVE_END_TO_END)
          return Result(source, renderer, display, settings, PolicyDisposition::SUPPORTED,
                        ColorExecutionDisposition::DIRECT, SafeFallbackExecution::NONE,
                        PolicyReason::NONE, {ProcessingPath::NATIVE_PLATFORM},
                        OutputEncoding::HLG_BT2020);
        return RejectResult(source, renderer, display, settings, PolicyDisposition::UNSUPPORTED,
                            PolicyReason::HLG_NATIVE_OUTPUT_UNAVAILABLE);
      }

      if (display.hdrOutputRouteEnabled && display.hlg == HlgOutputCapability::NATIVE_END_TO_END &&
          settings.hdrOutputPreference != HdrOutputPreference::FORCE_SDR)
      {
        if (!IsImportable(renderer, scanMode))
          return RejectResult(source, renderer, display, settings, PolicyDisposition::UNSUPPORTED,
                              ImportFailureReason(scanMode));
        return Result(source, renderer, display, settings, PolicyDisposition::SUPPORTED,
                      ColorExecutionDisposition::DIRECT, SafeFallbackExecution::NONE,
                      PolicyReason::NONE, {ProcessingPath::DIRECT}, OutputEncoding::HLG_BT2020);
      }

      if (!IsImportable(renderer, scanMode) || !CanUseColorProcessor(settings))
        return RejectResult(
            source, renderer, display, settings, PolicyDisposition::UNSUPPORTED,
            IsImportable(renderer, scanMode) ? PolicyReason::HLG_NATIVE_OUTPUT_UNAVAILABLE
                                             : ImportFailureReason(scanMode));

      const bool wantSdr = WantsSdr(display, settings);
      const bool canSdr = renderer.hlg == HlgProcessingCapability::CONVERT_TO_SDR ||
                          renderer.hlg == HlgProcessingCapability::CONVERT_TO_PQ_OR_SDR;
      const bool canPq = renderer.hlg == HlgProcessingCapability::CONVERT_TO_PQ ||
                         renderer.hlg == HlgProcessingCapability::CONVERT_TO_PQ_OR_SDR;
      if (wantSdr && canSdr)
        return Result(source, renderer, display, settings, PolicyDisposition::SUPPORTED,
                      ColorExecutionDisposition::QUALIFIED, SafeFallbackExecution::NONE,
                      PolicyReason::NONE,
                      {ProcessingPath::COLOR_PROCESSOR, DolbyVisionReshapeMode::NONE,
                       ToneMapMode::HLG_TO_SDR},
                      OutputEncoding::SDR_BT709);
      if (!wantSdr && display.pqBt2020 && canPq && HasPqRouteLuminancePrerequisite(display))
        return Result(
            source, renderer, display, settings, PolicyDisposition::SUPPORTED,
            ColorExecutionDisposition::QUALIFIED, SafeFallbackExecution::NONE, PolicyReason::NONE,
            {ProcessingPath::COLOR_PROCESSOR, DolbyVisionReshapeMode::NONE, ToneMapMode::HLG_TO_PQ},
            OutputEncoding::PQ_BT2020);
      return RejectResult(source, renderer, display, settings, PolicyDisposition::UNSUPPORTED,
                          wantSdr ? PolicyReason::TONE_MAPPING_UNAVAILABLE
                                  : PolicyReason::HLG_NATIVE_OUTPUT_UNAVAILABLE);
    }

    case VideoSourceClassification::DOLBY_VISION_PROFILE_5:
    {
      if (NativePresentationAvailable(renderer) && display.hdrOutputRouteEnabled &&
          display.nativeDolbyVision &&
          (opaque || settings.rendererPreference == RendererPreference::NATIVE_PLATFORM))
        return Result(source, renderer, display, settings, PolicyDisposition::SUPPORTED,
                      ColorExecutionDisposition::DIRECT, SafeFallbackExecution::NONE,
                      PolicyReason::NONE,
                      {ProcessingPath::NATIVE_PLATFORM, DolbyVisionReshapeMode::NONE,
                       ToneMapMode::NONE, DynamicMetadataMode::NATIVE_OUTPUT},
                      OutputEncoding::NATIVE_DOLBY_VISION);

      if (!HasUsableRpu(source) || !source.dolbyVisionReshape.IsComplete())
        return RejectResult(
            source, renderer, display, settings, PolicyDisposition::UNSUPPORTED,
            HasUsableRpu(source)
                ? PolicyReason::DV_RPU_MALFORMED
                : RpuFailureReason(source.dynamicMetadata.dolbyVisionRpu.status));

      if (!IsImportable(renderer, scanMode) ||
          !CanExecuteParsedDolbyVisionReshape(source, renderer) ||
          !CanUseColorProcessor(settings))
        return RejectResult(source, renderer, display, settings, PolicyDisposition::UNSUPPORTED,
                            IsImportable(renderer, scanMode)
                                ? PolicyReason::MANDATORY_DV_RESHAPE_UNAVAILABLE
                                : ImportFailureReason(scanMode));

      VideoProcessingColorState processing{ProcessingPath::COLOR_PROCESSOR,
                                           DolbyVisionReshapeMode::REQUIRED, ToneMapMode::NONE,
                                           DynamicMetadataMode::PROCESS};
      return ResolvePqOutput(source, renderer, display, settings, scanMode, processing);
    }

    case VideoSourceClassification::DOLBY_VISION_PROFILE_10:
    {
      const bool applyParsedDolbyVision =
          HasUsableRpu(source) && source.dolbyVisionReshape.IsComplete() &&
          IsImportable(renderer, scanMode) && CanUseColorProcessor(settings) &&
          CanExecuteParsedDolbyVisionReshape(source, renderer);
      if (applyParsedDolbyVision)
      {
        VideoProcessingColorState processing{
            ProcessingPath::COLOR_PROCESSOR,
            DolbyVisionReshapeMode::REQUIRED,
            ToneMapMode::NONE,
            DynamicMetadataMode::PROCESS};
        return ResolvePqOutput(source, renderer, display, settings, scanMode, processing);
      }

      if (HasProvenBaseLayer(source))
        return ResolveBaseLayer(source, renderer, display, settings, scanMode,
                                DolbyVisionReshapeMode::NONE,
                                PolicyReason::DV_BASE_LAYER_FALLBACK);

      if (HasProvenHlgBaseLayer(source))
        return ResolveHlgBaseLayer(source, renderer, display, settings, scanMode);

      return RejectResult(source, renderer, display, settings, PolicyDisposition::UNSUPPORTED,
                          HasUsableRpu(source)
                              ? PolicyReason::MANDATORY_DV_RESHAPE_UNAVAILABLE
                              : RpuFailureReason(source.dynamicMetadata.dolbyVisionRpu.status));
    }

    case VideoSourceClassification::DOLBY_VISION_PROFILE_7:
      if (NativePresentationAvailable(renderer) && display.hdrOutputRouteEnabled &&
          display.nativeDolbyVision && opaque)
        return Result(source, renderer, display, settings, PolicyDisposition::SUPPORTED,
                      ColorExecutionDisposition::DIRECT, SafeFallbackExecution::NONE,
                      PolicyReason::NONE,
                      {ProcessingPath::NATIVE_PLATFORM, DolbyVisionReshapeMode::NONE,
                       ToneMapMode::NONE, DynamicMetadataMode::NATIVE_OUTPUT},
                      OutputEncoding::NATIVE_DOLBY_VISION);

      // P7 MEL is a single-layer-no-residual reconstruction only when the
      // immutable per-frame mapping proves that the residual is disabled.
      // HDR10 base compatibility authorizes a separate BL-only fallback; it
      // is not evidence required for complete RPU reconstruction.
      if (source.dolbyVision->residualRequirement == DolbyVisionResidualRequirement::NONE &&
          HasUsableRpu(source) && source.dolbyVisionReshape.IsComplete() &&
          !RequiresDolbyVisionResidualReconstruction(source.dolbyVisionReshape) &&
          IsImportable(renderer, scanMode) && CanUseColorProcessor(settings) &&
          CanExecuteParsedDolbyVisionReshape(source, renderer))
      {
        VideoProcessingColorState processing{ProcessingPath::COLOR_PROCESSOR,
                                             DolbyVisionReshapeMode::REQUIRED,
                                             ToneMapMode::NONE,
                                             DynamicMetadataMode::PROCESS};
        return ResolvePqOutput(source, renderer, display, settings, scanMode, processing);
      }

      // A residual-required P7 source may become a qualified FEL request only
      // on a renderer that explicitly advertises residual execution. Exact BL
      // + EL contributor/resource qualification remains a later per-picture
      // boundary; neither timestamps nor source topology can substitute for it.
      if (input.enhancementLayerDecodable && CanExecuteProfile7Fel(source, renderer) &&
          IsImportable(renderer, scanMode) && CanUseColorProcessor(settings))
      {
        VideoProcessingColorState processing{ProcessingPath::COLOR_PROCESSOR,
                                             DolbyVisionReshapeMode::REQUIRED,
                                             ToneMapMode::NONE,
                                             DynamicMetadataMode::PROCESS};
        return ResolvePqOutput(source, renderer, display, settings, scanMode, processing);
      }

      if (!HasProvenBaseLayer(source))
      {
        return RejectResult(
            source, renderer, display, settings, PolicyDisposition::UNSUPPORTED,
            source.dolbyVision->residualRequirement == DolbyVisionResidualRequirement::REQUIRED
                ? PolicyReason::DV_RESIDUAL_REQUIRED
                : PolicyReason::DV_BASE_LAYER_NOT_PROVEN);
      }

      // The residual remains mandatory for complete Dolby Vision
      // reconstruction. It does not invalidate an independently proven
      // HDR10 base-layer presentation, which is also the route when the
      // decoder could not decode the enhancement layer.
      return ResolveBaseLayer(source, renderer, display, settings, scanMode,
                              DolbyVisionReshapeMode::NONE, PolicyReason::DV_BASE_LAYER_FALLBACK);

    case VideoSourceClassification::DOLBY_VISION_PROFILE_8_1:
    {
      if (settings.p81ReshapePreference == DolbyVisionReshapePreference::INVALID)
        return RejectResult(source, renderer, display, settings, PolicyDisposition::UNSUPPORTED,
                            PolicyReason::INVALID_DV81_ROUTE_OVERRIDE);

      if (settings.p81ReshapePreference == DolbyVisionReshapePreference::SKIP)
      {
        const auto& dv = source.dolbyVision;
        const bool provenHdr10Base =
            dv && dv->profile == 8 && dv->compatibilityId == 1 && dv->baseLayerPresent &&
            !dv->enhancementLayerPresent &&
            dv->residualRequirement == DolbyVisionResidualRequirement::NONE &&
            dv->baseLayerCompatibility == DolbyVisionBaseLayerCompatibility::HDR10_COMPATIBLE &&
            source.encoding.primaries == AVCOL_PRI_BT2020 &&
            source.encoding.transfer == AVCOL_TRC_SMPTE2084 &&
            source.encoding.matrix == AVCOL_SPC_BT2020_NCL;
        if (!provenHdr10Base)
          return RejectResult(source, renderer, display, settings, PolicyDisposition::UNSUPPORTED,
                              PolicyReason::DV_BASE_LAYER_NOT_PROVEN);
        if (!IsImportable(renderer, scanMode))
          return RejectResult(source, renderer, display, settings, PolicyDisposition::UNSUPPORTED,
                              ImportFailureReason(scanMode));
        if (WantsSdr(display, settings) || !display.pqBt2020)
          return RejectResult(source, renderer, display, settings, PolicyDisposition::UNSUPPORTED,
                              PolicyReason::HDR_DISPLAY_UNAVAILABLE);
        if (!HasPqRouteLuminancePrerequisite(display))
          return RejectResult(source, renderer, display, settings, PolicyDisposition::UNSUPPORTED,
                              PolicyReason::HDR_TARGET_LUMINANCE_UNAVAILABLE);

        VideoProcessingColorState processing{ProcessingPath::DIRECT,
                                             DolbyVisionReshapeMode::OPTIONAL_SKIP,
                                             ToneMapMode::NONE, DynamicMetadataMode::NONE};
        return Result(source, renderer, display, settings, PolicyDisposition::SAFE_FALLBACK,
                      ColorExecutionDisposition::SAFE_FALLBACK,
                      SafeFallbackExecution::DIRECT_PRESENTATION,
                      PolicyReason::DV_BASE_LAYER_FALLBACK, processing,
                      OutputEncoding::PQ_BT2020);
      }

      if (NativePresentationAvailable(renderer) && display.hdrOutputRouteEnabled &&
          display.nativeDolbyVision && opaque &&
          settings.p81ReshapePreference != DolbyVisionReshapePreference::APPLY)
        return Result(source, renderer, display, settings, PolicyDisposition::SUPPORTED,
                      ColorExecutionDisposition::DIRECT, SafeFallbackExecution::NONE,
                      PolicyReason::NONE,
                      {ProcessingPath::NATIVE_PLATFORM, DolbyVisionReshapeMode::NONE,
                       ToneMapMode::NONE, DynamicMetadataMode::NATIVE_OUTPUT},
                      OutputEncoding::NATIVE_DOLBY_VISION);
      if (!HasProvenBaseLayer(source))
        return RejectResult(source, renderer, display, settings, PolicyDisposition::UNSUPPORTED,
                            PolicyReason::DV_BASE_LAYER_NOT_PROVEN);

      const bool apply =
          settings.p81ReshapePreference != DolbyVisionReshapePreference::SKIP &&
          HasUsableRpu(source) && source.dolbyVisionReshape.IsComplete() &&
          IsImportable(renderer, scanMode) && CanUseColorProcessor(settings) &&
          CanExecuteParsedDolbyVisionReshape(source, renderer);
      if (apply)
      {
        VideoProcessingColorState processing{ProcessingPath::COLOR_PROCESSOR,
                                             DolbyVisionReshapeMode::OPTIONAL_APPLY,
                                             ToneMapMode::NONE, DynamicMetadataMode::PROCESS};
        if (settings.p81ReshapePreference == DolbyVisionReshapePreference::AUTO)
          processing.fallback = {VideoColorFallbackMode::COMPATIBLE_DV_BASE,
                                 ALL_EXECUTION_FAILURES};
        return ResolvePqOutput(source, renderer, display, settings, scanMode, processing);
      }

      PolicyReason reason = settings.p81ReshapePreference == DolbyVisionReshapePreference::APPLY
                                ? PolicyReason::MANDATORY_DV_RESHAPE_UNAVAILABLE
                                : PolicyReason::DV_OPTIONAL_RESHAPE_SKIPPED;
      if (!HasUsableRpu(source))
        reason = RpuFailureReason(source.dynamicMetadata.dolbyVisionRpu.status);
      if (settings.p81ReshapePreference == DolbyVisionReshapePreference::APPLY)
        return RejectResult(source, renderer, display, settings, PolicyDisposition::UNSUPPORTED,
                            reason);

      return ResolveBaseLayer(source, renderer, display, settings, scanMode,
                              DolbyVisionReshapeMode::OPTIONAL_SKIP, reason);
    }

    case VideoSourceClassification::DOLBY_VISION_PROFILE_8_4:
    {
      // Profile 8.4 remains HLG-base compatible, but a complete RPU
      // and reshape description represent the authoritative Dolby Vision
      // image. Prefer qualified reconstruction and reserve the HLG base for
      // an explicit compatibility fallback.
      const bool applyProfile84Reshape =
          HasUsableRpu(source) && source.dolbyVisionReshape.IsComplete() &&
          IsImportable(renderer, scanMode) && CanUseColorProcessor(settings) &&
          CanExecuteParsedDolbyVisionReshape(source, renderer);

      if (applyProfile84Reshape)
      {
        VideoProcessingColorState processing{
            ProcessingPath::COLOR_PROCESSOR,
            DolbyVisionReshapeMode::REQUIRED,
            ToneMapMode::NONE,
            DynamicMetadataMode::PROCESS};
        return ResolvePqOutput(source, renderer, display, settings, scanMode, processing);
      }

      if (NativePresentationAvailable(renderer) && display.hdrOutputRouteEnabled &&
          display.nativeDolbyVision && opaque)
        return Result(source, renderer, display, settings, PolicyDisposition::SUPPORTED,
                      ColorExecutionDisposition::DIRECT, SafeFallbackExecution::NONE,
                      PolicyReason::NONE,
                      {ProcessingPath::NATIVE_PLATFORM, DolbyVisionReshapeMode::NONE,
                       ToneMapMode::NONE, DynamicMetadataMode::NATIVE_OUTPUT},
                      OutputEncoding::NATIVE_DOLBY_VISION);

      if (!source.dolbyVision ||
          source.dolbyVision->baseLayerCompatibility !=
              DolbyVisionBaseLayerCompatibility::HLG_COMPATIBLE)
        return RejectResult(source, renderer, display, settings,
                            PolicyDisposition::UNSUPPORTED,
                            PolicyReason::DV_BASE_LAYER_NOT_PROVEN);

      if (display.hdrOutputRouteEnabled &&
          display.hlg == HlgOutputCapability::NATIVE_END_TO_END &&
          settings.hdrOutputPreference != HdrOutputPreference::FORCE_SDR)
      {
        if (!IsImportable(renderer, scanMode))
          return RejectResult(source, renderer, display, settings,
                              PolicyDisposition::UNSUPPORTED,
                              ImportFailureReason(scanMode));

        return Result(
            source, renderer, display, settings,
            PolicyDisposition::SAFE_FALLBACK,
            ColorExecutionDisposition::SAFE_FALLBACK,
            SafeFallbackExecution::DIRECT_PRESENTATION,
            PolicyReason::DV_BASE_LAYER_FALLBACK,
            {ProcessingPath::DIRECT,
             DolbyVisionReshapeMode::OPTIONAL_SKIP,
             ToneMapMode::NONE,
             DynamicMetadataMode::RETAIN_ONLY},
            OutputEncoding::HLG_BT2020);
      }

      if (!IsImportable(renderer, scanMode) ||
          !CanUseColorProcessor(settings))
        return RejectResult(
            source, renderer, display, settings,
            PolicyDisposition::UNSUPPORTED,
            IsImportable(renderer, scanMode)
                ? PolicyReason::HLG_NATIVE_OUTPUT_UNAVAILABLE
                : ImportFailureReason(scanMode));

      const bool wantSdr = WantsSdr(display, settings);
      const bool canSdr =
          renderer.hlg == HlgProcessingCapability::CONVERT_TO_SDR ||
          renderer.hlg == HlgProcessingCapability::CONVERT_TO_PQ_OR_SDR;
      const bool canPq =
          renderer.hlg == HlgProcessingCapability::CONVERT_TO_PQ ||
          renderer.hlg == HlgProcessingCapability::CONVERT_TO_PQ_OR_SDR;

      if (wantSdr && canSdr)
        return Result(
            source, renderer, display, settings,
            PolicyDisposition::SAFE_FALLBACK,
            ColorExecutionDisposition::SAFE_FALLBACK,
            SafeFallbackExecution::QUALIFIED_PROCESSING,
            PolicyReason::DV_BASE_LAYER_FALLBACK,
            {ProcessingPath::COLOR_PROCESSOR,
             DolbyVisionReshapeMode::OPTIONAL_SKIP,
             ToneMapMode::HLG_TO_SDR,
             DynamicMetadataMode::RETAIN_ONLY},
            OutputEncoding::SDR_BT709);

      if (!wantSdr && display.pqBt2020 && canPq &&
          HasPqRouteLuminancePrerequisite(display))
        return Result(
            source, renderer, display, settings,
            PolicyDisposition::SAFE_FALLBACK,
            ColorExecutionDisposition::SAFE_FALLBACK,
            SafeFallbackExecution::QUALIFIED_PROCESSING,
            PolicyReason::DV_BASE_LAYER_FALLBACK,
            {ProcessingPath::COLOR_PROCESSOR,
             DolbyVisionReshapeMode::OPTIONAL_SKIP,
             ToneMapMode::HLG_TO_PQ,
             DynamicMetadataMode::RETAIN_ONLY},
            OutputEncoding::PQ_BT2020);

      return RejectResult(
          source, renderer, display, settings,
          PolicyDisposition::UNSUPPORTED,
          wantSdr ? PolicyReason::TONE_MAPPING_UNAVAILABLE
                  : PolicyReason::HLG_NATIVE_OUTPUT_UNAVAILABLE);
    }

    case VideoSourceClassification::DOLBY_VISION_UNSUPPORTED:
    {
      if (NativePresentationAvailable(renderer) && display.hdrOutputRouteEnabled &&
          display.nativeDolbyVision && opaque)
        return Result(source, renderer, display, settings, PolicyDisposition::SUPPORTED,
                      ColorExecutionDisposition::DIRECT, SafeFallbackExecution::NONE,
                      PolicyReason::NONE,
                      {ProcessingPath::NATIVE_PLATFORM, DolbyVisionReshapeMode::NONE,
                       ToneMapMode::NONE, DynamicMetadataMode::NATIVE_OUTPUT},
                      OutputEncoding::NATIVE_DOLBY_VISION);

      const bool canApplyParsedMapping =
          HasUsableParsedDolbyVisionMapping(source) &&
          source.dolbyVision->residualRequirement == DolbyVisionResidualRequirement::NONE &&
          IsImportable(renderer, scanMode) && CanUseColorProcessor(settings) &&
          CanExecuteParsedDolbyVisionReshape(source, renderer);

      if (canApplyParsedMapping)
      {
        VideoProcessingColorState processing{
            ProcessingPath::COLOR_PROCESSOR,
            DolbyVisionReshapeMode::REQUIRED,
            ToneMapMode::NONE,
            DynamicMetadataMode::PROCESS};
        return ResolvePqOutput(source, renderer, display, settings, scanMode, processing);
      }

      if (!HasProvenBaseLayer(source))
        return RejectResult(source, renderer, display, settings, PolicyDisposition::UNSUPPORTED,
                            PolicyReason::DV_BASE_LAYER_NOT_PROVEN);

      return ResolveBaseLayer(source, renderer, display, settings, scanMode,
                              DolbyVisionReshapeMode::NONE,
                              PolicyReason::DV_BASE_LAYER_FALLBACK);
    }
  }

  return RejectResult(source, renderer, display, settings, PolicyDisposition::UNSUPPORTED,
                      PolicyReason::INVALID_SOURCE);
}

VideoColorPolicyResult ResolveVideoColorPolicy(const VideoColorPolicyInput& input,
                                               const RendererColorCapabilities& renderer,
                                               const DisplayColorCapabilities& display,
                                               const VideoColorPolicySettings& settings)
{
  return ResolveVideoColorPolicyRoute(input, renderer, {display, false}, settings);
}

ProspectiveNativeColourRequirement ResolveProspectiveNativeColourRequirement(
    const VideoColorPolicyInput& input,
    const RendererColorCapabilities& renderer,
    const VideoColorPolicySettings& settings,
    bool nativePqRouteSupported)
{
  using Requirement = ProspectiveNativeColourRequirement;
  const auto& source = input.source;
  // Unknown colour is not evidence for switching a desktop to SDR. Native opaque
  // platform output also cannot be inferred to be a Wayland PQ route.
  if (!source.IsStructurallyValid() || IsOpaque(source) ||
      source.classification == VideoSourceClassification::UNKNOWN ||
      source.classification == VideoSourceClassification::CONTRADICTORY)
    return Requirement::UNDETERMINED;

  const bool forceSdr = settings.hdrOutputPreference == HdrOutputPreference::FORCE_SDR;
  const bool sourceSdr = source.classification == VideoSourceClassification::SDR;
  if (settings.hdrOutputPreference != HdrOutputPreference::AUTO && !forceSdr &&
      settings.hdrOutputPreference != HdrOutputPreference::FORCE_HDR)
    return Requirement::UNDETERMINED;

  // This deliberately carries no physical generation, luminance, native DV, native HLG,
  // or native HDR10+ facts. Only the tested prospective route is enabled, not an output
  // capability publication. The result below is reduced to a requirement, never submitted.
  PolicyRouteDisplay route;
  route.prospectiveNativeConfiguration = true;
  const bool testPq = !forceSdr && !sourceSdr;
  if (testPq && !nativePqRouteSupported)
    return Requirement::UNDETERMINED;
  route.hdrOutputRouteEnabled = testPq;
  route.pqBt2020 = testPq;
  const auto policy = ResolveVideoColorPolicyRoute(input, renderer, route, settings);
  if (policy.execution == ColorExecutionDisposition::REJECT)
    return Requirement::UNDETERMINED;

  if (testPq && policy.desiredOutput.encoding == OutputEncoding::PQ_BT2020)
    return Requirement::REQUIRE_HDR;
  if (!testPq && policy.desiredOutput.encoding == OutputEncoding::SDR_BT709)
  {
    // FORCE_HDR on an SDR source is not authority for an SDR desktop mutation.
    if (sourceSdr && settings.hdrOutputPreference == HdrOutputPreference::FORCE_HDR)
      return Requirement::PRESERVE;
    return Requirement::REQUIRE_SDR;
  }
  return Requirement::UNDETERMINED;
}

DisplayColorCapabilities MakeDisplayColorCapabilities(const DisplayCapabilityQuery& query,
                                                      uint64_t generation,
                                                      bool hdrOutputRouteEnabled,
                                                      HlgOutputCapability verifiedHlgOutput,
                                                      std::optional<float> peakLuminanceNits,
                                                      std::optional<float> minimumLuminanceNits,
                                                      HdrOutputLuminanceSource luminanceSource)
{
  DisplayColorCapabilities snapshot;
  snapshot.generation = generation;
  snapshot.capabilityQueryStatus = query.status;
  snapshot.hdrOutputRouteEnabled =
      query.status == DisplayCapabilityQueryStatus::AVAILABLE && hdrOutputRouteEnabled;
  snapshot.pqBt2020 = query.capabilities.SupportsHDR10();
  snapshot.hlg = query.capabilities.SupportsHLG() ? verifiedHlgOutput : HlgOutputCapability::NONE;
  snapshot.hdr10Plus = query.capabilities.SupportsHDR10Plus();
  snapshot.nativeDolbyVision = query.capabilities.SupportsDolbyVision();
  snapshot.minimumLuminanceNits = minimumLuminanceNits;
  snapshot.peakLuminanceNits = peakLuminanceNits;
  snapshot.luminanceSource = peakLuminanceNits ? luminanceSource : HdrOutputLuminanceSource::NONE;
  return snapshot;
}

} // namespace KODI::VIDEO
