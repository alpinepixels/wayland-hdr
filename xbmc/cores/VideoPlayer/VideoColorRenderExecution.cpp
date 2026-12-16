/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "VideoColorRenderExecution.h"

#include "VideoColorReconfiguration.h"

#include <cmath>
#include <tuple>

namespace KODI::VIDEO
{
namespace
{
bool SameIdentity(const VideoPictureIdentity& left, const VideoPictureIdentity& right)
{
  return std::tie(left.epoch, left.sequence, left.timelineGeneration) ==
         std::tie(right.epoch, right.sequence, right.timelineGeneration);
}

bool SameCrop(const VideoVisibleCrop& left, const VideoVisibleCrop& right)
{
  return std::tie(left.left, left.top, left.right, left.bottom) ==
         std::tie(right.left, right.top, right.right, right.bottom);
}

bool SameProcessing(const VideoProcessingColorState& left, const VideoProcessingColorState& right)
{
  return std::tie(left.path, left.dolbyVisionReshape, left.toneMap, left.dynamicMetadata,
                  left.colorMap.mode, left.colorMap.toneMapMethod, left.colorMap.toneMapParameter,
                  left.colorMap.peakDetection, left.fallback.mode, left.fallback.allowedTriggers) ==
         std::tie(right.path, right.dolbyVisionReshape, right.toneMap, right.dynamicMetadata,
                  right.colorMap.mode, right.colorMap.toneMapMethod,
                  right.colorMap.toneMapParameter, right.colorMap.peakDetection,
                  right.fallback.mode, right.fallback.allowedTriggers);
}

bool SameOutput(const VideoOutputColorState& left, const VideoOutputColorState& right)
{
  return std::tie(left.encoding, left.mode, left.renderTarget.minimumLuminanceNits,
                  left.renderTarget.peakLuminanceNits, left.renderTarget.luminanceSource) ==
             std::tie(right.encoding, right.mode, right.renderTarget.minimumLuminanceNits,
                      right.renderTarget.peakLuminanceNits,
                      right.renderTarget.luminanceSource) &&
         left.renderTarget.mode == right.renderTarget.mode;
}
} // namespace

bool IsVideoColorProcessingStateValid(const VideoProcessingColorState& state)
{
  return GetVideoColorProcessingInvalidReason(state) == VideoColorProcessingInvalidReason::NONE;
}

VideoColorProcessingInvalidReason GetVideoColorProcessingInvalidReason(
    const VideoProcessingColorState& state)
{
  if (!std::isfinite(state.colorMap.toneMapParameter))
    return VideoColorProcessingInvalidReason::NONFINITE_TONE_MAP_PARAMETER;
  if (state.colorMap.toneMapParameter <= 0.0)
    return VideoColorProcessingInvalidReason::NONPOSITIVE_TONE_MAP_PARAMETER;
  if (state.path == ProcessingPath::NONE)
    return VideoColorProcessingInvalidReason::PROCESSING_PATH_UNSPECIFIED;
  if (state.colorMap.mode != VideoColorMapMode::LIBPLACEBO_DEFAULTS &&
      state.colorMap.mode != VideoColorMapMode::DISPLAY_PEAK_ADAPTATION &&
      state.colorMap.mode != VideoColorMapMode::EXPLICIT_TONE_MAP &&
      state.colorMap.mode != VideoColorMapMode::SDR_TO_PQ_REFERENCE_WHITE)
    return VideoColorProcessingInvalidReason::INVALID_COLOR_MAP_MODE;
  if (state.colorMap.peakDetection != VideoPeakDetectionMode::DISABLED &&
      state.colorMap.peakDetection != VideoPeakDetectionMode::ENABLED)
    return VideoColorProcessingInvalidReason::INVALID_PEAK_DETECTION_MODE;
  if (!IsVideoScalerPresetValid(state.reconstruction.scaler) ||
      !IsVideoDebandPresetValid(state.reconstruction.deband))
    return VideoColorProcessingInvalidReason::INVALID_SCALER_PRESET;
  if (!IsVideoPictureAdjustmentStateValid(state.pictureAdjustment) ||
      (!state.pictureAdjustment.IsNeutral() &&
       (state.path != ProcessingPath::COLOR_PROCESSOR ||
        state.dolbyVisionReshape != DolbyVisionReshapeMode::NONE)))
    return VideoColorProcessingInvalidReason::INVALID_PICTURE_ADJUSTMENT;
  if (state.colorMap.toneMapMethod != VideoToneMapMethod::OFF &&
      state.colorMap.toneMapMethod != VideoToneMapMethod::REINHARD &&
      state.colorMap.toneMapMethod != VideoToneMapMethod::ACES &&
      state.colorMap.toneMapMethod != VideoToneMapMethod::HABLE &&
      state.colorMap.toneMapMethod != VideoToneMapMethod::SPLINE &&
      state.colorMap.toneMapMethod != VideoToneMapMethod::BT2390)
    return VideoColorProcessingInvalidReason::INVALID_TONE_MAP_METHOD;
  if (state.colorMap.mode == VideoColorMapMode::EXPLICIT_TONE_MAP &&
      (state.colorMap.toneMapMethod == VideoToneMapMethod::REINHARD ||
       state.colorMap.toneMapMethod == VideoToneMapMethod::HABLE ||
       state.colorMap.toneMapMethod == VideoToneMapMethod::SPLINE ||
       state.colorMap.toneMapMethod == VideoToneMapMethod::BT2390) &&
      !IsVideoToneMapParameterValid(state.colorMap.toneMapMethod,
                                    state.colorMap.toneMapParameter))
    return VideoColorProcessingInvalidReason::UNSUPPORTED_TONE_MAP_PARAMETER;
  if (state.colorMap.mode != VideoColorMapMode::EXPLICIT_TONE_MAP &&
      (state.colorMap.toneMapMethod != VideoToneMapMethod::OFF ||
       state.colorMap.toneMapParameter != 1.0))
    return VideoColorProcessingInvalidReason::DISABLED_TONE_MAP_NOT_CANONICAL;
  if (state.colorMap.mode == VideoColorMapMode::EXPLICIT_TONE_MAP &&
      state.colorMap.toneMapMethod == VideoToneMapMethod::OFF)
    return VideoColorProcessingInvalidReason::ENABLED_TONE_MAP_METHOD_OFF;
  if (state.colorMap.mode == VideoColorMapMode::EXPLICIT_TONE_MAP &&
      state.toneMap == ToneMapMode::NONE)
    return VideoColorProcessingInvalidReason::COLOR_MAP_MODE_TONE_MAP_MISMATCH;
  if (state.fallback.mode == VideoColorFallbackMode::NONE &&
      state.fallback.allowedTriggers != VideoColorFallbackTrigger::NONE)
    return VideoColorProcessingInvalidReason::FALLBACK_TRIGGERS_WITHOUT_MODE;
  return VideoColorProcessingInvalidReason::NONE;
}

bool IsVideoColorOutputStateValid(const VideoOutputColorState& state)
{
  if (state.encoding == OutputEncoding::INVALID || state.mode == VideoOutputMode::INVALID ||
      !state.outputSignal.staticMetadata.IsStructurallyValid())
    return false;

  const auto& target = state.renderTarget;
  const auto& signal = state.outputSignal;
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

  if (state.encoding == OutputEncoding::PQ_BT2020)
    return state.mode == VideoOutputMode::HDR_PQ && hasValidPeak && hasValidMinimum &&
           target.luminanceSource != HdrOutputLuminanceSource::NONE;
  if (state.encoding == OutputEncoding::SDR_BT709)
    return state.mode == VideoOutputMode::SDR && !target.minimumLuminanceNits &&
           !target.peakLuminanceNits &&
           target.luminanceSource == HdrOutputLuminanceSource::NONE &&
           signal.decision == OutputStaticMetadataDecision::OMIT && !hasStaticMetadata;
  return hasValidMinimum && (!target.peakLuminanceNits || hasValidPeak);
}

bool IsVideoColorPeakDetectionQualified(const VideoColorRenderRequest& request)
{
  if (request.processing.colorMap.peakDetection == VideoPeakDetectionMode::DISABLED)
    return true;
  if (request.processing.colorMap.peakDetection != VideoPeakDetectionMode::ENABLED)
    return false;

  const bool plainHdr10Processing =
      request.source.classification == VideoSourceClassification::HDR10 &&
      request.disposition == PolicyDisposition::SUPPORTED &&
      request.execution == ColorExecutionDisposition::QUALIFIED &&
      request.safeFallbackExecution == SafeFallbackExecution::NONE &&
      request.processing.path == ProcessingPath::COLOR_PROCESSOR &&
      request.processing.dolbyVisionReshape == DolbyVisionReshapeMode::NONE &&
      request.processing.dynamicMetadata == DynamicMetadataMode::NONE;
  if (!plainHdr10Processing)
    return false;
  // PQ output adapted to the display peak.
  const bool pqDisplayAdaptation =
      request.processing.toneMap == ToneMapMode::NONE &&
      request.processing.colorMap.mode == VideoColorMapMode::DISPLAY_PEAK_ADAPTATION &&
      request.desiredOutput.encoding == OutputEncoding::PQ_BT2020 &&
      request.desiredOutput.mode == VideoOutputMode::HDR_PQ;
  // An explicit HDR10-to-SDR tone map.
  const bool sdrToneMap =
      request.processing.toneMap == ToneMapMode::HDR_TO_SDR &&
      request.processing.colorMap.mode == VideoColorMapMode::EXPLICIT_TONE_MAP &&
      request.desiredOutput.encoding == OutputEncoding::SDR_BT709 &&
      request.desiredOutput.mode == VideoOutputMode::SDR;
  return pqDisplayAdaptation || sdrToneMap;
}

bool IsSdrToPqReferenceWhiteProcessingQualified(const VideoColorRenderRequest& request)
{
  const auto& source = request.source;
  const auto& intent = request.outputProcessingIntent;
  if (!intent || !intent->IsValid() || !source.IsStructurallyValid() ||
      source.classification != VideoSourceClassification::SDR ||
      !HasLinearSdrRouteColorimetry(source) ||
      source.staticMetadata.masteringDisplay || source.staticMetadata.contentLight ||
      source.HasUsableDynamicMetadata() ||
      source.encoding.range == VideoColorRange::UNKNOWN ||
      request.processing.path != ProcessingPath::COLOR_PROCESSOR ||
      request.processing.dolbyVisionReshape != DolbyVisionReshapeMode::NONE ||
      request.processing.toneMap != ToneMapMode::NONE ||
      request.processing.dynamicMetadata != DynamicMetadataMode::NONE ||
      request.processing.colorMap.mode != VideoColorMapMode::SDR_TO_PQ_REFERENCE_WHITE ||
      request.processing.colorMap.toneMapMethod != VideoToneMapMethod::OFF ||
      request.processing.colorMap.toneMapParameter != 1.0 ||
      request.processing.colorMap.peakDetection != VideoPeakDetectionMode::DISABLED ||
      request.processing.fallback.mode != VideoColorFallbackMode::NONE ||
      request.processing.fallback.allowedTriggers != VideoColorFallbackTrigger::NONE ||
      request.desiredOutput.encoding != OutputEncoding::PQ_BT2020 ||
      request.desiredOutput.mode != VideoOutputMode::HDR_PQ ||
      request.desiredOutput.renderTarget.mode !=
          VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT ||
      request.desiredOutput.outputSignal.decision != OutputStaticMetadataDecision::OMIT ||
      !request.desiredOutput.renderTarget.peakLuminanceNits ||
      intent->guiReferenceWhiteNits > *request.desiredOutput.renderTarget.peakLuminanceNits ||
      !request.outputEnvironment || !request.outputEnvironment->HasAuthoritativeGuiFacts() ||
      request.outputEnvironment->Identity() != intent->outputEnvironment ||
      request.outputEnvironment->range != intent->outputRange ||
      request.outputEnvironment->guiReferenceWhiteNits != intent->guiReferenceWhiteNits ||
      request.outputEnvironment->guiReferenceWhiteProvenance !=
          intent->guiReferenceWhiteProvenance ||
      request.identity.epoch != intent->sourceRequirement.sourceEpoch ||
      request.identity.sequence < intent->sourceRequirement.sourceSequence ||
      request.identity.timelineGeneration != intent->sourceRequirement.timelineGeneration ||
      request.rendererGeneration != intent->sourceRequirement.rendererPolicyGeneration ||
      request.rendererExecutionGeneration !=
          intent->sourceRequirement.rendererExecutionGeneration ||
      request.displayGeneration != intent->sourceRequirement.displayPolicyGeneration ||
      request.settingsGeneration != intent->sourceRequirement.settingsPolicyGeneration)
    return false;

  const auto organization = source.layout.pixelStructure.organization;
  // The RenderManager transport request has no imported textures yet. Admit only
  // the canonical P010 source here, and require exact packing/topology whenever
  // an import is supplied. The numerical execution gate independently requires
  // the actual imported layout before publishing a qualified envelope.
  const bool importNotYetSupplied = request.importedLayout.importedTextureCount == 0 &&
                                    request.importedLayout.libplaceboPlaneCount == 0;
  const bool exactHardwareP010 =
      IsExactHardwareTenInSixteenP010Source(source) &&
      (importNotYetSupplied ||
       IsExactHardwareTenInSixteenP010Representation(source, request.importedLayout));
  const bool commonPackingValid =
      source.layout.sampleDepth >= 8 && source.layout.sampleDepth <= 16 &&
      source.layout.storageDepth == (source.layout.sampleDepth == 8 ? 8 : 16) &&
      source.layout.packing.IsStructurallyValid() &&
      source.layout.packing.sampleDepth == source.layout.sampleDepth &&
      source.layout.packing.storageDepth == source.layout.storageDepth &&
      ((source.layout.packing.bitShift == 0 &&
        source.layout.packing.alignment == VideoSamplePacking::LSB_ALIGNED) ||
       exactHardwareP010) &&
      source.layout.pixelStructure.alpha.presence == VideoSourceAlphaPresence::ABSENT;
  // HasLinearSdrRouteColorimetry above already admitted the matrix for this organization.
  const bool sourceMatrixValid =
      commonPackingValid && (organization == VideoSourcePixelOrganization::YUV ||
                             (organization == VideoSourcePixelOrganization::RGB &&
                              source.encoding.range == VideoColorRange::FULL));
  const bool scanModeSupported = request.scanMode == SourceScanMode::PROGRESSIVE ||
                                 request.scanMode == SourceScanMode::INTERLACED;
  return sourceMatrixValid && scanModeSupported &&
         request.disposition == PolicyDisposition::SUPPORTED &&
         request.execution == ColorExecutionDisposition::QUALIFIED &&
         request.safeFallbackExecution == SafeFallbackExecution::NONE;
}

bool ValidateVideoColorRenderRequest(const VideoColorRenderRequest& request,
                                     const RenderFrameHandle& slotHandle,
                                     const VideoPictureIdentity& slotIdentity)
{
  return ValidateVideoColorRenderRequestTransport(request, slotHandle, slotIdentity) &&
         request.importedLayout.IsStructurallyValid();
}

bool ValidateVideoColorRenderRequestTransport(
    const VideoColorRenderRequest& request,
    const RenderFrameHandle& slotHandle,
    const VideoPictureIdentity& slotIdentity)
{
  return request.scanMode == SourceScanMode::PROGRESSIVE &&
         ValidateVideoColorRenderRequestTransportFieldAware(
             request, slotHandle, slotIdentity);
}

bool ValidateVideoColorRenderRequestTransportFieldAware(
    const VideoColorRenderRequest& request,
    const RenderFrameHandle& slotHandle,
    const VideoPictureIdentity& slotIdentity)
{
  const bool validColorMapTarget =
      (request.desiredOutput.encoding == OutputEncoding::PQ_BT2020 &&
       request.processing.colorMap.mode == VideoColorMapMode::DISPLAY_PEAK_ADAPTATION) ||
      (request.desiredOutput.encoding == OutputEncoding::SDR_BT709 &&
       ((request.source.classification == VideoSourceClassification::SDR &&
         request.processing.colorMap.mode == VideoColorMapMode::LIBPLACEBO_DEFAULTS) ||
        (request.source.classification != VideoSourceClassification::SDR &&
         request.processing.colorMap.mode == VideoColorMapMode::EXPLICIT_TONE_MAP))) ||
      (request.desiredOutput.encoding == OutputEncoding::PQ_BT2020 &&
       request.processing.colorMap.mode == VideoColorMapMode::SDR_TO_PQ_REFERENCE_WHITE &&
       IsSdrToPqReferenceWhiteProcessingQualified(request)) ||
      (request.desiredOutput.encoding != OutputEncoding::PQ_BT2020 &&
       request.desiredOutput.encoding != OutputEncoding::SDR_BT709);

  const bool executionAuthorized =
      (request.execution == ColorExecutionDisposition::QUALIFIED &&
       request.disposition == PolicyDisposition::SUPPORTED &&
       request.safeFallbackExecution == SafeFallbackExecution::NONE &&
       request.processing.path == ProcessingPath::COLOR_PROCESSOR) ||
      (request.execution == ColorExecutionDisposition::SAFE_FALLBACK &&
       request.disposition == PolicyDisposition::SAFE_FALLBACK &&
       request.safeFallbackExecution == SafeFallbackExecution::QUALIFIED_PROCESSING &&
       request.processing.path == ProcessingPath::COLOR_PROCESSOR);

  const bool fallbackDoesNotRequestDolbyVisionReshape =
      request.execution != ColorExecutionDisposition::SAFE_FALLBACK ||
      (request.processing.dolbyVisionReshape != DolbyVisionReshapeMode::REQUIRED &&
       request.processing.dolbyVisionReshape != DolbyVisionReshapeMode::OPTIONAL_APPLY);

  const bool supportedScanMode =
      request.scanMode == SourceScanMode::PROGRESSIVE ||
      request.scanMode == SourceScanMode::INTERLACED;

  return executionAuthorized && fallbackDoesNotRequestDolbyVisionReshape && supportedScanMode &&
         request.IsGenerationQualified() &&
         request.handle == slotHandle &&
         SameIdentity(request.identity, slotIdentity) &&
         request.source.IsStructurallyValid() &&
         IsVideoColorProcessingStateValid(request.processing) &&
         IsVideoColorPeakDetectionQualified(request) &&
         validColorMapTarget &&
         request.desiredOutput.outputSignal.decision ==
             OutputStaticMetadataDecision::OMIT &&
         IsVideoColorOutputStateValid(request.desiredOutput);
}

bool ResolveVideoColorCrop(const VideoColorRenderRequest& request,
                           const VideoColorBackendLayout& backend,
                           VideoColorCropRectangle& crop)
{
  const auto& layout = request.source.layout;
  if (!layout.IsStructurallyValid() || !layout.packing.IsStructurallyValid() ||
      !request.importedLayout.IsStructurallyValid() || backend.kind != layout.kind ||
      backend.importedTextureCount != request.importedLayout.importedTextureCount ||
      backend.libplaceboPlaneCount != request.importedLayout.libplaceboPlaneCount ||
      backend.sampleDepth != request.importedLayout.packing.sampleDepth ||
      backend.storageDepth != request.importedLayout.packing.storageDepth ||
      backend.bitShift != request.importedLayout.packing.bitShift ||
      backend.planes[0].width < layout.decodedWidth ||
      backend.planes[0].height < layout.decodedHeight ||
      request.visibleCrop.left != layout.cropLeft || request.visibleCrop.top != layout.cropTop ||
      request.visibleCrop.right != layout.cropRight ||
      request.visibleCrop.bottom != layout.cropBottom ||
      request.visibleCrop.left + request.visibleCrop.right >= layout.decodedWidth ||
      request.visibleCrop.top + request.visibleCrop.bottom >= layout.decodedHeight)
    return false;

  for (size_t index = 0; index < request.importedLayout.importedTextureCount; ++index)
  {
    const auto& expected = request.importedLayout.planes[index];
    const auto& actual = backend.planes[index];
    const uint32_t minimumWidth =
        (layout.decodedWidth + (1U << expected.widthShift) - 1) >> expected.widthShift;
    const uint32_t minimumHeight =
        (layout.decodedHeight + (1U << expected.heightShift) - 1) >> expected.heightShift;
    if (actual.componentCount != expected.componentCount || actual.width < minimumWidth ||
        actual.height < minimumHeight)
      return false;
  }

  crop = {request.visibleCrop.left, request.visibleCrop.top,
          layout.decodedWidth - request.visibleCrop.right,
          layout.decodedHeight - request.visibleCrop.bottom};
  return crop.x1 - crop.x0 == layout.visibleWidth && crop.y1 - crop.y0 == layout.visibleHeight;
}

bool HasSameVideoColorTargetCacheKey(const VideoColorTargetCacheKey& left,
                                     const VideoColorTargetCacheKey& right)
{
  return left.handle == right.handle && SameIdentity(left.identity, right.identity) &&
         HasSameSourceLayout(left.layout, right.layout) && SameCrop(left.crop, right.crop) &&
         SameProcessing(left.processing, right.processing) &&
         SameOutput(left.output, right.output) &&
         std::tie(left.rendererGeneration, left.rendererExecutionGeneration,
                  left.displayGeneration, left.settingsGeneration,
                  left.contextGeneration, left.targetWidth, left.targetHeight, left.targetFormat) ==
             std::tie(right.rendererGeneration, right.rendererExecutionGeneration,
                      right.displayGeneration, right.settingsGeneration, right.contextGeneration,
                      right.targetWidth, right.targetHeight, right.targetFormat);
}

VideoColorTargetCacheMismatch GetVideoColorTargetCacheMismatch(
    const VideoColorTargetCacheKey& left, const VideoColorTargetCacheKey& right)
{
  if (left.handle != right.handle)
    return VideoColorTargetCacheMismatch::HANDLE;
  if (!SameIdentity(left.identity, right.identity))
    return VideoColorTargetCacheMismatch::IDENTITY;
  if (!HasSameSourceLayout(left.layout, right.layout))
    return VideoColorTargetCacheMismatch::SOURCE_LAYOUT;
  if (!SameCrop(left.crop, right.crop))
    return VideoColorTargetCacheMismatch::VISIBLE_CROP;
  if (!SameProcessing(left.processing, right.processing))
    return VideoColorTargetCacheMismatch::PROCESSING;
  if (!SameOutput(left.output, right.output))
    return VideoColorTargetCacheMismatch::DESIRED_OUTPUT;
  if (left.rendererGeneration != right.rendererGeneration)
    return VideoColorTargetCacheMismatch::RENDERER_GENERATION;
  if (left.rendererExecutionGeneration != right.rendererExecutionGeneration)
    return VideoColorTargetCacheMismatch::RENDERER_EXECUTION_GENERATION;
  if (left.displayGeneration != right.displayGeneration)
    return VideoColorTargetCacheMismatch::DISPLAY_GENERATION;
  if (left.settingsGeneration != right.settingsGeneration)
    return VideoColorTargetCacheMismatch::SETTINGS_GENERATION;
  if (left.contextGeneration != right.contextGeneration)
    return VideoColorTargetCacheMismatch::CONTEXT_GENERATION;
  if (left.targetWidth != right.targetWidth || left.targetHeight != right.targetHeight)
    return VideoColorTargetCacheMismatch::TARGET_DIMENSIONS;
  if (left.targetFormat != right.targetFormat)
    return VideoColorTargetCacheMismatch::TARGET_FORMAT;
  return VideoColorTargetCacheMismatch::NONE;
}

const char* ToString(VideoColorTargetCacheMismatch mismatch)
{
  switch (mismatch)
  {
    case VideoColorTargetCacheMismatch::NONE:
      return "none";
    case VideoColorTargetCacheMismatch::HANDLE:
      return "handle";
    case VideoColorTargetCacheMismatch::IDENTITY:
      return "identity";
    case VideoColorTargetCacheMismatch::SOURCE_LAYOUT:
      return "source-layout";
    case VideoColorTargetCacheMismatch::VISIBLE_CROP:
      return "visible-crop";
    case VideoColorTargetCacheMismatch::PROCESSING:
      return "processing";
    case VideoColorTargetCacheMismatch::DESIRED_OUTPUT:
      return "desired-output";
    case VideoColorTargetCacheMismatch::RENDERER_GENERATION:
      return "renderer-generation";
    case VideoColorTargetCacheMismatch::RENDERER_EXECUTION_GENERATION:
      return "renderer-execution-generation";
    case VideoColorTargetCacheMismatch::DISPLAY_GENERATION:
      return "display-generation";
    case VideoColorTargetCacheMismatch::SETTINGS_GENERATION:
      return "settings-generation";
    case VideoColorTargetCacheMismatch::CONTEXT_GENERATION:
      return "context-generation";
    case VideoColorTargetCacheMismatch::TARGET_DIMENSIONS:
      return "target-dimensions";
    case VideoColorTargetCacheMismatch::TARGET_FORMAT:
      return "target-format";
  }
  return "unknown";
}

bool IsVideoColorFallbackAllowed(const VideoColorRenderRequest& request,
                                 VideoColorRenderStatus failure)
{
  VideoColorFallbackTrigger trigger{VideoColorFallbackTrigger::NONE};
  switch (failure)
  {
    case VideoColorRenderStatus::SOURCE_IMPORT_FAILURE:
      trigger = VideoColorFallbackTrigger::SOURCE_IMPORT_FAILURE;
      break;
    case VideoColorRenderStatus::METADATA_MAPPING_FAILURE:
      trigger = VideoColorFallbackTrigger::METADATA_MAPPING_FAILURE;
      break;
    case VideoColorRenderStatus::RENDER_FAILURE:
      trigger = VideoColorFallbackTrigger::RENDER_FAILURE;
      break;
    case VideoColorRenderStatus::TARGET_RESOURCE_FAILURE:
      trigger = VideoColorFallbackTrigger::TARGET_RESOURCE_FAILURE;
      break;
    default:
      return false;
  }
  return request.processing.fallback.mode != VideoColorFallbackMode::NONE &&
         HasFallbackTrigger(request.processing.fallback.allowedTriggers, trigger);
}

VideoColorRenderResult MakeVideoColorRenderResult(const VideoColorRenderRequest& request,
                                                  VideoColorRenderStatus status)
{
  return {status,
          request.identity,
          request.handle,
          request.rendererGeneration,
          request.rendererExecutionGeneration,
          request.displayGeneration,
          request.settingsGeneration};
}

} // namespace KODI::VIDEO
