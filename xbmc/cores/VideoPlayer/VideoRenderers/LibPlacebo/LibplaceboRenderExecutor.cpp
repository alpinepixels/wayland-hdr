/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */
#include "LibplaceboRenderExecutor.h"

#include "LibplaceboGpuStageFences.h"

#include "system_gl.h"
#include "utils/log.h"

#include <cstdlib>
#include <sstream>

#include <libplacebo/opengl.h>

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

std::string ImportedTextureIds(pl_gpu gpu, const LibplaceboImportedResourceBundle& bundle)
{
  std::ostringstream result;
  result << '[';
  for (std::size_t index = 0; index < bundle.planes.size(); ++index)
  {
    if (index != 0)
      result << ',';

    unsigned int target{};
    unsigned int framebuffer{};
    int internalFormat{};
    const unsigned int texture =
        bundle.planes[index].texture
            ? pl_opengl_unwrap(gpu, bundle.planes[index].texture, &target, &internalFormat,
                               &framebuffer)
            : 0;
    result << texture;
  }
  result << ']';
  return result.str();
}

bool FelResourceIdentityDiagnosticsEnabled()
{
  static const bool enabled = std::getenv("KODI_STAGE5_DIAGNOSTIC_FEL_RESOURCE_IDS") != nullptr;
  return enabled;
}

bool DiagnosticP7BlOnlyProbeEnabled(const KODI::VIDEO::VideoColorRenderRequest* color)
{
  static const bool enabled =
      std::getenv("KODI_STAGE5_DIAGNOSTIC_P7_BL_ONLY") != nullptr ||
      std::getenv("KODI_STAGE5_DIAGNOSTIC_P7_SOFTWARE_PRIMARY") != nullptr;
  return enabled && color &&
         color->source.classification == KODI::VIDEO::VideoSourceClassification::DOLBY_VISION_PROFILE_7;
}

