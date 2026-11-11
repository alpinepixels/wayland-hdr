#include "VulkanRuntimeVideoGraph.h"
#include "cores/VideoPlayer/VideoRenderers/RenderManager.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/VulkanLibplaceboFrameImporter.h"
#include "utils/VulkanDiagnosticControl.h"

#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/SoftwareFrameImporter.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/VaapiDmaBufFrameImporter.h"
#if defined(HAVE_LIBVA)
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/VaapiDmaBufExportAdapter.h"
#endif
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/VulkanLibplaceboDmaBufImporter.h"
#include "utils/FlightRecorder.h"
#include "utils/log.h"

namespace
{
#if !defined(HAVE_LIBVA)
class CUnavailableVaapiImporter final
  : public KODI::VIDEO::LIBPLACEBO::ILibplaceboFrameImporter
{
public:
  KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImporterKind Kind() const override
  {
    return KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImporterKind::VAAPI;
  }

  KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImportAdmission CanImport(
      const KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImportRequest&) const override
  {
    return KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImportAdmission::UNSUPPORTED_SOURCE;
  }

  KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImportResult Import(
      const KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImportRequest&) override
  {
    KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImportResult result;
    result.status = KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::UNSUPPORTED_SOURCE_RESOURCE;
    return result;
  }

  KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus Retire(
      KODI::VIDEO::LIBPLACEBO::LibplaceboImportedResourceBundle&,
      const KODI::VIDEO::LIBPLACEBO::LibplaceboBackendSnapshot&) override
  {
    return KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::UNSUPPORTED_SOURCE_RESOURCE;
  }
};
#endif

const char* ProducerStatusName(
    KODI::RENDERING::VULKAN::VulkanLibplaceboProducerBundleStatus status) noexcept
{
  switch (status)
  {
    case KODI::RENDERING::VULKAN::VulkanLibplaceboProducerBundleStatus::SUCCESS: return "SUCCESS";
    case KODI::RENDERING::VULKAN::VulkanLibplaceboProducerBundleStatus::INVALID_DEVICE:
      return "INVALID_DEVICE";
    case KODI::RENDERING::VULKAN::VulkanLibplaceboProducerBundleStatus::BACKEND_FAILED:
      return "BACKEND_FAILED";
    case KODI::RENDERING::VULKAN::VulkanLibplaceboProducerBundleStatus::COMPLETION_FAILED:
      return "COMPLETION_FAILED";
    case KODI::RENDERING::VULKAN::VulkanLibplaceboProducerBundleStatus::TARGET_FAILED:
      return "TARGET_FAILED";
    case KODI::RENDERING::VULKAN::VulkanLibplaceboProducerBundleStatus::EXECUTION_FAILED:
      return "EXECUTION_FAILED";
    case KODI::RENDERING::VULKAN::VulkanLibplaceboProducerBundleStatus::CORE_FAILED:
      return "CORE_FAILED";
  }
  return "UNKNOWN";
}

const char* LayoutKindName(KODI::VIDEO::VideoSourceLayoutKind kind) noexcept
{
  using enum KODI::VIDEO::VideoSourceLayoutKind;
  switch (kind)
  {
    case UNKNOWN: return "UNKNOWN";
    case SOFTWARE_PLANES: return "SOFTWARE_PLANES";
    case HARDWARE_PLANES: return "HARDWARE_PLANES";
    case PLATFORM_OPAQUE: return "PLATFORM_OPAQUE";
  }
  return "UNKNOWN";
}

const char* ImporterKindName(
    KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImporterKind kind) noexcept
{
  using enum KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImporterKind;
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

KODI::VIDEO::GuiCompositionColorDomain ResolveCompositionColor(
    const KODI::VIDEO::VideoColorRenderRequest& request) noexcept
{
  using namespace KODI::VIDEO;
  switch (request.desiredOutput.encoding)
  {
    case OutputEncoding::SDR_BT709:
      if (request.desiredOutput.mode == VideoOutputMode::SDR)
        return {GuiColorModel::RGB, GuiColorPrimaries::BT709, GuiColorTransfer::LINEAR,
                GuiColorDomainQualification::QUALIFIED};
      break;
    case OutputEncoding::PQ_BT2020:
      if (request.desiredOutput.mode == VideoOutputMode::HDR_PQ)
        return {GuiColorModel::RGB, GuiColorPrimaries::BT2020, GuiColorTransfer::LINEAR,
                GuiColorDomainQualification::QUALIFIED};
      break;
    case OutputEncoding::HLG_BT2020:
      if (request.desiredOutput.mode == VideoOutputMode::HDR_HLG)
        return {GuiColorModel::RGB, GuiColorPrimaries::BT2020, GuiColorTransfer::LINEAR,
                GuiColorDomainQualification::QUALIFIED};
      break;
    case OutputEncoding::NATIVE_DOLBY_VISION:
    case OutputEncoding::INVALID:
      break;
  }
  return KODI::VIDEO::GuiCompositionColorDomain::Unknown();
}

class VulkanRuntimeVideoContextObserver final
  : public KODI::RENDERING::IGraphicsExecutionContextObserver
{
public:
  explicit VulkanRuntimeVideoContextObserver(
      KODI::RENDERING::GraphicsExecutionContextIdentity identity)
    : m_identity(identity)
  {
  }

  [[nodiscard]] KODI::RENDERING::GraphicsExecutionContextObservation Observe() const override
  {
    return {m_identity, m_identity.IsValid()};
  }

private:
  KODI::RENDERING::GraphicsExecutionContextIdentity m_identity;
};
} // namespace

namespace KODI::RENDERING::VULKAN
{
KODI::VIDEO::LIBPLACEBO::ILibplaceboFrameImporter* VulkanRuntimeVideoGraph::ImporterFor(
    const VideoPicture& picture) noexcept
{
  const auto route = KODI::VIDEO::LIBPLACEBO::ResolveLibplaceboPrimaryFrameRoute(
      picture.sourceColorState.layout.kind, picture.vulkanDecodedPicture != nullptr);
  if (!route)
    return nullptr;
  switch (*route)
  {
    case KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImporterKind::SOFTWARE:
      return m_softwareImporter.get();
    case KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImporterKind::VAAPI:
      return m_vaapiImporter.get();
    case KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImporterKind::VULKAN_FRAME:
      return m_vulkanImporter.get();
    case KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImporterKind::UNKNOWN:
    case KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImporterKind::EXTERNAL_IMAGE:
      return nullptr;
  }
  return nullptr;
}

KODI::VIDEO::LIBPLACEBO::LibplaceboRenderResult VulkanRuntimeVideoGraph::Submit(
    const VideoPicture& picture,
    const KODI::VIDEO::QualifiedVideoExecution& execution,
    KODI::VIDEO::LIBPLACEBO::RendererFieldRealizationIdentity field,
    const KODI::VIDEO::VideoColorRenderRequest& color,
    uint32_t width,
    uint32_t height) noexcept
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
      m_runtimeGeneration,
      m_identity.contextGeneration,
      0,
      0};
  KODI::UTILS::FlightVideoSpan admissionSpan{
      KODI::UTILS::FlightVideoStage::GRAPH_ADMISSION, traceIdentity};
  if (!m_acceptingNewWork.load(std::memory_order_acquire))
  {
    KODI_VULKAN_DIAGNOSTIC_LOGF(LOGINFO, "VULKAN-VIDEO-SUBMIT stage=GRAPH_ADMISSION acceptingNewWork=false "
                         "status=RETRY_LATER");
    KODI::VIDEO::LIBPLACEBO::LibplaceboRenderResult result;
    result.status = KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::RETRY_LATER;
    return result;
  }

