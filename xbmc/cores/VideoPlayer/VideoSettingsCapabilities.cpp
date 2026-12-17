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

bool IsToneMappingInputEligible(const VideoPresentationInfo& presentation)
{
  if (!presentation.source.color.IsStructurallyValid() ||
      presentation.source.color.classification != VideoSourceClassification::HDR10 ||
      !HasCurrentPolicy(presentation) || !presentation.colorPolicy.sdrOutputRouteRequired ||
      !presentation.colorPolicy.colorProcessorAllowed ||
      !presentation.rendererCapabilities.colorCapabilities->pqToneMapping ||
      !HasSupportedVideoToneMapMethod(
          *presentation.rendererCapabilities.colorCapabilities))
    return false;

  const auto import = presentation.rendererCapabilities.colorCapabilities->sourceImport;
  switch (presentation.executionScanState.scan)
  {
    case VideoSourceScanType::PROGRESSIVE:
      return import == SourceImportCapability::PROGRESSIVE_IMPORTABLE ||
             import == SourceImportCapability::FIELD_AWARE_IMPORTABLE;
    case VideoSourceScanType::INTERLACED:
      return import == SourceImportCapability::FIELD_AWARE_IMPORTABLE;
    case VideoSourceScanType::UNKNOWN:
      return false;
  }
  return false;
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
    case VideoSourceClassification::DOLBY_VISION_PROFILE_10:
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
    result.deband = unavailable;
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
      result.toneMapping =
          Hidden(VideoSettingApplicabilityReason::NOT_MEANINGFUL_FOR_CURRENT_SOURCE);
      result.toneMappingParameter =
          Hidden(VideoSettingApplicabilityReason::NOT_MEANINGFUL_FOR_CURRENT_SOURCE);
    }
    else
    {
      const bool hdr10Output =
          presentation.colorPolicy.desiredOutput.mode == VideoOutputMode::HDR_PQ;
      // Scene peak measurement also drives the curve of an HDR10-to-SDR tone map.
      const bool sdrToneMappedOutput =
          presentation.colorPolicy.desiredOutput.mode == VideoOutputMode::SDR &&
          presentation.colorPolicy.processing.toneMap == ToneMapMode::HDR_TO_SDR;
      const bool peakRelevant =
          (hdr10Output || sdrToneMappedOutput) && HasCurrentPolicy(presentation);
      if (!peakRelevant)
        result.peakDetection = Unavailable(VideoSettingApplicabilityReason::RENDERER_UNSUPPORTED);
      else if (!presentation.rendererCapabilities.colorCapabilities->peakDetection ||
               !presentation.colorPolicy.peakDetectionEligible)
        result.peakDetection = Unavailable(VideoSettingApplicabilityReason::RENDERER_UNSUPPORTED);
      else
        result.peakDetection = Available();

      if (!HasCurrentPolicy(presentation))
      {
        result.toneMapping = incomplete;
        result.toneMappingParameter = incomplete;
      }
      else if (presentation.colorPolicy.sdrOutputRouteRequired)
      {
        const bool eligible = IsToneMappingInputEligible(presentation);
        result.toneMapping = eligible
                                 ? Available()
                                 : Unavailable(VideoSettingApplicabilityReason::RENDERER_UNSUPPORTED);

        const auto method = presentation.colorPolicy.toneMapPreference;
        const float parameter = presentation.colorPolicy.toneMapPreferenceParameter;
        if (method == VideoToneMapMethod::REINHARD ||
            (method == VideoToneMapMethod::HABLE && parameter != 1.0F))
          result.toneMappingParameter =
              eligible ? Available()
                       : Unavailable(VideoSettingApplicabilityReason::RENDERER_UNSUPPORTED);
        else
          result.toneMappingParameter =
              Hidden(VideoSettingApplicabilityReason::NOT_MEANINGFUL_FOR_CURRENT_EXECUTION);
      }
      else
      {
        result.toneMapping =
            Hidden(VideoSettingApplicabilityReason::NOT_MEANINGFUL_FOR_CURRENT_OUTPUT);
        result.toneMappingParameter =
            Hidden(VideoSettingApplicabilityReason::NOT_MEANINGFUL_FOR_CURRENT_OUTPUT);
      }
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

  // A renderer that executes Kodi's qualified scaler presets applies the
  // chosen filter to upscaling and to chroma reconstruction; downscaling is
  // always the qualified hermite filter.
  // The colour capabilities are joined only for the exact current frame's renderer colour
  // generation, so they are themselves current-renderer evidence. Do not also require an
  // explicit render method: the Vulkan renderer is selected through the window system and
  // publishes none (activeRenderMethod is absent for RENDER_METHOD_AUTO).
  const bool scalerPresetRenderer =
      presentation.rendererCapabilities.rendererExecutionGeneration != 0 &&
      presentation.rendererCapabilities.colorCapabilities &&
      presentation.rendererCapabilities.colorCapabilities->scalerPresets;
  const auto& chroma = presentation.source.color.layout.pixelStructure.chromaSubsampling;
  const bool chromaReconstructed =
      chroma.applicable && (chroma.widthShift != 0 || chroma.heightShift != 0);
  if (scalerPresetRenderer &&
      (presentation.scale.relationship == VideoScaleRelationship::UPSCALE ||
       presentation.scale.relationship == VideoScaleRelationship::MIXED ||
       (presentation.scale.relationship == VideoScaleRelationship::ONE_TO_ONE &&
        chromaReconstructed) ||
       (presentation.scale.relationship == VideoScaleRelationship::DOWNSCALE &&
        chromaReconstructed)))
    result.scalingMethod = presentation.rendererCapabilities.scalingMethods
                               ? Available()
                               : Unavailable(VideoSettingApplicabilityReason::RENDERER_UNSUPPORTED);
  else if (scalerPresetRenderer &&
           (presentation.scale.relationship == VideoScaleRelationship::ONE_TO_ONE ||
            presentation.scale.relationship == VideoScaleRelationship::DOWNSCALE))
    result.scalingMethod =
        Hidden(VideoSettingApplicabilityReason::NOT_MEANINGFUL_FOR_CURRENT_SCALE);
  else if (presentation.scale.relationship == VideoScaleRelationship::ONE_TO_ONE)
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
  // A renderer that executes brightness and contrast through libplacebo applies them where the
  // current route already processes colour. On DIRECT presentation they would be a colour
  // transform the route does not have, so they show but do not apply there.
  const bool pictureAdjustmentRenderer =
      presentation.rendererCapabilities.rendererExecutionGeneration != 0 &&
      presentation.rendererCapabilities.colorCapabilities &&
      presentation.rendererCapabilities.colorCapabilities->pictureAdjustments;
  if (pictureAdjustmentRenderer)
  {
    const auto adjustment =
        !colorValid || !HasCurrentPolicy(presentation)
            ? incomplete
        : presentation.colorPolicy.pictureAdjustmentEligible
            ? Available()
            : Unavailable(VideoSettingApplicabilityReason::NOT_MEANINGFUL_FOR_CURRENT_EXECUTION);
    result.brightness = adjustment;
    result.contrast = adjustment;
  }
  else
  {
    result.brightness = legacy(RENDERFEATURE_BRIGHTNESS);
    result.contrast = legacy(RENDERFEATURE_CONTRAST);
  }
  result.gamma = legacy(RENDERFEATURE_GAMMA);
  // Debanding is reconstruction: it applies wherever the renderer executes the picture itself,
  // DIRECT included, and never on opaque native-platform presentation.
  const bool debandRenderer =
      presentation.rendererCapabilities.rendererExecutionGeneration != 0 &&
      presentation.rendererCapabilities.colorCapabilities &&
      presentation.rendererCapabilities.colorCapabilities->debanding;
  if (!debandRenderer)
    result.deband = Hidden(VideoSettingApplicabilityReason::RENDERER_UNSUPPORTED);
  else if (!colorValid || !HasCurrentPolicy(presentation))
    result.deband = incomplete;
  else if (presentation.colorPolicy.processing.path == ProcessingPath::NATIVE_PLATFORM ||
           presentation.colorPolicy.processing.path == ProcessingPath::NONE)
    result.deband = Unavailable(VideoSettingApplicabilityReason::NOT_MEANINGFUL_FOR_CURRENT_EXECUTION);
  else
    result.deband = Available();
  result.postProcessing = legacy(RENDERFEATURE_POSTPROCESS);
  result.noiseReduction = legacy(RENDERFEATURE_NOISE);
  result.sharpness = legacy(RENDERFEATURE_SHARPNESS);

  result.stereo = Available();
  result.stereoInvert =
      HasSwappableEyes(presentation.stereoMode)
          ? Available()
          : Hidden(VideoSettingApplicabilityReason::NOT_MEANINGFUL_FOR_CURRENT_SOURCE);

  return result;
}

} // namespace KODI::VIDEO
