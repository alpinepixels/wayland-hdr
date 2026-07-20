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
                  left.toneMapMethod, left.toneMapParameter, left.fallback.mode,
                  left.fallback.allowedTriggers) ==
         std::tie(right.path, right.dolbyVisionReshape, right.toneMap, right.dynamicMetadata,
                  right.toneMapMethod, right.toneMapParameter, right.fallback.mode,
                  right.fallback.allowedTriggers);
}

bool SameOutput(const VideoOutputColorState& left, const VideoOutputColorState& right)
{
  return left.encoding == right.encoding &&
         left.targetPeakLuminanceNits == right.targetPeakLuminanceNits;
}
} // namespace

bool IsVideoColorProcessingStateValid(const VideoProcessingColorState& state)
{
  if (!std::isfinite(state.toneMapParameter) || state.toneMapParameter <= 0.0)
    return false;
  if (state.path == ProcessingPath::NONE)
    return false;
  if (state.toneMap == ToneMapMode::NONE &&
      (state.toneMapMethod != VideoToneMapMethod::OFF || state.toneMapParameter != 1.0))
    return false;
  if (state.toneMap != ToneMapMode::NONE && state.toneMapMethod == VideoToneMapMethod::OFF)
    return false;
  if (state.fallback.mode == VideoColorFallbackMode::NONE &&
      state.fallback.allowedTriggers != VideoColorFallbackTrigger::NONE)
    return false;
  return true;
}

bool IsVideoColorOutputStateValid(const VideoOutputColorState& state)
{
  return state.encoding != OutputEncoding::INVALID &&
         (!state.targetPeakLuminanceNits || (std::isfinite(*state.targetPeakLuminanceNits) &&
                                             *state.targetPeakLuminanceNits > 0.0F)) &&
         state.staticMetadata.IsStructurallyValid();
}

bool ValidateVideoColorRenderRequest(const VideoColorRenderRequest& request,
                                     const RenderFrameHandle& slotHandle,
                                     const VideoPictureIdentity& slotIdentity)
{
  return request.IsGenerationQualified() && request.handle == slotHandle &&
         SameIdentity(request.identity, slotIdentity) &&
         request.scanMode == SourceScanMode::PROGRESSIVE &&
         request.disposition != PolicyDisposition::INVALID_INPUT &&
         request.disposition != PolicyDisposition::UNSUPPORTED &&
         request.source.IsStructurallyValid() &&
         IsVideoColorProcessingStateValid(request.processing) &&
         IsVideoColorOutputStateValid(request.desiredOutput);
}

bool ResolveVideoColorCrop(const VideoColorRenderRequest& request,
                           const VideoColorBackendLayout& backend,
                           VideoColorCropRectangle& crop)
{
  const auto& layout = request.source.layout;
  if (!layout.IsStructurallyValid() || !layout.packing.IsStructurallyValid() ||
      backend.kind != layout.kind || backend.planeCount != layout.planeCount ||
      backend.sampleDepth != layout.packing.sampleDepth ||
      backend.storageDepth != layout.packing.storageDepth ||
      backend.bitShift != layout.packing.bitShift || backend.lumaWidth < layout.decodedWidth ||
      backend.lumaHeight < layout.decodedHeight || request.visibleCrop.left != layout.cropLeft ||
      request.visibleCrop.top != layout.cropTop || request.visibleCrop.right != layout.cropRight ||
      request.visibleCrop.bottom != layout.cropBottom ||
      request.visibleCrop.left + request.visibleCrop.right >= layout.decodedWidth ||
      request.visibleCrop.top + request.visibleCrop.bottom >= layout.decodedHeight)
    return false;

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
         std::tie(left.rendererGeneration, left.displayGeneration, left.settingsGeneration,
                  left.contextGeneration, left.targetWidth, left.targetHeight, left.targetFormat) ==
             std::tie(right.rendererGeneration, right.displayGeneration, right.settingsGeneration,
                      right.contextGeneration, right.targetWidth, right.targetHeight,
                      right.targetFormat);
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
          request.displayGeneration,
          request.settingsGeneration};
}

} // namespace KODI::VIDEO
