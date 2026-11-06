/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */
#include "VulkanLibplaceboProducerBundle.h"

#include "cores/VideoPlayer/VideoRenderers/RenderManager.h"
#include "utils/VulkanDiagnosticControl.h"

#include "utils/FlightRecorder.h"
#include "utils/log.h"

#include <atomic>

namespace
{
std::atomic_flag g_signalEnvelopeProducerDiagnosticEmitted = ATOMIC_FLAG_INIT;
std::atomic_flag g_hdr10ContainmentExecutionDiagnosticEmitted = ATOMIC_FLAG_INIT;
std::atomic_flag g_hdr10ContainmentPublicationDiagnosticEmitted = ATOMIC_FLAG_INIT;

using namespace KODI::VIDEO;
using namespace KODI::VIDEO::LIBPLACEBO;

const char* OperationStatusName(LibplaceboOperationStatus status) noexcept
{
  using enum LibplaceboOperationStatus;
  switch (status)
  {
    case SUCCESS: return "SUCCESS";
    case RETRY_LATER: return "RETRY_LATER";
    case UNSUPPORTED: return "UNSUPPORTED";
    case INVALID_REQUEST: return "INVALID_REQUEST";
    case STALE_CONTEXT: return "STALE_CONTEXT";
    case STALE_RESOURCE: return "STALE_RESOURCE";
    case STALE_TARGET: return "STALE_TARGET";
    case STALE_LAYOUT: return "STALE_LAYOUT";
    case STALE_SURFACE: return "STALE_SURFACE";
    case PRESENTATION_REVOKED: return "PRESENTATION_REVOKED";
    case BACKEND_OR_DEVICE_LOST: return "BACKEND_OR_DEVICE_LOST";
    case BACKEND_ERROR: return "BACKEND_ERROR";
    case UNSUPPORTED_SOURCE_RESOURCE: return "UNSUPPORTED_SOURCE_RESOURCE";
    case MALFORMED_EXTERNAL_DESCRIPTOR: return "MALFORMED_EXTERNAL_DESCRIPTOR";
    case UNSUPPORTED_EXTERNAL_FOURCC: return "UNSUPPORTED_EXTERNAL_FOURCC";
    case UNSUPPORTED_EXTERNAL_MODIFIER: return "UNSUPPORTED_EXTERNAL_MODIFIER";
    case UNSUPPORTED_EXTERNAL_TOPOLOGY: return "UNSUPPORTED_EXTERNAL_TOPOLOGY";
    case INCOMPATIBLE_EXTERNAL_DEVICE_DOMAIN: return "INCOMPATIBLE_EXTERNAL_DEVICE_DOMAIN";
    case EXTERNAL_IMPORT_UNAVAILABLE: return "EXTERNAL_IMPORT_UNAVAILABLE";
    case EXTERNAL_EXPORT_FAILED: return "EXTERNAL_EXPORT_FAILED";
    case EXTERNAL_SYNC_FAILED: return "EXTERNAL_SYNC_FAILED";
    case EXTERNAL_TEXTURE_IMPORT_FAILED: return "EXTERNAL_TEXTURE_IMPORT_FAILED";
  }
  return "UNKNOWN";
}

const char* ImportAdmissionName(LibplaceboFrameImportAdmission status) noexcept
{
  using enum LibplaceboFrameImportAdmission;
  switch (status)
  {
    case ACCEPTED: return "ACCEPTED";
    case INVALID_REQUEST: return "INVALID_REQUEST";
    case UNSUPPORTED_SOURCE: return "UNSUPPORTED_SOURCE";
    case UNSUPPORTED_CONTEXT: return "UNSUPPORTED_CONTEXT";
    case STALE_CONTEXT: return "STALE_CONTEXT";
  }
  return "UNKNOWN";
}

const char* ImporterKindName(LibplaceboFrameImporterKind kind) noexcept
{
  using enum LibplaceboFrameImporterKind;
  switch (kind)
  {
    case UNKNOWN: return "UNKNOWN";
    case SOFTWARE: return "SOFTWARE";
    case VAAPI: return "VAAPI";
    case EXTERNAL_IMAGE: return "EXTERNAL_IMAGE";
    case VULKAN_FRAME: return "VULKAN_FRAME";
  }
  return "UNKNOWN";
}

const char* AcquireStatusName(RendererSlotAcquireStatus status) noexcept
{
  using enum RendererSlotAcquireStatus;
  switch (status)
  {
    case ACCEPTED: return "ACCEPTED";
    case INVALID_PRESENTATION: return "INVALID_PRESENTATION";
    case INVALID_RESOURCE_SET: return "INVALID_RESOURCE_SET";
    case INVALID_CONTEXT: return "INVALID_CONTEXT";
    case UNSUPPORTED_RESOURCE_SET: return "UNSUPPORTED_RESOURCE_SET";
    case NO_FREE_SLOT: return "NO_FREE_SLOT";
    case GENERATION_EXHAUSTED: return "GENERATION_EXHAUSTED";
  }
  return "UNKNOWN";
}

const char* StageStatusName(RendererSlotStageStatus status) noexcept
{
  using enum RendererSlotStageStatus;
  switch (status)
  {
    case ACCEPTED: return "ACCEPTED";
    case STALE_SLOT: return "STALE_SLOT";
    case STALE_CONTEXT: return "STALE_CONTEXT";
    case STALE_RESOURCE: return "STALE_RESOURCE";
    case INVALID_STATE: return "INVALID_STATE";
  }
  return "UNKNOWN";
}

const char* ImportStatusName(RendererSlotImportStatus status) noexcept
{
  using enum RendererSlotImportStatus;
  switch (status)
  {
    case ACCEPTED: return "ACCEPTED";
    case STALE_SLOT: return "STALE_SLOT";
    case STALE_CONTEXT: return "STALE_CONTEXT";
    case STALE_RESOURCE: return "STALE_RESOURCE";
    case INVALID_STATE: return "INVALID_STATE";
    case INVALID_IMPORTED_RESOURCE: return "INVALID_IMPORTED_RESOURCE";
    case BACKEND_ERROR: return "BACKEND_ERROR";
  }
  return "UNKNOWN";
}

const char* TargetReservationStatusName(IsolatedTargetReservationStatus status) noexcept
{
  using enum IsolatedTargetReservationStatus;
  switch (status)
  {
    case ACCEPTED: return "ACCEPTED";
    case CAPACITY_EXHAUSTED: return "CAPACITY_EXHAUSTED";
    case ALLOCATION_FAILED: return "ALLOCATION_FAILED";
    case INVALID_REQUEST: return "INVALID_REQUEST";
  }
  return "UNKNOWN";
}

const char* FieldSelectionName(RendererFieldSelection field) noexcept
{
  using enum RendererFieldSelection;
  switch (field)
  {
    case FULL: return "FULL";
    case TOP: return "TOP";
    case BOTTOM: return "BOTTOM";
  }
  return "UNKNOWN";
}

const char* FieldPassName(RendererFieldPass pass) noexcept
{
  using enum RendererFieldPass;
  switch (pass)
  {
    case FRAME: return "FRAME";
    case FIELD0: return "FIELD0";
    case FIELD1: return "FIELD1";
  }
  return "UNKNOWN";
}

const char* ScanModeName(SourceScanMode scan) noexcept
{
  using enum SourceScanMode;
  switch (scan)
  {
    case PROGRESSIVE: return "PROGRESSIVE";
    case INTERLACED: return "INTERLACED";
  }
  return "UNKNOWN";
}
} // namespace

