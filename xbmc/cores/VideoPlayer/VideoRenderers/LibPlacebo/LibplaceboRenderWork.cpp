/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */
#include "LibplaceboRenderWork.h"

#include <limits>

namespace KODI::VIDEO::LIBPLACEBO
{
LibplaceboRenderWorkReservation CLibplaceboRenderWorkCoordinator::Reserve(
    CLibplaceboRendererSlots& slots,
    LibplaceboRenderTargetResource& target,
    const RendererSlotHandle& slot,
    const VideoPictureIdentity& presentation,
    const PresentationResourceLease& primary,
    const GraphicsExecutionContextIdentity& context)
{
  if (m_lastGeneration == std::numeric_limits<uint64_t>::max())
    return {LibplaceboRenderWorkReservationStatus::GENERATION_EXHAUSTED, {}, presentation,
            target.Descriptor().identity};
  const auto targetIdentity = target.Descriptor().identity;
  if (!slot.IsValid() || !presentation.IsPresentationAdmissible() ||
      !primary.IsStructurallyValid())
    return {LibplaceboRenderWorkReservationStatus::STALE_SOURCE, {}, presentation, targetIdentity};
  if (targetIdentity.executionContext != context)
    return {LibplaceboRenderWorkReservationStatus::STALE_CONTEXT, {}, presentation, targetIdentity};

  const RendererWorkIdentity work{slot, primary, ++m_lastGeneration};
  // Register target first, then source.  The source failure path immediately
  // cancels the sole provisional record before this call returns.
  const auto targetStatus = target.RegisterWork(work, context);
  if (targetStatus != LibplaceboRenderTargetStatus::SUCCESS)
    return {targetStatus == LibplaceboRenderTargetStatus::STALE_CONTEXT
                ? LibplaceboRenderWorkReservationStatus::STALE_CONTEXT
                : LibplaceboRenderWorkReservationStatus::STALE_TARGET,
            {}, presentation, targetIdentity};
  const auto sourceStatus = slots.RegisterRenderWork(work, presentation, targetIdentity, context);
  if (sourceStatus != RendererWorkTransitionStatus::ACCEPTED)
  {
    static_cast<void>(target.CancelWork(work, context));
    return {sourceStatus == RendererWorkTransitionStatus::STALE_CONTEXT
                ? LibplaceboRenderWorkReservationStatus::STALE_CONTEXT
                : sourceStatus == RendererWorkTransitionStatus::STALE_SLOT ||
                        sourceStatus == RendererWorkTransitionStatus::STALE_RESOURCE
                    ? LibplaceboRenderWorkReservationStatus::STALE_SOURCE
                    : LibplaceboRenderWorkReservationStatus::ADMISSION_CLOSED,
            {}, presentation, targetIdentity};
  }
  return {LibplaceboRenderWorkReservationStatus::ACCEPTED, work, presentation, targetIdentity};
}

bool CLibplaceboRenderWorkCoordinator::ReconcileSyntheticCompletion(
    CLibplaceboRendererSlots& slots,
    LibplaceboRenderTargetResource& target,
    const LibplaceboRenderWorkReservation& reservation,
    const RendererCompletionToken& completion)
{
  if (!reservation.IsAccepted() || completion.work != reservation.work ||
      completion.executionContext != reservation.target.executionContext ||
      completion.state != RendererCompletionState::COMPLETE)
    return false;
  if (slots.ReconcileRenderWork(completion, reservation.presentation, reservation.target) !=
      RendererWorkTransitionStatus::ACCEPTED)
    return false;
  return target.ReconcileWork(completion) == LibplaceboRenderTargetStatus::SUCCESS;
}
} // namespace KODI::VIDEO::LIBPLACEBO