bool DiagnosticP7SoftwarePrimaryProbeEnabled(const KODI::VIDEO::VideoColorRenderRequest* color)
{
  static const bool enabled =
      std::getenv("KODI_STAGE5_DIAGNOSTIC_P7_SOFTWARE_PRIMARY") != nullptr;
  return enabled && color &&
         color->source.classification == KODI::VIDEO::VideoSourceClassification::DOLBY_VISION_PROFILE_7;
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
    RendererFieldRealizationIdentity fieldRealization,
    CLibplaceboGpuStageFenceTrace* gpuStageFences)
{
  const auto* color = execution.ProcessRequest();
  const auto* direct = execution.DirectAuthorization();
  const bool policyResidualFel = color && IsS084DolbyVisionFelProcessingAdmitted(*color);
  const bool diagnosticP7BlOnly = DiagnosticP7BlOnlyProbeEnabled(color);
  const bool diagnosticP7SoftwarePrimary = DiagnosticP7SoftwarePrimaryProbeEnabled(color);
  const bool residualFel = policyResidualFel && !diagnosticP7BlOnly;
  if (!execution.IsGenerationQualified() || (color == nullptr && direct == nullptr) ||
      (color && !IsS083DolbyVisionProcessingAdmitted(*color) && !policyResidualFel))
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
  {
    if (residualFel)
    {
      CLog::LogF(
          LOGERROR,
          "STAGE5-FEL realization rejected status=STALE_RESOURCE "
          "predicate=FEL_PRIMARY_EXECUTION_BINDING handle={} slot={}:{} "
          "identity={}:{}:{} executionIdentityPresent={} executionIdentity={}:{}:{} "
          "executionHandlePresent={} executionHandle={} primaryHandlePresent={} primaryHandle={} "
          "samePresentation={}",
          primary.primaryHandle ? primary.primaryHandle->ToString() : "<none>", slot.index,
          slot.generation, presentation.epoch, presentation.sequence, presentation.timelineGeneration,
          identity != nullptr, identity ? identity->epoch : 0, identity ? identity->sequence : 0,
          identity ? identity->timelineGeneration : 0, handle != nullptr,
          handle ? handle->ToString() : "<none>", primary.primaryHandle.has_value(),
          primary.primaryHandle ? primary.primaryHandle->ToString() : "<none>", samePresentation);
    }
    return {{}, LibplaceboOperationStatus::STALE_RESOURCE, std::nullopt};
  }
  if (target.Descriptor().identity.executionContext != snapshot.executionContext)
    return {{}, LibplaceboOperationStatus::STALE_TARGET, std::nullopt};

  auto sourceBorrow =
      slots.AcquireImportedResourceBorrow(slot, presentation, primary, snapshot.executionContext);
  if (!sourceBorrow.IsAccepted())
  {
    if (residualFel)
    {
      CLog::LogF(LOGERROR,
                 "STAGE5-FEL realization rejected status=STALE_RESOURCE "
                 "predicate=FEL_PRIMARY_IMPORTED_BORROW handle={} slot={}:{} identity={}:{}:{} "
                 "borrowStatus={}",
                 primary.primaryHandle ? primary.primaryHandle->ToString() : "<none>", slot.index,
                 slot.generation, presentation.epoch, presentation.sequence,
                 presentation.timelineGeneration, static_cast<int>(sourceBorrow.status));
    }
    return {{}, ToStatus(sourceBorrow.status), std::nullopt};
  }

  std::optional<PresentationResourceLease> enhancementLease;
  std::optional<LibplaceboImportedResourceBorrow> enhancementBorrow;
  if (residualFel)
  {
#if PL_API_VER >= 367 && defined(PL_HAVE_DOVI)
    const auto slotSnapshot = slots.Snapshot(slot);
    const bool slotPresent = slotSnapshot.has_value();
    const bool slotContextMatches =
        slotPresent && slotSnapshot->executionContext == snapshot.executionContext;
    const bool slotPresentationMatches =
        slotPresent && slotSnapshot->presentationIdentity.epoch == presentation.epoch &&
        slotSnapshot->presentationIdentity.sequence == presentation.sequence &&
        slotSnapshot->presentationIdentity.timelineGeneration == presentation.timelineGeneration;
    const bool auxiliaryLeasePresent =
        slotPresent && slotSnapshot->resources.auxiliaryResources.size() == 1 &&
        slotSnapshot->resources.auxiliaryResources.front().role ==
            PresentationResourceRole::ENHANCEMENT_LAYER;
    const bool enhancementPresent = execution.contributors.enhancement.has_value();
    const bool exactAssociation =
        enhancementPresent && execution.contributors.primary == execution.contributors.enhancement->identity &&
        execution.contributors.primary.timelineGeneration == presentation.timelineGeneration;
    if (!slotContextMatches || !slotPresentationMatches || !auxiliaryLeasePresent ||
        !exactAssociation)
    {
      CLog::LogF(
          LOGERROR,
          "STAGE5-FEL realization rejected status=STALE_RESOURCE "
          "predicate=FEL_ENHANCEMENT_RESOURCE_PRECONDITION handle={} slot={}:{} "
          "identity={}:{}:{} primarySequence={} primaryTimeline={} "
          "expectedEnhancementSequence={} enhancementPresent={} enhancementSequence={} "
          "enhancementTimeline={} decoderEpoch={} slotPresent={} slotContextMatches={} "
          "slotPresentationMatches={} auxiliaryLeasePresent={} exactAssociation={}",
          primary.primaryHandle ? primary.primaryHandle->ToString() : "<none>", slot.index,
          slot.generation, presentation.epoch, presentation.sequence, presentation.timelineGeneration,
          execution.contributors.primary.packetSequence,
          execution.contributors.primary.timelineGeneration,
          execution.contributors.primary.packetSequence, enhancementPresent,
          enhancementPresent ? execution.contributors.enhancement->identity.packetSequence : 0,
          enhancementPresent ? execution.contributors.enhancement->identity.timelineGeneration : 0,
          enhancementPresent ? execution.contributors.enhancement->decoderEpoch : 0, slotPresent,
          slotContextMatches, slotPresentationMatches, auxiliaryLeasePresent, exactAssociation);
      return {{}, LibplaceboOperationStatus::STALE_RESOURCE, std::nullopt};
    }

    enhancementLease = slotSnapshot->resources.auxiliaryResources.front();
    auto borrowed = slots.AcquireImportedResourceBorrow(slot, presentation, *enhancementLease,
                                                         snapshot.executionContext);
    if (!borrowed.IsAccepted())
    {
      CLog::LogF(LOGERROR,
                 "STAGE5-FEL realization rejected status=STALE_RESOURCE "
                 "predicate=FEL_ENHANCEMENT_IMPORTED_BORROW handle={} slot={}:{} "
                 "identity={}:{}:{} leaseResource={} leaseGeneration={} borrowStatus={}",
                 primary.primaryHandle ? primary.primaryHandle->ToString() : "<none>", slot.index,
                 slot.generation, presentation.epoch, presentation.sequence,
                 presentation.timelineGeneration,
                 enhancementLease->auxiliaryIdentity
                     ? enhancementLease->auxiliaryIdentity->resourceId
                     : 0,
                 enhancementLease->auxiliaryIdentity
                     ? enhancementLease->auxiliaryIdentity->lifetimeGeneration
                     : 0,
                 static_cast<int>(borrowed.status));
      return {{}, ToStatus(borrowed.status), std::nullopt};
    }
    enhancementBorrow.emplace(std::move(*borrowed.borrow));
#else
    return {{}, LibplaceboOperationStatus::UNSUPPORTED, std::nullopt};
#endif
  }

  const bool felPrimaryValid = sourceBorrow.borrow && sourceBorrow.borrow->IsValid();
  const auto felPrimaryPlanes = felPrimaryValid ? sourceBorrow.borrow->Bundle().planes.size() : 0;
  const bool felEnhancementValid =
      enhancementBorrow && enhancementBorrow->IsValid();
  const auto felEnhancementPlanes =
      felEnhancementValid ? enhancementBorrow->Bundle().planes.size() : 0;
  if (diagnosticP7BlOnly)
  {
    CLog::LogF(LOGDEBUG,
               "STAGE5-P7 bl-only-probe identity={}:{}:{} enabled=true policyResidualFel={}",
               presentation.epoch, presentation.sequence, presentation.timelineGeneration,
               policyResidualFel);
  }
  auto source = m_sourceBuilder.BuildPrimary(
      {std::move(*sourceBorrow.borrow), nullptr, &execution, fieldRealization,
       std::move(enhancementBorrow), diagnosticP7BlOnly});
  if (!source.IsSuccess())
  {
    if (residualFel)
    {
      CLog::LogF(LOGERROR,
                 "STAGE5-FEL source-frame build rejected handle={}:{} identity={}:{}:{} status={} "
                 "primaryValid={} enhancementValid={} primaryPlanes={} enhancementPlanes={}",
                 slot.index, slot.generation, presentation.epoch, presentation.sequence,
                 presentation.timelineGeneration, static_cast<int>(source.status), felPrimaryValid,
                 felEnhancementValid, felPrimaryPlanes, felEnhancementPlanes);
    }
    return {{},
            source.status == LibplaceboFrameBuildStatus::UNSUPPORTED_FIELD_REALIZATION
                ? LibplaceboOperationStatus::UNSUPPORTED
                : LibplaceboOperationStatus::INVALID_REQUEST,
            std::nullopt};
  }
  if (diagnosticP7SoftwarePrimary)
  {
    const auto& sourceFrame = source.prepared->Frames().front().Frame();
    CLog::LogF(LOGDEBUG,
               "STAGE5-P7 software-primary-render identity={}:{}:{} dovi={} enhancement={} "
               "transfer={} primaries={}",
               presentation.epoch, presentation.sequence, presentation.timelineGeneration,
               sourceFrame.repr.dovi != nullptr, sourceFrame.enhancement_layer != nullptr,
               sourceFrame.color.transfer == PL_COLOR_TRC_PQ ? "PQ" : "OTHER",
               sourceFrame.color.primaries == PL_COLOR_PRIM_BT_2020 ? "BT2020" : "OTHER");
  }
  auto targetBorrow = target.Borrow();


  if (!targetBorrow)
    return {{}, LibplaceboOperationStatus::STALE_TARGET, std::nullopt};
  auto targetFrame = color ? m_targetBuilder.Build(std::move(*targetBorrow), *color)
                           : m_targetBuilder.BuildDirect(std::move(*targetBorrow), *direct);
  if (!targetFrame.IsSuccess())
  {
    if (residualFel)
    {
      CLog::LogF(LOGERROR,
                 "STAGE5-FEL target-frame build rejected handle={}:{} identity={}:{}:{} status={}",
                 slot.index, slot.generation, presentation.epoch, presentation.sequence,
                 presentation.timelineGeneration, static_cast<int>(targetFrame.status));
    }
    return {{},
            targetFrame.status == LibplaceboTargetFrameBuildStatus::UNSUPPORTED_PROCESSING
                ? LibplaceboOperationStatus::UNSUPPORTED
                : targetFrame.status == LibplaceboTargetFrameBuildStatus::INVALID_TARGET
                      ? LibplaceboOperationStatus::STALE_TARGET
                      : LibplaceboOperationStatus::INVALID_REQUEST,
            std::nullopt};
  }
  auto params = color ? m_paramsBuilder.Build(*color, fieldRealization)
                      : m_paramsBuilder.BuildDirect(*direct, fieldRealization);
  if (!params.IsSuccess())
  {
    if (residualFel)
    {
      CLog::LogF(LOGERROR,
                 "STAGE5-FEL render-params build rejected handle={}:{} identity={}:{}:{} status={}",
                 slot.index, slot.generation, presentation.epoch, presentation.sequence,
                 presentation.timelineGeneration, static_cast<int>(params.status));
    }
    return {{},
            params.status == LibplaceboRenderParamsBuildStatus::UNSUPPORTED_PROCESSING
                ? LibplaceboOperationStatus::UNSUPPORTED
                : LibplaceboOperationStatus::INVALID_REQUEST,
            std::nullopt};
  }

  // All transient descriptions were built from this one immutable S08
  // transport. DIRECT stays separate from PROCESS while sharing exact work
  // reservation and completion ownership.
  if (!execution.IsGenerationQualified() ||
      (color && !IsS083DolbyVisionProcessingAdmitted(*color) && !residualFel) ||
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

  RendererWorkContributors contributors = RendererWorkContributors::SinglePrimary(primary);
  if (enhancementLease)
    contributors.auxiliary.emplace_back(*enhancementLease);
  const auto reservation = m_workCoordinator.Reserve(slots, target, slot, presentation, contributors,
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
  const bool sourceDovi = sourceFrame.Frame().repr.dovi != nullptr;
  const bool sourceNlq = sourceDovi && sourceFrame.Frame().repr.dovi->nlq_active;
  const bool sourceEnhancement = sourceFrame.Frame().enhancement_layer != nullptr;
  const auto preparedEnhancementPlanes =
      source.prepared->Frames().size() == 2 ? source.prepared->Frames().back().Frame().num_planes : 0;
  std::vector<const LibplaceboImportedResourceBundle*> importedResources{&sourceFrame.Imported()};
  if (residualFel)
  {
#if PL_API_VER >= 367 && defined(PL_HAVE_DOVI)
    if (source.prepared->Frames().size() != 2 ||
        sourceFrame.Frame().enhancement_layer != &source.prepared->Frames().back().Frame())
    {
      CLog::LogF(LOGERROR,
                 "STAGE5-FEL prepared-frame linkage rejected handle={}:{} work={} frames={} "
                 "enhancementAttached={} enhancementPlanes={}",
                 slot.index, slot.generation, reservation.work.workGeneration,
                 source.prepared->Frames().size(), sourceEnhancement, preparedEnhancementPlanes);
      if (completionProvider.CancelPreIssue(completionReservation.reservation) !=
              RendererCompletionProviderStatus::SUCCESS ||
          !m_workCoordinator.CancelPreIssue(slots, target, reservation))
        return {reservation.work, LibplaceboOperationStatus::BACKEND_ERROR, std::nullopt};
      return {{}, LibplaceboOperationStatus::INVALID_REQUEST, std::nullopt};
    }
    importedResources.emplace_back(&source.prepared->Frames().back().Imported());
#else
    return {{}, LibplaceboOperationStatus::UNSUPPORTED, std::nullopt};
#endif
  }
  const auto diagnosticResources = importedResources;
  LibplaceboRenderRequest authority{presentation,
                                    reservation.work,
                                    std::move(importedResources),
                                    reservation.target,
                                    reservation.content,
                                    snapshot.executionDomain,
                                    color,
                                    &execution};

  // Imports preceded the work reservation, but all their commands are in the
  // same render-context stream. This diagnostic fence is therefore issued
  // only after the exact work identity exists and before pl_render_image.
  // It has no completion/retirement authority.
  if (gpuStageFences)
    gpuStageFences->IssueUploadFence(snapshot, reservation.work, presentation,
                                     diagnosticResources);

  if (residualFel)
  {
    CLog::LogF(LOGDEBUG,
               "STAGE5-FEL render prepared handle={}:{} work={} dovi={} nlq={} enhancement={} "
               "primaryPlanes={} enhancementPlanes={} targetValid={} authorityValid={}",
               slot.index, slot.generation, reservation.work.workGeneration, sourceDovi, sourceNlq,
               sourceEnhancement, sourceFrame.Frame().num_planes, preparedEnhancementPlanes,
               targetFrame.prepared.has_value(), authority.IsStructurallyValid());

    const auto& contributors = execution.contributors;
    const auto enhancementResource = enhancementLease->auxiliaryIdentity;
    const std::string primaryTextures = FelResourceIdentityDiagnosticsEnabled()
                                            ? ImportedTextureIds(snapshot.gpu, sourceFrame.Imported())
                                            : "<disabled>";
    const std::string enhancementTextures =
        FelResourceIdentityDiagnosticsEnabled()
            ? ImportedTextureIds(snapshot.gpu, source.prepared->Frames().back().Imported())
            : "<disabled>";
    CLog::LogF(
        LOGDEBUG,
        "STAGE5-FEL resource issue primaryIdentity={}:{}:{} primarySource={}:{} "
        "enhancementSource={}:{} decoderEpoch={} slot={}:{} work={} targetGeneration={} "
        "blTextures={} elTextures={} enhancementLease={}:{}",
        presentation.epoch, presentation.sequence, presentation.timelineGeneration,
        contributors.primary.packetSequence, contributors.primary.timelineGeneration,
        contributors.enhancement->identity.packetSequence,
        contributors.enhancement->identity.timelineGeneration,
        contributors.enhancement->decoderEpoch, slot.index, slot.generation,
        reservation.work.workGeneration, reservation.target.targetGeneration, primaryTextures,
        enhancementTextures,
        enhancementResource ? enhancementResource->resourceId : 0,
        enhancementResource ? enhancementResource->lifetimeGeneration : 0);
  }

  auto result = core.ExecuteRenderRequest({std::move(authority), &sourceFrame.Frame(),
                                           &targetFrame.prepared->Frame(),
                                           &params.prepared->Params(), lease});

  if (gpuStageFences && result.status != LibplaceboOperationStatus::SUCCESS)
    gpuStageFences->Snapshot("RENDER_CORE_FAILURE");

  if (gpuStageFences && result.status == LibplaceboOperationStatus::SUCCESS)
  {
    gpuStageFences->IssueRenderFence(snapshot, reservation.work, presentation, diagnosticResources,
                                     targetFrame.prepared->Frame().planes[0].texture);
  }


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
  const auto attach = completionProvider.AttachAfterIssue(
      completionReservation.reservation,
      result.postRenderReceipt.value_or(LibplaceboPostRenderReceipt{}));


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
    LibplaceboRenderTargetResource& target)
{
  const auto snapshot = backend.Snapshot();
  if (!snapshot.IsReady())
    return {RendererCompletionReconcileStatus::STALE_CONTEXT, 0, 0, 0};
  return m_completionCoordinator.PollAndReconcile(
      completionProvider, slots, target, snapshot.executionContext, snapshot.executionDomain);
}

RendererCompletionReconcileResult CLibplaceboRenderExecutor::MaintainCompletions(
    ILibplaceboBackend& backend,
    IRendererCompletionProvider& completionProvider,
    CLibplaceboRendererSlots& slots,
    const CLibplaceboCompletionCoordinator::TargetResolver& targetResolver)
{
  return MaintainCompletions(backend, completionProvider, slots, targetResolver, {});
}

RendererCompletionReconcileResult CLibplaceboRenderExecutor::MaintainCompletions(
    ILibplaceboBackend& backend,
    IRendererCompletionProvider& completionProvider,
    CLibplaceboRendererSlots& slots,
    const CLibplaceboCompletionCoordinator::TargetResolver& targetResolver,
    const CLibplaceboCompletionCoordinator::RenderCompletionObserver& observer)
{
  const auto snapshot = backend.Snapshot();
  if (!snapshot.IsReady())
    return {RendererCompletionReconcileStatus::STALE_CONTEXT, 0, 0, 0};
  return m_completionCoordinator.PollAndReconcile(completionProvider, slots, targetResolver,
                                                   snapshot.executionContext, snapshot.executionDomain,
                                                   observer);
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
