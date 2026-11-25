/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "VideoColorRenderRequest.h"

#include <cstdint>

namespace KODI::VIDEO
{

struct VideoColorBackendLayout
{
  VideoSourceLayoutKind kind{VideoSourceLayoutKind::UNKNOWN};
  struct Plane
  {
    uint32_t width{0};
    uint32_t height{0};
    uint8_t componentCount{0};
  };
  uint8_t importedTextureCount{0};
  uint8_t libplaceboPlaneCount{0};
  std::array<Plane, 3> planes{};
  uint8_t sampleDepth{0};
  uint8_t storageDepth{0};
  uint8_t bitShift{0};
};

struct VideoColorCropRectangle
{
  uint32_t x0{0};
  uint32_t y0{0};
  uint32_t x1{0};
  uint32_t y1{0};
};

enum class VideoColorProcessingInvalidReason
{
  NONE,
  NONFINITE_TONE_MAP_PARAMETER,
  NONPOSITIVE_TONE_MAP_PARAMETER,
  UNSUPPORTED_TONE_MAP_PARAMETER,
  PROCESSING_PATH_UNSPECIFIED,
  DISABLED_TONE_MAP_NOT_CANONICAL,
  ENABLED_TONE_MAP_METHOD_OFF,
  INVALID_COLOR_MAP_MODE,
  INVALID_PEAK_DETECTION_MODE,
  INVALID_TONE_MAP_METHOD,
  COLOR_MAP_MODE_TONE_MAP_MISMATCH,
  FALLBACK_TRIGGERS_WITHOUT_MODE,
  INVALID_SCALER_PRESET,
  INVALID_PICTURE_ADJUSTMENT,
};

struct VideoColorTargetCacheKey
{
  RenderFrameHandle handle;
  VideoPictureIdentity identity;
  VideoSourceLayout layout;
  VideoVisibleCrop crop;
  VideoProcessingColorState processing;
  VideoOutputColorState output;
  uint64_t rendererGeneration{0};
  uint64_t rendererExecutionGeneration{0};
  uint64_t displayGeneration{0};
  uint64_t settingsGeneration{0};
  uint64_t contextGeneration{0};
  uint32_t targetWidth{0};
  uint32_t targetHeight{0};
  uint32_t targetFormat{0};
};

enum class VideoColorTargetCacheMismatch
{
  NONE,
  HANDLE,
  IDENTITY,
  SOURCE_LAYOUT,
  VISIBLE_CROP,
  PROCESSING,
  DESIRED_OUTPUT,
  RENDERER_GENERATION,
  RENDERER_EXECUTION_GENERATION,
  DISPLAY_GENERATION,
  SETTINGS_GENERATION,
  CONTEXT_GENERATION,
  TARGET_DIMENSIONS,
  TARGET_FORMAT,
};

[[nodiscard]] bool IsVideoColorProcessingStateValid(const VideoProcessingColorState& state);
[[nodiscard]] VideoColorProcessingInvalidReason GetVideoColorProcessingInvalidReason(
    const VideoProcessingColorState& state);
[[nodiscard]] bool IsVideoColorOutputStateValid(const VideoOutputColorState& state);
[[nodiscard]] bool IsVideoColorPeakDetectionQualified(const VideoColorRenderRequest& request);
[[nodiscard]] bool IsSdrToPqReferenceWhiteProcessingQualified(
    const VideoColorRenderRequest& request);
[[nodiscard]] bool ValidateVideoColorRenderRequestTransport(
    const VideoColorRenderRequest& request,
    const RenderFrameHandle& slotHandle,
    const VideoPictureIdentity& slotIdentity);
[[nodiscard]] bool ValidateVideoColorRenderRequestTransportFieldAware(
    const VideoColorRenderRequest& request,
    const RenderFrameHandle& slotHandle,
    const VideoPictureIdentity& slotIdentity);
[[nodiscard]] bool ValidateVideoColorRenderRequest(const VideoColorRenderRequest& request,
                                                   const RenderFrameHandle& slotHandle,
                                                   const VideoPictureIdentity& slotIdentity);
[[nodiscard]] bool ResolveVideoColorCrop(const VideoColorRenderRequest& request,
                                         const VideoColorBackendLayout& backend,
                                         VideoColorCropRectangle& crop);
[[nodiscard]] bool HasSameVideoColorTargetCacheKey(const VideoColorTargetCacheKey& left,
                                                   const VideoColorTargetCacheKey& right);
[[nodiscard]] VideoColorTargetCacheMismatch GetVideoColorTargetCacheMismatch(
    const VideoColorTargetCacheKey& left, const VideoColorTargetCacheKey& right);
[[nodiscard]] const char* ToString(VideoColorTargetCacheMismatch mismatch);
[[nodiscard]] bool IsVideoColorFallbackAllowed(const VideoColorRenderRequest& request,
                                               VideoColorRenderStatus failure);
[[nodiscard]] VideoColorRenderResult MakeVideoColorRenderResult(
    const VideoColorRenderRequest& request, VideoColorRenderStatus status);

} // namespace KODI::VIDEO
