/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "cores/VideoPlayer/VideoColorRenderRequest.h"

#include <cstdint>

namespace KODI::VIDEO
{

// The qualified-execution role is deliberately separate from policy
// capabilities and submission ownership. A registered renderer must state
// whether it is the exact executor for immutable qualified requests, is
// direct-only, or has an explicitly isolated legacy bridge.
enum class RendererQualifiedExecutionClass
{
  MODERN_QUALIFIED_EXECUTOR,
  DIRECT_ONLY,
  EXPLICIT_LEGACY_COMPATIBILITY,
};

// Describes a renderer's structural ability to execute qualified requests.
// This is deliberately separate from RendererColorCapabilities (policy input),
// buffer ownership and presentation authority.
struct RendererQualifiedExecutionCapability
{
  uint64_t rendererGeneration{0};
  bool exactExecution{false};
  bool authorizedSafeFallback{false};
};

enum class RendererQualifiedExecutionDisposition
{
  EXACT_EXECUTION,
  AUTHORIZED_SAFE_FALLBACK,
  REJECTED,
};

enum class RendererQualifiedExecutionRejection
{
  NONE,
  INVALID_REQUEST,
  STALE_RENDERER_GENERATION,
  UNSUPPORTED_PROCESSING,
  FALLBACK_NOT_AUTHORIZED,
  EXECUTION_TARGET_UNAVAILABLE,
};

// Renderer admission evidence for one immutable request. It intentionally
// carries neither backend/caller resource ownership nor presentation rights.
struct RendererQualifiedExecutionAdmission
{
  RendererQualifiedExecutionDisposition disposition{
      RendererQualifiedExecutionDisposition::REJECTED};
  RendererQualifiedExecutionRejection rejection{
      RendererQualifiedExecutionRejection::INVALID_REQUEST};
  VideoPictureIdentity identity;
  RenderFrameHandle handle;
  uint64_t rendererGeneration{0};
  uint64_t rendererExecutionGeneration{0};

  [[nodiscard]] bool IsAccepted() const noexcept
  {
    return disposition != RendererQualifiedExecutionDisposition::REJECTED &&
           rejection == RendererQualifiedExecutionRejection::NONE;
  }
};

[[nodiscard]] inline bool IsRendererQualifiedFallbackAuthorized(
    const VideoColorRenderRequest& request) noexcept
{
  return request.execution == ColorExecutionDisposition::SAFE_FALLBACK &&
         request.safeFallbackExecution != SafeFallbackExecution::NONE;
}

[[nodiscard]] inline RendererQualifiedExecutionAdmission RejectRendererQualifiedExecution(
    const VideoColorRenderRequest& request,
    RendererQualifiedExecutionRejection rejection) noexcept
{
  return {RendererQualifiedExecutionDisposition::REJECTED, rejection, request.identity,
          request.handle, request.rendererGeneration, request.rendererExecutionGeneration};
}

[[nodiscard]] inline RendererQualifiedExecutionAdmission AdmitRendererQualifiedExecution(
    const VideoColorRenderRequest& request,
    const RendererQualifiedExecutionCapability& capability) noexcept
{
  if (!request.IsGenerationQualified())
    return RejectRendererQualifiedExecution(request,
                                            RendererQualifiedExecutionRejection::INVALID_REQUEST);
  if (capability.rendererGeneration == 0 ||
      capability.rendererGeneration != request.rendererGeneration)
  {
    return RejectRendererQualifiedExecution(
        request, RendererQualifiedExecutionRejection::STALE_RENDERER_GENERATION);
  }

  if (request.execution == ColorExecutionDisposition::QUALIFIED && capability.exactExecution)
  {
    return {RendererQualifiedExecutionDisposition::EXACT_EXECUTION,
            RendererQualifiedExecutionRejection::NONE, request.identity, request.handle,
            request.rendererGeneration, request.rendererExecutionGeneration};
  }

  if (IsRendererQualifiedFallbackAuthorized(request) && capability.authorizedSafeFallback)
  {
    return {RendererQualifiedExecutionDisposition::AUTHORIZED_SAFE_FALLBACK,
            RendererQualifiedExecutionRejection::NONE, request.identity, request.handle,
            request.rendererGeneration, request.rendererExecutionGeneration};
  }

  return RejectRendererQualifiedExecution(
      request, request.execution == ColorExecutionDisposition::SAFE_FALLBACK
                   ? RendererQualifiedExecutionRejection::FALLBACK_NOT_AUTHORIZED
                   : RendererQualifiedExecutionRejection::UNSUPPORTED_PROCESSING);
}

} // namespace KODI::VIDEO
