/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */
#include "LibplaceboPresenter.h"

#include <limits>

namespace KODI::VIDEO::LIBPLACEBO
{
LibplaceboPresentationReservation CLibplaceboPresentationCoordinator::Reserve(
    LibplaceboRenderTargetResource& target, const LibplaceboPresentationRequest& request)
{
  if (!request.IsExact())
    return {LibplaceboOperationStatus::INVALID_REQUEST, {}};
  if (!request.layoutOwner->IsCurrent(*request.layout))
  {
    const auto& current = request.layoutOwner->Current();
    return {current && current->surface != request.layout->surface
                ? LibplaceboOperationStatus::STALE_SURFACE
                : LibplaceboOperationStatus::STALE_LAYOUT,
            {}};
  }
  if (!request.authorizationValidator->IsCurrent(request.layout->authorization))
    return {LibplaceboOperationStatus::PRESENTATION_REVOKED, {}};
  if (!target.IsCurrentPresentableContent(request.presentation, request.content,
                                          request.target.executionContext))
    return {LibplaceboOperationStatus::STALE_TARGET, {}};
  if (request.useKind == LibplaceboPresentationUseKind::CANDIDATE_PROMOTION &&
      target.PendingPresenterUseCount() >= MAX_PENDING_CANDIDATE_PRESENTER_USES)
    return {LibplaceboOperationStatus::RETRY_LATER, {}};
  if (m_lastGeneration == std::numeric_limits<uint64_t>::max())
    return {LibplaceboOperationStatus::RETRY_LATER, {}};

  RendererPresentationUseIdentity use{request.presentation,
                                       request.work,
                                       request.content,
                                       request.target,
                                       request.target.executionContext,
                                       ++m_lastGeneration};
  if (target.ReservePresentationUse(use) != LibplaceboRenderTargetStatus::SUCCESS)
    return {LibplaceboOperationStatus::STALE_TARGET, {}};
  return {LibplaceboOperationStatus::SUCCESS, use};
}

LibplaceboOperationStatus CLibplaceboPresentationCoordinator::Cancel(
    LibplaceboRenderTargetResource& target, const RendererPresentationUseIdentity& use)
{
  return target.CancelPresentationUse(use) == LibplaceboRenderTargetStatus::SUCCESS
             ? LibplaceboOperationStatus::SUCCESS
             : LibplaceboOperationStatus::STALE_TARGET;
}

LibplaceboOperationStatus CLibplaceboPresentationCoordinator::Submit(
    LibplaceboRenderTargetResource& target,
    const RendererPresentationUseIdentity& use,
    bool submitted)
{
  return target.SubmitPresentationUse(use, submitted) == LibplaceboRenderTargetStatus::SUCCESS
             ? (submitted ? LibplaceboOperationStatus::SUCCESS
                          : LibplaceboOperationStatus::BACKEND_ERROR)
             : LibplaceboOperationStatus::STALE_TARGET;
}
} // namespace KODI::VIDEO::LIBPLACEBO