namespace KODI::RENDERING::VULKAN
{
using namespace KODI::VIDEO;
using namespace KODI::VIDEO::LIBPLACEBO;

VulkanLibplaceboProducerBundleResult VulkanLibplaceboProducerBundle::Create(
    const VulkanLibplaceboProducerBundleRequest& request)
{
  VulkanLibplaceboProducerBundleResult result;
  if (request.device == nullptr || request.targetPoolCapacity == 0 || request.completionCapacity == 0)
  {
    result.diagnostic = "Vulkan producer bundle requires a device and nonzero capacities";
    return result;
  }

  auto bundle = std::unique_ptr<VulkanLibplaceboProducerBundle>(new VulkanLibplaceboProducerBundle);
  bundle->m_request = request;
  auto backend = CreateVulkanLibplaceboBackend(*request.device, request.backendApi);
  if (!backend.Succeeded())
  {
    result.status = VulkanLibplaceboProducerBundleStatus::BACKEND_FAILED;
    result.diagnostic = backend.diagnostic;
    return result;
  }
  bundle->m_backend = std::move(backend.backend);
  bundle->m_executionDomain = {LibplaceboExecutionDomainKind::EXPLICIT_DEVICE_QUEUE,
                               request.device->ExecutionContext().contextGeneration};
  if (!bundle->m_backend->BindExecutionDomain(bundle->m_executionDomain))
  {
    result.status = VulkanLibplaceboProducerBundleStatus::BACKEND_FAILED;
    result.diagnostic = "Vulkan backend execution domain rejected";
    return result;
  }

  VulkanCompletionAuthority* completion = request.completion;
  if (completion == nullptr)
  {
    bundle->m_ownedCompletion = std::make_unique<VulkanCompletionAuthority>(
        request.device->Get(), request.device->QueueAuthority(), request.device->ExecutionContext(),
        VulkanQueueCoordinate{request.device->GraphicsFamily(), 0},
        request.device->TimelineSemaphoreMaxValueDifference(), request.completionApi);
    if (bundle->m_ownedCompletion->Initialize() != VulkanCompletionCreateStatus::SUCCESS)
    {
      result.status = VulkanLibplaceboProducerBundleStatus::COMPLETION_FAILED;
      result.diagnostic = "Vulkan completion authority initialization failed";
      return result;
    }
    completion = bundle->m_ownedCompletion.get();
  }
  if (completion->ExecutionContext() != request.device->ExecutionContext())
  {
    result.status = VulkanLibplaceboProducerBundleStatus::COMPLETION_FAILED;
    result.diagnostic = "Vulkan completion authority execution identity mismatch";
    return result;
  }
  bundle->m_completionProvider = std::make_unique<VulkanLibplaceboCompletionProvider>(
      bundle->m_backend->Gpu(), *completion, request.device->ExecutionContext(),
      bundle->m_executionDomain, request.completionCapacity, request.completionProviderApi);
  bundle->m_targetRealizer = std::make_unique<CVulkanLibplaceboRenderTargetProvider>(
      *request.device, request.targetApi);
  bundle->m_targetPool = std::make_unique<CLibplaceboIsolatedTargetPool>(request.targetPoolCapacity);
  bundle->m_slots = std::make_unique<CLibplaceboRendererSlots>(request.targetPoolCapacity);
  bundle->m_executor = std::make_unique<CLibplaceboRenderExecutor>();
  result.status = VulkanLibplaceboProducerBundleStatus::SUCCESS;
  result.bundle = std::move(bundle);
  return result;
}

bool VulkanLibplaceboProducerBundle::PrepareTarget(const RendererSlotHandle& slot,
                                                   const VideoPictureIdentity& source,
                                                   RendererFieldRealizationIdentity field,
                                                   const RendererWorkIdentity& work,
                                                   uint32_t width,
                                                   uint32_t height)
{
  if (!m_backend || !m_targetRealizer || !m_targetPool || !m_completionProvider || !m_slots ||
      !m_executor || m_execution || m_work || !work.IsValid())
    return false;
  const auto snapshot = m_backend->Snapshot();
  if (m_core && m_coreRuntimeGeneration != m_runtimeGeneration)
  {
    m_core.reset();
    m_coreRuntimeGeneration = 0;
  }
  if (m_core && !m_core->IsExactFor(snapshot))
    return false;
  const auto reservation = m_targetPool->Reserve(
      slot, source, field, [&]()
      { return m_targetRealizer->Create(snapshot, {snapshot.executionContext, width, height}).target; });
  if (!reservation.IsAccepted() || !m_targetPool->Commit(reservation, work))
    return false;
  auto* target = m_targetPool->Find(work);
  auto* physical = target ? GetVulkanLibplaceboRenderTargetPhysicalResource(*target) : nullptr;
  auto* authority = m_completionProvider->Authority();
  if (!target || !physical || !authority)
    return false;
  m_execution = std::make_unique<CVulkanLibplaceboRenderExecution>(
      snapshot.gpu, *physical, *authority, m_request.device->QueueAuthority(),
      VulkanQueueCoordinate{m_request.device->GraphicsFamily(), 0}, snapshot.executionContext,
      target->Descriptor().identity.targetGeneration, m_request.executionApi);
  if (!m_execution->Initialize())
    return false;
  const bool createRenderer = !m_core;
  if (createRenderer)
    m_core = std::make_unique<CLibplaceboRenderCore>(m_request.rendererApi, m_execution->Api());
  else
    m_core->SetExecutionApi(m_execution->Api());
  if (!m_core->Initialize(snapshot))
    return false;
  if (createRenderer)
    m_coreRuntimeGeneration = m_runtimeGeneration;
  m_work = work;
  return true;
}

LibplaceboRenderResult VulkanLibplaceboProducerBundle::ExecuteProduction(
    const VideoPicture& picture,
    const QualifiedVideoExecution& execution,
    RendererFieldRealizationIdentity field,
    const VideoColorRenderRequest& color,
    ILibplaceboFrameImporter& importer,
    uint32_t width,
    uint32_t height,
    uint64_t runtimeGeneration)
{
  const auto* const ticket = execution.contributors.presentationWorkTicket
                                 ? &*execution.contributors.presentationWorkTicket
                                 : nullptr;
  KODI::UTILS::FlightVideoWorkIdentity traceIdentity{
      picture.identity.epoch,
      picture.identity.sequence,
      picture.identity.timelineGeneration,
      ticket ? ticket->identity.authorityGeneration : 0,
      ticket ? ticket->identity.value : 0,
      execution.Handle() ? static_cast<uint64_t>(execution.Handle()->index) : 0,
      execution.Handle() ? execution.Handle()->generation : 0,
      execution.RendererExecutionGeneration(),
      runtimeGeneration,
      m_backend ? m_backend->ExecutionContext().contextGeneration : 0,
      0,
      0};
  const auto invalid = [](LibplaceboOperationStatus status)
  { return LibplaceboRenderResult{{}, status, std::nullopt}; };
  const char* guardFailure = nullptr;
  if (!m_backend)
    guardFailure = "BACKEND_MISSING";
  else if (!m_targetRealizer)
    guardFailure = "TARGET_REALIZER_MISSING";
  else if (!m_targetPool)
    guardFailure = "TARGET_POOL_MISSING";
  else if (!m_completionProvider)
    guardFailure = "COMPLETION_PROVIDER_MISSING";
  else if (!m_slots)
    guardFailure = "SLOTS_MISSING";
  else if (!m_executor)
    guardFailure = "EXECUTOR_MISSING";
  else if (m_execution)
    guardFailure = "EXECUTION_ALREADY_ACTIVE";
  else if (m_work)
    guardFailure = "WORK_ALREADY_ACTIVE";
  else if (m_targetReservation)
    guardFailure = "TARGET_RESERVATION_ALREADY_ACTIVE";
  else if (!picture.identity.IsPresentationAdmissible())
    guardFailure = "PICTURE_IDENTITY_INVALID";
  else if (!execution.IsGenerationQualified())
    guardFailure = "EXECUTION_NOT_GENERATION_QUALIFIED";
  else if (execution.Identity() == nullptr)
    guardFailure = "EXECUTION_IDENTITY_MISSING";
  else if (execution.Handle() == nullptr)
    guardFailure = "EXECUTION_HANDLE_MISSING";
  else if (picture.identity.epoch != execution.Identity()->epoch ||
           picture.identity.sequence != execution.Identity()->sequence ||
           picture.identity.timelineGeneration != execution.Identity()->timelineGeneration)
    guardFailure = "IDENTITY_MISMATCH";
  else if (execution.contributors.presentationWorkTicket &&
           (!execution.contributors.presentationWorkTicket->IsValid() ||
            execution.contributors.presentationWorkTicket->source != picture.identity ||
            execution.contributors.presentationWorkTicket->handle != *execution.Handle() ||
            execution.contributors.presentationWorkTicket->rendererExecutionGeneration !=
                execution.RendererExecutionGeneration()))
    guardFailure = "WORK_TICKET_MISMATCH";
  else if (!field.IsValid())
    guardFailure = "FIELD_REALIZATION_INVALID";
  else if (width == 0)
    guardFailure = "WIDTH_ZERO";
  else if (height == 0)
    guardFailure = "HEIGHT_ZERO";

  if (guardFailure != nullptr)
  {
    KODI_VULKAN_DIAGNOSTIC_LOGF(LOGINFO,
               "VULKAN-VIDEO-SUBMIT stage=INITIAL_GUARD status=INVALID_REQUEST "
               "predicate={} executionGeneration={} backendContextGeneration={} field={} pass={} "
               "scanMode={} width={} height={}",
               guardFailure, execution.RendererExecutionGeneration(),
               m_backend ? m_backend->ExecutionContext().contextGeneration : 0,
               FieldSelectionName(field.field), FieldPassName(field.pass), ScanModeName(color.scanMode),
               width, height);
    return invalid(LibplaceboOperationStatus::INVALID_REQUEST);
  }

  m_runtimeGeneration = runtimeGeneration;

  const auto snapshot = m_backend->Snapshot();
  if (m_core && m_coreRuntimeGeneration != runtimeGeneration)
  {
    // The admission guards prove the preceding transaction was reconciled.
    // Do not carry renderer-owned caches across runtime owners, even when
    // those owners happen to borrow the same Vulkan device.
    m_core.reset();
    m_coreRuntimeGeneration = 0;
  }
  if (m_core && !m_core->IsExactFor(snapshot))
    return invalid(LibplaceboOperationStatus::STALE_CONTEXT);

  const auto resources = PresentationResourceSet::SinglePrimary(picture.identity, *execution.Handle());
  const auto expectedImporterKind = ResolveLibplaceboPrimaryFrameRoute(
                                        picture.sourceColorState.layout.kind,
                                        picture.vulkanDecodedPicture != nullptr)
                                      .value_or(LibplaceboFrameImporterKind::UNKNOWN);
  if (!resources.IsSinglePrimary() || importer.Kind() != expectedImporterKind)
  {
    KODI_VULKAN_DIAGNOSTIC_LOGF(LOGINFO,
               "VULKAN-VIDEO-SUBMIT stage=ROUTE_CHECK status=UNSUPPORTED_SOURCE_RESOURCE "
               "sourceLayout={} importerKind={} importerKindNumeric={} expectedKind={} "
               "expectedKindNumeric={} singlePrimary={}",
               static_cast<int>(picture.sourceColorState.layout.kind), ImporterKindName(importer.Kind()),
               static_cast<int>(importer.Kind()), ImporterKindName(expectedImporterKind),
               static_cast<int>(expectedImporterKind), resources.IsSinglePrimary());
    return invalid(LibplaceboOperationStatus::UNSUPPORTED_SOURCE_RESOURCE);
  }

  KODI::UTILS::FlightVideoSpan slotStageSpan{
      KODI::UTILS::FlightVideoStage::PRODUCER_SLOT_STAGE, traceIdentity};
  const auto staged = m_slots->ReserveCurrentExecution(resources, snapshot.executionContext);
  if (!staged.IsAccepted())
  {
    KODI_VULKAN_DIAGNOSTIC_LOGF(LOGINFO,
               "VULKAN-VIDEO-SUBMIT stage=SLOT_RESERVATION status=STALE_RESOURCE "
               "reservationStatus={}({})",
               AcquireStatusName(staged.status), static_cast<int>(staged.status));
    return invalid(LibplaceboOperationStatus::STALE_RESOURCE);
  }
  slotStageSpan.SetRendererSlot(staged.handle.index, staged.handle.generation);
  const auto stageStatus = m_slots->StageSubmission(
      staged.handle, resources.primary, snapshot.executionContext, picture, execution);
  slotStageSpan.SetResult(static_cast<uint16_t>(stageStatus));
  slotStageSpan.Finish();
  if (stageStatus != RendererSlotStageStatus::ACCEPTED)
  {
    KODI_VULKAN_DIAGNOSTIC_LOGF(LOGINFO,
               "VULKAN-VIDEO-SUBMIT stage=STAGE_SUBMISSION status=STALE_RESOURCE "
               "stageStatus={}({})",
               StageStatusName(stageStatus), static_cast<int>(stageStatus));
    static_cast<void>(m_slots->Retire(staged.handle, snapshot.executionContext));
    return invalid(LibplaceboOperationStatus::STALE_RESOURCE);
  }
  traceIdentity.slotIndex = staged.handle.index;
  traceIdentity.slotGeneration = staged.handle.generation;

  LibplaceboFrameImportRequest importRequest{&picture, resources.primary, snapshot.executionContext,
                                             snapshot, {}};
  if (importer.Kind() == LibplaceboFrameImporterKind::SOFTWARE)
    importRequest.readiness = ProducerReadinessEvidence::ContextOrdered(
        resources.primary, snapshot.executionContext);
  KODI::UTILS::FlightVideoSpan importAdmissionSpan{
      KODI::UTILS::FlightVideoStage::IMPORT_ADMISSION, traceIdentity};
  const auto admission = importer.CanImport(importRequest);
  importAdmissionSpan.SetResult(static_cast<uint16_t>(admission));
  importAdmissionSpan.Finish();
  KODI_VULKAN_DIAGNOSTIC_LOGF(LOGINFO,
             "VULKAN-VIDEO-SUBMIT stage=IMPORT_ADMISSION admission={}({}) importerKind={}({})",
             ImportAdmissionName(admission), static_cast<int>(admission),
             ImporterKindName(importer.Kind()), static_cast<int>(importer.Kind()));
  if (admission != LibplaceboFrameImportAdmission::ACCEPTED)
  {
    static_cast<void>(m_slots->Retire(staged.handle, snapshot.executionContext));
    return invalid(LibplaceboOperationStatus::UNSUPPORTED_SOURCE_RESOURCE);
  }
  KODI::UTILS::FlightVideoSpan importSpan{
      KODI::UTILS::FlightVideoStage::DECODED_FRAME_IMPORT, traceIdentity};
  auto imported = importer.Import(importRequest);
  importSpan.SetResult(static_cast<uint16_t>(imported.status));
  importSpan.Finish();
  KODI_VULKAN_DIAGNOSTIC_LOGF(LOGINFO,
             "VULKAN-VIDEO-SUBMIT stage=IMPORT_RESULT status={}({}) importedPresent={}",
             OperationStatusName(imported.status), static_cast<int>(imported.status),
             imported.imported.has_value());
  if (imported.status != LibplaceboOperationStatus::SUCCESS || !imported.imported)
  {
    static_cast<void>(m_slots->Retire(staged.handle, snapshot.executionContext));
    return invalid(imported.status);
  }

  const auto qualifiedImportedLayout =
      KODI::VIDEO::LIBPLACEBO::ToQualifiedImportedLayout(imported.imported->layout);
  KODI::UTILS::FlightVideoSpan attachSpan{
      KODI::UTILS::FlightVideoStage::IMPORTED_RESOURCE_ATTACH, traceIdentity};
  const auto attachStatus = m_slots->AttachImportedResource(
      staged.handle, resources.primary, snapshot.executionContext, *imported.imported, importer,
      snapshot);
  attachSpan.SetResult(static_cast<uint16_t>(attachStatus));
  attachSpan.Finish();
  if (picture.vulkanDecodedPicture)
    KODI_VULKAN_DIAGNOSTIC_LOGF(
        LOGINFO,
        "VD5-IMPORT-ATTACH status={} importer=VULKAN_FRAME frame={}:{}:{} slot={}/{}",
        attachStatus == RendererSlotImportStatus::ACCEPTED ? "success" : "failure",
        picture.identity.epoch, picture.identity.sequence, picture.identity.timelineGeneration,
        staged.handle.index, staged.handle.generation);
  if (attachStatus != RendererSlotImportStatus::ACCEPTED)
  {
    KODI_VULKAN_DIAGNOSTIC_LOGF(LOGINFO,
               "VULKAN-VIDEO-SUBMIT stage=ATTACH_IMPORTED_RESOURCE status={}({})",
               ImportStatusName(attachStatus), static_cast<int>(attachStatus));
    static_cast<void>(m_slots->Retire(staged.handle, snapshot.executionContext));
    return invalid(LibplaceboOperationStatus::STALE_RESOURCE);
  }

  if (!qualifiedImportedLayout)
  {
    const bool rolledBack = RollbackImportedResource(
        staged.handle, resources.primary, snapshot, importer);
    return invalid(rolledBack ? LibplaceboOperationStatus::INVALID_REQUEST
                              : LibplaceboOperationStatus::BACKEND_ERROR);
  }

  // The exact qualified plane topology is execution evidence produced by the
  // importer. Bind it to call-scoped copies only after import; never infer it
  // from source format semantics or mutate the RenderManager-owned request.
  QualifiedVideoExecution executionWithImportedLayout = execution;
  VideoColorRenderRequest colorWithImportedLayout = color;
  colorWithImportedLayout.importedLayout = *qualifiedImportedLayout;
  if (auto* process = std::get_if<VideoColorRenderRequest>(&executionWithImportedLayout.value))
    process->importedLayout = *qualifiedImportedLayout;

  // Reclaim displaced stable targets only after observing the exact
  // publication/read authority. This is nonblocking and leaves any target
  // with outstanding producer or presentation use owned by the pool.
  KODI::UTILS::FlightVideoSpan reclaimSpan{
      KODI::UTILS::FlightVideoStage::PRODUCER_TARGET_RECLAIM, traceIdentity};
  ReclaimTargets();
  reclaimSpan.SetResult(1);
  reclaimSpan.Finish();
  KODI::UTILS::FlightVideoSpan targetReserveSpan{
      KODI::UTILS::FlightVideoStage::TARGET_RECLAIM_AND_RESERVE, traceIdentity};
  auto targetReservation = m_targetPool->Reserve(
      staged.handle, picture.identity, field,
      [&]()
      {
        KODI::UTILS::FlightVideoSpan realizeSpan{
            KODI::UTILS::FlightVideoStage::TARGET_REALIZE, traceIdentity};
        auto realized = m_targetRealizer->Create(
            snapshot, {snapshot.executionContext, width, height});
        if (realized.target)
          realizeSpan.SetTargetGeneration(
              realized.target->Descriptor().identity.targetGeneration);
        realizeSpan.SetResult(static_cast<uint16_t>(realized.status));
        return std::move(realized.target);
      });
  if (targetReservation.target)
    targetReserveSpan.SetTargetGeneration(
        targetReservation.target->Descriptor().identity.targetGeneration);
  targetReserveSpan.SetResult(static_cast<uint16_t>(targetReservation.status));
  targetReserveSpan.Finish();
  if (KODI::UTILS::FlightRecorderIsEnabled())
  {
    auto reservationIdentity = traceIdentity;
    reservationIdentity.targetGeneration = targetReservation.targetIdentity.targetGeneration;
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::VIDEO_PRODUCER, KODI::UTILS::FlightEvent::STATE,
        static_cast<uint16_t>(targetReservation.status),
        static_cast<uint16_t>(KODI::UTILS::FlightProducerTargetReason::RESERVATION_RESULT),
        reservationIdentity.Facts());
    if (targetReservation.status ==
        KODI::VIDEO::LIBPLACEBO::IsolatedTargetReservationStatus::CAPACITY_EXHAUSTED)
      m_targetPool->RecordCapacitySnapshot(reservationIdentity.Facts());
  }
  if (!targetReservation.IsAccepted())
  {
    const bool rolledBack = RollbackImportedResource(
        staged.handle, resources.primary, snapshot, importer);
    KODI_VULKAN_DIAGNOSTIC_LOGF(LOGINFO,
               "VULKAN-VIDEO-TARGET TARGET_RESERVATION_ABORT_ROLLBACK status={}({}) rollback={}",
               TargetReservationStatusName(targetReservation.status),
               static_cast<int>(targetReservation.status), rolledBack);
    // Exhaustion is bounded backpressure, not stale identity. The exact
    // imported resource and renderer slot have been rolled back above, so the
    // caller may retry this still-owned decoded picture through its normal
    // admission path after existing completion/release evidence makes
    // capacity available. Allocation and identity failures remain fail-closed.
    return invalid(targetReservation.status ==
                           KODI::VIDEO::LIBPLACEBO::IsolatedTargetReservationStatus::CAPACITY_EXHAUSTED
                       ? LibplaceboOperationStatus::RETRY_LATER
                       : LibplaceboOperationStatus::STALE_TARGET);
  }
  auto* physical = GetVulkanLibplaceboRenderTargetPhysicalResource(*targetReservation.target);
  auto* authority = m_completionProvider->Authority();
  if (!physical || !authority)
  {
    KODI_VULKAN_DIAGNOSTIC_LOGF(LOGINFO,
               "VULKAN-VIDEO-SUBMIT stage=TARGET_PHYSICAL physicalPresent={} authorityPresent={}",
               physical != nullptr, authority != nullptr);
    m_targetPool->Cancel(targetReservation);
    static_cast<void>(RollbackImportedResource(
        staged.handle, resources.primary, snapshot, importer));
    return invalid(LibplaceboOperationStatus::STALE_TARGET);
  }
  traceIdentity.targetGeneration = targetReservation.target->Descriptor().identity.targetGeneration;
  m_execution = std::make_unique<CVulkanLibplaceboRenderExecution>(
      snapshot.gpu, *physical, *authority, m_request.device->QueueAuthority(),
      VulkanQueueCoordinate{m_request.device->GraphicsFamily(), 0}, snapshot.executionContext,
      targetReservation.target->Descriptor().identity.targetGeneration, m_request.executionApi);
  m_execution->SetFlightVideoIdentity(traceIdentity);
  KODI::UTILS::FlightVideoSpan semaphoreCreateSpan{
      KODI::UTILS::FlightVideoStage::TIMELINE_SEMAPHORE_CREATE, traceIdentity};
  if (!m_execution->Initialize())
  {
    semaphoreCreateSpan.SetResult(0);
    semaphoreCreateSpan.Finish();
    KODI_VULKAN_DIAGNOSTIC_LOGF(LOGINFO, "VULKAN-VIDEO-SUBMIT stage=EXECUTION_INITIALIZE success=false");
    m_execution.reset();
    m_targetPool->Cancel(targetReservation);
    static_cast<void>(RollbackImportedResource(
        staged.handle, resources.primary, snapshot, importer));
    return invalid(LibplaceboOperationStatus::BACKEND_ERROR);
  }
  semaphoreCreateSpan.SetResult(1);
  semaphoreCreateSpan.Finish();
  KODI_VULKAN_DIAGNOSTIC_LOGF(LOGINFO, "VULKAN-VIDEO-SUBMIT stage=EXECUTION_INITIALIZE success=true");
  const bool createRenderer = !m_core;
  KODI::UTILS::FlightVideoSpan rendererCreateSpan{
      KODI::UTILS::FlightVideoStage::LIBPLACEBO_RENDERER_CREATE,
      createRenderer ? std::optional{traceIdentity} : std::nullopt};
  KODI::UTILS::FlightVideoSpan rendererReuseSpan{
      KODI::UTILS::FlightVideoStage::LIBPLACEBO_RENDERER_REUSE,
      createRenderer ? std::nullopt : std::optional{traceIdentity}};
  if (createRenderer)
    m_core = std::make_unique<CLibplaceboRenderCore>(m_request.rendererApi, m_execution->Api());
  else
    m_core->SetExecutionApi(m_execution->Api());
  m_core->SetFlightVideoIdentity(traceIdentity);
  if (!m_core->Initialize(snapshot))
  {
    if (createRenderer)
    {
      rendererCreateSpan.SetResult(0);
      rendererCreateSpan.Finish();
    }
    KODI_VULKAN_DIAGNOSTIC_LOGF(LOGINFO, "VULKAN-VIDEO-SUBMIT stage=CORE_INITIALIZE success=false");
    m_core.reset();
    m_coreRuntimeGeneration = 0;
    m_execution.reset();
    m_targetPool->Cancel(targetReservation);
    static_cast<void>(RollbackImportedResource(
        staged.handle, resources.primary, snapshot, importer));
    return invalid(LibplaceboOperationStatus::BACKEND_ERROR);
  }
  if (createRenderer)
  {
    rendererCreateSpan.SetResult(1);
    rendererCreateSpan.Finish();
    m_coreRuntimeGeneration = runtimeGeneration;
  }
  else
  {
    rendererReuseSpan.SetResult(1);
    rendererReuseSpan.Finish();
  }
  KODI_VULKAN_DIAGNOSTIC_LOGF(LOGINFO, "VULKAN-VIDEO-SUBMIT stage=CORE_INITIALIZE success=true");

