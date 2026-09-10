/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "VideoSettingsCapabilities.h"

#include "VideoPresentationInfo.h"
#include "cores/VideoPlayer/VideoRenderers/BaseRenderer.h"
#include "cores/VideoSettings.h"

namespace KODI::VIDEO
{
namespace
{
constexpr VideoSettingApplicability Hidden(VideoSettingApplicabilityReason reason)
{
  return {VideoSettingAvailability::HIDDEN, reason};
}

constexpr VideoSettingApplicability Unavailable(VideoSettingApplicabilityReason reason)
{
  return {VideoSettingAvailability::UNAVAILABLE, reason};
}

constexpr VideoSettingApplicability Available()
{
  return {VideoSettingAvailability::AVAILABLE, VideoSettingApplicabilityReason::APPLICABLE};
}

bool HasCurrentRenderer(const VideoPresentationInfo& presentation)
{
  if (presentation.rendererCapabilities.rendererExecutionGeneration == 0 ||
      !presentation.rendererCapabilities.activeRenderMethod)
    return false;

  const int method = *presentation.rendererCapabilities.activeRenderMethod;
  return method >= RENDER_METHOD_GLSL && method <= RENDER_METHOD_STANDALONE_LIBPLACEBO;
}

bool HasCurrentPolicy(const VideoPresentationInfo& presentation)
{
  const auto& policy = presentation.colorPolicy;
  const auto& capabilities = presentation.rendererCapabilities;
  return policy.rendererGeneration != 0 && policy.displayGeneration != 0 &&
         policy.settingsGeneration != 0 && capabilities.colorCapabilities.has_value() &&
         capabilities.colorCapabilities->generation == policy.rendererGeneration &&
         presentation.qualifiedResources.IsStructurallyValid();
}

bool SupportsFeature(const VideoPresentationInfo& presentation, ERENDERFEATURE feature)
{
  const auto supported = presentation.rendererCapabilities.Supports(feature);
  return supported.has_value() && *supported;
}

bool IsHdrSource(VideoSourceClassification classification)
{
  switch (classification)
  {
    case VideoSourceClassification::HDR10:
    case VideoSourceClassification::HLG:
    case VideoSourceClassification::HDR10_PLUS:
    case VideoSourceClassification::DOLBY_VISION_PROFILE_5:
    case VideoSourceClassification::DOLBY_VISION_PROFILE_7:
    case VideoSourceClassification::DOLBY_VISION_PROFILE_8_1:
    case VideoSourceClassification::DOLBY_VISION_PROFILE_8_4:
    case VideoSourceClassification::DOLBY_VISION_UNSUPPORTED:
      return true;
    case VideoSourceClassification::UNKNOWN:
    case VideoSourceClassification::CONTRADICTORY:
    case VideoSourceClassification::SDR:
      return false;
  }
  return false;
}

bool HasSwappableEyes(const std::string& mode)
{
  return mode == "left_right" || mode == "right_left" || mode == "top_bottom" ||
         mode == "bottom_top";
}

VideoSettingApplicability GeometryCapability(const VideoPresentationInfo& presentation,
                                             ERENDERFEATURE feature)
{
  if (!presentation.geometry)
    return Unavailable(VideoSettingApplicabilityReason::PRESENTATION_INFORMATION_INCOMPLETE);
  if (!HasCurrentRenderer(presentation))
    return Unavailable(VideoSettingApplicabilityReason::RENDERER_UNSUPPORTED);
  const auto& geometry = *presentation.geometry;
  if (geometry.source.Width() <= 0.0F || geometry.source.Height() <= 0.0F ||
      geometry.destination.Width() <= 0.0F || geometry.destination.Height() <= 0.0F ||
      geometry.view.Width() <= 0.0F || geometry.view.Height() <= 0.0F)
    return Unavailable(VideoSettingApplicabilityReason::PRESENTATION_INFORMATION_INCOMPLETE);
  if (!SupportsFeature(presentation, feature))
    return Unavailable(VideoSettingApplicabilityReason::RENDERER_UNSUPPORTED);
  return Available();
}

VideoSettingApplicability ViewModeCapability(const VideoPresentationInfo& presentation)
{
  if (!presentation.geometry)
    return Unavailable(VideoSettingApplicabilityReason::PRESENTATION_INFORMATION_INCOMPLETE);
  if (!HasCurrentRenderer(presentation))
    return Unavailable(VideoSettingApplicabilityReason::RENDERER_UNSUPPORTED);
  const auto& geometry = *presentation.geometry;
  if (geometry.source.Width() <= 0.0F || geometry.source.Height() <= 0.0F ||
      geometry.destination.Width() <= 0.0F || geometry.destination.Height() <= 0.0F ||
      geometry.view.Width() <= 0.0F || geometry.view.Height() <= 0.0F)
    return Unavailable(VideoSettingApplicabilityReason::PRESENTATION_INFORMATION_INCOMPLETE);
  if (!SupportsFeature(presentation, RENDERFEATURE_STRETCH) &&
      !SupportsFeature(presentation, RENDERFEATURE_PIXEL_RATIO))
    return Unavailable(VideoSettingApplicabilityReason::RENDERER_UNSUPPORTED);
  return Available();
}
} // namespace

bool IsVideoViewModeOptionApplicable(int viewMode, const VideoPresentationInfo& presentation)
{
  if (viewMode != ViewModeWideZoom && viewMode != ViewModeStretch16x9Nonlin)
    return true;

  const auto supported = presentation.rendererCapabilities.Supports(RENDERFEATURE_NONLINSTRETCH);
  return presentation.IsCurrent() && supported.has_value() && *supported;
}

VideoSettingsCapabilities ResolveVideoSettingsCapabilities(
    const VideoPresentationInfo& presentation)
{
  VideoSettingsCapabilities result;

  // These controls do not alter or inspect the presentation. They remain
  // useful while no exact frame is current.
  result.saveDefaults = Available();
  result.calibration = Available();

  if (!presentation.IsCurrent())
  {
    const auto unavailable =
        Unavailable(VideoSettingApplicabilityReason::NO_EXACT_CURRENT_PRESENTATION);
    result.peakDetection = unavailable;
    result.toneMapping = unavailable;
    result.toneMappingParameter = unavailable;
    result.deinterlace = unavailable;
    result.scalingMethod = unavailable;
    result.viewMode = unavailable;
    result.zoom = unavailable;
    result.verticalShift = unavailable;
    result.pixelRatio = unavailable;
    result.orientation = unavailable;
    result.nonLinearStretch = unavailable;
    result.brightness = unavailable;
    result.contrast = unavailable;
    result.gamma = unavailable;
    result.postProcessing = unavailable;
    result.noiseReduction = unavailable;
    result.sharpness = unavailable;
    result.stereo = unavailable;
    result.stereoInvert = unavailable;
    result.videoStreamSelection = unavailable;
    return result;
  }

  const bool sourceValid = presentation.source.IsStructurallyValid();
  const bool colorValid = presentation.source.color.IsStructurallyValid();
  const bool scanValid = presentation.executionScanState.IsScanQualified();
  const bool standaloneLibplacebo =
      HasCurrentRenderer(presentation) &&
      *presentation.rendererCapabilities.activeRenderMethod == RENDER_METHOD_STANDALONE_LIBPLACEBO;
  const auto incomplete =
      Unavailable(VideoSettingApplicabilityReason::PRESENTATION_INFORMATION_INCOMPLETE);
  const auto sourceUnknown = Unavailable(VideoSettingApplicabilityReason::SOURCE_FACT_UNRESOLVED);

  if (!presentation.selectableVideoStreamCount)
    result.videoStreamSelection = incomplete;
  else if (*presentation.selectableVideoStreamCount <= 1)
    result.videoStreamSelection =
        Hidden(VideoSettingApplicabilityReason::NOT_MEANINGFUL_FOR_CURRENT_SOURCE);
  else
    result.videoStreamSelection = Available();

  if (!colorValid)
  {
    result.peakDetection = incomplete;
    result.toneMapping = incomplete;
    result.toneMappingParameter = incomplete;
  }
  else
  {
    const auto classification = presentation.source.color.classification;
    if (classification == VideoSourceClassification::UNKNOWN ||
        classification == VideoSourceClassification::CONTRADICTORY)
    {
      result.peakDetection = sourceUnknown;
      result.toneMapping = sourceUnknown;
      result.toneMappingParameter = sourceUnknown;
    }
    else if (classification != VideoSourceClassification::HDR10)
    {
      result.peakDetection =
          Hidden(classification == VideoSourceClassification::SDR
                     ? VideoSettingApplicabilityReason::NOT_MEANINGFUL_FOR_CURRENT_SOURCE
                     : VideoSettingApplicabilityReason::NOT_MEANINGFUL_FOR_CURRENT_SOURCE);
      const bool toneMapRelevant =
          IsHdrSource(classification) &&
          presentation.colorPolicy.processing.toneMap == ToneMapMode::HDR_TO_SDR;
      result.toneMapping =
          toneMapRelevant
              ? incomplete
              : Hidden(VideoSettingApplicabilityReason::NOT_MEANINGFUL_FOR_CURRENT_SOURCE);
      result.toneMappingParameter =
          toneMapRelevant
              ? incomplete
              : Hidden(VideoSettingApplicabilityReason::NOT_MEANINGFUL_FOR_CURRENT_SOURCE);
    }
    else
    {
      const bool hdr10Output =
          presentation.colorPolicy.desiredOutput.mode == VideoOutputMode::HDR_PQ;
      const bool peakRelevant = hdr10Output && HasCurrentPolicy(presentation);
      if (!peakRelevant)
        result.peakDetection = Unavailable(VideoSettingApplicabilityReason::RENDERER_UNSUPPORTED);
      else if (!presentation.rendererCapabilities.colorCapabilities->peakDetection ||
               presentation.colorPolicy.execution != ColorExecutionDisposition::QUALIFIED ||
               presentation.colorPolicy.processing.path != ProcessingPath::COLOR_PROCESSOR ||
               presentation.colorPolicy.processing.colorMap.mode !=
                   VideoColorMapMode::DISPLAY_PEAK_ADAPTATION)
        result.peakDetection = Unavailable(VideoSettingApplicabilityReason::RENDERER_UNSUPPORTED);
      else
        result.peakDetection = Available();

      result.toneMapping =
          Hidden(VideoSettingApplicabilityReason::NOT_MEANINGFUL_FOR_CURRENT_OUTPUT);
      result.toneMappingParameter =
          Hidden(VideoSettingApplicabilityReason::NOT_MEANINGFUL_FOR_CURRENT_OUTPUT);
    }
  }

  if (!scanValid)
    result.deinterlace = sourceUnknown;
  else if (presentation.executionScanState.scan == VideoSourceScanType::PROGRESSIVE)
    result.deinterlace = Hidden(VideoSettingApplicabilityReason::NOT_MEANINGFUL_FOR_CURRENT_SOURCE);
  else if (presentation.executionScanState.scan == VideoSourceScanType::INTERLACED)
  {
    const auto methods = presentation.rendererCapabilities.deinterlaceMethods;
    if (!methods)
      result.deinterlace = standaloneLibplacebo
                               ? Hidden(VideoSettingApplicabilityReason::NOT_MEANINGFUL_FOR_CURRENT_EXECUTION)
                               : Unavailable(VideoSettingApplicabilityReason::RENDERER_UNSUPPORTED);
    else
    {
      bool usable = false;
      for (std::size_t i = 0; i < methods->size(); ++i)
      {
        if (i != static_cast<std::size_t>(VS_INTERLACEMETHOD_NONE))
          usable |= methods->test(i);
      }
      result.deinterlace = usable
                               ? Available()
                               : standaloneLibplacebo
                                     ? Hidden(VideoSettingApplicabilityReason::NOT_MEANINGFUL_FOR_CURRENT_EXECUTION)
                                     : Unavailable(VideoSettingApplicabilityReason::RENDERER_UNSUPPORTED);
    }
  }
  else
    result.deinterlace = sourceUnknown;

  if (presentation.scale.relationship == VideoScaleRelationship::ONE_TO_ONE)
    result.scalingMethod =
        Hidden(VideoSettingApplicabilityReason::NOT_MEANINGFUL_FOR_CURRENT_SCALE);
  else if (presentation.scale.relationship == VideoScaleRelationship::UPSCALE ||
           presentation.scale.relationship == VideoScaleRelationship::DOWNSCALE ||
           presentation.scale.relationship == VideoScaleRelationship::MIXED)
  {
    if (!HasCurrentRenderer(presentation) || !presentation.rendererCapabilities.scalingMethods)
      result.scalingMethod = Unavailable(VideoSettingApplicabilityReason::RENDERER_UNSUPPORTED);
    else if (standaloneLibplacebo)
      result.scalingMethod = Hidden(VideoSettingApplicabilityReason::NOT_MEANINGFUL_FOR_CURRENT_EXECUTION);
    else
    {
      bool supported = false;
      for (std::size_t i = 0; i < presentation.rendererCapabilities.scalingMethods->size(); ++i)
        supported |= presentation.rendererCapabilities.scalingMethods->test(i);
      result.scalingMethod =
          supported ? Available()
                    : Unavailable(VideoSettingApplicabilityReason::RENDERER_UNSUPPORTED);
    }
  }
  else
    result.scalingMethod = sourceUnknown;

  result.viewMode = ViewModeCapability(presentation);
  result.zoom = GeometryCapability(presentation, RENDERFEATURE_ZOOM);
  result.verticalShift = GeometryCapability(presentation, RENDERFEATURE_VERTICAL_SHIFT);
  result.pixelRatio = GeometryCapability(presentation, RENDERFEATURE_PIXEL_RATIO);
  result.orientation = GeometryCapability(presentation, RENDERFEATURE_ROTATION);
  result.nonLinearStretch = standaloneLibplacebo
                                ? Hidden(VideoSettingApplicabilityReason::NOT_MEANINGFUL_FOR_CURRENT_EXECUTION)
                                : GeometryCapability(presentation, RENDERFEATURE_NONLINSTRETCH);

  const bool legacyPath =
      sourceValid && !IsHdrSource(presentation.source.color.classification) &&
      HasCurrentRenderer(presentation) &&
      *presentation.rendererCapabilities.activeRenderMethod != RENDER_METHOD_STANDALONE_LIBPLACEBO;
  const auto legacy = [&](ERENDERFEATURE feature)
  {
    if (!sourceValid ||
        presentation.source.color.classification == VideoSourceClassification::UNKNOWN ||
        presentation.source.color.classification == VideoSourceClassification::CONTRADICTORY)
      return Unavailable(VideoSettingApplicabilityReason::SOURCE_FACT_UNRESOLVED);
    if (standaloneLibplacebo)
      return Hidden(VideoSettingApplicabilityReason::NOT_MEANINGFUL_FOR_CURRENT_EXECUTION);
    if (!legacyPath)
    {
      return IsHdrSource(presentation.source.color.classification)
                 ? Hidden(VideoSettingApplicabilityReason::NOT_MEANINGFUL_FOR_CURRENT_EXECUTION)
                 : Unavailable(VideoSettingApplicabilityReason::RENDERER_UNSUPPORTED);
    }
    return SupportsFeature(presentation, feature)
               ? Available()
               : Unavailable(VideoSettingApplicabilityReason::RENDERER_UNSUPPORTED);
  };
  result.brightness = legacy(RENDERFEATURE_BRIGHTNESS);
  result.contrast = legacy(RENDERFEATURE_CONTRAST);
  result.gamma = legacy(RENDERFEATURE_GAMMA);
  result.postProcessing = legacy(RENDERFEATURE_POSTPROCESS);
  result.noiseReduction = legacy(RENDERFEATURE_NOISE);
  result.sharpness = legacy(RENDERFEATURE_SHARPNESS);

  const bool toneMapRelevant =
      colorValid && IsHdrSource(presentation.source.color.classification) &&
      presentation.colorPolicy.processing.toneMap == ToneMapMode::HDR_TO_SDR;
  if (toneMapRelevant)
  {
    const bool executable =
        HasCurrentPolicy(presentation) &&
        presentation.colorPolicy.execution == ColorExecutionDisposition::QUALIFIED &&
        presentation.colorPolicy.processing.path == ProcessingPath::COLOR_PROCESSOR &&
        presentation.rendererCapabilities.colorCapabilities->pqToneMapping;
    result.toneMapping = executable
                             ? Available()
                             : Unavailable(VideoSettingApplicabilityReason::RENDERER_UNSUPPORTED);
    const auto method = presentation.colorPolicy.processing.colorMap.toneMapMethod;
    if (method == VideoToneMapMethod::OFF)
    {
      result.toneMappingParameter =
          Hidden(VideoSettingApplicabilityReason::NOT_MEANINGFUL_FOR_CURRENT_EXECUTION);
    }
    else
    {
      const int activeMethod = presentation.rendererCapabilities.activeRenderMethod.value_or(-1);
      const bool legacyShaderPath = activeMethod == RENDER_METHOD_GLSL ||
                                    activeMethod == RENDER_METHOD_D3D_PS ||
                                    activeMethod == RENDER_METHOD_DXVA;
      const bool libplaceboPath = activeMethod == RENDER_METHOD_LIBPLACEBO ||
                                  activeMethod == RENDER_METHOD_STANDALONE_LIBPLACEBO;
      const bool parameterConsumed = (legacyShaderPath && (method == VideoToneMapMethod::REINHARD ||
                                                           method == VideoToneMapMethod::ACES ||
                                                           method == VideoToneMapMethod::HABLE)) ||
                                     (libplaceboPath && method == VideoToneMapMethod::REINHARD);
      const bool knownNonConsumingPath = libplaceboPath && !parameterConsumed;
      result.toneMappingParameter =
          knownNonConsumingPath
              ? Hidden(VideoSettingApplicabilityReason::NOT_MEANINGFUL_FOR_CURRENT_EXECUTION)
              : (parameterConsumed && executable
                     ? Available()
                     : Unavailable(VideoSettingApplicabilityReason::RENDERER_UNSUPPORTED));
    }
  }

  result.stereo = Available();
  result.stereoInvert =
      HasSwappableEyes(presentation.stereoMode)
          ? Available()
          : Hidden(VideoSettingApplicabilityReason::NOT_MEANINGFUL_FOR_CURRENT_SOURCE);

  return result;
}

} // namespace KODI::VIDEO
