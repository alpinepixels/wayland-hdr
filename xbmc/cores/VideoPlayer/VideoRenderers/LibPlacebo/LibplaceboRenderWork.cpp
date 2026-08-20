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
    const GraphicsExecutionContextIdentity& context,
    RendererFieldRealizationIdentity fieldRealization)
{
  return Reserve(slots, target, slot, presentation,
                 RendererWorkContributors::SinglePrimary(primary), context, fieldRealization);
}

LibplaceboRenderWorkReservation CLibplaceboRenderWorkCoordinator::Reserve(
    CLibplaceboRendererSlots& slots,
    LibplaceboRenderTargetResource& target,
    const RendererSlotHandle& slot,
    const VideoPictureIdentity& presentation,
    const RendererWorkContributors& contributors,
    const GraphicsExecutionContextIdentity& context,
    RendererFieldRealizationIdentity fieldRealization)
{
  if (!fieldRealization.IsValid())
    return {LibplaceboRenderWorkReservationStatus::STALE_SOURCE,
            {},
            {},
            presentation,
            target.Descriptor().identity,
            {}};

  if (m_lastGeneration == std::numeric_limits<uint64_t>::max() ||
      m_lastContentGeneration == std::numeric_limits<uint64_t>::max())
    return {LibplaceboRenderWorkReservationStatus::GENERATION_EXHAUSTED,
            {},
            {},
            presentation,
            target.Descriptor().identity,
            {}};
  const auto targetIdentity = target.Descriptor().identity;
  if (!slot.IsValid() || !presentation.IsPresentationAdmissible() ||
      !contributors.IsStructurallyValid())
    return {LibplaceboRenderWorkReservationStatus::STALE_SOURCE, {}, {}, presentation,
            targetIdentity, {}};
  if (targetIdentity.executionContext != context)
    return {LibplaceboRenderWorkReservationStatus::STALE_CONTEXT, {}, {}, presentation,
            targetIdentity, {}};

  const RendererWorkIdentity work{
      slot, contributors.primary, ++m_lastGeneration, fieldRealization};
  // Content generations are consumed even if a later pre-issue validation
  // fails; no abandoned lifetime may ever alias a later target content.
  const RenderTargetContentIdentity content{targetIdentity, work, ++m_lastContentGeneration};
  // Register target first, then source.  The source failure path immediately
  // cancels the sole provisional record before this call returns.
  const auto targetStatus = target.RegisterWork(work, content, presentation, context);
  if (targetStatus != LibplaceboRenderTargetStatus::SUCCESS)
    return {targetStatus == LibplaceboRenderTargetStatus::STALE_CONTEXT
                ? LibplaceboRenderWorkReservationStatus::STALE_CONTEXT
                : LibplaceboRenderWorkReservationStatus::STALE_TARGET,
            {},
            {},
            presentation,
            targetIdentity,
            {}};
  const auto contentStatus = target.ReserveContent(content, presentation, context);
  if (contentStatus != LibplaceboRenderTargetStatus::SUCCESS)
  {
    static_cast<void>(target.CancelWork(work, context));
    return {contentStatus == LibplaceboRenderTargetStatus::CONTENT_BUSY
                ? LibplaceboRenderWorkReservationStatus::ADMISSION_CLOSED
            : contentStatus == LibplaceboRenderTargetStatus::STALE_CONTEXT
                ? LibplaceboRenderWorkReservationStatus::STALE_CONTEXT
                : LibplaceboRenderWorkReservationStatus::STALE_TARGET,
            {},
            {},
            presentation,
            targetIdentity,
            {}};
  }
  const auto sourceStatus =
      slots.RegisterRenderWork(work, contributors, presentation, targetIdentity, content, context);
  if (sourceStatus != RendererWorkTransitionStatus::ACCEPTED)
  {
    static_cast<void>(target.CancelContent(content, context));
    static_cast<void>(target.CancelWork(work, context));
    return {sourceStatus == RendererWorkTransitionStatus::STALE_CONTEXT
                ? LibplaceboRenderWorkReservationStatus::STALE_CONTEXT
            : sourceStatus == RendererWorkTransitionStatus::STALE_SLOT ||
                    sourceStatus == RendererWorkTransitionStatus::STALE_RESOURCE
                ? LibplaceboRenderWorkReservationStatus::STALE_SOURCE
                : LibplaceboRenderWorkReservationStatus::ADMISSION_CLOSED,
            {},
            {},
            presentation,
            targetIdentity,
            {}};
  }
  if (target.CommitContent(content, context) != LibplaceboRenderTargetStatus::SUCCESS)
  {
    static_cast<void>(slots.CancelRenderWork(work, presentation, targetIdentity, content, context));
    static_cast<void>(target.CancelContent(content, context));
    static_cast<void>(target.CancelWork(work, context));
    return {LibplaceboRenderWorkReservationStatus::ADMISSION_CLOSED,
            {},
            {},
            presentation,
            targetIdentity,
            {}};
  }
  return {LibplaceboRenderWorkReservationStatus::ACCEPTED, work, contributors, presentation,
          targetIdentity, content};
}

bool CLibplaceboRenderWorkCoordinator::ReconcileSyntheticCompletion(
    CLibplaceboRendererSlots& slots,
    LibplaceboRenderTargetResource& target,
    const LibplaceboRenderWorkReservation& reservation,
    const RendererCompletionToken& completion)
{
  if (!reservation.IsAccepted() || !reservation.content.IsValid() ||
      completion.work != reservation.work ||
      completion.executionContext != reservation.target.executionContext ||
      completion.state != RendererCompletionState::COMPLETE)
    return false;
  if (!target.HasOutstandingRenderUse(reservation.work, reservation.content, reservation.presentation,
                                      reservation.target.executionContext))
    return false;
  if (slots.ReconcileRenderWork(completion, reservation.presentation, reservation.target,
                                reservation.content) != RendererWorkTransitionStatus::ACCEPTED)
    return false;
  return target.ReconcileWork(completion) == LibplaceboRenderTargetStatus::SUCCESS;
}

bool CLibplaceboRenderWorkCoordinator::CancelPreIssue(
    CLibplaceboRendererSlots& slots,
    LibplaceboRenderTargetResource& target,
    const LibplaceboRenderWorkReservation& reservation)
{
  if (!reservation.IsAccepted())
    return false;
  const auto context = reservation.target.executionContext;
  if (slots.CancelRenderWork(reservation.work, reservation.presentation, reservation.target,
                             reservation.content, context) != RendererWorkTransitionStatus::ACCEPTED)
    return false;
  if (target.CancelWork(reservation.work, context) != LibplaceboRenderTargetStatus::SUCCESS)
    return false;
  return target.CancelCommittedContentPreIssue(reservation.content, context) ==
         LibplaceboRenderTargetStatus::SUCCESS;
}
} // namespace KODI::VIDEO::LIBPLACEBO
