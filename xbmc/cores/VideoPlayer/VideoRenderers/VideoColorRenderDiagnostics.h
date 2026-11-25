/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "cores/VideoPlayer/VideoColorRenderExecution.h"

#include <optional>

namespace KODI::VIDEO::RENDERER
{

enum class ColorExecutionStage
{
  REQUEST_VALIDATION,
  SOURCE_VALIDATION,
  SOURCE_TRANSLATION,
  CROP_VALIDATION,
  STATIC_METADATA,
  DV_MAPPING,
  HDR10PLUS_MAPPING,
  SOURCE_TEXTURE_WRAP,
  TARGET_CACHE,
  TARGET_TEXTURE,
  TARGET_TEXTURE_WRAP,
  TARGET_FBO,
  LIBPLACEBO_RENDER,
  FALLBACK_CLASSIFICATION,
  FALLBACK_EXECUTION,
  TARGET_SELECTION,
  TARGET_BIND,
  TARGET_DRAW,
  COMPOSITING,
};

enum class ColorExecutionReason
{
  NONE,
  REQUEST_NOT_CURRENT,
  INVALID_SOURCE_STATE,
  INVALID_PROCESSING_STATE,
  INVALID_OUTPUT_STATE,
  NON_PROGRESSIVE,
  BACKEND_LAYOUT_MISMATCH,
  PACKING_MISMATCH,
  PLANE_COUNT_MISMATCH,
  INVALID_CROP,
  LUMA_ALLOCATION_TOO_SMALL,
  STATIC_METADATA_MAPPING_FAILED,
  DV_RESHAPE_ABSENT,
  DV_RESHAPE_INVALID,
  DV_MAPPING_FAILED,
  HDR10PLUS_PARSE_FAILED,
  HDR10PLUS_MAPPING_FAILED,
  SOURCE_TEXTURE_WRAP_FAILED,
  TARGET_TEXTURE_CREATE_FAILED,
  TARGET_TEXTURE_WRAP_FAILED,
  TARGET_FBO_FAILED,
  PL_RENDER_IMAGE_FAILED,
  TARGET_NOT_VALID,
  FINAL_TARGET_DRAW_SKIPPED,
  FINAL_TARGET_DRAW_FAILED,
  FALLBACK_NOT_AUTHORIZED,
  FALLBACK_FAILED,
};

enum class ColorCacheEvent
{
  CREATE,
  REUSE_FIRST,
  INVALIDATE,
  REBUILD,
};

enum class ColorCompositeStage
{
  TARGET_SELECTED,
  TARGET_BOUND,
  QUAD_DRAW_EXECUTED,
  TARGET_DRAW_SUCCEEDED,
  RENDER_UPDATE_COMPLETE,
};

[[nodiscard]] inline const char* ToString(VideoColorRenderStatus status)
{
  switch (status)
  {
    case VideoColorRenderStatus::SUCCESS:
      return "SUCCESS";
    case VideoColorRenderStatus::SAFE_FALLBACK_USED:
      return "SAFE_FALLBACK_USED";
    case VideoColorRenderStatus::UNSUPPORTED_MANDATORY_PROCESSING:
      return "UNSUPPORTED_MANDATORY_PROCESSING";
    case VideoColorRenderStatus::STALE_PRESENTATION:
      return "STALE_PRESENTATION";
    case VideoColorRenderStatus::SOURCE_IMPORT_FAILURE:
      return "SOURCE_IMPORT_FAILURE";
    case VideoColorRenderStatus::METADATA_MAPPING_FAILURE:
      return "METADATA_MAPPING_FAILURE";
    case VideoColorRenderStatus::RENDER_FAILURE:
      return "RENDER_FAILURE";
    case VideoColorRenderStatus::TARGET_RESOURCE_FAILURE:
      return "TARGET_RESOURCE_FAILURE";
    case VideoColorRenderStatus::INVALID_REQUEST:
      return "INVALID_REQUEST";
  }
  return "UNKNOWN";
}

[[nodiscard]] inline const char* ToString(VideoColorProcessingInvalidReason reason)
{
  switch (reason)
  {
    case VideoColorProcessingInvalidReason::NONE:
      return "NONE";
    case VideoColorProcessingInvalidReason::NONFINITE_TONE_MAP_PARAMETER:
      return "NONFINITE_TONE_MAP_PARAMETER";
    case VideoColorProcessingInvalidReason::NONPOSITIVE_TONE_MAP_PARAMETER:
      return "NONPOSITIVE_TONE_MAP_PARAMETER";
    case VideoColorProcessingInvalidReason::UNSUPPORTED_TONE_MAP_PARAMETER:
      return "UNSUPPORTED_TONE_MAP_PARAMETER";
    case VideoColorProcessingInvalidReason::PROCESSING_PATH_UNSPECIFIED:
      return "PROCESSING_PATH_UNSPECIFIED";
    case VideoColorProcessingInvalidReason::DISABLED_TONE_MAP_NOT_CANONICAL:
      return "DISABLED_TONE_MAP_NOT_CANONICAL";
    case VideoColorProcessingInvalidReason::ENABLED_TONE_MAP_METHOD_OFF:
      return "ENABLED_TONE_MAP_METHOD_OFF";
    case VideoColorProcessingInvalidReason::INVALID_COLOR_MAP_MODE:
      return "INVALID_COLOR_MAP_MODE";
    case VideoColorProcessingInvalidReason::INVALID_PEAK_DETECTION_MODE:
      return "INVALID_PEAK_DETECTION_MODE";
    case VideoColorProcessingInvalidReason::INVALID_SCALER_PRESET:
      return "INVALID_SCALER_PRESET";
    case VideoColorProcessingInvalidReason::INVALID_PICTURE_ADJUSTMENT:
      return "INVALID_PICTURE_ADJUSTMENT";
    case VideoColorProcessingInvalidReason::INVALID_TONE_MAP_METHOD:
      return "INVALID_TONE_MAP_METHOD";
    case VideoColorProcessingInvalidReason::COLOR_MAP_MODE_TONE_MAP_MISMATCH:
      return "COLOR_MAP_MODE_TONE_MAP_MISMATCH";
    case VideoColorProcessingInvalidReason::FALLBACK_TRIGGERS_WITHOUT_MODE:
      return "FALLBACK_TRIGGERS_WITHOUT_MODE";
  }
  return "UNKNOWN";
}

[[nodiscard]] inline const char* ToString(ColorExecutionStage stage)
{
  switch (stage)
  {
    case ColorExecutionStage::REQUEST_VALIDATION:
      return "request-validation";
    case ColorExecutionStage::SOURCE_VALIDATION:
      return "source-validation";
    case ColorExecutionStage::SOURCE_TRANSLATION:
      return "source-translation";
    case ColorExecutionStage::CROP_VALIDATION:
      return "crop-validation";
    case ColorExecutionStage::STATIC_METADATA:
      return "static-metadata";
    case ColorExecutionStage::DV_MAPPING:
      return "dv-mapping";
    case ColorExecutionStage::HDR10PLUS_MAPPING:
      return "hdr10plus-mapping";
    case ColorExecutionStage::SOURCE_TEXTURE_WRAP:
      return "source-texture-wrap";
    case ColorExecutionStage::TARGET_CACHE:
      return "target-cache";
    case ColorExecutionStage::TARGET_TEXTURE:
      return "target-texture";
    case ColorExecutionStage::TARGET_TEXTURE_WRAP:
      return "target-texture-wrap";
    case ColorExecutionStage::TARGET_FBO:
      return "target-fbo";
    case ColorExecutionStage::LIBPLACEBO_RENDER:
      return "pl-render-image";
    case ColorExecutionStage::FALLBACK_CLASSIFICATION:
      return "fallback-classification";
    case ColorExecutionStage::FALLBACK_EXECUTION:
      return "fallback-execution";
    case ColorExecutionStage::TARGET_SELECTION:
      return "target-selection";
    case ColorExecutionStage::TARGET_BIND:
      return "target-bind";
    case ColorExecutionStage::TARGET_DRAW:
      return "target-draw";
    case ColorExecutionStage::COMPOSITING:
      return "compositing";
  }
  return "unknown";
}

[[nodiscard]] inline const char* ToString(ColorExecutionReason reason)
{
  switch (reason)
  {
    case ColorExecutionReason::NONE:
      return "NONE";
    case ColorExecutionReason::REQUEST_NOT_CURRENT:
      return "REQUEST_NOT_CURRENT";
    case ColorExecutionReason::INVALID_SOURCE_STATE:
      return "INVALID_SOURCE_STATE";
    case ColorExecutionReason::INVALID_PROCESSING_STATE:
      return "INVALID_PROCESSING_STATE";
    case ColorExecutionReason::INVALID_OUTPUT_STATE:
      return "INVALID_OUTPUT_STATE";
    case ColorExecutionReason::NON_PROGRESSIVE:
      return "NON_PROGRESSIVE";
    case ColorExecutionReason::BACKEND_LAYOUT_MISMATCH:
      return "BACKEND_LAYOUT_MISMATCH";
    case ColorExecutionReason::PACKING_MISMATCH:
      return "PACKING_MISMATCH";
    case ColorExecutionReason::PLANE_COUNT_MISMATCH:
      return "PLANE_COUNT_MISMATCH";
    case ColorExecutionReason::INVALID_CROP:
      return "INVALID_CROP";
    case ColorExecutionReason::LUMA_ALLOCATION_TOO_SMALL:
      return "LUMA_ALLOCATION_TOO_SMALL";
    case ColorExecutionReason::STATIC_METADATA_MAPPING_FAILED:
      return "STATIC_METADATA_MAPPING_FAILED";
    case ColorExecutionReason::DV_RESHAPE_ABSENT:
      return "DV_RESHAPE_ABSENT";
    case ColorExecutionReason::DV_RESHAPE_INVALID:
      return "DV_RESHAPE_INVALID";
    case ColorExecutionReason::DV_MAPPING_FAILED:
      return "DV_MAPPING_FAILED";
    case ColorExecutionReason::HDR10PLUS_PARSE_FAILED:
      return "HDR10PLUS_PARSE_FAILED";
    case ColorExecutionReason::HDR10PLUS_MAPPING_FAILED:
      return "HDR10PLUS_MAPPING_FAILED";
    case ColorExecutionReason::SOURCE_TEXTURE_WRAP_FAILED:
      return "SOURCE_TEXTURE_WRAP_FAILED";
    case ColorExecutionReason::TARGET_TEXTURE_CREATE_FAILED:
      return "TARGET_TEXTURE_CREATE_FAILED";
    case ColorExecutionReason::TARGET_TEXTURE_WRAP_FAILED:
      return "TARGET_TEXTURE_WRAP_FAILED";
    case ColorExecutionReason::TARGET_FBO_FAILED:
      return "TARGET_FBO_FAILED";
    case ColorExecutionReason::PL_RENDER_IMAGE_FAILED:
      return "PL_RENDER_IMAGE_FAILED";
    case ColorExecutionReason::TARGET_NOT_VALID:
      return "TARGET_NOT_VALID";
    case ColorExecutionReason::FINAL_TARGET_DRAW_SKIPPED:
      return "FINAL_TARGET_DRAW_SKIPPED";
    case ColorExecutionReason::FINAL_TARGET_DRAW_FAILED:
      return "FINAL_TARGET_DRAW_FAILED";
    case ColorExecutionReason::FALLBACK_NOT_AUTHORIZED:
      return "FALLBACK_NOT_AUTHORIZED";
    case ColorExecutionReason::FALLBACK_FAILED:
      return "FALLBACK_FAILED";
  }
  return "UNKNOWN";
}

[[nodiscard]] inline const char* ToString(ColorCacheEvent event)
{
  switch (event)
  {
    case ColorCacheEvent::CREATE:
      return "create";
    case ColorCacheEvent::REUSE_FIRST:
      return "reuse-first";
    case ColorCacheEvent::INVALIDATE:
      return "invalidate";
    case ColorCacheEvent::REBUILD:
      return "rebuild";
  }
  return "unknown";
}

[[nodiscard]] inline const char* ToString(ColorCompositeStage stage)
{
  switch (stage)
  {
    case ColorCompositeStage::TARGET_SELECTED:
      return "target-selected";
    case ColorCompositeStage::TARGET_BOUND:
      return "target-bound";
    case ColorCompositeStage::QUAD_DRAW_EXECUTED:
      return "quad-draw-executed";
    case ColorCompositeStage::TARGET_DRAW_SUCCEEDED:
      return "target-draw-succeeded";
    case ColorCompositeStage::RENDER_UPDATE_COMPLETE:
      return "render-update-complete";
  }
  return "unknown";
}

struct ColorDiagnosticKey
{
  VideoPictureIdentity identity;
  RenderFrameHandle handle;
  uint64_t rendererGeneration{0};
  uint64_t displayGeneration{0};
  uint64_t settingsGeneration{0};

