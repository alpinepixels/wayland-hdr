/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */
#include "LibplaceboRenderParamsBuilder.h"

#include "cores/VideoPlayer/VideoColorRenderExecution.h"

#include <memory>

namespace KODI::VIDEO::LIBPLACEBO
{
namespace
{
bool PrepareLibplaceboDeinterlaceParams(
    const RendererFieldRealizationIdentity& realization,
    std::unique_ptr<pl_deinterlace_params>& deinterlace)
{
  deinterlace.reset();

  if (!realization.IsValid())
    return false;

  if (realization.field == RendererFieldSelection::FULL)
    return realization.pass == RendererFieldPass::FRAME;

  // Physical field without FIELD0/FIELD1 is reserved for later
  // PresentSingle/PresentBlend execution. Do not guess here.
  if (realization.pass == RendererFieldPass::FRAME)
    return false;

  deinterlace =
      std::make_unique<pl_deinterlace_params>(
          pl_deinterlace_default_params);

  // Kodi RenderManager already selected Bob. Never substitute
  // libplacebo's default BWDIF policy.
  deinterlace->algo = PL_DEINTERLACE_BOB;

  return true;
}
} // namespace

LibplaceboRenderParamsBuildResult CLibplaceboRenderParamsBuilder::Build(
    const KODI::VIDEO::VideoColorRenderRequest& request,
    RendererFieldRealizationIdentity fieldRealization) const
{
  using namespace KODI::VIDEO;
  if (!request.IsGenerationQualified() || !IsVideoColorProcessingStateValid(request.processing) ||
      !IsVideoColorOutputStateValid(request.desiredOutput))
    return {LibplaceboRenderParamsBuildStatus::INVALID_QUALIFIED_REQUEST, std::nullopt};

  std::unique_ptr<pl_deinterlace_params> deinterlace;
  if (!PrepareLibplaceboDeinterlaceParams(fieldRealization, deinterlace))
    return {LibplaceboRenderParamsBuildStatus::UNSUPPORTED_PROCESSING, std::nullopt};

  auto colorMap = std::make_unique<pl_color_map_params>(pl_color_map_default_params);
  std::unique_ptr<pl_peak_detect_params> peakDetect;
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

  switch (request.processing.colorMap.peakDetection)
  {
    case VideoPeakDetectionMode::DISABLED:
      break;
    case VideoPeakDetectionMode::ENABLED:
      if (!IsVideoColorPeakDetectionQualified(request))
        return {LibplaceboRenderParamsBuildStatus::INVALID_QUALIFIED_REQUEST, std::nullopt};
      peakDetect = std::make_unique<pl_peak_detect_params>(pl_peak_detect_default_params);
      break;
    default:
      return {LibplaceboRenderParamsBuildStatus::INVALID_QUALIFIED_REQUEST, std::nullopt};
  }

  pl_render_params params = pl_render_default_params;
  params.color_map_params = colorMap.get();
  params.peak_detect_params = peakDetect.get();
  params.deinterlace_params = deinterlace.get();

  return {LibplaceboRenderParamsBuildStatus::SUCCESS,
          LibplaceboPreparedRenderParams{
              std::move(colorMap), std::move(peakDetect), std::move(deinterlace), params}};
}

LibplaceboRenderParamsBuildResult CLibplaceboRenderParamsBuilder::BuildDirect(
    const KODI::VIDEO::DirectVideoExecutionAuthorization& authorization,
    RendererFieldRealizationIdentity fieldRealization) const
{
  if (!authorization.IsGenerationQualified())
    return {LibplaceboRenderParamsBuildStatus::INVALID_QUALIFIED_REQUEST, std::nullopt};

  std::unique_ptr<pl_deinterlace_params> deinterlace;
  if (!PrepareLibplaceboDeinterlaceParams(fieldRealization, deinterlace))
    return {LibplaceboRenderParamsBuildStatus::UNSUPPORTED_PROCESSING, std::nullopt};

  // DIRECT is S08's explicit no-transform authorization. Keep libplacebo's
  // renderer in the same target/ownership pipeline, but supply no color-map
  // or peak-detection policy that could invent processing.
  pl_render_params params = pl_render_default_params;
  params.color_map_params = nullptr;
  params.peak_detect_params = nullptr;
  params.deinterlace_params = deinterlace.get();

  return {LibplaceboRenderParamsBuildStatus::SUCCESS,
          LibplaceboPreparedRenderParams{
              nullptr, nullptr, std::move(deinterlace), params}};
}
} // namespace KODI::VIDEO::LIBPLACEBO
