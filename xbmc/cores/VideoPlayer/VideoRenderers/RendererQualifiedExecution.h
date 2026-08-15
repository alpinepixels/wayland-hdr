/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "cores/VideoPlayer/VideoColorRenderRequest.h"
#include "cores/VideoPlayer/VideoColorRenderExecution.h"

#include <cstdint>
#include <utility>
#include <variant>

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

/*!\brief S08-authorized execution transport for one exact presentation.
 *
 * DIRECT deliberately has its own immutable representation.  It is not a
 * VideoColorRenderRequest with invented processing fields: S08 has proved
 * that the source/output relationship needs no color-processor operation.
 * PROCESS retains the existing request unchanged.
 */
struct DirectVideoExecutionAuthorization
{
  VideoPictureIdentity identity;
  RenderFrameHandle handle;
  VideoSourceColorState source;
  VideoOutputColorState desiredOutput;
  PolicyDisposition disposition{PolicyDisposition::INVALID_INPUT};
  ColorExecutionDisposition execution{ColorExecutionDisposition::REJECT};
  SafeFallbackExecution safeFallbackExecution{SafeFallbackExecution::NONE};
  PolicyReason reason{PolicyReason::INVALID_SOURCE};
  uint64_t rendererGeneration{};
  uint64_t rendererExecutionGeneration{};
  uint64_t displayGeneration{};
  uint64_t settingsGeneration{};
  SourceScanMode scanMode{SourceScanMode::PROGRESSIVE};
  VideoVisibleCrop visibleCrop;
  std::optional<float> displayPeakLuminanceNits;

  [[nodiscard]] bool IsGenerationQualified() const noexcept
  {
    return identity.IsValid() && handle.index >= 0 && handle.HasGeneration() &&
           source.IsStructurallyValid() && IsVideoColorOutputStateValid(desiredOutput) &&
           ((disposition == PolicyDisposition::SUPPORTED &&
             execution == ColorExecutionDisposition::DIRECT &&
             safeFallbackExecution == SafeFallbackExecution::NONE) ||
            (disposition == PolicyDisposition::SAFE_FALLBACK &&
             execution == ColorExecutionDisposition::SAFE_FALLBACK &&
             safeFallbackExecution == SafeFallbackExecution::DIRECT_PRESENTATION)) &&
           rendererGeneration != 0 &&
           rendererExecutionGeneration != 0 && displayGeneration != 0 && settingsGeneration != 0;
  }
};

enum class QualifiedVideoExecutionKind
{
  DIRECT,
  PROCESS,
};

struct QualifiedVideoExecution
{
  QualifiedVideoExecutionKind kind{QualifiedVideoExecutionKind::DIRECT};
  std::variant<DirectVideoExecutionAuthorization, VideoColorRenderRequest> value;

  [[nodiscard]] static QualifiedVideoExecution Direct(DirectVideoExecutionAuthorization direct)
  {
    return {QualifiedVideoExecutionKind::DIRECT, std::move(direct)};
  }
  [[nodiscard]] static QualifiedVideoExecution Process(VideoColorRenderRequest request)
  {
    return {QualifiedVideoExecutionKind::PROCESS, std::move(request)};
  }
  [[nodiscard]] const DirectVideoExecutionAuthorization* DirectAuthorization() const noexcept
  {
    return kind == QualifiedVideoExecutionKind::DIRECT
               ? std::get_if<DirectVideoExecutionAuthorization>(&value)
               : nullptr;
  }
  [[nodiscard]] const VideoColorRenderRequest* ProcessRequest() const noexcept
  {
    return kind == QualifiedVideoExecutionKind::PROCESS
               ? std::get_if<VideoColorRenderRequest>(&value)
               : nullptr;
  }
  [[nodiscard]] bool IsGenerationQualified() const noexcept
  {
    if (const auto* direct = DirectAuthorization())
      return direct->IsGenerationQualified();
    if (const auto* process = ProcessRequest())
      return process->IsGenerationQualified();
    return false;
  }
  [[nodiscard]] const VideoPictureIdentity* Identity() const noexcept
  {
    if (const auto* direct = DirectAuthorization())
      return &direct->identity;
    if (const auto* process = ProcessRequest())
      return &process->identity;
    return nullptr;
  }
  [[nodiscard]] const RenderFrameHandle* Handle() const noexcept
  {
    if (const auto* direct = DirectAuthorization())
      return &direct->handle;
    if (const auto* process = ProcessRequest())
      return &process->handle;
    return nullptr;
  }
  [[nodiscard]] uint64_t RendererExecutionGeneration() const noexcept
  {
    if (const auto* direct = DirectAuthorization())
      return direct->rendererExecutionGeneration;
    if (const auto* process = ProcessRequest())
      return process->rendererExecutionGeneration;
    return 0;
  }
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

[[nodiscard]] inline RendererQualifiedExecutionAdmission RejectQualifiedVideoExecution(
    const QualifiedVideoExecution& execution,
    RendererQualifiedExecutionRejection rejection) noexcept
{
  const auto* identity = execution.Identity();
  const auto* handle = execution.Handle();
  const uint64_t rendererGeneration = execution.DirectAuthorization()
                                          ? execution.DirectAuthorization()->rendererGeneration
                                          : execution.ProcessRequest()
                                                ? execution.ProcessRequest()->rendererGeneration
                                                : 0;
  return {RendererQualifiedExecutionDisposition::REJECTED, rejection, identity ? *identity : VideoPictureIdentity{},
          handle ? *handle : RenderFrameHandle{}, rendererGeneration,
          execution.RendererExecutionGeneration()};
}

[[nodiscard]] inline RendererQualifiedExecutionAdmission AdmitDirectVideoExecution(
    const QualifiedVideoExecution& execution) noexcept
{
  const auto* direct = execution.DirectAuthorization();
  if (direct == nullptr || !direct->IsGenerationQualified())
    return RejectQualifiedVideoExecution(execution,
                                         RendererQualifiedExecutionRejection::INVALID_REQUEST);
  return {RendererQualifiedExecutionDisposition::EXACT_EXECUTION,
          RendererQualifiedExecutionRejection::NONE, direct->identity, direct->handle,
          direct->rendererGeneration, direct->rendererExecutionGeneration};
}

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
