/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "LibplaceboRenderTarget.h"
#include "cores/VideoPlayer/VideoColorRenderRequest.h"
#include "cores/VideoPlayer/VideoRenderers/RendererQualifiedExecution.h"

#include <optional>

namespace KODI::VIDEO::LIBPLACEBO
{
enum class LibplaceboTargetFrameBuildStatus
{
  SUCCESS,
  STALE_TARGET,
  STALE_CONTEXT,
  INVALID_TARGET,
  INVALID_QUALIFIED_REQUEST,
  INVALID_TARGET_LUMINANCE,
  UNSUPPORTED_PROCESSING,
};

class LibplaceboPreparedTargetFrame
{
public:
  LibplaceboPreparedTargetFrame(const LibplaceboPreparedTargetFrame&) = delete;
  LibplaceboPreparedTargetFrame& operator=(const LibplaceboPreparedTargetFrame&) = delete;
  LibplaceboPreparedTargetFrame(LibplaceboPreparedTargetFrame&&) noexcept = default;
  LibplaceboPreparedTargetFrame& operator=(LibplaceboPreparedTargetFrame&&) noexcept = default;

  [[nodiscard]] const LibplaceboRenderTargetIdentity& Identity() const
  {
    return m_borrow.View().descriptor.identity;
  }
  [[nodiscard]] const GraphicsExecutionContextIdentity& ExecutionContext() const
  {
    return m_borrow.View().descriptor.identity.executionContext;
  }
  [[nodiscard]] const pl_frame& Frame() const { return m_frame; }

private:
  friend class CLibplaceboTargetFrameBuilder;
  LibplaceboPreparedTargetFrame(LibplaceboRenderTargetBorrow borrow, pl_frame frame)
    : m_borrow(std::move(borrow)),
      m_frame(frame)
  {
  }
  LibplaceboRenderTargetBorrow m_borrow;
  pl_frame m_frame{};
};

struct LibplaceboTargetFrameBuildResult
{
  LibplaceboTargetFrameBuildStatus status{LibplaceboTargetFrameBuildStatus::INVALID_TARGET};
  std::optional<LibplaceboPreparedTargetFrame> prepared;
  [[nodiscard]] bool IsSuccess() const { return status == LibplaceboTargetFrameBuildStatus::SUCCESS; }
};

/* S06's exact SDR class remains a subset of the S08.1 static execution class. */
[[nodiscard]] bool IsS06SdrProcessingAdmitted(
    const KODI::VIDEO::VideoColorRenderRequest& request);
[[nodiscard]] bool IsS081StaticProcessingAdmitted(
    const KODI::VIDEO::VideoColorRenderRequest& request);
[[nodiscard]] bool IsS082Hdr10PlusOrHlgProcessingAdmitted(
    const KODI::VIDEO::VideoColorRenderRequest& request);
[[nodiscard]] bool IsS083DolbyVisionProcessingAdmitted(
    const KODI::VIDEO::VideoColorRenderRequest& request);
[[nodiscard]] bool IsS084DolbyVisionFelProcessingAdmitted(
    const KODI::VIDEO::VideoColorRenderRequest& request);

class CLibplaceboTargetFrameBuilder
{
public:
  [[nodiscard]] LibplaceboTargetFrameBuildResult Build(
      LibplaceboRenderTargetBorrow borrow,
      const KODI::VIDEO::VideoColorRenderRequest& request) const;
  [[nodiscard]] LibplaceboTargetFrameBuildResult BuildDirect(
      LibplaceboRenderTargetBorrow borrow,
      const KODI::VIDEO::DirectVideoExecutionAuthorization& authorization) const;
};
} // namespace KODI::VIDEO::LIBPLACEBO
