/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */
#include "LibplaceboTargetFrameBuilder.h"

namespace KODI::VIDEO::LIBPLACEBO
{
bool IsS06SdrProcessingAdmitted(const KODI::VIDEO::VideoColorRenderRequest& request)
{
  using namespace KODI::VIDEO;
  return request.source.classification == VideoSourceClassification::SDR &&
         request.desiredOutput.encoding == OutputEncoding::SDR_BT709 &&
         request.desiredOutput.mode == VideoOutputMode::SDR &&
         request.disposition == PolicyDisposition::SUPPORTED &&
         request.execution == ColorExecutionDisposition::QUALIFIED &&
         request.safeFallbackExecution == SafeFallbackExecution::NONE &&
         request.processing.path == ProcessingPath::COLOR_PROCESSOR &&
         request.processing.dolbyVisionReshape == DolbyVisionReshapeMode::NONE &&
         request.processing.toneMap == ToneMapMode::NONE &&
         request.processing.dynamicMetadata == DynamicMetadataMode::NONE &&
         request.processing.colorMap.mode == VideoColorMapMode::LIBPLACEBO_DEFAULTS &&
         request.processing.colorMap.peakDetection == VideoPeakDetectionMode::DISABLED &&
         request.scanMode == SourceScanMode::PROGRESSIVE && !request.displayPeakLuminanceNits;
}

LibplaceboTargetFrameBuildResult CLibplaceboTargetFrameBuilder::Build(
    LibplaceboRenderTargetBorrow borrow, const KODI::VIDEO::VideoColorRenderRequest& request) const
{
  if (!IsS06SdrProcessingAdmitted(request))
    return {LibplaceboTargetFrameBuildStatus::UNSUPPORTED_PROCESSING, std::nullopt};
  if (!borrow.IsValid() || !borrow.View().IsStructurallyValid())
    return {LibplaceboTargetFrameBuildStatus::INVALID_TARGET, std::nullopt};
  const auto& view = borrow.View();
  if (view.texture->params.format == nullptr || view.texture->params.format->num_components != 4 ||
      view.texture->params.format->component_depth[0] < 16 || !view.texture->params.renderable)
    return {LibplaceboTargetFrameBuildStatus::INVALID_TARGET, std::nullopt};

  pl_frame frame{};
  frame.num_planes = 1;
  frame.planes[0].texture = view.texture;
  frame.planes[0].components = 4;
  frame.planes[0].component_mapping[0] = PL_CHANNEL_R;
  frame.planes[0].component_mapping[1] = PL_CHANNEL_G;
  frame.planes[0].component_mapping[2] = PL_CHANNEL_B;
  frame.planes[0].component_mapping[3] = PL_CHANNEL_A;
  frame.repr.sys = PL_COLOR_SYSTEM_RGB;
  frame.repr.levels = PL_COLOR_LEVELS_FULL;
  frame.repr.alpha = PL_ALPHA_INDEPENDENT;
  frame.repr.bits.sample_depth = view.texture->params.format->component_depth[0];
  frame.repr.bits.color_depth = view.texture->params.format->component_depth[0];
  frame.color.primaries = PL_COLOR_PRIM_BT_709;
  frame.color.transfer = PL_COLOR_TRC_BT_1886;
  frame.crop = {0.0f, 0.0f, static_cast<float>(view.descriptor.width),
                static_cast<float>(view.descriptor.height)};
  frame.rotation = PL_ROTATION_0;
  frame.acquire = nullptr;
  frame.release = nullptr;
  return {LibplaceboTargetFrameBuildStatus::SUCCESS,
          LibplaceboPreparedTargetFrame{std::move(borrow), frame}};
}
} // namespace KODI::VIDEO::LIBPLACEBO
