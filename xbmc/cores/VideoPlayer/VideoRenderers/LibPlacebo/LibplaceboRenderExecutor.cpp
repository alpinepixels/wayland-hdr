/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */
#include "LibplaceboRenderExecutor.h"

#include "system_gl.h"
#include "utils/log.h"

#include <cstdlib>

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
LibplaceboOperationStatus ToStatus(RendererCompletionProviderStatus status)
{
  switch (status)
  {
    case RendererCompletionProviderStatus::RETRY_LATER:
      return LibplaceboOperationStatus::RETRY_LATER;
    case RendererCompletionProviderStatus::STALE_CONTEXT:
    case RendererCompletionProviderStatus::STALE_DOMAIN:
      return LibplaceboOperationStatus::STALE_CONTEXT;
    case RendererCompletionProviderStatus::BACKEND_LOST:
      return LibplaceboOperationStatus::BACKEND_OR_DEVICE_LOST;
    default:
      return LibplaceboOperationStatus::BACKEND_ERROR;
  }
}
} // namespace

LibplaceboRenderResult CLibplaceboRenderExecutor::ExecutePrimary(
    ILibplaceboBackend& backend,
    CLibplaceboRenderCore& core,
    IRendererCompletionProvider& completionProvider,
    CLibplaceboRendererSlots& slots,
    LibplaceboRenderTargetResource& target,
    const RendererSlotHandle& slot,
    const VideoPictureIdentity& presentation,
    const PresentationResourceLease& primary,
    const KODI::VIDEO::VideoColorRenderRequest& color)
{
  return ExecutePrimary(backend, core, completionProvider, slots, target, slot, presentation, primary,
                        KODI::VIDEO::QualifiedVideoExecution::Process(color));
}