  KODI::UTILS::FlightVideoSpan executePrimarySpan{
      KODI::UTILS::FlightVideoStage::EXECUTOR_PRIMARY, traceIdentity};
  const auto render = m_executor->ExecutePrimary(
      *m_backend, *m_core, *m_completionProvider, *m_slots, *targetReservation.target, staged.handle,
      picture.identity, resources.primary, executionWithImportedLayout, field);
  executePrimarySpan.SetResult(static_cast<uint16_t>(render.status));
  executePrimarySpan.Finish();
  KODI_VULKAN_DIAGNOSTIC_LOGF(LOGINFO,
             "VULKAN-VIDEO-SUBMIT stage=EXECUTE_PRIMARY status={}({}) workValid={} "
             "completionPresent={}",
             OperationStatusName(render.status), static_cast<int>(render.status), render.work.IsValid(),
             render.completion.has_value());
  m_slots->ClearStagedSubmission(staged.handle, snapshot.executionContext);
  if (!render.work.IsValid())
  {
    m_core.reset();
    m_coreRuntimeGeneration = 0;
    m_execution.reset();
    m_targetPool->Cancel(targetReservation);
    // No valid render-work identity was returned. Reconcile the exact imported
    // resource using the existing same-context pre-issue rollback contract.
    // If retirement fails, report a backend error and leave ownership contained.
    const bool rolledBack = RollbackImportedResource(
        staged.handle, resources.primary, snapshot, importer);
    return rolledBack ? render : invalid(LibplaceboOperationStatus::BACKEND_ERROR);
  }
  if (!m_targetPool->Commit(targetReservation, render.work))
  {
    KODI_VULKAN_DIAGNOSTIC_LOGF(LOGINFO, "VULKAN-VIDEO-SUBMIT stage=TARGET_COMMIT success=false");
    return invalid(LibplaceboOperationStatus::BACKEND_ERROR);
  }
  KODI_VULKAN_DIAGNOSTIC_LOGF(LOGINFO, "VULKAN-VIDEO-SUBMIT stage=TARGET_COMMIT success=true");
  m_targetReservation = targetReservation;
  m_work = render.work;
  m_source = picture.identity;
  m_workTicket = execution.contributors.presentationWorkTicket;
  if (picture.vulkanDecodedPicture)
    KODI_VULKAN_DIAGNOSTIC_LOGF(
        LOGINFO,
        "VD5-WORK-SUBMIT status=success frame={}:{}:{} slot={}/{} workGeneration={}",
        picture.identity.epoch, picture.identity.sequence, picture.identity.timelineGeneration,
        staged.handle.index, staged.handle.generation, render.work.workGeneration);
  const auto policy = ResolveVideoSignalEnvelopePolicy(
      picture.sourceColorState, colorWithImportedLayout, render.reconstructionGain, width, height,
      field.field == RendererFieldSelection::FULL && field.pass == RendererFieldPass::FRAME,
      targetReservation.target->Descriptor().identity.targetGeneration, render.hdr10Containment,
      render.work.workGeneration);
  m_signalEnvelopePolicy = policy.identity;
  m_signalEnvelope = policy.envelope;
  if (picture.sourceColorState.classification == VideoSourceClassification::HDR10 &&
      render.completion &&
      KODI::UTILS::VulkanDiagnosticControl::ShouldLogCategory(
          KODI::UTILS::VulkanDiagnosticCategory::COLOR, LOGDEBUG) &&
      !g_hdr10ContainmentExecutionDiagnosticEmitted.test_and_set(std::memory_order_relaxed))
  {
    const auto& evidence = render.hdr10Containment;
    KODI_VULKAN_DIAGNOSTIC_LOG_CATEGORY(
        KODI::UTILS::VulkanDiagnosticCategory::COLOR, LOGDEBUG,
        "VULKAN-HDR10-CONTAINMENT phase=EXECUTION source={}:{}:{} configured={} "
        "routeAdmitted={} rgbContainmentExecuted={} outputContainmentExecuted={} "
        "evidenceValid={} evidenceIdentityMatches={} evidenceTargetGeneration={} "
        "targetGeneration={} evidenceOperationGeneration={} operationGeneration={} "
        "envelopeKnown={} policyFailure={}",
        picture.identity.epoch, picture.identity.sequence, picture.identity.timelineGeneration,
        render.hdr10ContainmentConfigured, policy.diagnostics.routeEligible,
        evidence.preTransferContainmentApplied, evidence.linearTargetContainmentApplied,
        evidence.IsValid(), policy.diagnostics.containmentExecutionIdentityMatches,
        evidence.execution.targetGeneration,
        targetReservation.target->Descriptor().identity.targetGeneration,
        evidence.execution.operationGeneration, render.work.workGeneration,
        policy.envelope.IsKnown(),
        KODI::VIDEO::VideoSignalEnvelopeQualificationFailureName(policy.diagnostics.failure));
  }
  if (render.completion &&
      KODI::UTILS::VulkanDiagnosticControl::ShouldLogCategory(
          KODI::UTILS::VulkanDiagnosticCategory::COLOR, LOGDEBUG) &&
      !g_signalEnvelopeProducerDiagnosticEmitted.test_and_set(std::memory_order_relaxed))
  {
    const auto& diagnostic = policy.diagnostics;
    const bool requestSemanticValid = diagnostic.requestGenerationQualified &&
                                      diagnostic.sourceSemanticValid;
    const auto* outputEnvironment = color.outputEnvironment ? &*color.outputEnvironment : nullptr;
    KODI_VULKAN_DIAGNOSTIC_LOG_CATEGORY(
        KODI::UTILS::VulkanDiagnosticCategory::COLOR, LOGDEBUG,
        "VKSIGNAL-ENVELOPE-DIAG POLICY source={}:{}:{} packingPolicyVersion={} "
        "requestGenerationEvaluated={} requestGenerationQualified={} "
        "requestSemanticValid={} sourceSemanticEvaluated={} sourceSemanticValid={} "
        "requestIdentityEvaluated={} sourceRequestIdentityMatch={} "
        "sourceClassification={} layoutKind={} pixelOrganization={} alphaPresence={} "
        "sampleDepth={} storageDepth={} packingSampleDepth={} "
        "packingStorageDepth={} packingBitShift={} packingAlignment={} range={} matrix={} "
        "sourceComponentGateEvaluated={} organizationYuvEvaluated={} organizationYuv={} "
        "matrixBt709Evaluated={} matrixBt709={} alphaAbsentEvaluated={} alphaAbsent={} "
        "sampleDepthSupportedEvaluated={} sampleDepthSupported={} "
        "storageRepresentationSupportedEvaluated={} storageRepresentationSupported={} "
        "packingStructurallyValidEvaluated={} packingStructurallyValid={} "
        "packingSampleDepthMatchesEvaluated={} packingSampleDepthMatches={} "
        "sourceStorageMatchesPackingEvaluated={} sourceStorageMatchesPacking={} "
        "bitShiftSupportedEvaluated={} bitShiftSupported={} "
        "alignmentSupportedEvaluated={} alignmentSupported={} "
        "rangeKnownSupportedEvaluated={} rangeKnownSupported={} "
        "primaries={} transfer={} directRouteEligible={} routeSourceHdr10={} "
        "routeExecutionQualified={} routeDispositionSupported={} routeNoSafeFallback={} "
        "routeProcessingPathColorProcessor={} routeNoDolbyVisionReshape={} "
        "routeToneMapNone={} routeDynamicMetadataNone={} routeSourceNotDolbyVision={} "
        "routeNoUsableDynamicMetadata={} requestExecution={} requestDisposition={} "
        "safeFallbackExecution={} processingPath={} reshape={} toneMap={} dynamicMetadata={} "
        "sourceDolbyVision={} sourceUsableDynamicMetadata={} "
        "scanEligible={} fullFrameEligible={} mainExtentEligible={} "
        "preparedParamsPresent=true preparedParamsIdentity=logged-by-LIBPLACEBO "
        "samplerFamilyAttempted=true samplerFamilyValid={} familyGainValid={} familyGain={} "
        "qualificationIdentity={} sourceComponentIntervalValid={} "
        "lumaCodeMinimum={} lumaCodeMaximum={} chromaCodeMinimum={} chromaCodeMaximum={} "
        "reconstructedLumaMinimum={} reconstructedLumaMaximum={} "
        "reconstructedChromaDifferenceMinimum={} reconstructedChromaDifferenceMaximum={} "
        "matrixRangeIntervalEvaluated={} matrixRangeIntervalValid={} encodedRgbMinimum={} "
        "encodedRgbMaximum={} transferIntervalEvaluated={} transferIntervalValid={} "
        "colorMapQualificationEvaluated={} colorMapQualified={} "
        "targetDomainGateEvaluated={} "
        "targetDomainQualified={} finalIntervalValid={} finalMinimum={} finalMaximum={} "
        "policyResult={} policyFailure={}",
        picture.identity.epoch, picture.identity.sequence, picture.identity.timelineGeneration,
        VIDEO_SIGNAL_ENVELOPE_PACKING_POLICY_VERSION, diagnostic.requestGenerationEvaluated,
        diagnostic.requestGenerationQualified, requestSemanticValid,
        diagnostic.sourceSemanticEvaluated, diagnostic.sourceSemanticValid,
        diagnostic.requestIdentityEvaluated, diagnostic.requestIdentityMatch,
        static_cast<int>(picture.sourceColorState.classification),
        static_cast<int>(picture.sourceColorState.layout.kind),
        static_cast<int>(picture.sourceColorState.layout.pixelStructure.organization),
        static_cast<int>(picture.sourceColorState.layout.pixelStructure.alpha.presence),
        picture.sourceColorState.layout.sampleDepth, picture.sourceColorState.layout.storageDepth,
        picture.sourceColorState.layout.packing.sampleDepth,
        picture.sourceColorState.layout.packing.storageDepth,
        picture.sourceColorState.layout.packing.bitShift,
        static_cast<int>(picture.sourceColorState.layout.packing.alignment),
        static_cast<int>(picture.sourceColorState.encoding.range),
        static_cast<int>(picture.sourceColorState.encoding.matrix),
        diagnostic.sourceComponentGateEvaluated, diagnostic.sourceOrganizationYuvEvaluated,
        diagnostic.sourceOrganizationYuv, diagnostic.sourceMatrixBt709Evaluated,
        diagnostic.sourceMatrixBt709, diagnostic.sourceAlphaAbsentEvaluated,
        diagnostic.sourceAlphaAbsent, diagnostic.sourceSampleDepthSupportedEvaluated,
        diagnostic.sourceSampleDepthSupported,
        diagnostic.sourceStorageRepresentationSupportedEvaluated,
        diagnostic.sourceStorageRepresentationSupported,
        diagnostic.sourcePackingStructurallyValidEvaluated,
        diagnostic.sourcePackingStructurallyValid,
        diagnostic.sourcePackingSampleDepthMatchesEvaluated,
        diagnostic.sourcePackingSampleDepthMatches, diagnostic.sourceStorageMatchesPackingEvaluated,
        diagnostic.sourceStorageMatchesPacking, diagnostic.sourceBitShiftSupportedEvaluated,
        diagnostic.sourceBitShiftSupported, diagnostic.sourceAlignmentSupportedEvaluated,
        diagnostic.sourceAlignmentSupported, diagnostic.sourceRangeSupportedEvaluated,
        diagnostic.sourceRangeSupported,
        static_cast<int>(picture.sourceColorState.encoding.primaries),
        static_cast<int>(picture.sourceColorState.encoding.transfer), diagnostic.routeEligible,
        diagnostic.routeSourceHdr10, diagnostic.routeExecutionQualified,
        diagnostic.routeDispositionSupported, diagnostic.routeNoSafeFallback,
        diagnostic.routeProcessingPathColorProcessor, diagnostic.routeNoDolbyVisionReshape,
        diagnostic.routeToneMapNone, diagnostic.routeDynamicMetadataNone,
        diagnostic.routeSourceNotDolbyVision, diagnostic.routeNoUsableDynamicMetadata,
        static_cast<int>(color.execution), static_cast<int>(color.disposition),
        static_cast<int>(color.safeFallbackExecution), static_cast<int>(color.processing.path),
        static_cast<int>(color.processing.dolbyVisionReshape),
        static_cast<int>(color.processing.toneMap),
        static_cast<int>(color.processing.dynamicMetadata),
        picture.sourceColorState.dolbyVision.has_value(),
        picture.sourceColorState.HasUsableDynamicMetadata(), diagnostic.scanEligible,
        diagnostic.fullFrameEligible, diagnostic.mainExtentEligible,
        render.reconstructionGain.IsValid(), render.reconstructionGain.IsValid(),
        render.reconstructionGain.maximumGain, render.reconstructionGain.qualificationIdentity,
        diagnostic.sourceComponentIntervalValid, diagnostic.lumaCodeInterval.minimum,
        diagnostic.lumaCodeInterval.maximum, diagnostic.chromaCodeInterval.minimum,
        diagnostic.chromaCodeInterval.maximum, diagnostic.reconstructedLuma.minimum,
        diagnostic.reconstructedLuma.maximum, diagnostic.reconstructedChromaDifference.minimum,
        diagnostic.reconstructedChromaDifference.maximum, diagnostic.matrixRangeIntervalEvaluated,
        diagnostic.matrixRangeIntervalValid, diagnostic.encodedRgb.minimum,
        diagnostic.encodedRgb.maximum, diagnostic.transferIntervalEvaluated,
        diagnostic.transferIntervalValid, diagnostic.colorMapQualificationEvaluated,
        diagnostic.colorMapQualified, diagnostic.targetDomainGateEvaluated,
        diagnostic.targetDomainQualified, diagnostic.finalIntervalValid,
        diagnostic.linearTarget.minimum, diagnostic.linearTarget.maximum, policy.IsQualified(),
        KODI::VIDEO::VideoSignalEnvelopeQualificationFailureName(diagnostic.failure));
    KODI_VULKAN_DIAGNOSTIC_LOG_CATEGORY(
        KODI::UTILS::VulkanDiagnosticCategory::COLOR, LOGDEBUG,
        "VKSIGNAL-ENVELOPE-DIAG FLOW source={}:{}:{} "
        "requestGenerationEvaluated={} requestGenerationQualified={} "
        "sourceSemanticEvaluated={} sourceSemanticValid={} "
        "requestIdentityEvaluated={} requestIdentityMatch={} "
        "routeEligibilityEvaluated={} routeEligible={} scanEligibilityEvaluated={} "
        "scanEligible={} fullFrameEligibilityEvaluated={} fullFrameEligible={} "
        "mainExtentEligibilityEvaluated={} mainExtentEligible={} "
        "colorMapQualificationEvaluated={} colorMapQualified={} "
        "targetDomainGateEvaluated={} targetDomainQualified={} "
        "sourceTransferPrimariesEvaluated={} sourcePrimariesBt709Evaluated={} "
        "sourcePrimariesBt709={} sourceTransferBt709Evaluated={} sourceTransferBt709={} "
        "reconstructionGainEvaluated={} reconstructionGainValid={} "
        "sourceComponentGateEvaluated={} matrixRangeIntervalEvaluated={} "
        "transferIntervalEvaluated={} finalIntervalEvaluated={} policyFailure={}",
        picture.identity.epoch, picture.identity.sequence, picture.identity.timelineGeneration,
        diagnostic.requestGenerationEvaluated, diagnostic.requestGenerationQualified,
        diagnostic.sourceSemanticEvaluated, diagnostic.sourceSemanticValid,
        diagnostic.requestIdentityEvaluated, diagnostic.requestIdentityMatch,
        diagnostic.routeEligibilityEvaluated, diagnostic.routeEligible,
        diagnostic.scanEligibilityEvaluated, diagnostic.scanEligible,
        diagnostic.fullFrameEligibilityEvaluated, diagnostic.fullFrameEligible,
        diagnostic.mainExtentEligibilityEvaluated, diagnostic.mainExtentEligible,
        diagnostic.colorMapQualificationEvaluated, diagnostic.colorMapQualified,
        diagnostic.targetDomainGateEvaluated, diagnostic.targetDomainQualified,
        diagnostic.sourceTransferPrimariesEvaluated, diagnostic.sourcePrimariesBt709Evaluated,
        diagnostic.sourcePrimariesBt709, diagnostic.sourceTransferBt709Evaluated,
        diagnostic.sourceTransferBt709, diagnostic.reconstructionGainEvaluated,
        diagnostic.reconstructionGainValid, diagnostic.sourceComponentGateEvaluated,
        diagnostic.matrixRangeIntervalEvaluated, diagnostic.transferIntervalEvaluated,
        diagnostic.finalIntervalEvaluated,
        KODI::VIDEO::VideoSignalEnvelopeQualificationFailureName(diagnostic.failure));
    KODI_VULKAN_DIAGNOSTIC_LOG_CATEGORY(
        KODI::UTILS::VulkanDiagnosticCategory::COLOR, LOGDEBUG,
        "VKSIGNAL-ENVELOPE-DIAG TARGET source={}:{}:{} targetGeneration={} "
        "outputEncoding={} outputMode={} renderTargetMode={} "
        "outputContractEvaluated={} outputContractValid={} "
        "outputEncodingEvaluated={} outputEncodingSdrBt709={} "
        "outputModeEvaluated={} outputModeSdr={} "
        "renderTargetModeEvaluated={} renderTargetLinearComposition={} "
        "environmentPresenceEvaluated={} environmentPresent={} "
        "environmentFactsEvaluated={} rangeStatus={} rangeStatusAvailable={} "
        "rangePresent={} range={} referenceWhiteStatus={} referenceWhiteStatusAvailable={} "
        "referenceWhitePresent={} referenceWhiteNits={} referenceWhitePositive={} "
        "referenceWhiteProvenance={} environmentHasAuthoritativeFacts={} "
        "environmentCurrentEvaluated={} environmentDisplayGeneration={} "
        "requestDisplayGeneration={} environmentDisplayGenerationNonzero={} "
        "environmentDisplayGenerationMatches={} environmentSettingsGeneration={} "
        "videoPolicySettingsGeneration={} environmentSettingsGenerationNonzero={} "
        "environmentSettingsGenerationValid={} environmentCurrent={} "
        "outputSignalDecision={} outputSignalEquivalence={} "
        "targetMinimumLuminancePresent={} targetMinimumLuminanceNits={} "
        "targetPeakLuminancePresent={} targetPeakLuminanceNits={} "
        "targetLuminanceSource={} targetGenerationNonzero={} "
        "failure={} targetDomainQualified={}",
        picture.identity.epoch, picture.identity.sequence, picture.identity.timelineGeneration,
        targetReservation.target->Descriptor().identity.targetGeneration,
        static_cast<int>(color.desiredOutput.encoding), static_cast<int>(color.desiredOutput.mode),
        static_cast<int>(color.desiredOutput.renderTarget.mode),
        diagnostic.targetOutputContractEvaluated, diagnostic.targetOutputContractValid,
        diagnostic.targetOutputEncodingEvaluated, diagnostic.targetOutputEncodingSdrBt709,
        diagnostic.targetOutputModeEvaluated, diagnostic.targetOutputModeSdr,
        diagnostic.targetRenderTargetModeEvaluated, diagnostic.targetRenderTargetLinearComposition,
        diagnostic.targetEnvironmentPresenceEvaluated, diagnostic.targetEnvironmentPresent,
        diagnostic.targetEnvironmentFactsEvaluated,
        outputEnvironment ? static_cast<int>(outputEnvironment->rangeStatus) : -1,
        diagnostic.targetRangeStatusAvailable, diagnostic.targetRangeValuePresent,
        outputEnvironment && outputEnvironment->range ? static_cast<int>(*outputEnvironment->range)
                                                      : -1,
        outputEnvironment ? static_cast<int>(outputEnvironment->guiReferenceWhiteStatus) : -1,
        diagnostic.targetReferenceWhiteStatusAvailable, diagnostic.targetReferenceWhiteValuePresent,
        outputEnvironment ? outputEnvironment->guiReferenceWhiteNits.value_or(-1.0F) : -1.0F,
        diagnostic.targetReferenceWhiteValuePositive,
        outputEnvironment ? static_cast<int>(outputEnvironment->guiReferenceWhiteProvenance) : -1,
        diagnostic.targetEnvironmentHasAuthoritativeFacts,
        diagnostic.targetEnvironmentCurrentEvaluated,
        outputEnvironment ? outputEnvironment->displayGeneration : 0, color.displayGeneration,
        diagnostic.targetEnvironmentDisplayGenerationNonzero,
        diagnostic.targetEnvironmentDisplayGenerationMatches,
        outputEnvironment ? outputEnvironment->settingsGeneration : 0,
        color.settingsGeneration, diagnostic.targetEnvironmentSettingsGenerationNonzero,
        diagnostic.targetEnvironmentSettingsGenerationValid,
        diagnostic.targetEnvironmentCurrent,
        static_cast<int>(color.desiredOutput.outputSignal.decision),
        static_cast<int>(color.desiredOutput.outputSignal.equivalence),
        color.desiredOutput.renderTarget.minimumLuminanceNits.has_value(),
        color.desiredOutput.renderTarget.minimumLuminanceNits.value_or(-1.0F),
        color.desiredOutput.renderTarget.peakLuminanceNits.has_value(),
        color.desiredOutput.renderTarget.peakLuminanceNits.value_or(-1.0F),
        static_cast<int>(color.desiredOutput.renderTarget.luminanceSource),
        targetReservation.target->Descriptor().identity.targetGeneration != 0,
        KODI::VIDEO::VideoSignalEnvelopeQualificationFailureName(diagnostic.failure),
        diagnostic.targetDomainQualified);
  }
  KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
            "VULKAN-SIGNAL-ENVELOPE PRODUCER source={}:{}:{} targetGeneration={} "
            "policyKind={} policyGeneration={} known={} minimum={} maximum={} "
            "unit={} provenance={} envelopeGeneration={} sourceExtent={}x{} targetExtent={}x{} "
            "fullFrame={} sourceClassification={} sourceLayoutKind={} processingPath={} scanMode={}",
            picture.identity.epoch, picture.identity.sequence, picture.identity.timelineGeneration,
            targetReservation.target->Descriptor().identity.targetGeneration,
            static_cast<int>(policy.identity.kind), policy.identity.generation,
            policy.envelope.IsKnown(), policy.envelope.minimumLinearComponent,
            policy.envelope.maximumLinearComponent, static_cast<int>(policy.envelope.unit),
            static_cast<int>(policy.envelope.provenance), policy.envelope.compositionGeneration,
            picture.sourceColorState.layout.visibleWidth, picture.sourceColorState.layout.visibleHeight,
            width, height,
            field.field == RendererFieldSelection::FULL && field.pass == RendererFieldPass::FRAME,
            static_cast<int>(picture.sourceColorState.classification),
            static_cast<int>(picture.sourceColorState.layout.kind),
            static_cast<int>(color.processing.path), static_cast<int>(color.scanMode));
  return render;
}

