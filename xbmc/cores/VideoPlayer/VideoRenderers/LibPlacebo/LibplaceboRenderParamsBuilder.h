/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "cores/VideoPlayer/VideoColorRenderRequest.h"
#include "cores/VideoPlayer/VideoRenderers/RendererQualifiedExecution.h"
#include "RendererWork.h"

#include <libplacebo/renderer.h>

#include <memory>
#include <optional>

namespace KODI::VIDEO::LIBPLACEBO
{
enum class LibplaceboRenderParamsBuildStatus
{
  SUCCESS,
  INVALID_QUALIFIED_REQUEST,
  UNSUPPORTED_PROCESSING,
};

/*!\brief Move-only call-scoped libplacebo render parameters.
 *
 * pl_render_params stores pointers. The color-map allocation is deliberately
 * heap-backed so its address survives moves of this result and remains valid
 * until the caller's pl_render_image invocation returns.
 */
class LibplaceboPreparedRenderParams
{
public:
  LibplaceboPreparedRenderParams(const LibplaceboPreparedRenderParams&) = delete;
  LibplaceboPreparedRenderParams& operator=(const LibplaceboPreparedRenderParams&) = delete;
  LibplaceboPreparedRenderParams(LibplaceboPreparedRenderParams&&) noexcept = default;
  LibplaceboPreparedRenderParams& operator=(LibplaceboPreparedRenderParams&&) noexcept = default;

  [[nodiscard]] const pl_render_params& Params() const { return m_params; }

private:
  friend class CLibplaceboRenderParamsBuilder;
  LibplaceboPreparedRenderParams(
      std::unique_ptr<pl_color_map_params> colorMap,
      std::unique_ptr<pl_peak_detect_params> peakDetect,
      std::unique_ptr<pl_deinterlace_params> deinterlace,
      pl_render_params params)
    : m_colorMap(std::move(colorMap)),
      m_peakDetect(std::move(peakDetect)),
      m_deinterlace(std::move(deinterlace)),
      m_params(params)
  {
  }

  std::unique_ptr<pl_color_map_params> m_colorMap;
  std::unique_ptr<pl_peak_detect_params> m_peakDetect;
  std::unique_ptr<pl_deinterlace_params> m_deinterlace;
  pl_render_params m_params{};
};

struct LibplaceboRenderParamsBuildResult
{
  LibplaceboRenderParamsBuildStatus status{
      LibplaceboRenderParamsBuildStatus::INVALID_QUALIFIED_REQUEST};
  std::optional<LibplaceboPreparedRenderParams> prepared;

  [[nodiscard]] bool IsSuccess() const
  {
    return status == LibplaceboRenderParamsBuildStatus::SUCCESS;
  }
};

class CLibplaceboRenderParamsBuilder
{
public:
  [[nodiscard]] LibplaceboRenderParamsBuildResult Build(
      const KODI::VIDEO::VideoColorRenderRequest& request,
      RendererFieldRealizationIdentity fieldRealization = {}) const;
  [[nodiscard]] LibplaceboRenderParamsBuildResult BuildDirect(
      const KODI::VIDEO::DirectVideoExecutionAuthorization& authorization,
      RendererFieldRealizationIdentity fieldRealization = {}) const;
};
} // namespace KODI::VIDEO::LIBPLACEBO