  const bool hasVulkanCarrier = picture.vulkanDecodedPicture != nullptr;
  const auto route = KODI::VIDEO::LIBPLACEBO::ResolveLibplaceboPrimaryFrameRoute(
      picture.sourceColorState.layout.kind, hasVulkanCarrier);
  const bool vulkanRuntimeActive =
      m_runtimeValid && m_runtimeValid->load(std::memory_order_acquire) && m_foundation &&
      m_foundation->HasDevice() && m_producer && m_vulkanImporter &&
      m_producer->Backend().Snapshot().IsReady() &&
      m_producer->Backend().Snapshot().executionContext == m_identity;
  KODI_VULKAN_DIAGNOSTIC_LOGF(
      LOGINFO,
      "VD5-GRAPH-ROUTE carrier={} layout={} route={} runtimeActive={} frame={}:{}:{}",
      hasVulkanCarrier, LayoutKindName(picture.sourceColorState.layout.kind),
      route ? ImporterKindName(*route) : "UNSUPPORTED", vulkanRuntimeActive,
      picture.identity.epoch, picture.identity.sequence, picture.identity.timelineGeneration);
  if (hasVulkanCarrier &&
      route != KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImporterKind::VULKAN_FRAME)
  {
    KODI_VULKAN_DIAGNOSTIC_LOGF(
        LOGINFO,
        "VD5-GRAPH-ROUTE-FAIL reason=vulkan_carrier_did_not_select_vulkan_frame "
        "frame={}:{}:{}",
        picture.identity.epoch, picture.identity.sequence, picture.identity.timelineGeneration);
  }
  if (!IsImportRouteRuntimeEligible(route, vulkanRuntimeActive))
  {
    KODI_VULKAN_DIAGNOSTIC_LOGF(
        LOGWARNING,
        "VULKAN-VIDEO-SUBMIT stage=IMPORTER_ROUTE status=UNSUPPORTED_SOURCE_RESOURCE "
        "vulkanCarrier={} nativeVulkanRuntimeActive={} route={}",
        hasVulkanCarrier, vulkanRuntimeActive, route ? static_cast<int>(*route) : -1);
    KODI::VIDEO::LIBPLACEBO::LibplaceboRenderResult result;
    result.status = KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::UNSUPPORTED_SOURCE_RESOURCE;
    return result;
  }
  if (AttachmentState() != VulkanVideoGraphAttachmentState::ACTIVE)
  {
    KODI_VULKAN_DIAGNOSTIC_LOGF(LOGINFO,
               "VULKAN-VIDEO-SUBMIT stage=GRAPH_ADMISSION attachmentState={} status=RETRY_LATER",
               static_cast<int>(AttachmentState()));
    KODI::VIDEO::LIBPLACEBO::LibplaceboRenderResult result;
    result.status = KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::RETRY_LATER;
    return result;
  }
  if (!m_producer || m_pendingSubmission || m_producer->HasActiveTransaction())
  {
    KODI_VULKAN_DIAGNOSTIC_LOGF(LOGINFO,
               "VULKAN-VIDEO-SUBMIT stage=GRAPH_ADMISSION acceptingNewWork=true status=RETRY_LATER "
               "reason=ACTIVE_TRANSACTION");
    KODI::VIDEO::LIBPLACEBO::LibplaceboRenderResult result;
    result.status = KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::RETRY_LATER;
    return result;
  }
  auto* importer = ImporterFor(picture);
  const bool softwareImporterPresent = m_softwareImporter != nullptr;
  const bool hardwareImporterPresent = m_vaapiImporter != nullptr;
  KODI_VULKAN_DIAGNOSTIC_LOGF(LOGINFO,
             "VULKAN-VIDEO-SUBMIT stage=GRAPH_ADMISSION acceptingNewWork=true");
  KODI_VULKAN_DIAGNOSTIC_LOGF(LOGINFO,
             "VULKAN-VIDEO-SUBMIT stage=IMPORTER_ROUTE sourceLayout={} importerPresent={} "
             "importerKind={} importerKindNumeric={} softwareImporterPresent={} "
             "hardwareImporterPresent={}",
             LayoutKindName(picture.sourceColorState.layout.kind), importer != nullptr,
             importer ? ImporterKindName(importer->Kind()) : "UNKNOWN",
             importer ? static_cast<int>(importer->Kind()) : -1, softwareImporterPresent,
             hardwareImporterPresent);
  if (importer == nullptr)
  {
    KODI_VULKAN_DIAGNOSTIC_LOGF(LOGINFO,
               "VULKAN-VIDEO-SUBMIT stage=IMPORTER_ROUTE status=UNSUPPORTED_SOURCE_RESOURCE "
               "reason=no_importer");
    KODI::VIDEO::LIBPLACEBO::LibplaceboRenderResult result;
    result.status = KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::UNSUPPORTED_SOURCE_RESOURCE;
    return result;
  }
  KODI_VULKAN_DIAGNOSTIC_LOGF(LOGINFO, "VULKAN-VIDEO-SUBMIT stage=ENTER_EXECUTE_PRODUCTION");
  admissionSpan.SetResult(1);
  admissionSpan.Finish();
  KODI::UTILS::FlightVideoSpan producerSpan{
      KODI::UTILS::FlightVideoStage::PRODUCER_EXECUTE_PRODUCTION, traceIdentity};
  auto result = m_producer->ExecuteProduction(picture, execution, field, color, *importer, width,
                                              height, m_runtimeGeneration, m_softwareImporter.get());
  producerSpan.SetResult(static_cast<uint16_t>(result.status));
  producerSpan.Finish();
  if (result.status == KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::SUCCESS)
  {
    SetPublicationSourceAuthority(picture.identity);
    m_pendingSubmission = PendingSubmission{picture.identity, *execution.Handle(),
                                            ResolveCompositionColor(color)};
  }
  return result;
}

KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileResult
VulkanRuntimeVideoGraph::ReconcilePendingSubmission() noexcept
{
  if (!m_producer)
    return {KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatus::STALE_CONTEXT, 0, 0, 0};

  // Published T reads are independent of whether another producer submission is pending.
  // Progress their exact completion records on every normal owner pass; otherwise the final
  // consumer of a source can remain retained indefinitely after its completion is signalled.
  m_producer->ProgressReadCompletions();
  if (!m_pendingSubmission)
    return {KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatus::STALE_CONTEXT, 0, 0, 0};

  const auto pending = *m_pendingSubmission;
  // Keep the authority snapshot serialized with the actual completion and
  // publication decision. A setter racing after a copied snapshot must not
  // leave this reconciliation authorized by an obsolete lifetime.
  std::unique_lock lifetimeLock(m_sourceLifetimeMutex);
  std::optional<::VideoSourceLifetimeIdentity> canonicalLifetime;
  canonicalLifetime = m_canonicalSourceLifetimeAuthority;
  const uint64_t canonicalAuthorityGeneration = m_canonicalSourceLifetimeAuthorityGeneration;
  KODI_VULKAN_DIAGNOSTIC_LOGF(LOGINFO,
             "VULKAN-VIDEO-COMPLETION RECONCILE_ENTER source={}:{}:{} "
             "presentationSource={}:{}:{} presentationSourcePresent={} "
             "canonicalLifetime={}:{} canonicalLifetimePresent={} "
             "canonicalAuthorityGeneration={} handle={} "
             "owner=runtime_graph",
             pending.identity.epoch, pending.identity.sequence,
             pending.identity.timelineGeneration,
             m_publicationSourceAuthority ? m_publicationSourceAuthority->epoch : 0,
             m_publicationSourceAuthority ? m_publicationSourceAuthority->sequence : 0,
             m_publicationSourceAuthority ? m_publicationSourceAuthority->timelineGeneration : 0,
             m_publicationSourceAuthority.has_value(),
             canonicalLifetime ? canonicalLifetime->epoch : 0,
             canonicalLifetime ? canonicalLifetime->timelineGeneration : 0,
             canonicalLifetime.has_value(), canonicalAuthorityGeneration,
             pending.handle.ToString());
  const auto currentSource = m_publicationSourceAuthority.value_or(::VideoPictureIdentity{});
  const auto currentLifetime = canonicalLifetime.value_or(::VideoSourceLifetimeIdentity{});
  KODI::UTILS::FlightVideoSpan reconcileSpan{
      KODI::UTILS::FlightVideoStage::GRAPH_COMPLETION_RECONCILE,
      m_producer->CurrentFlightIdentity()};
  const auto result = m_producer->Reconcile(currentSource, currentLifetime, pending.color);
  reconcileSpan.SetResult(static_cast<uint16_t>(result.status));
  reconcileSpan.Finish();
  KODI_VULKAN_DIAGNOSTIC_LOGF(LOGINFO,
             "VULKAN-VIDEO-COMPLETION RECONCILE_RESULT source={}:{}:{} "
             "canonicalLifetime={}:{} canonicalAuthorityGeneration={} status={} pending={} "
             "completed={} contained={} owner=runtime_graph",
             pending.identity.epoch, pending.identity.sequence,
             pending.identity.timelineGeneration, currentLifetime.epoch,
             currentLifetime.timelineGeneration, canonicalAuthorityGeneration,
             KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatusName(result.status),
             result.pending, result.completed, result.contained);
  if (result.status == KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatus::SUCCESS ||
      result.status == KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatus::CONTAINED)
  {
    m_pendingSubmission.reset();
    KODI_VULKAN_DIAGNOSTIC_LOGF(LOGINFO,
               "VULKAN-VIDEO-COMPLETION TRANSACTION_RELEASED source={}:{}:{} "
               "owner=runtime_graph",
               pending.identity.epoch, pending.identity.sequence,
               pending.identity.timelineGeneration);
  }
  return result;
}

KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileResult
VulkanRuntimeVideoGraph::ReconcilePendingSubmissionForPreparation(
    CRenderManager& renderManager,
    const KODI::VIDEO::VideoPresentationPreparationSnapshot& snapshot) noexcept
{
  using KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileResult;
  using KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatus;
  using KODI::VIDEO::VideoPresentationWorkTicketState;
  if (!m_producer || !snapshot.IsValid() || !m_runtimeValid ||
      !m_runtimeValid->load(std::memory_order_acquire) ||
      AttachmentState() != VulkanVideoGraphAttachmentState::ACTIVE || !IsAcceptingNewWork())
    return {RendererCompletionReconcileStatus::STALE_IDENTITY, 0, 0, 0};

  const auto pending = m_pendingSubmission;
  const auto& producerTicket = m_producer->PendingWorkTicket();
  const auto current = renderManager.GetVideoPresentationInfo();
  if (current.valid == false || current.current == false ||
      current.identity == snapshot.workTicket.source ||
      renderManager.GetVideoPresentationWorkTicketState(snapshot.workTicket) !=
          VideoPresentationWorkTicketState::VALID ||
      !renderManager.ValidateVideoPresentationPreparationSnapshot(snapshot))
    return {RendererCompletionReconcileStatus::STALE_IDENTITY, 0, 0, 0};

  if (pending)
  {
    if (!producerTicket || *producerTicket != snapshot.workTicket ||
        pending->identity != snapshot.workTicket.source ||
        pending->handle != snapshot.workTicket.handle)
      return {RendererCompletionReconcileStatus::STALE_IDENTITY, 0, 0, 0};
  }
  else if (!m_producer->HasPreparedCandidate(snapshot.workTicket))
    return {RendererCompletionReconcileStatus::STALE_IDENTITY, 0, 0, 0};

  std::optional<::VideoSourceLifetimeIdentity> canonicalLifetime;
  uint64_t canonicalGeneration{};
  {
    std::lock_guard lifetimeLock(m_sourceLifetimeMutex);
    canonicalLifetime = m_canonicalSourceLifetimeAuthority;
    canonicalGeneration = m_canonicalSourceLifetimeAuthorityGeneration;
  }
  if (!canonicalLifetime || !canonicalLifetime->IsValid() ||
      canonicalLifetime->epoch != snapshot.workTicket.source.epoch ||
      canonicalLifetime->timelineGeneration != snapshot.workTicket.timelineGeneration)
    return {RendererCompletionReconcileStatus::STALE_IDENTITY, 0, 0, 0};

  if (!pending)
  {
    const auto read = RetainPreparedRead(renderManager, snapshot);
    if (read == VulkanCompletedVideoTargetReadStatus::STALE_SOURCE)
      static_cast<void>(RevokePreparedCandidate(snapshot.workTicket));
    bool lifetimeStillCurrent{};
    {
      std::lock_guard lifetimeLock(m_sourceLifetimeMutex);
      lifetimeStillCurrent =
          canonicalGeneration == m_canonicalSourceLifetimeAuthorityGeneration &&
          canonicalLifetime == m_canonicalSourceLifetimeAuthority;
    }
    if (!lifetimeStillCurrent)
    {
      static_cast<void>(RevokePreparedCandidate(snapshot.workTicket));
      return {RendererCompletionReconcileStatus::STALE_IDENTITY, 0, 0, 0};
    }
    return read == VulkanCompletedVideoTargetReadStatus::ACQUIRED
               ? RendererCompletionReconcileResult{RendererCompletionReconcileStatus::SUCCESS, 0,
                                                   0, 0}
               : RendererCompletionReconcileResult{RendererCompletionReconcileStatus::PENDING, 0,
                                                   1, 0};
  }

  KODI::UTILS::FlightVideoSpan reconcileSpan{
      KODI::UTILS::FlightVideoStage::GRAPH_COMPLETION_RECONCILE,
      m_producer->CurrentFlightIdentity()};
  const auto result = m_producer->ReconcileForPreparation(
      renderManager, snapshot, current.identity, pending->color);
  reconcileSpan.SetResult(static_cast<uint16_t>(result.status));
  reconcileSpan.Finish();
  if (result.status == RendererCompletionReconcileStatus::SUCCESS ||
      result.status == RendererCompletionReconcileStatus::CONTAINED)
    m_pendingSubmission.reset();
  if (result.status == RendererCompletionReconcileStatus::SUCCESS)
  {
    const auto read = RetainPreparedRead(renderManager, snapshot);
    if (read != VulkanCompletedVideoTargetReadStatus::ACQUIRED)
    {
      if (read == VulkanCompletedVideoTargetReadStatus::STALE_SOURCE)
        static_cast<void>(RevokePreparedCandidate(snapshot.workTicket));
      return {read == VulkanCompletedVideoTargetReadStatus::PENDING
                  ? RendererCompletionReconcileStatus::PENDING
                  : RendererCompletionReconcileStatus::STALE_IDENTITY,
              result.completed, 1, result.contained};
    }
  }
  bool lifetimeStillCurrent{};
  {
    std::lock_guard lifetimeLock(m_sourceLifetimeMutex);
    lifetimeStillCurrent =
        canonicalGeneration == m_canonicalSourceLifetimeAuthorityGeneration &&
        canonicalLifetime == m_canonicalSourceLifetimeAuthority;
  }
  if (!lifetimeStillCurrent)
  {
    static_cast<void>(RevokePreparedCandidate(snapshot.workTicket));
    return {RendererCompletionReconcileStatus::STALE_IDENTITY, result.completed,
            result.pending, result.contained};
  }
  KODI_VULKAN_DIAGNOSTIC_LOG_CATEGORY(
      KODI::UTILS::VulkanDiagnosticCategory::VIDEO,
      result.status == RendererCompletionReconcileStatus::SUCCESS ? LOGINFO : LOGDEBUG,
      "VULKAN-VIDEO-PREPARATION queued_completion source={}:{}:{} ticket={} current={}:{}:{} "
      "result={} completed={} pending={} contained={} currentPublicationUnchanged=true",
      snapshot.workTicket.source.epoch, snapshot.workTicket.source.sequence,
      snapshot.workTicket.timelineGeneration, snapshot.workTicket.identity.value,
      current.identity.epoch, current.identity.sequence, current.identity.timelineGeneration,
      KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatusName(result.status),
      result.completed, result.pending, result.contained);
  return result;
}