LibplaceboRenderResult CLibplaceboRenderExecutor::ExecutePrimary(
    ILibplaceboBackend& backend,
    CLibplaceboRenderCore& core,
    IRendererCompletionProvider& completionProvider,
    CLibplaceboRendererSlots& slots,
    LibplaceboRenderTargetResource& target,
    const RendererSlotHandle& slot,
    const VideoPictureIdentity& presentation,
    const PresentationResourceLease& primary,
    const KODI::VIDEO::QualifiedVideoExecution& execution,
    RendererFieldRealizationIdentity fieldRealization)
{
  const auto* color = execution.ProcessRequest();
  const auto* direct = execution.DirectAuthorization();
  if (!execution.IsGenerationQualified() || (color == nullptr && direct == nullptr) ||
      (color && !IsS083DolbyVisionProcessingAdmitted(*color)))
  {
    return {{}, LibplaceboOperationStatus::UNSUPPORTED, std::nullopt};
  }

  const auto scanMode = color ? color->scanMode : direct->scanMode;
  const bool exactFieldExecution =
      (scanMode == KODI::VIDEO::SourceScanMode::PROGRESSIVE &&
       fieldRealization.field == RendererFieldSelection::FULL &&
       fieldRealization.pass == RendererFieldPass::FRAME) ||
      (scanMode == KODI::VIDEO::SourceScanMode::INTERLACED &&
       (fieldRealization.field == RendererFieldSelection::TOP ||
        fieldRealization.field == RendererFieldSelection::BOTTOM) &&
       (fieldRealization.pass == RendererFieldPass::FIELD0 ||
        fieldRealization.pass == RendererFieldPass::FIELD1));

  if (!exactFieldExecution)
    return {{}, LibplaceboOperationStatus::UNSUPPORTED, std::nullopt};

  const auto snapshot = backend.Snapshot();


  if (!snapshot.IsReady() || !core.IsExactFor(snapshot))
    return {{}, LibplaceboOperationStatus::STALE_CONTEXT, std::nullopt};
  const auto* identity = execution.Identity();
  const auto* handle = execution.Handle();
  const bool samePresentation = identity && identity->epoch == presentation.epoch &&
                                identity->sequence == presentation.sequence &&
                                identity->timelineGeneration == presentation.timelineGeneration;
  if (!samePresentation || !handle || !primary.primaryHandle || *handle != *primary.primaryHandle)
    return {{}, LibplaceboOperationStatus::STALE_RESOURCE, std::nullopt};
  if (target.Descriptor().identity.executionContext != snapshot.executionContext)
    return {{}, LibplaceboOperationStatus::STALE_TARGET, std::nullopt};

  auto sourceBorrow =
      slots.AcquireImportedResourceBorrow(slot, presentation, primary, snapshot.executionContext);
  if (!sourceBorrow.IsAccepted())
    return {{}, ToStatus(sourceBorrow.status), std::nullopt};
  auto source = m_sourceBuilder.BuildPrimary(
      {std::move(*sourceBorrow.borrow), nullptr, &execution, fieldRealization});
  if (!source.IsSuccess())
    return {{},
            source.status == LibplaceboFrameBuildStatus::UNSUPPORTED_FIELD_REALIZATION
                ? LibplaceboOperationStatus::UNSUPPORTED
                : LibplaceboOperationStatus::INVALID_REQUEST,
            std::nullopt};
  auto targetBorrow = target.Borrow();


  if (!targetBorrow)
    return {{}, LibplaceboOperationStatus::STALE_TARGET, std::nullopt};
  auto targetFrame = color ? m_targetBuilder.Build(std::move(*targetBorrow), *color)
                           : m_targetBuilder.BuildDirect(std::move(*targetBorrow), *direct);
  if (!targetFrame.IsSuccess())
    return {{},
            targetFrame.status == LibplaceboTargetFrameBuildStatus::UNSUPPORTED_PROCESSING
                ? LibplaceboOperationStatus::UNSUPPORTED
                : targetFrame.status == LibplaceboTargetFrameBuildStatus::INVALID_TARGET
                      ? LibplaceboOperationStatus::STALE_TARGET
                      : LibplaceboOperationStatus::INVALID_REQUEST,
            std::nullopt};
  auto params = color ? m_paramsBuilder.Build(*color, fieldRealization)
                      : m_paramsBuilder.BuildDirect(*direct, fieldRealization);
  if (!params.IsSuccess())
    return {{},
            params.status == LibplaceboRenderParamsBuildStatus::UNSUPPORTED_PROCESSING
                ? LibplaceboOperationStatus::UNSUPPORTED
                : LibplaceboOperationStatus::INVALID_REQUEST,
            std::nullopt};

  // All transient descriptions were built from this one immutable S08
  // transport. DIRECT stays separate from PROCESS while sharing exact work
  // reservation and completion ownership.
  if (!execution.IsGenerationQualified() ||
      (color && !IsS083DolbyVisionProcessingAdmitted(*color)) ||
      (direct && !direct->IsGenerationQualified()))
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

  const auto reservation =
      m_workCoordinator.Reserve(slots, target, slot, presentation, primary,
                                snapshot.executionContext, fieldRealization);
  if (!reservation.IsAccepted())
    return {{}, ToStatus(reservation.status), std::nullopt};
  const auto completionReservation =
      completionProvider.Reserve(RendererCompletionKey::Render(reservation.work),
                                 snapshot.executionContext, snapshot.executionDomain);


  if (!completionReservation.IsAccepted())
  {
    if (!m_workCoordinator.CancelPreIssue(slots, target, reservation))
      return {reservation.work, LibplaceboOperationStatus::BACKEND_ERROR, std::nullopt};
    return {{}, ToStatus(completionReservation.status), std::nullopt};
  }
  const auto& sourceFrame = source.prepared->Frames().front();
  LibplaceboRenderRequest authority{presentation,
                                    reservation.work,
                                    {&sourceFrame.Imported()},
                                    reservation.target,
                                    reservation.content,
                                    snapshot.executionDomain,
                                    color,
                                    &execution};

  auto result = core.ExecuteRenderRequest({std::move(authority), &sourceFrame.Frame(),
                                           &targetFrame.prepared->Frame(),
                                           &params.prepared->Params(), lease});


  if (!result.completion)
  {
    // The core rejected before calling pl_render_image, so no GPU issue is
    // possible and both exact reservations may be cancelled.
    if (completionProvider.CancelPreIssue(completionReservation.reservation) !=
            RendererCompletionProviderStatus::SUCCESS ||
        !m_workCoordinator.CancelPreIssue(slots, target, reservation))
      return {reservation.work, LibplaceboOperationStatus::BACKEND_ERROR, std::nullopt};
    return result;
  }

  // pl_render_image can return false after it has emitted native commands.
  // Attach exact evidence on both outcomes before changing content visibility.
  const auto attach = completionProvider.AttachAfterIssue(completionReservation.reservation);


  if (attach != RendererCompletionProviderStatus::SUCCESS)
  {
    static_cast<void>(
        target.MarkContentSubmission(reservation.content, false, snapshot.executionContext));
    return {reservation.work, ToStatus(attach), result.completion};
  }

  const bool submitted = result.status == LibplaceboOperationStatus::SUCCESS;
  const auto markStatus =
      target.MarkContentSubmission(reservation.content, submitted, snapshot.executionContext);


  if (markStatus != LibplaceboRenderTargetStatus::SUCCESS)
    return {reservation.work, LibplaceboOperationStatus::BACKEND_ERROR, result.completion};
  return result;
}

RendererCompletionReconcileResult CLibplaceboRenderExecutor::MaintainCompletions(
    ILibplaceboBackend& backend,
    IRendererCompletionProvider& completionProvider,
    CLibplaceboRendererSlots& slots,
    LibplaceboRenderTargetResource& target) const
{
  const auto snapshot = backend.Snapshot();
  if (!snapshot.IsReady())
    return {RendererCompletionReconcileStatus::STALE_CONTEXT, 0, 0, 0};
  return m_completionCoordinator.PollAndReconcile(
      completionProvider, slots, target, snapshot.executionContext, snapshot.executionDomain);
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