LibplaceboRenderTargetResource* VulkanLibplaceboProducerBundle::Target() const noexcept
{
  return m_work && m_targetPool ? m_targetPool->Find(*m_work) : nullptr;
}

KODI::UTILS::FlightVideoWorkIdentity
VulkanLibplaceboProducerBundle::CurrentFlightIdentity() const noexcept
{
  const auto* const target = m_work && m_targetPool ? m_targetPool->Find(*m_work) : nullptr;
  const auto* const ticket = m_workTicket ? &*m_workTicket : nullptr;
  return {m_source ? m_source->epoch : 0,
          m_source ? m_source->sequence : 0,
          m_source ? m_source->timelineGeneration : 0,
          ticket ? ticket->identity.authorityGeneration : 0,
          ticket ? ticket->identity.value : 0,
          ticket ? static_cast<uint64_t>(ticket->handle.index) : 0,
          ticket ? ticket->handle.generation : 0,
          ticket ? ticket->rendererExecutionGeneration : 0,
          m_runtimeGeneration,
          m_backend ? m_backend->ExecutionContext().contextGeneration : 0,
          target ? target->Descriptor().identity.targetGeneration : 0,
          m_work ? m_work->workGeneration : 0};
}

void VulkanLibplaceboProducerBundle::ReclaimTargets() noexcept
{
  if (!m_backend || !m_targetPool)
    return;
  const auto backend = m_backend->Snapshot();
  if (!backend.IsReady())
    return;

  // Read completion belongs to the immutable publication authority. Poll it
  // before reclaim so a completed composition read can release its exact
  // target-use record without making the producer infer completion.
  static_cast<void>(m_publication.PollReadCompletions());
  m_targetPool->Reclaim(backend.executionContext);
}