VulkanCompletedVideoTargetReadStatus VulkanRuntimeVideoGraph::AcquirePreparationRead(
    CRenderManager& renderManager,
    const KODI::VIDEO::VideoPresentationPreparationSnapshot& snapshot,
    VulkanCompletedVideoTargetPreparationReadLease& lease) noexcept
{
  lease = {};
  if (!m_producer || !m_runtimeValid || !m_runtimeValid->load(std::memory_order_acquire) ||
      AttachmentState() != VulkanVideoGraphAttachmentState::ACTIVE || !IsAcceptingNewWork() ||
      !snapshot.IsValid() ||
      renderManager.GetVideoPresentationWorkTicketState(snapshot.workTicket) !=
          KODI::VIDEO::VideoPresentationWorkTicketState::VALID ||
      !renderManager.ValidateVideoPresentationPreparationSnapshot(snapshot))
    return VulkanCompletedVideoTargetReadStatus::STALE_SOURCE;
  return m_producer->AcquirePreparationRead(renderManager, snapshot, lease);
}

VulkanCompletedVideoTargetReadStatus VulkanRuntimeVideoGraph::RetainPreparedRead(
    CRenderManager& renderManager,
    const KODI::VIDEO::VideoPresentationPreparationSnapshot& snapshot) noexcept
{
  if (!snapshot.IsValid() ||
      renderManager.GetVideoPresentationWorkTicketState(snapshot.workTicket) !=
          KODI::VIDEO::VideoPresentationWorkTicketState::VALID ||
      !renderManager.ValidateVideoPresentationPreparationSnapshot(snapshot))
    return VulkanCompletedVideoTargetReadStatus::STALE_SOURCE;
  if (m_preparationRead && m_preparationRead->IsValid())
    return m_preparationRead->WorkTicket() == snapshot.workTicket
               ? VulkanCompletedVideoTargetReadStatus::ACQUIRED
               : VulkanCompletedVideoTargetReadStatus::STALE_SOURCE;
  VulkanCompletedVideoTargetPreparationReadLease lease;
  const auto status = AcquirePreparationRead(renderManager, snapshot, lease);
  if (status == VulkanCompletedVideoTargetReadStatus::ACQUIRED)
    m_preparationRead.emplace(std::move(lease));
  return status;
}