  bool operator==(const ColorDiagnosticKey& other) const
  {
    return identity.epoch == other.identity.epoch && identity.sequence == other.identity.sequence &&
           identity.timelineGeneration == other.identity.timelineGeneration &&
           handle == other.handle && rendererGeneration == other.rendererGeneration &&
           displayGeneration == other.displayGeneration &&
           settingsGeneration == other.settingsGeneration;
  }
};

struct ColorExecutionDiagnostic
{
  VideoColorRenderStatus status{VideoColorRenderStatus::STALE_PRESENTATION};
  ColorExecutionReason reason{ColorExecutionReason::NONE};
  ColorExecutionStage stage{ColorExecutionStage::REQUEST_VALIDATION};

  bool operator==(const ColorExecutionDiagnostic&) const = default;
};

enum class ColorTargetPeakSource
{
  ZERO,
  ACTIVE_DISPLAY,
  USER_SETTING,
  PLATFORM_FALLBACK,
};

enum class ColorMapFunctionDiagnostic
{
  LIBPLACEBO_DEFAULT,
  SPLINE,
  REINHARD,
  HABLE,
  UNKNOWN,
};

struct ColorSpaceContractDiagnostic
{
  VideoSourceClassification sourceClassification{VideoSourceClassification::UNKNOWN};
  uint8_t dolbyVisionProfile{0};
  int sourceSystem{0};
  int sourceLevels{0};
  int sourceSampleDepth{0};
  int sourceColorDepth{0};
  int sourceBitShift{0};
  int sourcePrimaries{0};
  int sourceTransfer{0};
  float sourceMinLuma{0.0F};
  float sourceMaxLuma{0.0F};
  float sourceMaxCll{0.0F};
  float sourceMaxFall{0.0F};
  float sourceMaxPqY{0.0F};
  float sourceAveragePqY{0.0F};
  uint16_t ownedSourceMinimumPq{0};
  uint16_t ownedSourceMaximumPq{0};
  std::optional<float> ownedMaximumPqY;
  std::optional<float> ownedAveragePqY;
  OutputEncoding desiredOutput{OutputEncoding::INVALID};
  VideoOutputMode outputMode{VideoOutputMode::INVALID};
  int targetSystem{0};
  int targetLevels{0};
  int targetPrimaries{0};
  int targetTransfer{0};
  float targetMinLuma{0.0F};
  float targetMaxLuma{0.0F};
  float targetMaxCll{0.0F};
  float targetMaxFall{0.0F};
  float targetMaxPqY{0.0F};
  std::optional<float> desiredTargetPeakLuminanceNits;
  ColorTargetPeakSource targetPeakSource{ColorTargetPeakSource::ZERO};
  bool qualifiedHdrOutput{false};
  bool legacyPassthroughHdr{false};
  std::optional<float> displayPeakLuminanceNits;
  std::optional<float> sourceMasteringMinimumLuminance;
  std::optional<float> sourceMasteringMaximumLuminance;
  std::optional<float> desiredMasteringMinimumLuminance;
  std::optional<float> desiredMasteringMaximumLuminance;
  bool dolbyVisionReshapeAttached{false};
  uint64_t dolbyVisionReshapeHash{0};
  VideoColorMapMode colorMapMode{VideoColorMapMode::LIBPLACEBO_DEFAULTS};
  ColorMapFunctionDiagnostic colorMapFunction{ColorMapFunctionDiagnostic::LIBPLACEBO_DEFAULT};
  VideoPeakDetectionMode peakDetectionMode{VideoPeakDetectionMode::DISABLED};