void VulkanLibplaceboProducerBundle::ClearCompletedTransaction() noexcept
{
  const auto* const target = m_work && m_targetPool ? m_targetPool->Find(*m_work) : nullptr;
  const auto* const ticket = m_workTicket ? &*m_workTicket : nullptr;
  KODI::UTILS::FlightVideoWorkIdentity traceIdentity{
      m_source ? m_source->epoch : 0,
      m_source ? m_source->sequence : 0,
      m_source ? m_source->timelineGeneration : 0,
      ticket ? ticket->identity.authorityGeneration : 0,
      ticket ? ticket->identity.value : 0,
      ticket ? static_cast<uint64_t>(ticket->handle.index) : 0,
      ticket ? ticket->handle.generation : 0,
      ticket ? ticket->rendererExecutionGeneration : 0,
      m_runtimeGeneration,
      m_backend ? m_backend->ExecutionContext().contextGeneration : 0,
      target ? target->Descriptor().identity.targetGeneration : 0,
      m_work ? m_work->workGeneration : 0};
  KODI::UTILS::FlightVideoSpan clearSpan{
      KODI::UTILS::FlightVideoStage::TARGET_RECONCILE_AND_RECLAIM, traceIdentity};
  m_work.reset();
  m_source.reset();
  m_workTicket.reset();
  m_targetReservation.reset();
  m_revokedCompletedWork.reset();
  m_pendingReconcileDiagnosticPolls = 0;
  m_signalEnvelopePolicy = {};
  m_signalEnvelope = {};
  if (m_core)
  {
    // The adapter is transaction-local and points at m_execution. Clear it
    // before destroying that adapter; the exact-domain renderer stays alive.
    m_core->SetExecutionApi({});
  }
  m_execution.reset();
  clearSpan.SetResult(1);
  clearSpan.Finish();
}

