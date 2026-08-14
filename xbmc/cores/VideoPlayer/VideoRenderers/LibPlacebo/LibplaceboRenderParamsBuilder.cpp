/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */
#include "LibplaceboRenderParamsBuilder.h"

#include "cores/VideoPlayer/VideoColorRenderExecution.h"

#include <memory>

namespace KODI::VIDEO::LIBPLACEBO
{
LibplaceboRenderParamsBuildResult CLibplaceboRenderParamsBuilder::Build(
    const KODI::VIDEO::VideoColorRenderRequest& request) const
{
  using namespace KODI::VIDEO;
  if (!request.IsGenerationQualified() || !IsVideoColorProcessingStateValid(request.processing) ||
      !IsVideoColorOutputStateValid(request.desiredOutput))
    return {LibplaceboRenderParamsBuildStatus::INVALID_QUALIFIED_REQUEST, std::nullopt};

  auto colorMap = std::make_unique<pl_color_map_params>(pl_color_map_default_params);
  switch (request.processing.colorMap.mode)
  {
    case VideoColorMapMode::LIBPLACEBO_DEFAULTS:
      break;
    case VideoColorMapMode::DISPLAY_PEAK_ADAPTATION:
      if (request.desiredOutput.encoding != OutputEncoding::PQ_BT2020 ||
          request.desiredOutput.mode != VideoOutputMode::HDR_PQ)
        return {LibplaceboRenderParamsBuildStatus::INVALID_QUALIFIED_REQUEST, std::nullopt};
      colorMap->tone_mapping_function = &pl_tone_map_spline;
      break;
    case VideoColorMapMode::EXPLICIT_TONE_MAP:
      if ((request.processing.toneMap != ToneMapMode::HDR_TO_SDR &&
           request.processing.toneMap != ToneMapMode::HLG_TO_SDR) ||
          request.desiredOutput.encoding != OutputEncoding::SDR_BT709 ||
          request.desiredOutput.mode != VideoOutputMode::SDR)
        return {LibplaceboRenderParamsBuildStatus::INVALID_QUALIFIED_REQUEST, std::nullopt};
      switch (request.processing.colorMap.toneMapMethod)
      {
        case VideoToneMapMethod::REINHARD:
          colorMap->tone_mapping_function = &pl_tone_map_reinhard;
          colorMap->tone_constants.reinhard_contrast = request.processing.colorMap.toneMapParameter;
          break;
        case VideoToneMapMethod::HABLE:
          if (request.processing.colorMap.toneMapParameter != 1.0)
            return {LibplaceboRenderParamsBuildStatus::UNSUPPORTED_PROCESSING, std::nullopt};
          colorMap->tone_mapping_function = &pl_tone_map_hable;
          break;
        case VideoToneMapMethod::ACES:
          return {LibplaceboRenderParamsBuildStatus::UNSUPPORTED_PROCESSING, std::nullopt};
        default:
          return {LibplaceboRenderParamsBuildStatus::INVALID_QUALIFIED_REQUEST, std::nullopt};
      }
      break;
  }

  // Display-peak adaptation is static target-luminance mapping. It is not
  // temporal source peak detection, which policy still authorizes only as off.
  if (request.processing.colorMap.peakDetection != VideoPeakDetectionMode::DISABLED)
    return {LibplaceboRenderParamsBuildStatus::UNSUPPORTED_PROCESSING, std::nullopt};

  pl_render_params params = pl_render_default_params;
  params.color_map_params = colorMap.get();
  params.peak_detect_params = nullptr;
  return {LibplaceboRenderParamsBuildStatus::SUCCESS,
          LibplaceboPreparedRenderParams{std::move(colorMap), params}};
}
} // namespace KODI::VIDEO::LIBPLACEBO