  bool operator==(const ColorSpaceContractDiagnostic&) const = default;
};

[[nodiscard]] inline bool RecordColorSpaceContractDiagnostic(
    std::optional<ColorSpaceContractDiagnostic>& recorded,
    const ColorSpaceContractDiagnostic& diagnostic)
{
  if (recorded && *recorded == diagnostic)
    return false;
  recorded = diagnostic;
  return true;
}

enum class ColorExecutionLogDecision
{
  SUPPRESS,
  FIRST,
  PERIODIC,
  CHANGE,
  RECOVERY,
};

struct ColorExecutionRateChannel
{
  std::optional<ColorExecutionDiagnostic> diagnostic;
  uint64_t rendererGeneration{0};
  uint64_t displayGeneration{0};
  uint64_t settingsGeneration{0};
  VideoPictureIdentity firstIdentity;
  RenderFrameHandle firstHandle;
  uint64_t suppressed{0};
  VideoColorProcessingInvalidReason processingInvalid{VideoColorProcessingInvalidReason::NONE};
};

struct ColorExecutionRateState
{
  ColorExecutionRateChannel primary;
  ColorExecutionRateChannel fallback;
};

struct ColorExecutionLogObservation
{
  ColorExecutionLogDecision decision{ColorExecutionLogDecision::SUPPRESS};
  uint64_t suppressed{0};
  VideoPictureIdentity firstIdentity;
  RenderFrameHandle firstHandle;
};

[[nodiscard]] inline ColorExecutionLogObservation ObserveColorExecution(
    ColorExecutionRateState& state,
    const VideoColorRenderRequest& request,
    const ColorExecutionDiagnostic& diagnostic,
    uint64_t periodicInterval = 120)
{
  ColorExecutionRateChannel& channel =
      diagnostic.status == VideoColorRenderStatus::SAFE_FALLBACK_USED ? state.fallback
                                                                      : state.primary;
  const auto processingInvalid = GetVideoColorProcessingInvalidReason(request.processing);
  const bool sameTuple = channel.diagnostic && *channel.diagnostic == diagnostic &&
                         channel.rendererGeneration == request.rendererGeneration &&
                         channel.displayGeneration == request.displayGeneration &&
                         channel.settingsGeneration == request.settingsGeneration &&
                         channel.processingInvalid == processingInvalid;
  if (!sameTuple)
  {
    const bool recovery = channel.diagnostic &&
                          channel.diagnostic->status != VideoColorRenderStatus::SUCCESS &&
                          diagnostic.status == VideoColorRenderStatus::SUCCESS;
    const bool hadDiagnostic = channel.diagnostic.has_value();
    channel.diagnostic = diagnostic;
    channel.rendererGeneration = request.rendererGeneration;
    channel.displayGeneration = request.displayGeneration;
    channel.settingsGeneration = request.settingsGeneration;
    channel.processingInvalid = processingInvalid;
    channel.firstIdentity = request.identity;
    channel.firstHandle = request.handle;
    channel.suppressed = 0;
    return {recovery        ? ColorExecutionLogDecision::RECOVERY
            : hadDiagnostic ? ColorExecutionLogDecision::CHANGE
                            : ColorExecutionLogDecision::FIRST,
            0, channel.firstIdentity, channel.firstHandle};
  }

  ++channel.suppressed;
  if (periodicInterval != 0 && channel.suppressed % periodicInterval == 0)
    return {ColorExecutionLogDecision::PERIODIC, channel.suppressed, channel.firstIdentity,
            channel.firstHandle};
  return {ColorExecutionLogDecision::SUPPRESS, channel.suppressed, channel.firstIdentity,
          channel.firstHandle};
}

struct ColorRenderDiagnosticState
{
  std::optional<ColorDiagnosticKey> key;
  std::optional<ColorExecutionDiagnostic> execution;
  std::optional<ColorExecutionDiagnostic> fallbackExecution;
  std::optional<ColorCacheEvent> cacheEvent;
  uint32_t compositeStages{0};
  uint8_t fallbackEvents{0};
  bool requestLogged{false};
  bool cacheReuseLogged{false};
};

[[nodiscard]] inline ColorDiagnosticKey MakeColorDiagnosticKey(
    const VideoColorRenderRequest& request)
{
  return {request.identity, request.handle, request.rendererGeneration, request.displayGeneration,
          request.settingsGeneration};
}

[[nodiscard]] inline bool BeginColorRequestDiagnostics(ColorRenderDiagnosticState& state,
                                                       const VideoColorRenderRequest& request)
{
  const auto key = MakeColorDiagnosticKey(request);
  if (!state.key || *state.key != key)
  {
    state = {};
    state.key = key;
  }
  if (state.requestLogged)
    return false;
  state.requestLogged = true;
  return true;
}

[[nodiscard]] inline bool RecordColorExecutionDiagnostic(ColorRenderDiagnosticState& state,
                                                         const VideoColorRenderRequest& request,
                                                         const ColorExecutionDiagnostic& diagnostic)
{
  if (!state.key || *state.key != MakeColorDiagnosticKey(request))
    return false;
  auto& recorded = diagnostic.status == VideoColorRenderStatus::SAFE_FALLBACK_USED
                       ? state.fallbackExecution
                       : state.execution;
  if (recorded && *recorded == diagnostic)
    return false;
  recorded = diagnostic;
  return true;
}

[[nodiscard]] inline bool RecordColorCacheDiagnostic(ColorRenderDiagnosticState& state,
                                                     const VideoColorRenderRequest& request,
                                                     ColorCacheEvent event)
{
  if (!state.key || *state.key != MakeColorDiagnosticKey(request))
    return false;
  if (event == ColorCacheEvent::REUSE_FIRST && state.cacheReuseLogged)
    return false;
  if (event == ColorCacheEvent::REUSE_FIRST)
    state.cacheReuseLogged = true;
  if (state.cacheEvent && *state.cacheEvent == event && event != ColorCacheEvent::REBUILD)
    return false;
  state.cacheEvent = event;
  return true;
}

[[nodiscard]] inline bool RecordColorCompositeDiagnostic(ColorRenderDiagnosticState& state,
                                                         const VideoColorRenderRequest& request,
                                                         ColorCompositeStage stage)
{
  if (!state.key || *state.key != MakeColorDiagnosticKey(request))
    return false;
  const uint32_t bit = uint32_t{1} << static_cast<uint32_t>(stage);
  if ((state.compositeStages & bit) != 0)
    return false;
  state.compositeStages |= bit;
  return true;
}

[[nodiscard]] inline bool RecordColorFallbackDiagnostic(ColorRenderDiagnosticState& state,
                                                        const VideoColorRenderRequest& request,
                                                        bool attempted,
                                                        bool succeeded)
{
  if (!state.key || *state.key != MakeColorDiagnosticKey(request))
    return false;
  const uint8_t bit = attempted ? (succeeded ? 4 : 2) : 1;
  if ((state.fallbackEvents & bit) != 0)
    return false;
  state.fallbackEvents |= bit;
  return true;
}

} // namespace KODI::VIDEO::RENDERER
