/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */
#include "LibplaceboRenderExecutor.h"

namespace KODI::VIDEO::LIBPLACEBO
{
namespace
{
LibplaceboOperationStatus ToStatus(RendererSlotBorrowStatus status)
{
  switch (status)
  {
    case RendererSlotBorrowStatus::STALE_CONTEXT:
      return LibplaceboOperationStatus::STALE_CONTEXT;
    case RendererSlotBorrowStatus::STALE_SLOT:
    case RendererSlotBorrowStatus::STALE_PRESENTATION:
    case RendererSlotBorrowStatus::STALE_RESOURCE:
      return LibplaceboOperationStatus::STALE_RESOURCE;
    default:
      return LibplaceboOperationStatus::INVALID_REQUEST;
  }
}
LibplaceboOperationStatus ToStatus(LibplaceboRenderWorkReservationStatus status)
{
  switch (status)
  {
    case LibplaceboRenderWorkReservationStatus::STALE_CONTEXT:
      return LibplaceboOperationStatus::STALE_CONTEXT;
    case LibplaceboRenderWorkReservationStatus::STALE_TARGET:
      return LibplaceboOperationStatus::STALE_TARGET;
    case LibplaceboRenderWorkReservationStatus::STALE_SOURCE:
      return LibplaceboOperationStatus::STALE_RESOURCE;
    case LibplaceboRenderWorkReservationStatus::ADMISSION_CLOSED:
      return LibplaceboOperationStatus::RETRY_LATER;
    default:
      return LibplaceboOperationStatus::INVALID_REQUEST;
  }
}
} // namespace

LibplaceboRenderResult CLibplaceboRenderExecutor::ExecutePrimary(
    ILibplaceboBackend& backend,
    CLibplaceboRenderCore& core,
    CLibplaceboRendererSlots& slots,
    LibplaceboRenderTargetResource& target,
    const RendererSlotHandle& slot,
    const VideoPictureIdentity& presentation,
    const PresentationResourceLease& primary,
    const KODI::VIDEO::VideoColorRenderRequest& color)
{
  if (!IsS082Hdr10PlusOrHlgProcessingAdmitted(color))
    return {{}, LibplaceboOperationStatus::UNSUPPORTED, std::nullopt};
  const auto snapshot = backend.Snapshot();
  if (!snapshot.IsReady() || !core.IsExactFor(snapshot))
    return {{}, LibplaceboOperationStatus::STALE_CONTEXT, std::nullopt};
  const bool samePresentation =
      color.identity.epoch == presentation.epoch &&
      color.identity.sequence == presentation.sequence &&
      color.identity.timelineGeneration == presentation.timelineGeneration;
  if (!samePresentation || !primary.primaryHandle || color.handle != *primary.primaryHandle)
    return {{}, LibplaceboOperationStatus::STALE_RESOURCE, std::nullopt};
  if (target.Descriptor().identity.executionContext != snapshot.executionContext)
    return {{}, LibplaceboOperationStatus::STALE_TARGET, std::nullopt};

  auto sourceBorrow =
      slots.AcquireImportedResourceBorrow(slot, presentation, primary, snapshot.executionContext);
  if (!sourceBorrow.IsAccepted())
    return {{}, ToStatus(sourceBorrow.status), std::nullopt};
  auto source = m_sourceBuilder.BuildPrimary({std::move(*sourceBorrow.borrow), &color});
  if (!source.IsSuccess())
    return {{}, LibplaceboOperationStatus::INVALID_REQUEST, std::nullopt};
  auto targetBorrow = target.Borrow();
  if (!targetBorrow)
    return {{}, LibplaceboOperationStatus::STALE_TARGET, std::nullopt};
  auto targetFrame = m_targetBuilder.Build(std::move(*targetBorrow), color);
  if (!targetFrame.IsSuccess())
    return {{},
            targetFrame.status == LibplaceboTargetFrameBuildStatus::UNSUPPORTED_PROCESSING
                ? LibplaceboOperationStatus::UNSUPPORTED
                : targetFrame.status == LibplaceboTargetFrameBuildStatus::INVALID_TARGET
                      ? LibplaceboOperationStatus::STALE_TARGET
                      : LibplaceboOperationStatus::INVALID_REQUEST,
            std::nullopt};
  auto params = m_paramsBuilder.Build(color);
  if (!params.IsSuccess())
    return {{},
            params.status == LibplaceboRenderParamsBuildStatus::UNSUPPORTED_PROCESSING
                ? LibplaceboOperationStatus::UNSUPPORTED
                : LibplaceboOperationStatus::INVALID_REQUEST,
            std::nullopt};

  // All three transient descriptions were built from this one qualified
  // request. Recheck its admission immediately before reserving ownership for
  // GPU work; no builder result carries an independently mutable policy.
  if (!IsS082Hdr10PlusOrHlgProcessingAdmitted(color))
    return {{}, LibplaceboOperationStatus::STALE_RESOURCE, std::nullopt};

  const auto lease =
      backend.AcquireExecutionLease(snapshot.executionContext, snapshot.executionDomain);
  if (!lease.IsAccepted())
    return {{},
            lease.status == LibplaceboExecutionLeaseStatus::RETRY_LATER
                ? LibplaceboOperationStatus::RETRY_LATER
            : lease.status == LibplaceboExecutionLeaseStatus::BACKEND_OR_DEVICE_LOST
                ? LibplaceboOperationStatus::BACKEND_OR_DEVICE_LOST
                : LibplaceboOperationStatus::STALE_CONTEXT,
            std::nullopt};

  const auto reservation = m_workCoordinator.Reserve(slots, target, slot, presentation, primary,
                                                     snapshot.executionContext);
  if (!reservation.IsAccepted())
    return {{}, ToStatus(reservation.status), std::nullopt};
  const auto& sourceFrame = source.prepared->Frames().front();
  LibplaceboRenderRequest authority{presentation,
                                    reservation.work,
                                    {&sourceFrame.Imported()},
                                    reservation.target,
                                    reservation.content,
                                    snapshot.executionDomain,
                                    &color};
  auto result = core.ExecuteRenderRequest(
      {std::move(authority), &sourceFrame.Frame(), &targetFrame.prepared->Frame(),
       &params.prepared->Params(), lease});
  const bool submitted = result.status == LibplaceboOperationStatus::SUCCESS;
  if (target.MarkContentSubmission(reservation.content, submitted, snapshot.executionContext) !=
      LibplaceboRenderTargetStatus::SUCCESS)
    return {reservation.work, LibplaceboOperationStatus::BACKEND_ERROR, result.completion};
  return result;
}

bool CLibplaceboRenderExecutor::ReconcileSyntheticCompletion(
    CLibplaceboRendererSlots& slots,
    LibplaceboRenderTargetResource& target,
    const LibplaceboRenderWorkReservation& reservation,
    const RendererCompletionToken& completion)
{
  return m_workCoordinator.ReconcileSyntheticCompletion(slots, target, reservation, completion);
}
} // namespace KODI::VIDEO::LIBPLACEBO
