/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "cores/VideoPlayer/VideoColorRenderExecution.h"
#include "cores/VideoPlayer/VideoRenderers/VideoColorRenderDiagnostics.h"

#include <array>
#include <cstdint>

#include <libplacebo/renderer.h>

namespace KODI::VIDEO::RENDERER
{

struct LinuxColorTranslationInput
{
  const VideoColorRenderRequest& request;
  VideoColorBackendLayout backend;
  std::array<pl_tex, 3> sourceTextures{};
  bool vuChroma{false};
};

struct LinuxColorTranslationResult
{
  bool success{false};
  ColorExecutionReason reason{ColorExecutionReason::NONE};
  ColorExecutionStage stage{ColorExecutionStage::SOURCE_TRANSLATION};
};

class CQualifiedLinuxColorTranslation
{
public:
  using RenderFunction = bool (*)(pl_renderer,
                                  const pl_frame*,
                                  const pl_frame*,
                                  const pl_render_params*);

  CQualifiedLinuxColorTranslation();
  CQualifiedLinuxColorTranslation(const CQualifiedLinuxColorTranslation&) = delete;
  CQualifiedLinuxColorTranslation& operator=(const CQualifiedLinuxColorTranslation&) = delete;
  CQualifiedLinuxColorTranslation(CQualifiedLinuxColorTranslation&&) = delete;
  CQualifiedLinuxColorTranslation& operator=(CQualifiedLinuxColorTranslation&&) = delete;

  [[nodiscard]] LinuxColorTranslationResult Build(const LinuxColorTranslationInput& input);
  void BindTargetTexture(pl_tex texture);
  [[nodiscard]] bool Render(pl_renderer renderer, RenderFunction render = pl_render_image) const;

  [[nodiscard]] const pl_frame& SourceFrame() const { return m_source; }
  [[nodiscard]] const pl_frame& TargetFrame() const { return m_target; }
  [[nodiscard]] const pl_dovi_metadata& DolbyVisionMetadata() const { return m_dovi; }
  [[nodiscard]] const pl_color_map_params& ColorMapParameters() const { return m_colorMap; }
  [[nodiscard]] const pl_render_params& RenderParameters() const { return m_renderParams; }
  [[nodiscard]] bool DolbyVisionAttached() const { return m_source.repr.dovi == &m_dovi; }
  [[nodiscard]] uint64_t ReshapeHash() const { return m_reshapeHash; }
  [[nodiscard]] ColorMapFunctionDiagnostic ColorMapFunction() const;

private:
  pl_frame m_source{};
  pl_frame m_target{};
  pl_dovi_metadata m_dovi{};
  pl_color_map_params m_colorMap{};
  pl_peak_detect_params m_peakDetect{};
  pl_render_params m_renderParams{};
  uint64_t m_reshapeHash{0};
  ColorMapFunctionDiagnostic m_colorMapFunction{ColorMapFunctionDiagnostic::UNKNOWN};
};

} // namespace KODI::VIDEO::RENDERER