std::optional<VulkanCompletedVideoTargetPreparationReadLease>
VulkanRuntimeVideoGraph::TakePreparedRead(
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket) noexcept
{
  if (!m_preparationRead || !m_preparationRead->IsValid() ||
      m_preparationRead->WorkTicket() != ticket)
    return std::nullopt;
  auto lease = std::move(*m_preparationRead);
  m_preparationRead.reset();
  return lease;
}

void VulkanRuntimeVideoGraph::ProgressPreparedRead(CRenderManager& renderManager) noexcept
{
  if (!m_preparationRead || !m_preparationRead->IsValid())
  {
    m_preparationRead.reset();
    return;
  }
  const auto& snapshot = m_preparationRead->PreparationSnapshot();
  if (renderManager.GetVideoPresentationWorkTicketState(snapshot.workTicket) ==
          KODI::VIDEO::VideoPresentationWorkTicketState::VALID &&
      renderManager.ValidateVideoPresentationPreparationSnapshot(snapshot))
    return;

  const auto source = snapshot.workTicket.source;
  const auto workTicket = snapshot.workTicket;
  const auto ticket = workTicket.identity.value;
  const auto release = m_preparationRead->ReleaseUnconsumed();
  if (release == VulkanCompletedVideoTargetReadStatus::ACQUIRED)
    m_preparationRead.reset();
  const bool candidateRevoked = release == VulkanCompletedVideoTargetReadStatus::ACQUIRED &&
                                RevokePreparedCandidate(workTicket);
  KODI_VULKAN_DIAGNOSTIC_LOG_CATEGORY(
      KODI::UTILS::VulkanDiagnosticCategory::VIDEO,
      candidateRevoked ? LOGDEBUG : LOGWARNING,
      "VULKAN-VIDEO-PREPARATION queued_read_revoked source={}:{}:{} ticket={} "
      "result={} candidateRetired={} targetRetainedByOtherOwners={}",
      source.epoch, source.sequence, source.timelineGeneration, ticket,
      static_cast<int>(release), candidateRevoked,
      !candidateRevoked);
}