bool VulkanLibplaceboProducerBundle::RollbackImportedResource(
    const RendererSlotHandle& slot,
    const PresentationResourceLease& resource,
    const LibplaceboBackendSnapshot& backend,
    ILibplaceboFrameImporter& importer) noexcept
{
  const auto retired = m_slots->Retire(slot, backend.executionContext);
  if (retired != RendererSlotTransitionStatus::ACCEPTED &&
      retired != RendererSlotTransitionStatus::ALREADY_RETIRING)
    return false;

  const auto released = m_slots->RetireImportedResource(slot, resource, backend, importer);
  return released == RendererSlotTransitionStatus::ACCEPTED ||
         released == RendererSlotTransitionStatus::ALREADY_TERMINAL;
}

RendererRetirementNotificationStatus VulkanLibplaceboProducerBundle::RetireRendererFrame(
    const RenderFrameHandle& handle, RendererRetirementReason reason)
{
  if (handle.index < 0 || !handle.HasGeneration())
    return RendererRetirementNotificationStatus::INVALID_HANDLE;
  if (!m_backend || !m_slots)
    return RendererRetirementNotificationStatus::CONTEXT_UNAVAILABLE;

  const auto backend = m_backend->Snapshot();
  if (!backend.IsReady())
    return RendererRetirementNotificationStatus::CONTEXT_UNAVAILABLE;

  const auto slot = m_slots->FindSlotForPresentation(handle, backend.executionContext);
  if (!slot)
    return RendererRetirementNotificationStatus::STALE_HANDLE;
  const auto snapshot = m_slots->Snapshot(*slot);
  if (!snapshot)
    return RendererRetirementNotificationStatus::STALE_HANDLE;

  const auto status = m_slots->Retire(*slot, backend.executionContext);
  if (status == RendererSlotTransitionStatus::ACCEPTED)
  {
    static_cast<void>(m_publication.RetireSource(snapshot->presentationIdentity));
    ReclaimTargets();
    return RendererRetirementNotificationStatus::ACCEPTED;
  }
  if (status == RendererSlotTransitionStatus::ALREADY_RETIRING)
    return RendererRetirementNotificationStatus::ALREADY_RETIRING;

  KODI_VULKAN_DIAGNOSTIC_LOGF(LOGWARNING,
             "VULKAN-VIDEO renderer retirement rejected handle={} reason={} status={}",
             handle.ToString(), static_cast<int>(reason), static_cast<int>(status));
  return RendererRetirementNotificationStatus::BACKEND_ERROR;
}

