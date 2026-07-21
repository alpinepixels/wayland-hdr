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

namespace KODI::VIDEO
{
namespace
{
constexpr VideoColorFallbackTrigger ALL_EXECUTION_FAILURES =
    VideoColorFallbackTrigger::SOURCE_IMPORT_FAILURE |
    VideoColorFallbackTrigger::METADATA_MAPPING_FAILURE |
    VideoColorFallbackTrigger::RENDER_FAILURE | VideoColorFallbackTrigger::TARGET_RESOURCE_FAILURE;

bool HasValidHdrTargetLuminance(const DisplayColorCapabilities& display)
{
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

VideoColorPolicyResult Result(const VideoSourceColorState& source,
                              const RendererColorCapabilities& renderer,
                              const DisplayColorCapabilities& display,
                              const VideoColorPolicySettings& settings,
                              PolicyDisposition disposition,
                              PolicyReason reason,
                              VideoProcessingColorState processing = {},
                              OutputEncoding output = OutputEncoding::INVALID)
{
  VideoColorPolicyResult result;
  result.disposition = disposition;
  result.reason = reason;
  result.processing = processing;
  if (output == OutputEncoding::PQ_BT2020)
    result.processing.colorMap.mode = VideoColorMapMode::DISPLAY_PEAK_ADAPTATION;
  else if (result.processing.toneMap != ToneMapMode::NONE)
  {
    result.processing.colorMap.mode = VideoColorMapMode::EXPLICIT_TONE_MAP;
    result.processing.colorMap.toneMapMethod = settings.toneMapMethod;
    result.processing.colorMap.toneMapParameter = settings.toneMapParameter;
  }
  else
    result.processing.colorMap.mode = VideoColorMapMode::LIBPLACEBO_DEFAULTS;
  result.desiredOutput.encoding = output;
  result.desiredOutput.mode = OutputMode(output);
  if (output == OutputEncoding::PQ_BT2020 || output == OutputEncoding::HLG_BT2020 ||
      output == OutputEncoding::NATIVE_DOLBY_VISION)
  {
    result.desiredOutput.minimumLuminanceNits = display.minimumLuminanceNits;
    result.desiredOutput.targetPeakLuminanceNits = display.peakLuminanceNits;
    result.desiredOutput.luminanceSource = display.luminanceSource;
    result.desiredOutput.staticMetadata = source.staticMetadata;
  }
  result.rendererGeneration = renderer.generation;
  result.displayGeneration = display.generation;
  result.settingsGeneration = settings.generation;
  return result;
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
  return settings.hdrOutputPreference == HdrOutputPreference::FORCE_SDR || !display.hdrEnabled;
}

bool CanToneMap(const RendererColorCapabilities& renderer,
                SourceScanMode scanMode,
                const VideoColorPolicySettings& settings)
{
  return renderer.pqToneMapping && settings.toneMapMethod != VideoToneMapMethod::OFF &&
         settings.rendererPreference != RendererPreference::DIRECT &&
         IsImportable(renderer, scanMode);
}

bool CanUseColorProcessor(const VideoColorPolicySettings& settings)
{
  return settings.rendererPreference != RendererPreference::DIRECT &&
         settings.rendererPreference != RendererPreference::NATIVE_PLATFORM;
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

bool HasProvenBaseLayer(const VideoSourceColorState& source)
{
  return source.dolbyVision && source.dolbyVision->baseLayerCompatibility ==
                                   DolbyVisionBaseLayerCompatibility::HDR10_COMPATIBLE;
}

VideoColorPolicyResult ResolvePqOutput(const VideoSourceColorState& source,
                                       const RendererColorCapabilities& renderer,
                                       const DisplayColorCapabilities& display,
                                       const VideoColorPolicySettings& settings,
                                       SourceScanMode scanMode,
                                       VideoProcessingColorState processing,
                                       PolicyDisposition disposition = PolicyDisposition::SUPPORTED,
                                       PolicyReason reason = PolicyReason::NONE)
{
  if (!WantsSdr(display, settings) && display.pqBt2020 && HasValidHdrTargetLuminance(display))
  {
    if (processing.path == ProcessingPath::NONE)
    {
      if (!IsImportable(renderer, scanMode))
        return Result(source, renderer, display, settings, PolicyDisposition::UNSUPPORTED,
                      ImportFailureReason(scanMode));
      processing.path = ProcessingPath::DIRECT;
    }
    return Result(source, renderer, display, settings, disposition, reason, processing,
                  OutputEncoding::PQ_BT2020);
  }

  if (CanToneMap(renderer, scanMode, settings))
  {
    processing.path = ProcessingPath::COLOR_PROCESSOR;
    processing.toneMap = ToneMapMode::HDR_TO_SDR;
    if (processing.fallback.mode == VideoColorFallbackMode::LEGACY_DIRECT)
      processing.fallback = {};
    const PolicyDisposition mappedDisposition =
        disposition == PolicyDisposition::SUPPORTED ? PolicyDisposition::SUPPORTED : disposition;
    return Result(source, renderer, display, settings, mappedDisposition, reason, processing,
                  OutputEncoding::SDR_BT709);
  }

  const PolicyReason failureReason = WantsSdr(display, settings)
                                         ? PolicyReason::TONE_MAPPING_UNAVAILABLE
                                     : display.pqBt2020 && !HasValidHdrTargetLuminance(display)
                                         ? PolicyReason::HDR_TARGET_LUMINANCE_UNAVAILABLE
                                         : PolicyReason::HDR_DISPLAY_UNAVAILABLE;
  return Result(source, renderer, display, settings, PolicyDisposition::UNSUPPORTED, failureReason);
}

VideoColorPolicyResult ResolveBaseLayer(const VideoSourceColorState& source,
                                        const RendererColorCapabilities& renderer,
                                        const DisplayColorCapabilities& display,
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
} // unnamed namespace

VideoColorPolicyResult ResolveVideoColorPolicy(const VideoColorPolicyInput& input,
                                               const RendererColorCapabilities& renderer,
                                               const DisplayColorCapabilities& display,
                                               const VideoColorPolicySettings& settings)
{
  const VideoSourceColorState& source = input.source;
  const SourceScanMode scanMode = input.scanMode;
  if (!source.IsStructurallyValid())
    return Result(source, renderer, display, settings, PolicyDisposition::INVALID_INPUT,
                  PolicyReason::INVALID_SOURCE);
  if (renderer.generation == 0 || display.generation == 0)
    return Result(source, renderer, display, settings, PolicyDisposition::INVALID_INPUT,
                  PolicyReason::INVALID_CAPABILITY_GENERATION);
  if (settings.generation == 0 || !std::isfinite(settings.toneMapParameter) ||
      settings.toneMapParameter <= 0.0F)
    return Result(source, renderer, display, settings, PolicyDisposition::INVALID_INPUT,
                  PolicyReason::INVALID_SETTINGS_GENERATION);

  if (source.classification == VideoSourceClassification::CONTRADICTORY)
    return Result(source, renderer, display, settings, PolicyDisposition::UNSUPPORTED,
                  PolicyReason::CONTRADICTORY_SOURCE);

  const bool opaque = IsOpaque(source);
  if (opaque && !renderer.nativePlatformPresentation)
    return Result(source, renderer, display, settings, PolicyDisposition::UNSUPPORTED,
                  PolicyReason::NATIVE_PLATFORM_REQUIRED);

  switch (source.classification)
  {
    case VideoSourceClassification::UNKNOWN:
      return Result(source, renderer, display, settings, PolicyDisposition::UNSUPPORTED,
                    PolicyReason::UNKNOWN_SOURCE);

    case VideoSourceClassification::CONTRADICTORY:
      break;

    case VideoSourceClassification::SDR:
      if (!opaque && !IsImportable(renderer, scanMode))
        return Result(source, renderer, display, settings, PolicyDisposition::UNSUPPORTED,
                      ImportFailureReason(scanMode));
      return Result(source, renderer, display, settings, PolicyDisposition::SUPPORTED,
                    PolicyReason::NONE,
                    {opaque ? ProcessingPath::NATIVE_PLATFORM : ProcessingPath::DIRECT},
                    OutputEncoding::SDR_BT709);

    case VideoSourceClassification::HDR10:
      if (opaque)
      {
        if (display.hdrEnabled && display.pqBt2020)
          return Result(source, renderer, display, settings, PolicyDisposition::SUPPORTED,
                        PolicyReason::NONE, {ProcessingPath::NATIVE_PLATFORM},
                        OutputEncoding::PQ_BT2020);
        return Result(source, renderer, display, settings, PolicyDisposition::UNSUPPORTED,
                      PolicyReason::HDR_DISPLAY_UNAVAILABLE);
      }
      {
        VideoProcessingColorState processing;
        processing.fallback = {VideoColorFallbackMode::LEGACY_DIRECT, ALL_EXECUTION_FAILURES};
        return ResolvePqOutput(source, renderer, display, settings, scanMode, processing);
      }

    case VideoSourceClassification::HDR10_PLUS:
    {
      if (opaque)
      {
        if (renderer.hdr10Plus == Hdr10PlusCapability::NATIVE_OUTPUT && display.hdrEnabled &&
            display.pqBt2020 && display.hdr10Plus)
          return Result(source, renderer, display, settings, PolicyDisposition::SUPPORTED,
                        PolicyReason::NONE,
                        {ProcessingPath::NATIVE_PLATFORM, DolbyVisionReshapeMode::NONE,
                         ToneMapMode::NONE, DynamicMetadataMode::NATIVE_OUTPUT},
                        OutputEncoding::PQ_BT2020);
        return Result(source, renderer, display, settings, PolicyDisposition::UNSUPPORTED,
                      PolicyReason::HDR10_PLUS_OUTPUT_UNAVAILABLE);
      }

      if (renderer.hdr10Plus == Hdr10PlusCapability::NATIVE_OUTPUT && display.hdrEnabled &&
          display.pqBt2020 && display.hdr10Plus && renderer.nativePlatformPresentation)
        return Result(source, renderer, display, settings, PolicyDisposition::SUPPORTED,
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
      const PolicyReason reason = display.hdrEnabled && display.pqBt2020 && !display.hdr10Plus
                                      ? PolicyReason::HDR10_PLUS_OUTPUT_UNAVAILABLE
                                      : PolicyReason::HDR10_PLUS_PROCESSING_UNAVAILABLE;
      return ResolvePqOutput(source, renderer, display, settings, scanMode, processing,
                             PolicyDisposition::SAFE_FALLBACK, reason);
    }

    case VideoSourceClassification::HLG:
    {
      if (opaque)
      {
        if (display.hdrEnabled && display.hlg == HlgOutputCapability::NATIVE_END_TO_END)
          return Result(source, renderer, display, settings, PolicyDisposition::SUPPORTED,
                        PolicyReason::NONE, {ProcessingPath::NATIVE_PLATFORM},
                        OutputEncoding::HLG_BT2020);
        return Result(source, renderer, display, settings, PolicyDisposition::UNSUPPORTED,
                      PolicyReason::HLG_NATIVE_OUTPUT_UNAVAILABLE);
      }

      if (display.hdrEnabled && display.hlg == HlgOutputCapability::NATIVE_END_TO_END &&
          settings.hdrOutputPreference != HdrOutputPreference::FORCE_SDR)
      {
        if (!IsImportable(renderer, scanMode))
          return Result(source, renderer, display, settings, PolicyDisposition::UNSUPPORTED,
                        ImportFailureReason(scanMode));
        return Result(source, renderer, display, settings, PolicyDisposition::SUPPORTED,
                      PolicyReason::NONE, {ProcessingPath::DIRECT}, OutputEncoding::HLG_BT2020);
      }

      if (!IsImportable(renderer, scanMode) || !CanUseColorProcessor(settings))
        return Result(source, renderer, display, settings, PolicyDisposition::UNSUPPORTED,
                      IsImportable(renderer, scanMode) ? PolicyReason::HLG_NATIVE_OUTPUT_UNAVAILABLE
                                                       : ImportFailureReason(scanMode));

      const bool wantSdr = WantsSdr(display, settings);
      const bool canSdr = renderer.hlg == HlgProcessingCapability::CONVERT_TO_SDR ||
                          renderer.hlg == HlgProcessingCapability::CONVERT_TO_PQ_OR_SDR;
      const bool canPq = renderer.hlg == HlgProcessingCapability::CONVERT_TO_PQ ||
                         renderer.hlg == HlgProcessingCapability::CONVERT_TO_PQ_OR_SDR;
      if (wantSdr && canSdr)
        return Result(source, renderer, display, settings, PolicyDisposition::SUPPORTED,
                      PolicyReason::NONE,
                      {ProcessingPath::COLOR_PROCESSOR, DolbyVisionReshapeMode::NONE,
                       ToneMapMode::HLG_TO_SDR},
                      OutputEncoding::SDR_BT709);
      if (!wantSdr && display.pqBt2020 && canPq && HasValidHdrTargetLuminance(display))
        return Result(
            source, renderer, display, settings, PolicyDisposition::SUPPORTED, PolicyReason::NONE,
            {ProcessingPath::COLOR_PROCESSOR, DolbyVisionReshapeMode::NONE, ToneMapMode::HLG_TO_PQ},
            OutputEncoding::PQ_BT2020);
      return Result(source, renderer, display, settings, PolicyDisposition::UNSUPPORTED,
                    wantSdr ? PolicyReason::TONE_MAPPING_UNAVAILABLE
                            : PolicyReason::HLG_NATIVE_OUTPUT_UNAVAILABLE);
    }

    case VideoSourceClassification::DOLBY_VISION_PROFILE_5:
    {
      if (NativePresentationAvailable(renderer) && display.hdrEnabled &&
          display.nativeDolbyVision &&
          (opaque || settings.rendererPreference == RendererPreference::NATIVE_PLATFORM))
        return Result(source, renderer, display, settings, PolicyDisposition::SUPPORTED,
                      PolicyReason::NONE,
                      {ProcessingPath::NATIVE_PLATFORM, DolbyVisionReshapeMode::NONE,
                       ToneMapMode::NONE, DynamicMetadataMode::NATIVE_OUTPUT},
                      OutputEncoding::NATIVE_DOLBY_VISION);

      if (!HasUsableRpu(source) || !source.dolbyVisionReshape.IsComplete())
        return Result(source, renderer, display, settings, PolicyDisposition::UNSUPPORTED,
                      HasUsableRpu(source)
                          ? PolicyReason::DV_RPU_MALFORMED
                          : RpuFailureReason(source.dynamicMetadata.dolbyVisionRpu.status));

      if (!IsImportable(renderer, scanMode) ||
          renderer.dolbyVision != DolbyVisionProcessingCapability::SINGLE_LAYER_NO_RESIDUAL ||
          !CanUseColorProcessor(settings))
        return Result(source, renderer, display, settings, PolicyDisposition::UNSUPPORTED,
                      IsImportable(renderer, scanMode)
                          ? PolicyReason::MANDATORY_DV_RESHAPE_UNAVAILABLE
                          : ImportFailureReason(scanMode));

      VideoProcessingColorState processing{ProcessingPath::COLOR_PROCESSOR,
                                           DolbyVisionReshapeMode::REQUIRED, ToneMapMode::NONE,
                                           DynamicMetadataMode::PROCESS};
      return ResolvePqOutput(source, renderer, display, settings, scanMode, processing);
    }

    case VideoSourceClassification::DOLBY_VISION_PROFILE_7:
      if (NativePresentationAvailable(renderer) && display.hdrEnabled &&
          display.nativeDolbyVision && opaque)
        return Result(source, renderer, display, settings, PolicyDisposition::SUPPORTED,
                      PolicyReason::NONE,
                      {ProcessingPath::NATIVE_PLATFORM, DolbyVisionReshapeMode::NONE,
                       ToneMapMode::NONE, DynamicMetadataMode::NATIVE_OUTPUT},
                      OutputEncoding::NATIVE_DOLBY_VISION);
      if (source.dolbyVision->residualRequirement == DolbyVisionResidualRequirement::REQUIRED)
        return Result(source, renderer, display, settings, PolicyDisposition::UNSUPPORTED,
                      PolicyReason::DV_RESIDUAL_REQUIRED);
      if (!HasProvenBaseLayer(source))
        return Result(source, renderer, display, settings, PolicyDisposition::UNSUPPORTED,
                      PolicyReason::DV_BASE_LAYER_NOT_PROVEN);
      return ResolveBaseLayer(source, renderer, display, settings, scanMode,
                              DolbyVisionReshapeMode::NONE, PolicyReason::DV_BASE_LAYER_FALLBACK);

    case VideoSourceClassification::DOLBY_VISION_PROFILE_8_1:
    {
      if (NativePresentationAvailable(renderer) && display.hdrEnabled &&
          display.nativeDolbyVision && opaque)
        return Result(source, renderer, display, settings, PolicyDisposition::SUPPORTED,
                      PolicyReason::NONE,
                      {ProcessingPath::NATIVE_PLATFORM, DolbyVisionReshapeMode::NONE,
                       ToneMapMode::NONE, DynamicMetadataMode::NATIVE_OUTPUT},
                      OutputEncoding::NATIVE_DOLBY_VISION);
      if (!HasProvenBaseLayer(source))
        return Result(source, renderer, display, settings, PolicyDisposition::UNSUPPORTED,
                      PolicyReason::DV_BASE_LAYER_NOT_PROVEN);

      const bool apply =
          settings.p81ReshapePreference != DolbyVisionReshapePreference::SKIP &&
          HasUsableRpu(source) && source.dolbyVisionReshape.IsComplete() &&
          IsImportable(renderer, scanMode) && CanUseColorProcessor(settings) &&
          renderer.dolbyVision == DolbyVisionProcessingCapability::SINGLE_LAYER_NO_RESIDUAL;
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
        return Result(source, renderer, display, settings, PolicyDisposition::UNSUPPORTED, reason);

      return ResolveBaseLayer(source, renderer, display, settings, scanMode,
                              DolbyVisionReshapeMode::OPTIONAL_SKIP, reason);
    }

    case VideoSourceClassification::DOLBY_VISION_UNSUPPORTED:
      if (NativePresentationAvailable(renderer) && display.hdrEnabled &&
          display.nativeDolbyVision && opaque)
        return Result(source, renderer, display, settings, PolicyDisposition::SUPPORTED,
                      PolicyReason::NONE,
                      {ProcessingPath::NATIVE_PLATFORM, DolbyVisionReshapeMode::NONE,
                       ToneMapMode::NONE, DynamicMetadataMode::NATIVE_OUTPUT},
                      OutputEncoding::NATIVE_DOLBY_VISION);
      if (!HasProvenBaseLayer(source))
        return Result(source, renderer, display, settings, PolicyDisposition::UNSUPPORTED,
                      PolicyReason::DV_BASE_LAYER_NOT_PROVEN);
      return ResolveBaseLayer(source, renderer, display, settings, scanMode,
                              DolbyVisionReshapeMode::NONE, PolicyReason::DV_BASE_LAYER_FALLBACK);
  }

  return Result(source, renderer, display, settings, PolicyDisposition::UNSUPPORTED,
                PolicyReason::INVALID_SOURCE);
}

DisplayColorCapabilities MakeDisplayColorCapabilities(const CHDRCapabilities& capabilities,
                                                      uint64_t generation,
                                                      bool hdrEnabled,
                                                      HlgOutputCapability verifiedHlgOutput,
                                                      std::optional<float> peakLuminanceNits,
                                                      std::optional<float> minimumLuminanceNits,
                                                      HdrOutputLuminanceSource luminanceSource)
{
  DisplayColorCapabilities snapshot;
  snapshot.generation = generation;
  snapshot.hdrEnabled = hdrEnabled;
  snapshot.pqBt2020 = capabilities.SupportsHDR10();
  snapshot.hlg = capabilities.SupportsHLG() ? verifiedHlgOutput : HlgOutputCapability::NONE;
  snapshot.hdr10Plus = capabilities.SupportsHDR10Plus();
  snapshot.nativeDolbyVision = capabilities.SupportsDolbyVision();
  snapshot.minimumLuminanceNits = minimumLuminanceNits;
  snapshot.peakLuminanceNits = peakLuminanceNits;
  snapshot.luminanceSource = peakLuminanceNits ? luminanceSource : HdrOutputLuminanceSource::NONE;
  return snapshot;
}

} // namespace KODI::VIDEO