bool VulkanRuntimeVideoGraph::RevokePreparedCandidate(
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket) noexcept
{
  if (!m_producer)
    return false;
  if (m_preparationRead && m_preparationRead->WorkTicket() == ticket)
  {
    const auto released = m_preparationRead->ReleaseUnconsumed();
    if (released != VulkanCompletedVideoTargetReadStatus::ACQUIRED)
      return false;
    m_preparationRead.reset();
  }
  return m_producer->RevokePreparedCandidate(ticket);
}

VulkanCompletedVideoTargetPublicationStatus VulkanRuntimeVideoGraph::AdoptPrepared(
    CRenderManager& renderManager,
    const KODI::VIDEO::VideoPresentationPreparationSnapshot& snapshot) noexcept
{
  const auto current = renderManager.GetVideoPresentationInfo();
  if (!m_producer || !m_runtimeValid || !m_runtimeValid->load(std::memory_order_acquire) ||
      AttachmentState() != VulkanVideoGraphAttachmentState::ACTIVE || !current.valid ||
      !current.current ||
      current.identity != snapshot.workTicket.source || !current.workTicket ||
      *current.workTicket != snapshot.workTicket ||
      renderManager.GetVideoPresentationWorkTicketState(snapshot.workTicket) !=
          KODI::VIDEO::VideoPresentationWorkTicketState::VALID ||
      !renderManager.ValidateVideoPresentationPreparationSnapshot(snapshot))
    return VulkanCompletedVideoTargetPublicationStatus::STALE_SOURCE;
  const auto adopted = m_producer->AdoptPrepared(renderManager, snapshot);
  if (adopted == VulkanCompletedVideoTargetPublicationStatus::SUCCESS && m_preparationRead &&
      m_preparationRead->WorkTicket() == snapshot.workTicket)
  {
    const auto released = m_preparationRead->ReleaseUnconsumed();
    if (released == VulkanCompletedVideoTargetReadStatus::ACQUIRED)
      m_preparationRead.reset();
    else
      KODI_VULKAN_DIAGNOSTIC_LOG_CATEGORY(
          KODI::UTILS::VulkanDiagnosticCategory::VIDEO,
          LOGWARNING,
          "VULKAN-VIDEO-PREPARATION selected_read_release_pending source={}:{}:{} ticket={} "
          "status={}",
          snapshot.workTicket.source.epoch, snapshot.workTicket.source.sequence,
          snapshot.workTicket.source.timelineGeneration,
          snapshot.workTicket.identity.value, static_cast<int>(released));
  }
  return adopted;
}

RendererRetirementNotificationStatus VulkanRuntimeVideoGraph::RetireFrame(
    const RenderFrameHandle& handle, RendererRetirementReason reason)
{
  if (!m_producer || !m_runtimeValid || !m_runtimeValid->load(std::memory_order_acquire))
    return RendererRetirementNotificationStatus::CONTEXT_UNAVAILABLE;
  return m_producer->RetireRendererFrame(handle, reason);
}