RendererReleaseStatus VulkanLibplaceboProducerBundle::ReleaseRendererFrame(
    const RenderFrameHandle& handle,
    ILibplaceboFrameImporter& softwareImporter,
    ILibplaceboFrameImporter& vaapiImporter,
    ILibplaceboFrameImporter* vulkanImporter)
{
  if (!m_backend || !m_slots)
    return RendererReleaseStatus::BACKEND_ERROR;

  const auto backend = m_backend->Snapshot();
  if (!backend.IsReady())
    return RendererReleaseStatus::SYNC_ERROR;
  const auto slot = m_slots->FindSlotForPresentation(handle, backend.executionContext);
  if (!slot)
    return RendererReleaseStatus::STALE_HANDLE;
  const auto snapshot = m_slots->Snapshot(*slot);
  if (!snapshot || snapshot->resourceStates.empty())
    return RendererReleaseStatus::BACKEND_ERROR;

  bool pending{false};
  for (const auto& resource : snapshot->resourceStates)
  {
    if (resource.state == RendererResourceLifecycleState::TERMINAL)
      continue;

    if (resource.state == RendererResourceLifecycleState::NOT_IMPORTED ||
        !resource.retirementImporterKind)
    {
      const auto terminalized =
          m_slots->TerminalizeResource(*slot, resource.lease, backend.executionContext);
      if (terminalized == RendererSlotTransitionStatus::ACCEPTED ||
          terminalized == RendererSlotTransitionStatus::ALREADY_TERMINAL)
        continue;
      if (terminalized == RendererSlotTransitionStatus::PENDING_COMPLETION ||
          terminalized == RendererSlotTransitionStatus::PENDING_RESOURCE_BORROW)
      {
        pending = true;
        continue;
      }
      return RendererReleaseStatus::SYNC_ERROR;
    }

    ILibplaceboFrameImporter* importer{};
    // Dispatch retirement through the importer that attached and owns the
    // complete source lifetime. The imported bundle's importerKind describes
    // its inner realization (for example EXTERNAL_IMAGE for VAAPI DMA-BUF).
    switch (*resource.retirementImporterKind)
    {
      case LibplaceboFrameImporterKind::SOFTWARE:
        importer = &softwareImporter;
        break;
      case LibplaceboFrameImporterKind::VAAPI:
        importer = &vaapiImporter;
        break;
      case LibplaceboFrameImporterKind::VULKAN_FRAME:
        importer = vulkanImporter;
        if (importer == nullptr)
          return RendererReleaseStatus::SYNC_ERROR;
        break;
      case LibplaceboFrameImporterKind::UNKNOWN:
      case LibplaceboFrameImporterKind::EXTERNAL_IMAGE:
        return RendererReleaseStatus::SYNC_ERROR;
    }

    const auto retired =
        m_slots->RetireImportedResource(*slot, resource.lease, backend, *importer);
    if (resource.retirementImporterKind == LibplaceboFrameImporterKind::VULKAN_FRAME)
    {
      const bool terminal = retired == RendererSlotTransitionStatus::ACCEPTED ||
                            retired == RendererSlotTransitionStatus::ALREADY_TERMINAL;
      KODI_VULKAN_DIAGNOSTIC_LOGF(
          terminal ? LOGINFO : LOGDEBUG,
          "VD5-RETIRE requested={} handle={} activeBorrows={} outstandingWork={} "
          "unmapCount={} terminal={} status={}",
          resource.retirementRequested, handle.ToString(), resource.activeBorrows,
          resource.outstandingWork.size(), terminal ? 1 : 0, terminal,
          static_cast<int>(retired));
    }
    if (retired == RendererSlotTransitionStatus::ACCEPTED ||
        retired == RendererSlotTransitionStatus::ALREADY_TERMINAL)
      continue;
    if (retired == RendererSlotTransitionStatus::PENDING_COMPLETION ||
        retired == RendererSlotTransitionStatus::PENDING_RESOURCE_BORROW)
    {
      pending = true;
      continue;
    }
    return RendererReleaseStatus::SYNC_ERROR;
  }

  return pending ? RendererReleaseStatus::PENDING : RendererReleaseStatus::RELEASED;
}

RendererCompletionReconcileResult VulkanLibplaceboProducerBundle::Reconcile(
    const VideoPictureIdentity& presentationSource,
    const VideoSourceLifetimeIdentity& currentLifetime,
    const GuiCompositionColorDomain& color,
    bool referenceWhiteIsSdr,
    bool alphaOpaque)
{
  return ReconcileInternal(presentationSource, currentLifetime, color, referenceWhiteIsSdr,
                           alphaOpaque, nullptr, nullptr);
}

RendererCompletionReconcileResult VulkanLibplaceboProducerBundle::ReconcileForPreparation(
    CRenderManager& renderManager,
    const VideoPresentationPreparationSnapshot& snapshot,
    const VideoPictureIdentity& schedulerCurrent,
    const GuiCompositionColorDomain& color) noexcept
{
  const auto current = renderManager.GetVideoPresentationInfo();
  if (!snapshot.IsValid() || !current.valid || !current.current ||
      current.identity != schedulerCurrent || current.identity == snapshot.workTicket.source ||
      renderManager.GetVideoPresentationWorkTicketState(snapshot.workTicket) !=
          VideoPresentationWorkTicketState::VALID ||
      !renderManager.ValidateVideoPresentationPreparationSnapshot(snapshot) || !m_work ||
      !m_source || !m_workTicket || *m_workTicket != snapshot.workTicket ||
      *m_source != snapshot.workTicket.source || !m_signalEnvelope.IsStructurallyValid())
    return {RendererCompletionReconcileStatus::STALE_IDENTITY, 0, 0, 0};

  const VideoSourceLifetimeIdentity currentLifetime{snapshot.workTicket.source.epoch,
                                                     snapshot.workTicket.timelineGeneration};
  return ReconcileInternal(schedulerCurrent, currentLifetime, color, true, true,
                           &renderManager, &snapshot);
}

VulkanCompletedVideoTargetReadStatus VulkanLibplaceboProducerBundle::AcquirePreparationRead(
    CRenderManager& renderManager,
    const VideoPresentationPreparationSnapshot& snapshot,
    VulkanCompletedVideoTargetPreparationReadLease& lease) noexcept
{
  lease = {};
  if (!snapshot.IsValid() ||
      renderManager.GetVideoPresentationWorkTicketState(snapshot.workTicket) !=
          VideoPresentationWorkTicketState::VALID ||
      !renderManager.ValidateVideoPresentationPreparationSnapshot(snapshot) || !m_targetPool ||
      !m_completionProvider || !m_completionProvider->Authority())
    return VulkanCompletedVideoTargetReadStatus::STALE_SOURCE;
  return m_publication.AcquirePreparationRead(*m_targetPool, snapshot,
                                               *m_completionProvider->Authority(), lease);
}

VulkanCompletedVideoTargetPublicationStatus VulkanLibplaceboProducerBundle::AdoptPrepared(
    CRenderManager& renderManager,
    const VideoPresentationPreparationSnapshot& snapshot) noexcept
{
  const auto current = renderManager.GetVideoPresentationInfo();
  if (!snapshot.IsValid() ||
      !current.valid || !current.current || current.identity != snapshot.workTicket.source ||
      !current.workTicket || *current.workTicket != snapshot.workTicket ||
      renderManager.GetVideoPresentationWorkTicketState(snapshot.workTicket) !=
          VideoPresentationWorkTicketState::VALID ||
      !renderManager.ValidateVideoPresentationPreparationSnapshot(snapshot) || !m_targetPool)
    return VulkanCompletedVideoTargetPublicationStatus::STALE_SOURCE;
  return m_publication.AdoptPrepared(
      *m_targetPool, snapshot.workTicket,
      {snapshot.workTicket.source.epoch, snapshot.workTicket.timelineGeneration});
}

bool VulkanLibplaceboProducerBundle::RevokePreparedCandidate(
    const VideoPresentationWorkTicket& ticket) noexcept
{
  if (!m_targetPool)
    return false;
  const auto work = m_publication.PreparedWork(ticket);
  if (!work)
    return false;
  const bool retirementRequested = m_publication.RetireSource(ticket.source);
  if (!retirementRequested)
    return false;
  ReclaimTargets();
  const bool targetStillOwned = m_targetPool->Find(*work) != nullptr;
  KODI_VULKAN_DIAGNOSTIC_LOG_CATEGORY(
      KODI::UTILS::VulkanDiagnosticCategory::VIDEO, LOGDEBUG,
      "VULKAN-VIDEO-PREPARATION candidate_revoked source={}:{}:{} ticket={} "
      "workGeneration={} stableOwnershipRevoked={} targetStillOwned={} "
      "inFlightOwnershipPreserved=true",
      ticket.source.epoch, ticket.source.sequence, ticket.source.timelineGeneration,
      ticket.identity.value, work->workGeneration, retirementRequested, targetStillOwned);
  return true;
}