RendererReleaseStatus VulkanRuntimeVideoGraph::TryReleaseBuffer(const RenderFrameHandle& handle)
{
  if (!m_producer || !m_runtimeValid || !m_runtimeValid->load(std::memory_order_acquire))
    return RendererReleaseStatus::SYNC_ERROR;
  if (!m_softwareImporter || !m_vaapiImporter)
    return RendererReleaseStatus::BACKEND_ERROR;
  return m_producer->ReleaseRendererFrame(handle, *m_softwareImporter, *m_vaapiImporter,
                                          m_vulkanImporter.get());
}

std::pair<VulkanRuntimeVideoGraphStatus, std::unique_ptr<VulkanRuntimeVideoGraph>>
VulkanRuntimeVideoGraph::Create(const VulkanRuntimeVideoGraphInput& input)
{
  if (input.outputPolicy && !input.outputPolicy->IsValid())
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
              "VULKAN-VIDEO-PREPARE phase=VIDEO_GRAPH_CREATE status=INVALID_INPUT "
              "reason=OUTPUT_POLICY_INVALID");
    return {VulkanRuntimeVideoGraphStatus::INVALID_INPUT, nullptr};
  }
  if (!input.foundation.HasDevice() || input.foundation.Device().Get() == VK_NULL_HANDLE)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
              "VULKAN-VIDEO-PREPARE phase=VIDEO_GRAPH_CREATE status=INVALID_INPUT "
              "reason=FOUNDATION_DEVICE_UNAVAILABLE");
    return {VulkanRuntimeVideoGraphStatus::INVALID_INPUT, nullptr};
  }

  auto request = input.request;
  request.device = &input.foundation.Device();
  request.completion = &input.foundation.Completion();
  auto result = VulkanLibplaceboProducerBundle::Create(request);
  if (!result.Succeeded())
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
              "VULKAN-VIDEO-PREPARE phase=PRODUCER_CREATE status={} diagnostic={}",
              ProducerStatusName(result.status), result.diagnostic);
    return {VulkanRuntimeVideoGraphStatus::PRODUCER_FAILED, nullptr};
  }

  const auto identity = input.foundation.Device().ExecutionContext();
  auto contextObserver = std::make_unique<VulkanRuntimeVideoContextObserver>(identity);
  auto softwareImporter = std::make_unique<KODI::VIDEO::LIBPLACEBO::CSoftwareFrameImporter>(2);
  const auto backend = result.bundle->Backend().Snapshot();
#if defined(HAVE_LIBVA)
  auto vaapiExporter = std::make_unique<KODI::VIDEO::LIBPLACEBO::CVaapiDmaBufExportAdapter>();
  auto vaapiImporter = std::make_unique<KODI::VIDEO::LIBPLACEBO::CVaapiDmaBufFrameImporter>(
      result.bundle->Backend(), result.bundle->Backend(), *vaapiExporter,
      std::make_unique<KODI::VIDEO::LIBPLACEBO::CVulkanLibplaceboDmaBufImporter>(
          backend.gpu, identity, result.bundle->Backend().DeviceDomain(),
          backend.capabilities.dmaBufTextureImport),
      *contextObserver);
#else
  auto vaapiImporter = std::make_unique<CUnavailableVaapiImporter>();
#endif
  auto vulkanImporter = std::make_unique<KODI::VIDEO::LIBPLACEBO::CVulkanLibplaceboFrameImporter>(
      result.bundle->Backend(), backend.gpu, identity);

#if defined(HAVE_LIBVA)
  return {VulkanRuntimeVideoGraphStatus::SUCCESS,
          std::unique_ptr<VulkanRuntimeVideoGraph>(new VulkanRuntimeVideoGraph(
              input.foundation, std::move(result.bundle), std::move(contextObserver),
              std::move(softwareImporter), std::move(vaapiImporter), std::move(vulkanImporter),
              std::move(vaapiExporter), identity, input.runtimeGeneration, input.outputPolicy))};
#else
  return {VulkanRuntimeVideoGraphStatus::SUCCESS,
          std::unique_ptr<VulkanRuntimeVideoGraph>(new VulkanRuntimeVideoGraph(
              input.foundation, std::move(result.bundle), std::move(contextObserver),
              std::move(softwareImporter), std::move(vaapiImporter), std::move(vulkanImporter),
              identity, input.runtimeGeneration, input.outputPolicy))};
#endif
}
} // namespace KODI::RENDERING::VULKAN