RendererCompletionReconcileResult VulkanLibplaceboProducerBundle::ReconcileInternal(
    const VideoPictureIdentity& presentationSource,
    const VideoSourceLifetimeIdentity& currentLifetime,
    const GuiCompositionColorDomain& color,
    bool referenceWhiteIsSdr,
    bool alphaOpaque,
    CRenderManager* preparationAuthority,
    const VideoPresentationPreparationSnapshot* preparationSnapshot)
{
  if (m_revokedCompletedWork)
  {
    ReclaimTargets();
    if (m_targetPool && m_targetPool->Find(*m_revokedCompletedWork) != nullptr)
      return {RendererCompletionReconcileStatus::PENDING, 0, 1, 0};

    KODI_VULKAN_DIAGNOSTIC_LOGF(LOGINFO,
               "VULKAN-VIDEO-COMPLETION outcome=REVOKED_SOURCE_COMPLETED workGeneration={} "
               "publicationSuppressed=true targetReclaimed=true",
               m_revokedCompletedWork->workGeneration);
    ClearCompletedTransaction();
    return {RendererCompletionReconcileStatus::CONTAINED, 0, 0, 1};
  }

  if (!m_backend || !m_completionProvider || !m_slots || !m_targetPool || !m_executor || !m_work)
    return {RendererCompletionReconcileStatus::STALE_CONTEXT, 0, 0, 0};

  // Presentation may lag both producer completion and seek invalidation. Its
  // identity is diagnostic only; publication lifetime comes from the
  // independently transported RenderManager/decoder authority.
  const bool sourceLifetimeCurrent =
      currentLifetime.IsValid() && m_source &&
      currentLifetime.epoch == m_source->epoch &&
      currentLifetime.timelineGeneration == m_source->timelineGeneration;
  const auto renderedSource = m_source;
  bool published = false;
  bool preparationRetained = false;
  bool preparationRevoked = false;
  VulkanCompletedVideoTargetPublicationStatus publicationStatus{
      VulkanCompletedVideoTargetPublicationStatus::INVALID_CANDIDATE};
  const auto workTicket = m_workTicket;
  const auto* const currentTarget = m_work ? m_targetPool->Find(*m_work) : nullptr;
  KODI::UTILS::FlightVideoWorkIdentity traceIdentity{
      m_source ? m_source->epoch : 0,
      m_source ? m_source->sequence : 0,
      m_source ? m_source->timelineGeneration : 0,
      workTicket ? workTicket->identity.authorityGeneration : 0,
      workTicket ? workTicket->identity.value : 0,
      workTicket ? static_cast<uint64_t>(workTicket->handle.index) : 0,
      workTicket ? workTicket->handle.generation : 0,
      workTicket ? workTicket->rendererExecutionGeneration : 0,
      m_runtimeGeneration,
      m_backend->ExecutionContext().contextGeneration,
      currentTarget ? currentTarget->Descriptor().identity.targetGeneration : 0,
      m_work ? m_work->workGeneration : 0};
  const auto observer =
      [this, &presentationSource, &currentLifetime, &color, workTicket, referenceWhiteIsSdr,
       alphaOpaque, sourceLifetimeCurrent, renderedSource, preparationAuthority,
       preparationSnapshot, &published, &preparationRetained, &preparationRevoked,
       &publicationStatus](const RendererCompletionReservation& reservation,
                           LibplaceboRenderTargetResource& target, const TargetRenderUseRecord& use,
                           const RendererCompletionToken& completion)
  {
    if (reservation.key.kind != RendererCompletionWorkKind::RENDER || !m_completionProvider ||
        !m_work || !m_source || reservation.key.renderWork != *m_work)
      return;
    if (!sourceLifetimeCurrent || !renderedSource)
      return;
    const auto token = m_completionProvider->CompletionToken(reservation);
    if (!token)
      return;
    const auto* physical = GetVulkanLibplaceboRenderTargetPhysicalResource(target);
    if (!physical)
      return;
    VulkanCompletedVideoTargetCandidate candidate{
        *renderedSource,
        reservation.key.renderWork,
        use.content,
        m_backend->ExecutionContext(),
        target.Descriptor().identity.targetGeneration,
        physical->ImageGeneration(),
        *token,
        color,
        referenceWhiteIsSdr,
        alphaOpaque,
        m_signalEnvelope.IsStructurallyValid()
            ? m_signalEnvelope
            : KODI::VIDEO::LinearSignalEnvelope::Unknown(
                  color, target.Descriptor().identity.targetGeneration),
        m_signalEnvelopePolicy,
        workTicket};
    static_cast<void>(completion);
    if (preparationSnapshot)
    {
      if (!preparationAuthority ||
          !preparationAuthority->ValidateVideoPresentationPreparationSnapshot(
              *preparationSnapshot) ||
          preparationAuthority->GetVideoPresentationWorkTicketState(workTicket.value_or(
              KODI::VIDEO::VideoPresentationWorkTicket{})) !=
              KODI::VIDEO::VideoPresentationWorkTicketState::VALID)
      {
        preparationRevoked = true;
        publicationStatus = VulkanCompletedVideoTargetPublicationStatus::STALE_SOURCE;
      }
      else
      {
        publicationStatus = m_publication.RetainForPreparation(
            *m_targetPool, target, candidate, currentLifetime);
        preparationRetained =
            publicationStatus == VulkanCompletedVideoTargetPublicationStatus::SUCCESS ||
            publicationStatus == VulkanCompletedVideoTargetPublicationStatus::ALREADY_CURRENT;
      }
    }
    else
    {
      publicationStatus = m_publication.Publish(*m_targetPool, target, candidate, currentLifetime);
      published = publicationStatus == VulkanCompletedVideoTargetPublicationStatus::SUCCESS;
    }
    KODI_VULKAN_DIAGNOSTIC_LOG_CATEGORY(
        KODI::UTILS::VulkanDiagnosticCategory::COMPLETION, LOGDEBUG,
        "VULKAN-VIDEO-COMPLETION PUBLICATION_RESULT status={} published={} "
        "source={}:{}:{} presentationSource={}:{}:{} canonicalLifetime={}:{} "
        "sourceLifetimeCurrent={}",
        static_cast<int>(publicationStatus), published, renderedSource->epoch,
        renderedSource->sequence, renderedSource->timelineGeneration, presentationSource.epoch,
        presentationSource.sequence, presentationSource.timelineGeneration, currentLifetime.epoch,
        currentLifetime.timelineGeneration, sourceLifetimeCurrent);
    if (published && candidate.signalEnvelope.IsKnown() &&
        candidate.signalEnvelopePolicy.kind ==
            KODI::VIDEO::LinearSignalEnvelopePolicyKind::HDR10_YUV_PRE_PQ_CONTAINED &&
        KODI::UTILS::VulkanDiagnosticControl::ShouldLogCategory(
            KODI::UTILS::VulkanDiagnosticCategory::COLOR, LOGDEBUG) &&
        !g_hdr10ContainmentPublicationDiagnosticEmitted.test_and_set(std::memory_order_relaxed))
    {
      KODI_VULKAN_DIAGNOSTIC_LOG_CATEGORY(
          KODI::UTILS::VulkanDiagnosticCategory::COLOR, LOGDEBUG,
          "VULKAN-HDR10-CONTAINMENT phase=PUBLICATION source={}:{}:{} targetGeneration={} "
          "imageGeneration={} envelopeKnown={} minimum={} maximum={} publicationStatus={}",
          candidate.source.epoch, candidate.source.sequence, candidate.source.timelineGeneration,
          candidate.targetGeneration, candidate.imageGeneration, candidate.signalEnvelope.IsKnown(),
          candidate.signalEnvelope.minimumLinearComponent,
          candidate.signalEnvelope.maximumLinearComponent, static_cast<int>(publicationStatus));
    }
  };
  KODI::UTILS::FlightVideoSpan completionPollSpan{
      KODI::UTILS::FlightVideoStage::PRODUCER_COMPLETION_POLL, traceIdentity};
  const auto result = m_executor->MaintainCompletions(
      *m_backend, *m_completionProvider, *m_slots,
      [this](const RendererWorkIdentity& work) { return m_targetPool->Find(work); }, observer);
  completionPollSpan.SetResult(static_cast<uint16_t>(result.status));
  completionPollSpan.Finish();
  if (result.status == RendererCompletionReconcileStatus::PENDING && m_work && m_source)
  {
    ++m_pendingReconcileDiagnosticPolls;
    if (m_pendingReconcileDiagnosticPolls == 1 || m_pendingReconcileDiagnosticPolls % 120 == 0)
    {
      const auto* target = m_targetPool->Find(*m_work);
      const auto* physical = target ? GetVulkanLibplaceboRenderTargetPhysicalResource(*target)
                                    : nullptr;
      KODI_VULKAN_DIAGNOSTIC_LOGF(LOGINFO,
                 "VULKAN-VIDEO-COMPLETION RENDER_USE_PENDING polls={} source={}:{}:{} "
                 "rendererHandle={} renderSlot={}:{} workGeneration={} executionDomainGeneration={} "
                 "targetGeneration={} imageGeneration={} targetFound={} physicalTargetFound={}",
                 m_pendingReconcileDiagnosticPolls, m_source->epoch, m_source->sequence,
                 m_source->timelineGeneration,
                 m_work->resource.primaryHandle ? m_work->resource.primaryHandle->ToString()
                                                : "<none>",
                 m_work->slot.index, m_work->slot.generation, m_work->workGeneration,
                 m_executionDomain.generation,
                 target ? target->Descriptor().identity.targetGeneration : 0,
                 physical ? physical->ImageGeneration() : 0, target != nullptr,
                 physical != nullptr);
    }
  }
  if (result.status == RendererCompletionReconcileStatus::SUCCESS &&
      (published || preparationRetained))
  {
    // The exact work, target and source have already been transferred to the
    // immutable publication and the pool's STABLE entry.  Release only the
    // driver call state so the next transaction can obtain fresh identities;
    // the authorities remain the owners of completion and retirement.
    ClearCompletedTransaction();
    ReclaimTargets();
  }
  else if (result.status == RendererCompletionReconcileStatus::SUCCESS && !published &&
           !preparationRetained)
  {
    if (!sourceLifetimeCurrent || preparationRevoked)
    {
      const auto revokedWork = *m_work;
      if (!m_targetPool->RequestRelease(revokedWork))
      {
        KODI_VULKAN_DIAGNOSTIC_LOGF(LOGERROR,
                   "VULKAN-VIDEO-COMPLETION outcome=REVOKED_SOURCE_RELEASE_REJECTED "
                   "workGeneration={} publicationSuppressed=true",
                   revokedWork.workGeneration);
        return {RendererCompletionReconcileStatus::INVALID_RESULT, result.completed,
                result.pending, result.contained};
      }

      m_revokedCompletedWork = revokedWork;
      ReclaimTargets();
      const bool targetReclaimed = m_targetPool->Find(revokedWork) == nullptr;
      KODI_VULKAN_DIAGNOSTIC_LOGF(LOGINFO,
                 "VULKAN-VIDEO-COMPLETION outcome=REVOKED_SOURCE_COMPLETED "
                 "source={}:{}:{} presentationSource={}:{}:{} canonicalLifetime={}:{} "
                 "physicalCompletion=COMPLETE sourceLifetimeCurrent={} "
                 "workGeneration={} targetGeneration={} completionObserved=true "
                 "publicationSuppressed=true targetReleaseRequested=true targetReclaimed={}",
                 m_source ? m_source->epoch : 0, m_source ? m_source->sequence : 0,
                 m_source ? m_source->timelineGeneration : 0, presentationSource.epoch,
                 presentationSource.sequence, presentationSource.timelineGeneration,
                 currentLifetime.epoch, currentLifetime.timelineGeneration,
                 sourceLifetimeCurrent,
                 revokedWork.workGeneration,
                 m_targetReservation ? m_targetReservation->targetIdentity.targetGeneration : 0,
                 targetReclaimed);
      if (targetReclaimed)
      {
        ClearCompletedTransaction();
        return {RendererCompletionReconcileStatus::CONTAINED, result.completed,
                result.pending, result.contained + 1};
      }
      return {RendererCompletionReconcileStatus::PENDING, result.completed, 1,
              result.contained};
    }

    // Completion was observed, but the immutable publication contract did not
    // accept the candidate. Do not report SUCCESS: the caller must retain the
    // accepted transaction rather than admitting a second one as if ownership
    // had transferred.
    return {RendererCompletionReconcileStatus::INVALID_RESULT, result.completed, result.pending,
            result.contained};
  }
  return result;
}
} // namespace KODI::RENDERING::VULKAN
