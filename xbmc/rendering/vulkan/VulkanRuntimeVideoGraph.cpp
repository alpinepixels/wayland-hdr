#include "VulkanRuntimeVideoGraph.h"

#include "ServiceBroker.h"
#include "application/AppInboundProtocol.h"

#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h"
#include "cores/VideoPlayer/SecondaryVideoContributor.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboTargetFrameBuilder.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/SoftwareFrameImporter.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/VaapiDmaBufFrameImporter.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/VulkanLibplaceboFrameImporter.h"
#include "cores/VideoPlayer/VideoRenderers/RenderManager.h"
#include "utils/VideoDiagnosticControl.h"
#if defined(HAVE_LIBVA)
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/VaapiDmaBufExportAdapter.h"
#endif
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/VulkanLibplaceboDmaBufImporter.h"
#include "utils/FlightRecorder.h"
#include "utils/log.h"

#include <cmath>
#include <limits>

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
std::optional<KODI::VIDEO::TargetPixelBounds> ResolveVulkanJoinedVideoRectangle(
    const KODI::VIDEO::VideoPresentationGeometryPublication& publication,
    KODI::VIDEO::PixelExtent outputExtent,
    bool allowPartialCanvas) noexcept
{
  using namespace KODI::VIDEO;
  if (!publication.IsStructurallyValid() || !outputExtent.IsValid() ||
      outputExtent.width > static_cast<uint32_t>(std::numeric_limits<int>::max()) ||
      outputExtent.height > static_cast<uint32_t>(std::numeric_limits<int>::max()))
    return std::nullopt;
  const auto source = ExpectedCompositionResourceExtent(publication.source);
  const auto& layout = publication.source.layout;
  const auto& semantic = publication.semantic;
  const auto mapped = MapViewRectToTarget(semantic.destination, semantic.view, outputExtent);
  if (!source.IsValid() || layout.cropLeft || layout.cropTop || layout.cropRight ||
      layout.cropBottom || semantic.rotation != VideoQuarterTurn::DEG_0 ||
      semantic.warp != VideoSpatialWarp::LINEAR ||
      semantic.source != VisibleSourceRectF{0, 0, static_cast<double>(source.width),
                                           static_cast<double>(source.height)} ||
      !mapped || mapped->x1 < 0 || mapped->y1 < 0 ||
      mapped->x2 > outputExtent.width || mapped->y2 > outputExtent.height)
    return std::nullopt;
  if (!allowPartialCanvas &&
      *mapped != TargetRectF{0, 0, static_cast<double>(outputExtent.width),
                             static_cast<double>(outputExtent.height)})
    return std::nullopt;
  // Pixel-center coverage for the rasterized output. Never rederive this from
  // the libplacebo source dimensions or the GUI dimensions at a later stage.
  const auto edge = [](double value) { return static_cast<uint32_t>(std::ceil(value - 0.5)); };
  const TargetPixelBounds rectangle{edge(mapped->x1), edge(mapped->y1),
                                     edge(mapped->x2), edge(mapped->y2)};
  if (rectangle.left >= rectangle.right || rectangle.top >= rectangle.bottom)
    return std::nullopt;
  return rectangle;
}

VulkanRuntimeVideoGraph::OperationClaimStatus
VulkanRuntimeVideoGraph::TryAcquireOperationClaim(OperationClaim& claim) noexcept
{
  if (claim)
    return OperationClaimStatus::BUSY;
  if (!m_operationOrder.TryAcquire())
    return OperationClaimStatus::BUSY;
  claim = OperationClaim{this};
  return OperationClaimStatus::ACQUIRED;
}

void VulkanRuntimeVideoGraph::NotifyProducerProgress() const noexcept
{
  // GPU_COMPLETION dispatch is a wake-only entry to the existing producer
  // consumer. It must revalidate the exact token, route and graph lifetime.
  // Do not call RenderManager here: the releasing caller may still own an
  // outer lock. No new completion or presentation authority is established.
  if (const auto port = CServiceBroker::GetAppPort())
    port->NotifyWorkAvailable(ApplicationWakeReason::GPU_COMPLETION);
}

void VulkanRuntimeVideoGraph::ReleaseOperationOrder() noexcept
{
  if (m_operationOrder.Release())
    NotifyProducerProgress();
}

void VulkanRuntimeVideoGraph::RequestProducerProgressOnOperationRelease() const noexcept
{
  if (!m_operationOrder.RequestReleaseWake())
    NotifyProducerProgress(); // Release won the race before registration.
}

KODI::VIDEO::LIBPLACEBO::LibplaceboResourcePreparationEvidence
VulkanRuntimeVideoGraph::PrepareResourceForQualification(
    OperationClaim& claim,
    std::shared_ptr<const VideoPicture> picture,
    const KODI::VIDEO::LIBPLACEBO::LibplaceboResourcePreparationIdentity& identity)
{
  using namespace KODI::VIDEO::LIBPLACEBO;
  LibplaceboResourcePreparationEvidence result;
  result.identity = identity;
  if (!claim.IsFor(*this) || !m_producer || !m_runtimeValid ||
      !m_runtimeValid->load(std::memory_order_acquire) || !m_acceptingNewWork.load(
          std::memory_order_acquire) || AttachmentState() != VulkanVideoGraphAttachmentState::ACTIVE)
  {
    result.status = LibplaceboOperationStatus::RETRY_LATER;
    return result;
  }
  const auto backend = m_producer->Backend().Snapshot();
  if (!picture || !backend.IsReady() || identity.executionContext != m_identity ||
      identity.executionDomain != backend.executionDomain ||
      identity.graphGeneration != m_runtimeGeneration)
  {
    result.status = LibplaceboOperationStatus::STALE_CONTEXT;
    return result;
  }
  auto* importer = ImporterFor(*picture);
  if (!importer)
  {
    result.status = LibplaceboOperationStatus::UNSUPPORTED_SOURCE_RESOURCE;
    return result;
  }
  return m_preparationOwner.Prepare(m_producer->Backend(), *importer, std::move(picture), identity);
}

KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus
VulkanRuntimeVideoGraph::CommitPreparedResource(
    OperationClaim& claim,
    const KODI::VIDEO::LIBPLACEBO::LibplaceboResourcePreparationIdentity& identity) noexcept
{
  if (!claim.IsFor(*this) || identity.executionContext != m_identity ||
      identity.graphGeneration != m_runtimeGeneration || !m_runtimeValid ||
      !m_runtimeValid->load(std::memory_order_acquire))
    return KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::STALE_CONTEXT;
  return m_preparationOwner.Commit(identity);
}

KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus
VulkanRuntimeVideoGraph::RetirePreparedResource(OperationClaim& claim)
{
  if (!claim.IsFor(*this))
    return KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::CPU_BUSY;
  return m_preparationOwner.Retire();
}

KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus
VulkanRuntimeVideoGraph::CloseAndRetirePreparedResource()
{
  OperationClaim claim;
  if (TryAcquireOperationClaim(claim) != OperationClaimStatus::ACQUIRED)
    return KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::CPU_BUSY;
  m_preparationOwner.Close();
  return m_preparationOwner.Retire();
}

bool VulkanRuntimeVideoGraph::CanRetireBackend() const noexcept
{
  OperationClaim claim;
  if (const_cast<VulkanRuntimeVideoGraph*>(this)->TryAcquireOperationClaim(claim) !=
          OperationClaimStatus::ACQUIRED ||
      !m_producer)
    return false;
  return !m_deferredJoinedSource && m_retainedJoinedSources.empty() &&
         !m_producer->JoinedReadyTicket() && m_producer->CanShutdownBackend();
}

bool VulkanRuntimeVideoGraph::RetireBackendResources() noexcept
{
  OperationClaim claim;
  if (TryAcquireOperationClaim(claim) != OperationClaimStatus::ACQUIRED || !m_producer)
    return false;
  if (m_deferredJoinedSource || !m_retainedJoinedSources.empty() ||
      m_producer->JoinedReadyTicket() || !m_producer->CanShutdownBackend())
    return false;
  // Every imported frame has retired, so the pool holds only idle textures, and no new
  // frame can be imported once the caller has stopped accepting work.
  return !m_softwareImporter ||
         m_softwareImporter->DrainReusableTextures(m_producer->Backend().Snapshot()) ==
             KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::SUCCESS;
}

bool VulkanRuntimeVideoGraph::AbandonLibplaceboImagesForDeviceLoss(
    const VulkanTerminalDeviceTeardownAuthority& authority) noexcept
{
  OperationClaim claim;
  if (TryAcquireOperationClaim(claim) != OperationClaimStatus::ACQUIRED || !m_producer)
    return false;
  return m_producer->Backend().AbandonGuiImagesForDeviceLoss(authority);
}

VulkanRuntimeVideoGraph::ProducerStateObservation
VulkanRuntimeVideoGraph::ObserveProducerState() const noexcept
{
  OperationClaim claim;
  if (const_cast<VulkanRuntimeVideoGraph*>(this)->TryAcquireOperationClaim(claim) !=
      OperationClaimStatus::ACQUIRED)
    return {};
  return ObserveProducerStateOwned(claim);
}

VulkanRuntimeVideoGraph::ProducerStateObservation
VulkanRuntimeVideoGraph::ObserveProducerStateOwned(const OperationClaim& claim) const noexcept
{
  if (!claim.IsFor(*this))
    return {};
  ProducerStateFacts facts;
  facts.producerTransactionActive = m_producer && m_producer->HasActiveTransaction();
  facts.outstandingPreparationResource = m_preparationOwner.HasOutstandingResource();
  if (m_producer)
  {
    facts.pendingWorkTicket = m_producer->PendingWorkTicket();
    facts.joinedSubmission = m_producer->HasJoinedTransaction();
    facts.joinedReadyTicket = m_producer->JoinedReadyTicket();
    facts.preparedCandidateTicket = m_producer->PreparedCandidateTicket();
    facts.flightIdentity = m_producer->CurrentFlightIdentity();
    facts.outstandingReadOwnership = m_producer->Publication().HasOutstandingReadOwnership();
  }
  if (m_deferredJoinedSource)
  {
    facts.deferredJoinedTicket = m_deferredJoinedSource->ticket;
    facts.deferredJoinedAttempted = m_deferredJoinedSource->attempted;
    facts.deferredJoinedRetiring = m_deferredJoinedSource->retiring;
  }
  facts.pendingSubmission = m_pendingSubmission.has_value();
  if (m_pendingSubmission)
  {
    facts.pendingSubmissionAccepted = m_pendingSubmission->acceptedForSelectionTiming;
    facts.pendingSource = m_pendingSubmission->identity;
    facts.pendingHandle = m_pendingSubmission->handle;
  }
  facts.pendingBobOperation = static_cast<bool>(m_pendingBobOperation);
  {
    std::unique_lock preparedReadLock{m_preparationReadMutex, std::try_to_lock};
    if (!preparedReadLock.owns_lock())
      return {};
    facts.preparedRead = m_preparationRead && m_preparationRead->IsValid();
  }
  return {OperationClaimStatus::ACQUIRED, std::move(facts)};
}

bool VulkanRuntimeVideoGraph::JoinedSubmissionBlocksCapacity() const noexcept
{
  OperationClaim claim;
  if (const_cast<VulkanRuntimeVideoGraph*>(this)->TryAcquireOperationClaim(claim) !=
      OperationClaimStatus::ACQUIRED)
    return false;
  return m_deferredJoinedSource.has_value() ||
         (m_producer && (m_producer->HasJoinedTransaction() || m_producer->JoinedReadyTicket()));
}

VulkanRuntimeVideoGraph::ProducerAdmissionDependencyStatus
VulkanRuntimeVideoGraph::ObserveProducerAdmissionDependency() const noexcept
{
  using Status = ProducerAdmissionDependencyStatus;
  OperationClaim claim;
  if (const_cast<VulkanRuntimeVideoGraph*>(this)->TryAcquireOperationClaim(claim) !=
      OperationClaimStatus::ACQUIRED)
    return Status::CLAIM_BUSY;

  // A submission can be incapable of accepting another picture while a
  // retained read, queued preparation or field continuation makes it unsuitable
  // for selection-timing deferral. Neither inspect nor mutate those owners here.
  if (!m_producer || !m_pendingSubmission || !m_pendingSubmission->acceptedForSelectionTiming ||
      !m_producer->HasActiveTransaction() || !m_runtimeValid ||
      !m_runtimeValid->load(std::memory_order_acquire) ||
      AttachmentState() != VulkanVideoGraphAttachmentState::ACTIVE || !IsAcceptingNewWork() ||
      !m_foundation)
    return Status::NO_EXACT_ACCEPTED_WORK;
  const auto ticket = m_producer->PendingWorkTicket();
  const auto dependency = m_producer->ObservePendingRenderCompletion();
  const auto* const completion = m_foundation->CompletionIfPresent();
  if (!ticket || !ticket->IsValid() || ticket->source != m_pendingSubmission->identity ||
      ticket->handle != m_pendingSubmission->handle || !dependency || !dependency->IsValid() ||
      !completion)
    return Status::NO_EXACT_ACCEPTED_WORK;

  // Do not keep the admission path asleep on an already signalled marker:
  // normal submission can still reconcile if no owner has consumed it yet.
  // A query error is not evidence of either capacity or a waitable dependency.
  switch (completion->Poll(dependency->Token()))
  {
    case VulkanCompletionPollStatus::PENDING:
      return Status::GPU_PENDING;
    case VulkanCompletionPollStatus::COMPLETE:
      return Status::GPU_COMPLETE;
    default:
      return Status::GPU_QUERY_UNQUALIFIED;
  }
}

std::optional<VulkanGpuCompletionDependency>
VulkanRuntimeVideoGraph::ObservePendingProducerCompletion() const noexcept
{
  OperationClaim claim;
  if (const_cast<VulkanRuntimeVideoGraph*>(this)->TryAcquireOperationClaim(claim) !=
      OperationClaimStatus::ACQUIRED)
  {
    RequestProducerProgressOnOperationRelease();
    return std::nullopt;
  }
  if (!m_producer || !m_pendingSubmission || !m_pendingSubmission->acceptedForSelectionTiming ||
      !m_producer->PendingWorkTicket() || !m_runtimeValid ||
      !m_runtimeValid->load(std::memory_order_acquire) ||
      AttachmentState() != VulkanVideoGraphAttachmentState::ACTIVE || !IsAcceptingNewWork())
    return std::nullopt;
  return m_producer->ObservePendingRenderCompletion();
}

bool VulkanRuntimeVideoGraph::ReconcileCompletedCurrentProducer(
    const VulkanCompletionToken& token, ::CRenderManager& renderManager) noexcept
{
  OperationClaim claim;
  if (TryAcquireOperationClaim(claim) != OperationClaimStatus::ACQUIRED)
  {
    RequestProducerProgressOnOperationRelease();
    return false;
  }
  if (!m_producer || !m_pendingSubmission || !m_pendingSubmission->acceptedForSelectionTiming ||
      !m_runtimeValid || !m_runtimeValid->load(std::memory_order_acquire) ||
      AttachmentState() != VulkanVideoGraphAttachmentState::ACTIVE || !IsAcceptingNewWork() ||
      !m_foundation)
    return false;
  const auto dependency = m_producer->ObservePendingRenderCompletion();
  const auto* const completion = m_foundation->CompletionIfPresent();
  const auto ticket = m_producer->PendingWorkTicket();
  if (!dependency || dependency->Token() != token || !completion ||
      completion->Poll(token) != VulkanCompletionPollStatus::COMPLETE || !ticket ||
      ticket->source != m_pendingSubmission->identity || ticket->handle != m_pendingSubmission->handle)
    return false;
  const auto current = renderManager.GetVideoPresentationInfo();
  if (!current.IsCurrent() || current.workTicket != ticket ||
      !renderManager.ValidateVideoPresentationWorkTicket(*ticket))
    return false;
  // The existing graph reconciler retains lifetime, publication, BOB and read
  // ownership checks. No authority is inferred from the notification itself.
  using Status = KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatus;
  const auto result = ReconcilePendingSubmissionOwned(claim);
  return result.status == Status::SUCCESS || result.status == Status::CONTAINED;
}

bool VulkanRuntimeVideoGraph::ProducerTransactionMayBeActive() const noexcept
{
  const auto observation = ObserveProducerState();
  return observation.status != OperationClaimStatus::ACQUIRED || !observation.facts ||
         observation.facts->producerTransactionActive || observation.facts->deferredJoinedTicket ||
         observation.facts->joinedReadyTicket;
}

VulkanRuntimeVideoGraph::AttachmentPendingStatus
VulkanRuntimeVideoGraph::SetAttachmentPending() noexcept
{
  OperationClaim claim;
  if (TryAcquireOperationClaim(claim) != OperationClaimStatus::ACQUIRED)
    return AttachmentPendingStatus::BUSY;
  const auto state = ObserveProducerStateOwned(claim);
  if (!state.facts || state.facts->producerTransactionActive || state.facts->pendingSubmission ||
      state.facts->pendingBobOperation || state.facts->deferredJoinedTicket ||
      state.facts->joinedReadyTicket)
    return AttachmentPendingStatus::NOT_PRISTINE;
  auto expected = VulkanVideoGraphAttachmentState::ACTIVE;
  return m_attachmentState.compare_exchange_strong(
             expected, VulkanVideoGraphAttachmentState::PENDING, std::memory_order_acq_rel)
             ? AttachmentPendingStatus::PENDING
             : AttachmentPendingStatus::NOT_PRISTINE;
}

bool VulkanRuntimeVideoGraph::HasOutstandingOwnership() const noexcept
{
  const auto observation = ObserveProducerState();
  if (observation.status != OperationClaimStatus::ACQUIRED || !observation.facts)
    return true;
  return observation.facts->producerTransactionActive || observation.facts->pendingSubmission ||
         observation.facts->pendingBobOperation || observation.facts->outstandingReadOwnership ||
         observation.facts->outstandingPreparationResource ||
         observation.facts->deferredJoinedTicket || observation.facts->joinedReadyTicket;
}

bool VulkanRuntimeVideoGraph::HasOutstandingPublicationOwnership() const noexcept
{
  const auto observation = ObserveProducerState();
  return observation.status != OperationClaimStatus::ACQUIRED || !observation.facts ||
         observation.facts->outstandingReadOwnership;
}

std::optional<VulkanCompletedVideoTargetSnapshot>
VulkanRuntimeVideoGraph::ObserveExactPublicationOwned(
    const OperationClaim& claim,
    const VideoPictureIdentity& source,
    std::optional<KODI::VIDEO::VideoFieldOutputOperationIdentity> operation,
    uint64_t rendererExecutionGeneration) const noexcept
{
  if (!claim.IsFor(*this) || !m_producer)
    return std::nullopt;
  return m_producer->Publication().ObserveExact(source, std::move(operation), m_runtimeGeneration,
                                                 rendererExecutionGeneration);
}

std::optional<VulkanCompletedVideoTargetSnapshot>
VulkanRuntimeVideoGraph::ObserveExactPublication(
    const VideoPictureIdentity& source,
    std::optional<KODI::VIDEO::VideoFieldOutputOperationIdentity> operation,
    uint64_t rendererExecutionGeneration) const noexcept
{
  OperationClaim claim;
  if (const_cast<VulkanRuntimeVideoGraph*>(this)->TryAcquireOperationClaim(claim) !=
      OperationClaimStatus::ACQUIRED)
    return std::nullopt;
  return ObserveExactPublicationOwned(claim, source, std::move(operation),
                                     rendererExecutionGeneration);
}

VulkanRuntimeVideoGraph::PublicationObservation
VulkanRuntimeVideoGraph::ObserveCurrentAndExactPublication(
    const VideoPictureIdentity& source,
    std::optional<KODI::VIDEO::VideoFieldOutputOperationIdentity> operation,
    uint64_t rendererExecutionGeneration) const noexcept
{
  OperationClaim claim;
  if (const_cast<VulkanRuntimeVideoGraph*>(this)->TryAcquireOperationClaim(claim) !=
      OperationClaimStatus::ACQUIRED)
    return {};

  PublicationObservation observation;
  observation.status = OperationClaimStatus::ACQUIRED;
  observation.current = ObserveCurrentPublicationOwned(claim, rendererExecutionGeneration);
  observation.exact = ObserveExactPublicationOwned(claim, source, std::move(operation),
                                                   rendererExecutionGeneration);
  return observation;
}

std::optional<VulkanCompletedVideoTargetSnapshot>
VulkanRuntimeVideoGraph::ObserveCurrentPublicationOwned(
    const OperationClaim& claim, uint64_t rendererExecutionGeneration) const noexcept
{
  if (!claim.IsFor(*this) || !m_producer)
    return std::nullopt;
  return m_producer->Publication().ObserveCurrent(m_runtimeGeneration,
                                                   rendererExecutionGeneration);
}

std::optional<VulkanCompletedVideoTargetSnapshot>
VulkanRuntimeVideoGraph::ObserveCurrentPublication(
    uint64_t rendererExecutionGeneration) const noexcept
{
  OperationClaim claim;
  if (const_cast<VulkanRuntimeVideoGraph*>(this)->TryAcquireOperationClaim(claim) !=
      OperationClaimStatus::ACQUIRED)
    return std::nullopt;
  return ObserveCurrentPublicationOwned(claim, rendererExecutionGeneration);
}

std::optional<VulkanCompletedVideoTargetSnapshot>
VulkanRuntimeVideoGraph::ObserveForOutputPreparationOwned(
    const OperationClaim& claim,
    const VideoPictureIdentity& source,
    uint64_t rendererExecutionGeneration) const noexcept
{
  if (!claim.IsFor(*this) || !m_producer)
    return std::nullopt;
  return m_producer->Publication().ObserveForOutputPreparation(
      source, m_runtimeGeneration, rendererExecutionGeneration);
}

std::optional<VulkanCompletedVideoTargetSnapshot>
VulkanRuntimeVideoGraph::ObserveForOutputPreparation(
    const VideoPictureIdentity& source, uint64_t rendererExecutionGeneration) const noexcept
{
  OperationClaim claim;
  if (const_cast<VulkanRuntimeVideoGraph*>(this)->TryAcquireOperationClaim(claim) !=
      OperationClaimStatus::ACQUIRED)
    return std::nullopt;
  return ObserveForOutputPreparationOwned(claim, source, rendererExecutionGeneration);
}

std::optional<VulkanCompletedVideoTargetSnapshot> VulkanRuntimeVideoGraph::ObserveCompletedWork(
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
      const std::optional<KODI::VIDEO::VideoFieldOutputOperationIdentity>& field) const noexcept
{
  OperationClaim claim;
  if (!ticket.IsValid() || ticket.runtimeGeneration != m_runtimeGeneration ||
      const_cast<VulkanRuntimeVideoGraph*>(this)->TryAcquireOperationClaim(claim) !=
          OperationClaimStatus::ACQUIRED || !m_producer)
    return std::nullopt;
  const auto* target = m_producer->Publication().FindExactForTicket(ticket.source, ticket, field);
  if (!target)
    return std::nullopt;
  auto snapshot = MakeVulkanCompletedVideoTargetSnapshot(
      *target, m_runtimeGeneration, ticket.rendererExecutionGeneration);
  return snapshot.IsStructurallyValid() ? std::optional{std::move(snapshot)} : std::nullopt;
}

std::optional<VulkanCompletedVideoTargetSnapshot> VulkanRuntimeVideoGraph::ObserveExactCurrent(
    const KODI::VIDEO::VideoPresentationInfo& current) const noexcept
{
  OperationClaim claim;
  if (const_cast<VulkanRuntimeVideoGraph*>(this)->TryAcquireOperationClaim(claim) !=
          OperationClaimStatus::ACQUIRED ||
      !m_producer)
    return std::nullopt;
  return m_producer->Publication().ObserveExactCurrent(current, m_runtimeGeneration);
}

std::optional<VulkanCompletedVideoTargetSnapshot> VulkanRuntimeVideoGraph::ObserveExactCurrent(
    const KODI::VIDEO::VideoPresentationInfo& current,
    const KODI::VIDEO::VideoFieldOutputOperationIdentity& operation) const noexcept
{
  OperationClaim claim;
  if (const_cast<VulkanRuntimeVideoGraph*>(this)->TryAcquireOperationClaim(claim) !=
          OperationClaimStatus::ACQUIRED ||
      !m_producer)
    return std::nullopt;
  return m_producer->Publication().ObserveExactCurrent(current, operation, m_runtimeGeneration);
}

std::optional<VulkanCompletedVideoTargetSnapshot>
VulkanRuntimeVideoGraph::ObserveExactCurrentSource(
    const KODI::VIDEO::VideoPresentationInfo& current) const noexcept
{
  OperationClaim claim;
  if (const_cast<VulkanRuntimeVideoGraph*>(this)->TryAcquireOperationClaim(claim) !=
          OperationClaimStatus::ACQUIRED ||
      !m_producer)
    return std::nullopt;
  return m_producer->Publication().ObserveExactCurrentSource(current, m_runtimeGeneration);
}

VulkanCompletedVideoTargetReadStatus VulkanRuntimeVideoGraph::AcquireExactRead(
    const VulkanCompletedVideoTargetSnapshot& snapshot,
    VulkanCompletionAuthority& completion,
    VulkanCompletedVideoTargetReadLease& lease) noexcept
{
  OperationClaim claim;
  if (TryAcquireOperationClaim(claim) != OperationClaimStatus::ACQUIRED)
    return VulkanCompletedVideoTargetReadStatus::CPU_BUSY;
  return AcquireExactReadImpl(snapshot, completion, lease);
}

VulkanCompletedVideoTargetReadStatus VulkanRuntimeVideoGraph::AcquireExactReadImpl(
    const VulkanCompletedVideoTargetSnapshot& snapshot,
    VulkanCompletionAuthority& completion,
    VulkanCompletedVideoTargetReadLease& lease) noexcept
{
  if (m_testNextExactReadStatus)
  {
    const auto status = *m_testNextExactReadStatus;
    m_testNextExactReadStatus.reset();
    if (status != VulkanCompletedVideoTargetReadStatus::ACQUIRED)
      return status;
  }
  if (!m_producer || snapshot.key.runtimeGeneration != m_runtimeGeneration ||
      snapshot.key.executionContext != m_identity)
    return VulkanCompletedVideoTargetReadStatus::STALE_CONTEXT;
  return m_producer->Publication().AcquireStableRead(snapshot, m_identity, completion, lease);
}

VulkanVideoReadLeaseOwnership VulkanRuntimeVideoGraph::ObserveReadLeaseOwnership(
    const VulkanCompletedVideoTargetSnapshot& snapshot,
    const VulkanCompletedVideoTargetReadLease& lease) const noexcept
{
  // The claim orders this read against the producer transaction. Failing to obtain it says
  // only that the producer is mid-transaction; report that as BUSY so callers keep it apart
  // from a lease that is genuinely no longer the publication's.
  OperationClaim claim;
  if (const_cast<VulkanRuntimeVideoGraph*>(this)->TryAcquireOperationClaim(claim) !=
      OperationClaimStatus::ACQUIRED)
    return VulkanVideoReadLeaseOwnership::BUSY;
  return m_producer && snapshot.key.runtimeGeneration == m_runtimeGeneration &&
                 snapshot.key.executionContext == m_identity &&
                 m_producer->Publication().IsExactReadLease(snapshot, lease)
             ? VulkanVideoReadLeaseOwnership::OWNED
             : VulkanVideoReadLeaseOwnership::NOT_OWNED;
}

VulkanCompletedVideoTargetReadStatus VulkanRuntimeVideoGraph::PollReadCompletions() noexcept
{
  OperationClaim claim;
  if (TryAcquireOperationClaim(claim) != OperationClaimStatus::ACQUIRED)
    return VulkanCompletedVideoTargetReadStatus::CPU_BUSY;
  return m_producer ? m_producer->Publication().PollReadCompletions()
                    : VulkanCompletedVideoTargetReadStatus::INVALID_LEASE;
}

bool VulkanRuntimeVideoGraph::HasPendingSubmission() const noexcept
{
  const auto observation = ObserveProducerState();
  return observation.status != OperationClaimStatus::ACQUIRED || !observation.facts ||
         observation.facts->pendingSubmission;
}

std::optional<KODI::VIDEO::VideoPresentationWorkTicket>
VulkanRuntimeVideoGraph::PreparedCandidateTicket() const noexcept
{
  const auto observation = ObserveProducerState();
  return observation.facts ? observation.facts->preparedCandidateTicket : std::nullopt;
}

std::optional<KODI::VIDEO::VideoPresentationWorkTicket>
VulkanRuntimeVideoGraph::PreparationCandidateTicket() const noexcept
{
  const auto observation = ObserveProducerState();
  if (!observation.facts)
    return std::nullopt;
  return observation.facts->preparedCandidateTicket
             ? observation.facts->preparedCandidateTicket
             : observation.facts->producerTransactionActive ? observation.facts->pendingWorkTicket
                                                             : std::nullopt;
}

void VulkanRuntimeVideoGraph::SetCanonicalSourceLifetimeAuthorityLocked(
    ::VideoSourceLifetimeIdentity lifetime) noexcept
{
  const auto previous = m_canonicalSourceLifetimeAuthority;
  if (lifetime.IsValid())
    m_canonicalSourceLifetimeAuthority = lifetime;
  else
    m_canonicalSourceLifetimeAuthority.reset();
  if (previous != m_canonicalSourceLifetimeAuthority)
  {
    ++m_canonicalSourceLifetimeAuthorityGeneration;
    if (m_canonicalSourceLifetimeAuthorityGeneration == 0)
      ++m_canonicalSourceLifetimeAuthorityGeneration;
  }
}

void VulkanRuntimeVideoGraph::SetCanonicalSourceLifetimeAuthorityPair(
    VulkanRuntimeVideoGraph* first,
    VulkanRuntimeVideoGraph* second,
    ::VideoSourceLifetimeIdentity lifetime) noexcept
{
  if (first && second && first != second)
  {
    std::scoped_lock lock(first->m_sourceLifetimeMutex, second->m_sourceLifetimeMutex);
    first->SetCanonicalSourceLifetimeAuthorityLocked(lifetime);
    second->SetCanonicalSourceLifetimeAuthorityLocked(lifetime);
    return;
  }

  auto* const graph = first ? first : second;
  if (!graph)
    return;

  std::lock_guard lock(graph->m_sourceLifetimeMutex);
  graph->SetCanonicalSourceLifetimeAuthorityLocked(lifetime);
}

struct VulkanRuntimeVideoGraph::PendingBobOperation
{
  VideoPicture picture;
  KODI::VIDEO::QualifiedVideoExecution execution;
  KODI::VIDEO::LIBPLACEBO::RendererFieldRealizationIdentity successorField;
  // Exact field-0 output this continuation belongs to. Field 1 is admitted only
  // while that output is still live in this graph's completed-target
  // publication (as the queued candidate or as a published target).
  KODI::VIDEO::VideoFieldOutputOperationIdentity firstFieldOperation;
  KODI::VIDEO::VideoColorRenderRequest color;
  uint32_t width{};
  uint32_t height{};
  bool waitForFirstFieldAdoption{false};

  PendingBobOperation(
      const VideoPicture& pictureIn,
      const KODI::VIDEO::QualifiedVideoExecution& executionIn,
      KODI::VIDEO::LIBPLACEBO::RendererFieldRealizationIdentity successorFieldIn,
      KODI::VIDEO::VideoFieldOutputOperationIdentity firstFieldOperationIn,
      const KODI::VIDEO::VideoColorRenderRequest& colorIn,
      uint32_t widthIn,
      uint32_t heightIn)
    : execution(executionIn),
      successorField(std::move(successorFieldIn)),
      firstFieldOperation(std::move(firstFieldOperationIn)),
      color(colorIn),
      width(widthIn),
      height(heightIn)
  {
    picture.CopyRef(pictureIn);
  }
};

struct VulkanRuntimeVideoGraph::ProcessingReexecutionInputs
{
  VideoPicture picture;
  KODI::VIDEO::QualifiedVideoExecution execution;
  KODI::VIDEO::VideoColorRenderRequest color;
  uint32_t width{};
  uint32_t height{};

  ProcessingReexecutionInputs(const VideoPicture& pictureIn,
                              const KODI::VIDEO::QualifiedVideoExecution& executionIn,
                              const KODI::VIDEO::VideoColorRenderRequest& colorIn,
                              uint32_t widthIn,
                              uint32_t heightIn)
    : execution(executionIn), color(colorIn), width(widthIn), height(heightIn)
  {
    picture.CopyRef(pictureIn);
  }
};

KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus
VulkanRuntimeVideoGraph::AdmitDeferredJoinedSourceOwned(
    OperationClaim& claim, const VideoPicture& picture,
    const KODI::VIDEO::QualifiedVideoExecution& execution,
    KODI::VIDEO::LIBPLACEBO::RendererFieldRealizationIdentity field,
    uint32_t width, uint32_t height,
    std::shared_ptr<const ProcessingReexecutionInputs>* retainedInputs) noexcept
{
  using namespace KODI::VIDEO;
  using namespace KODI::VIDEO::LIBPLACEBO;
  if (!claim.IsFor(*this))
    return LibplaceboOperationStatus::CPU_BUSY;
  if (!m_producer || !m_runtimeValid || !m_runtimeValid->load(std::memory_order_acquire) ||
      AttachmentState() != VulkanVideoGraphAttachmentState::ACTIVE || !IsAcceptingNewWork())
    return LibplaceboOperationStatus::STALE_CONTEXT;
  if (m_deferredJoinedSource || m_pendingSubmission || m_pendingBobOperation ||
      m_producer->HasActiveTransaction() || m_producer->JoinedReadyTicket())
    return LibplaceboOperationStatus::RETRY_LATER;
  const auto* process = execution.ProcessRequest();
  const auto* direct = execution.DirectAuthorization();
  if (!process && !direct)
    return LibplaceboOperationStatus::INVALID_REQUEST;
  const auto color = process ? *process : direct->ToRenderRequest();
  const auto& ticket = execution.contributors.presentationWorkTicket;
  if (!ticket || !ticket->IsValid() || !execution.IsGenerationQualified() ||
      !picture.identity.IsPresentationAdmissible() || ticket->handle.index < 0 ||
      !execution.Identity() || !execution.Handle() ||
      *execution.Identity() != picture.identity || ticket->source != picture.identity ||
      ticket->handle != *execution.Handle() || ticket->handle != color.handle ||
      ticket->runtimeGeneration != m_runtimeGeneration ||
      ticket->executionContextGeneration != m_identity.contextGeneration ||
      ticket->rendererExecutionGeneration != color.rendererExecutionGeneration ||
      color.identity != picture.identity || !color.IsGenerationQualified() ||
      ticket->rendererPolicyGeneration != color.rendererGeneration ||
      ticket->displayPolicyGeneration != color.displayGeneration ||
      ticket->settingsPolicyGeneration != color.settingsGeneration)
    return LibplaceboOperationStatus::INVALID_REQUEST;
  const auto& layout = color.source.layout;
  // A Dolby Vision FEL source is admitted as one exact layered source: the retained picture
  // reference owns both the base-layer buffer and the enhancement contributor, and the producer
  // re-validates the complete contributor set (identities, decoder epoch, RPU/NLQ) at issue.
  const bool layeredFel =
      execution.contributors.enhancement && process &&
      execution.resources.auxiliary.requirement == QualifiedVideoResourceRequirement::REQUIRED &&
      KODI::VIDEO::LIBPLACEBO::IsS084DolbyVisionFelProcessingAdmitted(*process) &&
      picture.enhancementContributor != nullptr;
  if ((execution.contributors.enhancement && !layeredFel) ||
      color.scanMode != SourceScanMode::PROGRESSIVE ||
      field.field != RendererFieldSelection::FULL || field.pass != RendererFieldPass::FRAME ||
      field.outputOperation || width == 0 || height == 0 ||
      layout.visibleWidth != width || layout.visibleHeight != height ||
      layout.cropLeft || layout.cropTop || layout.cropRight || layout.cropBottom ||
      color.desiredOutput.renderTarget.mode !=
          VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT ||
      (color.desiredOutput.encoding != OutputEncoding::PQ_BT2020 &&
       color.desiredOutput.encoding != OutputEncoding::SDR_BT709) || !ImporterFor(picture))
    return LibplaceboOperationStatus::UNSUPPORTED;
  // Validate the already-transported source lifetime, independently of GUI or output facts.
  {
    std::lock_guard lock(m_sourceLifetimeMutex);
    if (!m_canonicalSourceLifetimeAuthority ||
        m_canonicalSourceLifetimeAuthority->epoch != ticket->source.epoch ||
        m_canonicalSourceLifetimeAuthority->timelineGeneration != ticket->timelineGeneration)
      return LibplaceboOperationStatus::PRESENTATION_REVOKED;
  }
  // No duplicate renderer-slot ownership: this is an unissued CPU source, not a second render.
  if (m_producer->ObserveRetainedRendererFrame(ticket->handle) != std::optional{false})
    return LibplaceboOperationStatus::STALE_RESOURCE;
  auto inputs = MakeProcessingReexecutionInputs(picture, execution, color, width, height,
                                                layeredFel);
  if (!inputs)
    return LibplaceboOperationStatus::BACKEND_ERROR;
  if (m_retainedJoinedSources.size() >= m_presentationBufferCapacity ||
      m_retainedJoinedSources.contains(ticket->handle.index))
    return LibplaceboOperationStatus::RETRY_LATER;
  try
  {
    m_retainedJoinedSources.emplace(ticket->handle.index, DeferredJoinedSource{inputs, field, *ticket});
  }
  catch (...)
  {
    return LibplaceboOperationStatus::BACKEND_ERROR;
  }
  // Processing re-execution remains single-primary only; a layered source never offers it.
  if (retainedInputs && !layeredFel)
    *retainedInputs = inputs;
  m_deferredJoinedSource.emplace(DeferredJoinedSource{std::move(inputs), std::move(field), *ticket});
  return LibplaceboOperationStatus::SUCCESS;
}

bool VulkanRuntimeVideoGraph::DeferredSourceYieldsToRecovery(
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket) const noexcept
{
  if (!m_deferredJoinedSource)
    return true;
  const auto& deferred = *m_deferredJoinedSource;
  return !deferred.attempted && !deferred.retiring && deferred.ticket != ticket &&
         deferred.ticket.handle.index != ticket.handle.index &&
         deferred.ticket.source.epoch == ticket.source.epoch &&
         deferred.ticket.source.timelineGeneration == ticket.source.timelineGeneration &&
         deferred.ticket.source.sequence > ticket.source.sequence;
}

bool VulkanRuntimeVideoGraph::MayRetainJoinedRecoverySource(
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket) noexcept
{
  OperationClaim claim;
  if (TryAcquireOperationClaim(claim) != OperationClaimStatus::ACQUIRED)
    return true;
  const auto it = m_retainedJoinedSources.find(ticket.handle.index);
  return it != m_retainedJoinedSources.end() && it->second.ticket == ticket &&
         !it->second.retiring;
}

bool VulkanRuntimeVideoGraph::ObserveHeldDirectRecoverySource(
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket) noexcept
{
  OperationClaim claim;
  if (TryAcquireOperationClaim(claim) != OperationClaimStatus::ACQUIRED || !m_producer ||
      !DeferredSourceYieldsToRecovery(ticket) || m_pendingSubmission || m_pendingBobOperation ||
      m_producer->HasActiveTransaction() || m_producer->JoinedReadyTicket() ||
      !m_runtimeValid || !m_runtimeValid->load(std::memory_order_acquire) ||
      !IsAcceptingNewWork() || AttachmentState() != VulkanVideoGraphAttachmentState::ACTIVE)
    return false;
  const auto it = m_retainedJoinedSources.find(ticket.handle.index);
  return it != m_retainedJoinedSources.end() && it->second.ticket == ticket &&
         it->second.direct && !it->second.retiring;
}

std::optional<VulkanOutputTargetHandle> VulkanRuntimeVideoGraph::ObserveJoinedRecoveryOutput(
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
    const VulkanOutputTargetPool& pool) noexcept
{
  OperationClaim claim;
  if (TryAcquireOperationClaim(claim) != OperationClaimStatus::ACQUIRED || !m_producer ||
      !DeferredSourceYieldsToRecovery(ticket) || m_pendingSubmission || m_pendingBobOperation ||
      m_producer->HasActiveTransaction() || m_producer->JoinedReadyTicket() ||
      !m_runtimeValid || !m_runtimeValid->load(std::memory_order_acquire) ||
      !IsAcceptingNewWork() || AttachmentState() != VulkanVideoGraphAttachmentState::ACTIVE)
    return std::nullopt;
  const auto it = m_retainedJoinedSources.find(ticket.handle.index);
  if (it == m_retainedJoinedSources.end() || it->second.ticket != ticket || it->second.retiring)
    return std::nullopt;
  return m_producer->ObserveRetiredJoinedOutput(ticket, pool);
}

KODI::VIDEO::LIBPLACEBO::LibplaceboRenderResult VulkanRuntimeVideoGraph::ExecuteDeferredJoinedSource(
    CRenderManager& renderManager,
    const KODI::VIDEO::VideoPresentationPreparationSnapshot& snapshot,
    VulkanJoinedProducerDestination* destination) noexcept
{
  using namespace KODI::VIDEO;
  using namespace KODI::VIDEO::LIBPLACEBO;
  const auto reject = [](LibplaceboOperationStatus status, const char* reason)
  {
    LibplaceboRenderResult result;
    result.status = status;
    result.rejectionPredicate = reason;
    return result;
  };
  OperationClaim claim;
  if (TryAcquireOperationClaim(claim) != OperationClaimStatus::ACQUIRED)
    return reject(LibplaceboOperationStatus::CPU_BUSY, "GRAPH_OPERATION_BUSY");
  const bool heldDirect = destination && destination->heldDirectRecovery;
  const bool recovery = destination && (destination->retiredOutput.has_value() || heldDirect);
  if ((!recovery && !m_deferredJoinedSource) ||
      (recovery && !DeferredSourceYieldsToRecovery(snapshot.workTicket)) ||
      !m_producer || !m_runtimeValid ||
      !m_runtimeValid->load(std::memory_order_acquire) || !IsAcceptingNewWork() ||
      AttachmentState() != VulkanVideoGraphAttachmentState::ACTIVE)
    return reject(LibplaceboOperationStatus::STALE_CONTEXT, "DEFERRED_SOURCE_UNAVAILABLE");
  const auto retained = m_retainedJoinedSources.find(snapshot.workTicket.handle.index);
  if (recovery && !heldDirect &&
      (retained == m_retainedJoinedSources.end() ||
       !destination->output || !destination->output->Owner() ||
       m_producer->ObserveRetiredJoinedOutput(snapshot.workTicket,
           *destination->output->Owner()) != destination->retiredOutput))
    return reject(LibplaceboOperationStatus::STALE_RESOURCE, "JOINED_RECOVERY_NOT_RETIRED");
  // A held direct picture has no retired pool output: its proof is the exact paused hold of the
  // CURRENT ticket plus the source retained after that ticket's own direct write. It re-renders
  // into a pool output, never into another WSI image.
  if (heldDirect && (destination->retiredOutput || destination->direct ||
                     retained == m_retainedJoinedSources.end() || !retained->second.direct ||
                     !destination->output || !destination->output->Owner() ||
                     !renderManager.IsPausedHoldOfCurrent(snapshot.workTicket)))
    return reject(LibplaceboOperationStatus::STALE_RESOURCE, "HELD_DIRECT_RECOVERY_NOT_EXACT");
  auto& source = recovery ? retained->second : *m_deferredJoinedSource;
  if (source.attempted || source.retiring || source.ticket != snapshot.workTicket ||
      !snapshot.IsValid() || snapshot.fieldOutputOperation ||
      (destination && destination->ticket != source.ticket) ||
      renderManager.GetVideoPresentationWorkTicketState(source.ticket) !=
          VideoPresentationWorkTicketState::VALID ||
      !renderManager.ValidateVideoPresentationPreparationSnapshot(snapshot, false))
    return reject(LibplaceboOperationStatus::PRESENTATION_REVOKED, "DEFERRED_SOURCE_SNAPSHOT_MISMATCH");
  if (destination && destination->direct &&
      renderManager.ObserveCurrentPresentationTransport().workTicket != std::optional{source.ticket})
    return reject(LibplaceboOperationStatus::PRESENTATION_REVOKED, "DIRECT_SOURCE_NOT_CURRENT");
  {
    std::lock_guard lock(m_sourceLifetimeMutex);
    if (!m_canonicalSourceLifetimeAuthority ||
        m_canonicalSourceLifetimeAuthority->epoch != source.ticket.source.epoch ||
        m_canonicalSourceLifetimeAuthority->timelineGeneration != source.ticket.timelineGeneration)
      return reject(LibplaceboOperationStatus::PRESENTATION_REVOKED, "DEFERRED_SOURCE_LIFETIME_REVOKED");
  }
  if (m_pendingSubmission || m_pendingBobOperation || m_producer->HasActiveTransaction() ||
      m_producer->JoinedReadyTicket())
    return reject(LibplaceboOperationStatus::RETRY_LATER, "DEFERRED_SOURCE_PRODUCER_OCCUPIED");
  // Qualify authentic source and raster destination before importing anything.
  // Partial-canvas output uses the native linear SDR or bounded packed PQ route.
  if (destination)
  {
    const auto& transform = destination->binding.transform;
    const PixelExtent sourceExtent{source.inputs->width, source.inputs->height};
    const PixelExtent outputExtent{transform.outputWidth, transform.outputHeight};
    const bool partial = (transform.encoding == OutputEncoding::SDR_BT709 &&
                          transform.sdrPixelTransfer == VulkanSdrPixelTransfer::LINEAR) ||
                         transform.encoding == OutputEncoding::PQ_BT2020;
    const auto rectangle = ResolveVulkanJoinedVideoRectangle(snapshot.geometry, outputExtent,
                                                             partial);
    if (ExpectedCompositionResourceExtent(snapshot.geometry.source) != sourceExtent ||
        !rectangle)
      return reject(LibplaceboOperationStatus::UNSUPPORTED, "DEFERRED_JOINED_GEOMETRY_NOT_QUALIFIED");
    destination->videoRectangle = *rectangle == TargetPixelBounds{0, 0, outputExtent.width,
                                                                  outputExtent.height}
                                      ? std::nullopt : rectangle;
  }
  const auto inputs = source.inputs;
  const auto handle = source.ticket.handle;
  if (!recovery)
    source.attempted = true;
  auto result = SubmitOperation(claim, inputs->picture, inputs->execution, source.field,
                                inputs->color, inputs->width, inputs->height, destination);
  if (destination && (result.status == LibplaceboOperationStatus::SUCCESS ||
                      m_producer->HasJoinedTransaction()))
    m_joinedIssuedGeometry.emplace(snapshot.workTicket, snapshot.geometry.semantic);
  if (recovery)
  {
    // Recovery is not a new scheduler admission. A failed post-issue operation is
    // contained by the producer, never retried through the ordinary raw path.
    if (result.status != LibplaceboOperationStatus::SUCCESS &&
        !(result.status == LibplaceboOperationStatus::UNSUPPORTED &&
          result.rejectionPredicate == "JOINED_PRODUCER_DESTINATION_NOT_QUALIFIED"))
      m_retainedJoinedSources.erase(handle.index);
    return result;
  }
  if (result.status == LibplaceboOperationStatus::SUCCESS || m_producer->HasActiveTransaction() ||
      m_producer->ObserveRetainedRendererFrame(handle) == std::optional{true})
  {
    // Exact renderer-slot/transaction ownership has replaced the CPU source reservation.
    // A failed issued operation remains under the ordinary producer containment owner.
    // A successful direct write keeps the source of this CURRENT picture only, for a paused
    // GUI refresh; it supersedes the previous direct picture's source.
    const bool keepDirect = destination && destination->direct &&
                            result.status == LibplaceboOperationStatus::SUCCESS;
    if (keepDirect)
    {
      for (auto it = m_retainedJoinedSources.begin(); it != m_retainedJoinedSources.end();)
        it = it->second.direct && it->first != handle.index ? m_retainedJoinedSources.erase(it)
                                                             : std::next(it);
      if (const auto kept = m_retainedJoinedSources.find(handle.index);
          kept != m_retainedJoinedSources.end() && kept->second.ticket == source.ticket)
        kept->second.direct = true;
    }
    else if (!destination || destination->direct ||
             result.status != LibplaceboOperationStatus::SUCCESS)
      m_retainedJoinedSources.erase(handle.index);
    m_deferredJoinedSource.reset();
  }
  else if (result.status == LibplaceboOperationStatus::UNSUPPORTED &&
           result.rejectionPredicate == "JOINED_PRODUCER_DESTINATION_NOT_QUALIFIED" &&
           m_producer->ObserveRetainedRendererFrame(handle) == std::optional{false})
  {
    // This predicate is emitted by the producer's explicit pre-import guard. No release,
    // import or submission occurred, so the scheduler may choose the ordinary route.
    source.attempted = false;
  }
  // All other failures keep the retained CPU source, non-reissuable, until exact retirement.
  return result;
}

KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileResult
VulkanRuntimeVideoGraph::ReconcileJoinedPreparation(
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket) noexcept
{
  using KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatus;
  OperationClaim claim;
  if (TryAcquireOperationClaim(claim) != OperationClaimStatus::ACQUIRED)
    return {RendererCompletionReconcileStatus::CPU_BUSY, 0, 0, 0};
  if (!m_producer || !ticket.IsValid() || ticket.runtimeGeneration != m_runtimeGeneration ||
      ticket.executionContextGeneration != m_identity.contextGeneration)
    return {RendererCompletionReconcileStatus::STALE_IDENTITY, 0, 0, 0};
  if (m_producer->JoinedReadyTicket() == std::optional{ticket})
    return {RendererCompletionReconcileStatus::SUCCESS, 1, 0, 0};
  if (!m_pendingSubmission || !m_producer->HasJoinedTransaction() ||
      m_producer->PendingWorkTicket() != std::optional{ticket} ||
      m_pendingSubmission->identity != ticket.source || m_pendingSubmission->handle != ticket.handle)
    return {RendererCompletionReconcileStatus::STALE_IDENTITY, 0, 0, 0};
  return ReconcilePendingSubmissionOwned(claim);
}

VulkanRuntimeVideoGraph::JoinedReceiptTransfer
VulkanRuntimeVideoGraph::TransferJoinedPreparationReceipt(
    CRenderManager* renderManager,
    const KODI::VIDEO::VideoPresentationPreparationSnapshot& snapshot,
    const VulkanOutputTargetHandle& output) noexcept
{
  return TransferJoinedPreparationReceiptImpl(renderManager, snapshot, &output, nullptr);
}

VulkanRuntimeVideoGraph::JoinedReceiptTransfer
VulkanRuntimeVideoGraph::TransferDirectJoinedPreparationReceipt(
    CRenderManager* renderManager,
    const KODI::VIDEO::VideoPresentationPreparationSnapshot& snapshot,
    const KODI::VIDEO::VideoPresentationDirectOutputIdentity& output) noexcept
{
  return TransferJoinedPreparationReceiptImpl(renderManager, snapshot, nullptr, &output);
}

VulkanRuntimeVideoGraph::JoinedReceiptTransfer
VulkanRuntimeVideoGraph::TransferJoinedPreparationReceiptImpl(
    CRenderManager* renderManager,
    const KODI::VIDEO::VideoPresentationPreparationSnapshot& snapshot,
    const VulkanOutputTargetHandle* output,
    const KODI::VIDEO::VideoPresentationDirectOutputIdentity* direct) noexcept
{
  using namespace KODI::VIDEO;
  OperationClaim claim;
  if (TryAcquireOperationClaim(claim) != OperationClaimStatus::ACQUIRED)
    return {JoinedReceiptDisposition::BUSY};
  const auto& ticket = snapshot.workTicket;
  if (!m_producer || !ticket.IsValid() || ticket.runtimeGeneration != m_runtimeGeneration ||
      ticket.executionContextGeneration != m_identity.contextGeneration ||
      (output ? (direct || !output->IsValid() || output->executionContext != m_identity) :
                (!direct || !direct->IsValid())) ||
      m_producer->JoinedReadyTicket() != std::optional{ticket})
    return {JoinedReceiptDisposition::NOT_READY};
  bool authoritative = renderManager && m_runtimeValid &&
      m_runtimeValid->load(std::memory_order_acquire) && IsAcceptingNewWork() &&
      AttachmentState() == VulkanVideoGraphAttachmentState::ACTIVE && snapshot.IsValid() &&
      !snapshot.fieldOutputOperation && m_joinedIssuedGeometry &&
      m_joinedIssuedGeometry->first == ticket &&
      m_joinedIssuedGeometry->second == snapshot.geometry.semantic &&
      renderManager->GetVideoPresentationWorkTicketState(ticket) ==
          VideoPresentationWorkTicketState::VALID &&
      renderManager->ValidateVideoPresentationPreparationSnapshot(snapshot, false);
  if (authoritative && direct)
    authoritative =
        renderManager->ObserveCurrentPresentationTransport().workTicket == std::optional{ticket};
  std::lock_guard lock(m_sourceLifetimeMutex);
  authoritative = authoritative && m_canonicalSourceLifetimeAuthority &&
      m_canonicalSourceLifetimeAuthority->epoch == ticket.source.epoch &&
      m_canonicalSourceLifetimeAuthority->timelineGeneration == ticket.timelineGeneration;
  auto receipt = output ? m_producer->TakeJoinedCompletion(ticket, *output) :
                          m_producer->TakeDirectJoinedCompletion(ticket, *direct);
  if (!receipt)
    return {JoinedReceiptDisposition::NOT_READY};
  m_joinedIssuedGeometry.reset();
  if (authoritative && !receipt->directReleaseOnly)
    return {JoinedReceiptDisposition::ACCEPTED, std::move(receipt)};
  // A revoked direct product still owns an acquired native image. Transfer its exact
  // terminal completion to the existing owner for release only; unlike a retained
  // pool product it cannot be retired by simply discarding the receipt.
  return direct ? JoinedReceiptTransfer{JoinedReceiptDisposition::REVOKED, std::move(receipt)}
                : JoinedReceiptTransfer{JoinedReceiptDisposition::REVOKED};
}

struct VulkanRuntimeVideoGraph::PendingProcessingReexecution
{
  std::shared_ptr<const ProcessingReexecutionInputs> inputs;
  KODI::VIDEO::QualifiedVideoExecution execution;
  KODI::VIDEO::VideoColorRenderRequest color;
  KODI::VIDEO::VideoPresentationWorkTicket predecessor;
  KODI::VIDEO::VideoPresentationWorkTicket successor;
};

std::shared_ptr<const VulkanRuntimeVideoGraph::ProcessingReexecutionInputs>
VulkanRuntimeVideoGraph::MakeProcessingReexecutionInputs(
    const VideoPicture& picture,
    const KODI::VIDEO::QualifiedVideoExecution& execution,
    const KODI::VIDEO::VideoColorRenderRequest& color,
    uint32_t width,
    uint32_t height,
    bool joinedLayeredSource) noexcept
{
  // Single-primary progressive PROCESS and DIRECT executions. A layered (FEL) source is retained
  // only as an exact deferred joined source; it never becomes a processing re-execution input.
  // DIRECT carries its own processing: scaler reconstruction applies there too.
  if ((!execution.ProcessRequest() && !execution.DirectAuthorization()) ||
      (execution.contributors.enhancement && !joinedLayeredSource) ||
      !execution.contributors.presentationWorkTicket ||
      color.fieldRequirement.deinterlace == KODI::VIDEO::VideoScanDeinterlaceIntent::RENDER_BOB)
    return {};
  try
  {
    return std::make_shared<const ProcessingReexecutionInputs>(picture, execution, color, width,
                                                               height);
  }
  catch (...)
  {
    return {};
  }
}

bool VulkanRuntimeVideoGraph::RequestProcessingReexecution(
    std::shared_ptr<const ProcessingReexecutionInputs> inputs,
    const KODI::VIDEO::VideoPresentationWorkTicket& predecessor,
    const KODI::VIDEO::VideoPresentationWorkTicket& successor,
    const KODI::VIDEO::VideoProcessingColorState& processing) noexcept
{
  // The predecessor is the admitted ticket or a promoted successor of it; either way the same
  // picture and handle. Its exact live publication is checked when the owner pass submits.
  const auto& admitted = inputs ? inputs->execution.contributors.presentationWorkTicket
                                : std::optional<KODI::VIDEO::VideoPresentationWorkTicket>{};
  if (!inputs || !admitted || !predecessor.IsValid() || !successor.IsValid() ||
      admitted->source != predecessor.source || admitted->handle != predecessor.handle ||
      successor.source != predecessor.source || successor.handle != predecessor.handle ||
      successor.identity == predecessor.identity ||
      successor.runtimeGeneration != m_runtimeGeneration)
    return false;
  std::shared_ptr<PendingProcessingReexecution> pending;
  try
  {
    pending = std::make_shared<PendingProcessingReexecution>(PendingProcessingReexecution{
        inputs, inputs->execution, inputs->color, predecessor, successor});
  }
  catch (...)
  {
    return false;
  }
  // Same admission, new execution identity and new processing preferences only.
  KODI::VIDEO::VideoProcessingColorState* executionProcessing = nullptr;
  if (auto* request = std::get_if<KODI::VIDEO::VideoColorRenderRequest>(&pending->execution.value);
      request && pending->execution.ProcessRequest())
    executionProcessing = &request->processing;
  else if (auto* direct =
               std::get_if<KODI::VIDEO::DirectVideoExecutionAuthorization>(&pending->execution.value);
           direct && pending->execution.DirectAuthorization())
    executionProcessing = &direct->processing;
  if (!executionProcessing)
    return false;
  // Reconstruction (scaler, debanding) and picture adjustment are the processing preferences.
  executionProcessing->reconstruction = processing.reconstruction;
  executionProcessing->pictureAdjustment = processing.pictureAdjustment;
  pending->color.processing.reconstruction = processing.reconstruction;
  pending->color.processing.pictureAdjustment = processing.pictureAdjustment;
  pending->execution.contributors.presentationWorkTicket = successor;
  if (!pending->execution.IsGenerationQualified())
    return false;
  std::lock_guard lock(m_processingReexecutionMutex);
  m_requestedProcessingReexecution = std::move(pending);
  return true;
}

RendererProcessingReexecutionStatus VulkanRuntimeVideoGraph::ObserveProcessingReexecution(
    const VideoPictureIdentity& source,
    const KODI::VIDEO::VideoPresentationWorkTicket& successor) noexcept
{
  {
    std::lock_guard lock(m_processingReexecutionMutex);
    if (m_requestedProcessingReexecution &&
        m_requestedProcessingReexecution->successor == successor)
      return RendererProcessingReexecutionStatus::PENDING;
  }
  OperationClaim claim;
  if (TryAcquireOperationClaim(claim) != OperationClaimStatus::ACQUIRED || !m_producer)
    return RendererProcessingReexecutionStatus::PENDING;
  if (m_producer->Publication().FindExactForTicket(source, successor))
    return RendererProcessingReexecutionStatus::PUBLISHED;
  if (m_submittedProcessingReexecution == std::optional{successor} &&
      (m_pendingSubmission || m_producer->HasActiveTransaction()))
    return RendererProcessingReexecutionStatus::PENDING;
  return RendererProcessingReexecutionStatus::NOT_PENDING;
}

void VulkanRuntimeVideoGraph::RequestSupersededProcessingRetirement(
    const VideoPictureIdentity& source,
    const KODI::VIDEO::VideoPresentationWorkTicket& successor) noexcept
{
  std::lock_guard lock(m_processingReexecutionMutex);
  m_requestedSupersededRetirement.emplace(source, successor);
}

void VulkanRuntimeVideoGraph::ProgressProcessingReexecutionOwned(OperationClaim& claim) noexcept
{
  using KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus;
  if (!claim.IsFor(*this) || !m_producer)
    return;
  std::shared_ptr<PendingProcessingReexecution> pending;
  std::optional<std::pair<VideoPictureIdentity, KODI::VIDEO::VideoPresentationWorkTicket>>
      retirement;
  {
    std::lock_guard lock(m_processingReexecutionMutex);
    retirement = std::exchange(m_requestedSupersededRetirement, std::nullopt);
    if (!m_pendingSubmission && !m_pendingBobOperation && !m_deferredJoinedSource &&
        !m_producer->HasActiveTransaction() && !m_producer->JoinedReadyTicket())
      pending = std::exchange(m_requestedProcessingReexecution, nullptr);
  }
  if (retirement &&
      m_producer->Publication().RetireSupersededSourceWork(retirement->first, retirement->second))
    KODI_VIDEO_DIAGNOSTIC_LOGF(LOGINFO,
                               "VULKAN-VIDEO-REEXECUTION superseded=RETIRED source={}:{}:{} "
                               "ticket={}",
                               retirement->first.epoch, retirement->first.sequence,
                               retirement->first.timelineGeneration,
                               retirement->second.identity.value);
  if (!pending)
    return;

  const auto& source = pending->inputs->picture.identity;
  std::optional<::VideoSourceLifetimeIdentity> canonicalLifetime;
  {
    std::lock_guard lifetimeLock(m_sourceLifetimeMutex);
    canonicalLifetime = m_canonicalSourceLifetimeAuthority;
  }
  const bool lifetimeCurrent = canonicalLifetime && canonicalLifetime->IsValid() &&
                               canonicalLifetime->epoch == source.epoch &&
                               canonicalLifetime->timelineGeneration == source.timelineGeneration;
  // The predecessor's output must still be live: re-execution replaces a presented picture,
  // it never resurrects a retired one.
  if (!lifetimeCurrent || pending->successor.runtimeGeneration != m_runtimeGeneration ||
      !m_producer->Publication().FindExactForTicket(source, pending->predecessor))
  {
    KODI_VIDEO_DIAGNOSTIC_LOGF(LOGINFO,
                               "VULKAN-VIDEO-REEXECUTION result=DROPPED source={}:{}:{} "
                               "lifetimeCurrent={} successor={}",
                               source.epoch, source.sequence, source.timelineGeneration,
                               lifetimeCurrent, pending->successor.identity.value);
    return;
  }
  const auto result =
      SubmitOperation(claim, pending->inputs->picture, pending->execution,
                      KODI::VIDEO::LIBPLACEBO::RendererFieldRealizationIdentity{}, pending->color,
                      pending->inputs->width, pending->inputs->height);
  if (result.status == LibplaceboOperationStatus::SUCCESS)
  {
    m_submittedProcessingReexecution = pending->successor;
    KODI_VIDEO_DIAGNOSTIC_LOGF(LOGINFO,
                               "VULKAN-VIDEO-REEXECUTION result=SUBMITTED source={}:{}:{} "
                               "predecessor={} successor={}",
                               source.epoch, source.sequence, source.timelineGeneration,
                               pending->predecessor.identity.value,
                               pending->successor.identity.value);
    return;
  }
  if (result.status == LibplaceboOperationStatus::RETRY_LATER ||
      result.status == LibplaceboOperationStatus::CPU_BUSY)
  {
    // Not consumed: hand it back unless a newer request superseded it meanwhile.
    std::lock_guard lock(m_processingReexecutionMutex);
    if (!m_requestedProcessingReexecution)
      m_requestedProcessingReexecution = std::move(pending);
    return;
  }
  KODI_VIDEO_DIAGNOSTIC_LOGF(LOGWARNING,
                             "VULKAN-VIDEO-REEXECUTION result=REJECTED source={}:{}:{} "
                             "successor={} status={} predicate={}",
                             source.epoch, source.sequence, source.timelineGeneration,
                             pending->successor.identity.value, static_cast<int>(result.status),
                             result.rejectionPredicate.empty() ? "NONE"
                                                               : result.rejectionPredicate);
}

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
    uint32_t height,
    std::optional<KODI::VIDEO::LIBPLACEBO::RendererFieldRealizationIdentity>
        successorField) noexcept
{
  OperationClaim claim;
  if (TryAcquireOperationClaim(claim) != OperationClaimStatus::ACQUIRED)
  {
    KODI::VIDEO::LIBPLACEBO::LibplaceboRenderResult result;
    result.status = KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::CPU_BUSY;
    return result;
  }
  return SubmitImpl(claim, picture, execution, std::move(field), color, width, height,
                    std::move(successorField));
}

KODI::VIDEO::LIBPLACEBO::LibplaceboRenderResult VulkanRuntimeVideoGraph::SubmitOwned(
    OperationClaim& claim,
    const VideoPicture& picture,
    const KODI::VIDEO::QualifiedVideoExecution& execution,
    KODI::VIDEO::LIBPLACEBO::RendererFieldRealizationIdentity field,
    const KODI::VIDEO::VideoColorRenderRequest& color,
    uint32_t width,
    uint32_t height,
    std::optional<KODI::VIDEO::LIBPLACEBO::RendererFieldRealizationIdentity>
        successorField) noexcept
{
  if (!claim.IsFor(*this))
  {
    KODI::VIDEO::LIBPLACEBO::LibplaceboRenderResult result;
    result.status = KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::CPU_BUSY;
    result.rejectionPredicate = "GRAPH_OPERATION_CLAIM_MISSING_OR_STALE";
    return result;
  }
  return SubmitImpl(claim, picture, execution, std::move(field), color, width, height,
                    std::move(successorField));
}

KODI::VIDEO::LIBPLACEBO::LibplaceboRenderResult VulkanRuntimeVideoGraph::SubmitImpl(
    OperationClaim& claim,
    const VideoPicture& picture,
    const KODI::VIDEO::QualifiedVideoExecution& execution,
    KODI::VIDEO::LIBPLACEBO::RendererFieldRealizationIdentity field,
    const KODI::VIDEO::VideoColorRenderRequest& color,
    uint32_t width,
    uint32_t height,
    std::optional<KODI::VIDEO::LIBPLACEBO::RendererFieldRealizationIdentity>
        successorField) noexcept
{
  using namespace KODI::VIDEO;
  using namespace KODI::VIDEO::LIBPLACEBO;
  if (!claim.IsFor(*this))
  {
    LibplaceboRenderResult result;
    result.status = LibplaceboOperationStatus::CPU_BUSY;
    result.rejectionPredicate = "GRAPH_OPERATION_CLAIM_MISSING_OR_STALE";
    return result;
  }
  const auto retry = []
  {
    LibplaceboRenderResult result;
    result.status = LibplaceboOperationStatus::RETRY_LATER;
    return result;
  };
  const auto reject = [](const char* predicate)
  {
    LibplaceboRenderResult result;
    result.status = LibplaceboOperationStatus::INVALID_REQUEST;
    result.rejectionPredicate = predicate;
    return result;
  };

  if (!m_producer || m_pendingSubmission || m_pendingBobOperation || m_deferredJoinedSource ||
      m_producer->HasActiveTransaction() || m_producer->JoinedReadyTicket())
    return retry();

  const bool bobRequired =
      color.fieldRequirement.deinterlace == VideoScanDeinterlaceIntent::RENDER_BOB;
  std::shared_ptr<PendingBobOperation> pendingBob;
  if (bobRequired)
  {
    const auto* ticket = execution.contributors.presentationWorkTicket
                             ? &*execution.contributors.presentationWorkTicket
                             : nullptr;
    const auto field0 = MakeVideoFieldOutputOperationIdentity(
        color.fieldRequirement, picture.identity, execution.RendererExecutionGeneration(),
        m_runtimeGeneration, 0);
    const auto field1 = MakeVideoFieldOutputOperationIdentity(
        color.fieldRequirement, picture.identity, execution.RendererExecutionGeneration(),
        m_runtimeGeneration, 1);
    const auto rejectBob = [&](uint32_t predicateIndex, const char* predicate)
    {
      const uint32_t predicateBit = 1U << predicateIndex;
      if ((m_bobAdmissionDiagnosticMask.fetch_or(predicateBit, std::memory_order_relaxed) &
           predicateBit) == 0)
      {
        KODI_VIDEO_DIAGNOSTIC_LOGF(
            LOGERROR,
            "VULKAN-BOB-GRAPH-ADMISSION result=REJECTED predicate={} "
            "source={}:{}:{} handle={}:{} rendererExecutionGeneration={} "
            "runtimeGeneration={} ticketPresent={} ticketValid={} ticketIdentity={}:{} "
            "ticketSource={}:{}:{} ticketRuntimeGeneration={} "
            "field0Pass={} field0Selection={} field0OperationPresent={} field0Ordinal={} "
            "field0OperationRendererGeneration={} field0OperationRuntimeGeneration={} "
            "expectedField0Present={} field1Present={} field1Pass={} field1Selection={} "
            "field1OperationPresent={} field1Ordinal={} field1OperationRendererGeneration={} "
            "field1OperationRuntimeGeneration={} expectedField1Present={}",
            predicate, picture.identity.epoch, picture.identity.sequence,
            picture.identity.timelineGeneration, execution.Handle() ? execution.Handle()->index : 0,
            execution.Handle() ? execution.Handle()->generation : 0,
            execution.RendererExecutionGeneration(), m_runtimeGeneration, ticket != nullptr,
            ticket && ticket->IsValid(), ticket ? ticket->identity.authorityGeneration : 0,
            ticket ? ticket->identity.value : 0, ticket ? ticket->source.epoch : 0,
            ticket ? ticket->source.sequence : 0, ticket ? ticket->source.timelineGeneration : 0,
            ticket ? ticket->runtimeGeneration : 0, static_cast<int>(field.pass),
            static_cast<int>(field.field), field.outputOperation.has_value(),
            field.outputOperation
                ? static_cast<unsigned int>(field.outputOperation->sample.identity.ordinal)
                : 0U,
            field.outputOperation ? field.outputOperation->rendererExecutionGeneration : 0,
            field.outputOperation ? field.outputOperation->runtimeGeneration : 0,
            field0.has_value(), successorField.has_value(),
            successorField ? static_cast<int>(successorField->pass) : -1,
            successorField ? static_cast<int>(successorField->field) : -1,
            successorField && successorField->outputOperation.has_value(),
            successorField && successorField->outputOperation
                ? static_cast<unsigned int>(
                      successorField->outputOperation->sample.identity.ordinal)
                : 0U,
            successorField && successorField->outputOperation
                ? successorField->outputOperation->rendererExecutionGeneration
                : 0,
            successorField && successorField->outputOperation
                ? successorField->outputOperation->runtimeGeneration
                : 0,
            field1.has_value());
      }
      return reject(predicate);
    };
    // Keep each authority predicate named at the boundary that actually rejects it. This is
    // deliberately an ordered split of the previous conjunction, so the rejection result and
    // fail-closed semantics are unchanged.
    if (!ticket)
      return rejectBob(0, "BOB_WORK_TICKET_MISSING");
    if (!ticket->IsValid())
      return rejectBob(1, "BOB_WORK_TICKET_INVALID");
    if (ticket->source != picture.identity)
      return rejectBob(2, "BOB_WORK_TICKET_SOURCE_MISMATCH");
    if (ticket->runtimeGeneration != m_runtimeGeneration)
      return rejectBob(3, "BOB_WORK_TICKET_RUNTIME_GENERATION_MISMATCH");
    if (!field0 || !field1)
      return rejectBob(4, "BOB_FIELD_OPERATION_IDENTITY_UNAVAILABLE");
    if (field.pass != RendererFieldPass::FIELD0)
      return rejectBob(5, "BOB_FIRST_OPERATION_NOT_FIELD0");
    if (field.outputOperation != field0)
      return rejectBob(6, "BOB_FIELD0_OPERATION_IDENTITY_MISMATCH");
    if (field.field != (field0->sample.IsTopField() ? RendererFieldSelection::TOP
                                                    : RendererFieldSelection::BOTTOM))
      return rejectBob(7, "BOB_FIELD0_PARITY_MISMATCH");
    if (!successorField)
      return rejectBob(8, "BOB_FIELD1_OPERATION_MISSING");
    if (successorField->pass != RendererFieldPass::FIELD1)
      return rejectBob(9, "BOB_SUCCESSOR_NOT_FIELD1");
    if (successorField->outputOperation != field1)
      return rejectBob(10, "BOB_FIELD1_OPERATION_IDENTITY_MISMATCH");
    if (successorField->field != (field1->sample.IsTopField() ? RendererFieldSelection::TOP
                                                              : RendererFieldSelection::BOTTOM))
      return rejectBob(11, "BOB_FIELD1_PARITY_MISMATCH");
    try
    {
      pendingBob = std::make_shared<PendingBobOperation>(
          picture, execution, *successorField, *field0, color, width, height);
    }
    catch (...)
    {
      return rejectBob(12, "BOB_FIELD_CONTINUATION_ALLOCATION_FAILED");
    }
  }
  else if (successorField || field.pass != RendererFieldPass::FRAME ||
           field.field != RendererFieldSelection::FULL || field.outputOperation)
    return reject("NON_BOB_EXECUTION_HAS_FIELD_OPERATION");

  auto result = SubmitOperation(claim, picture, execution, std::move(field), color, width, height);
  if (result.status == LibplaceboOperationStatus::SUCCESS && pendingBob)
    m_pendingBobOperation = std::move(pendingBob);
  return result;
}

KODI::VIDEO::LIBPLACEBO::LibplaceboRenderResult VulkanRuntimeVideoGraph::SubmitOperation(
    OperationClaim& claim,
    const VideoPicture& picture,
    const KODI::VIDEO::QualifiedVideoExecution& execution,
    KODI::VIDEO::LIBPLACEBO::RendererFieldRealizationIdentity field,
    const KODI::VIDEO::VideoColorRenderRequest& color,
    uint32_t width,
    uint32_t height,
    VulkanJoinedProducerDestination* joined) noexcept
{
  if (!claim.IsFor(*this))
  {
    KODI::VIDEO::LIBPLACEBO::LibplaceboRenderResult result;
    result.status = KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::CPU_BUSY;
    return result;
  }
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
    KODI_VIDEO_DIAGNOSTIC_LOGF(LOGINFO,
                               "VULKAN-VIDEO-SUBMIT stage=GRAPH_ADMISSION acceptingNewWork=false "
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
  KODI_VIDEO_DIAGNOSTIC_LOGF(
      LOGINFO,
      "VULKAN-DECODE-GRAPH-ROUTE carrier={} layout={} route={} runtimeActive={} frame={}:{}:{}",
      hasVulkanCarrier, LayoutKindName(picture.sourceColorState.layout.kind),
      route ? ImporterKindName(*route) : "UNSUPPORTED", vulkanRuntimeActive, picture.identity.epoch,
      picture.identity.sequence, picture.identity.timelineGeneration);
  if (hasVulkanCarrier &&
      route != KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImporterKind::VULKAN_FRAME)
  {
    KODI_VIDEO_DIAGNOSTIC_LOGF(
        LOGINFO,
        "VULKAN-DECODE-GRAPH-ROUTE-FAIL reason=vulkan_carrier_did_not_select_vulkan_frame "
        "frame={}:{}:{}",
        picture.identity.epoch, picture.identity.sequence, picture.identity.timelineGeneration);
  }
  if (!IsImportRouteRuntimeEligible(route, vulkanRuntimeActive))
  {
    KODI_VIDEO_DIAGNOSTIC_LOGF(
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
    KODI_VIDEO_DIAGNOSTIC_LOGF(
        LOGINFO, "VULKAN-VIDEO-SUBMIT stage=GRAPH_ADMISSION attachmentState={} status=RETRY_LATER",
        static_cast<int>(AttachmentState()));
    KODI::VIDEO::LIBPLACEBO::LibplaceboRenderResult result;
    result.status = KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::RETRY_LATER;
    return result;
  }
  if (!m_producer || m_pendingSubmission || m_producer->HasActiveTransaction() ||
      m_producer->JoinedReadyTicket())
  {
    KODI_VIDEO_DIAGNOSTIC_LOGF(
        LOGINFO,
        "VULKAN-VIDEO-SUBMIT stage=GRAPH_ADMISSION acceptingNewWork=true status=RETRY_LATER "
        "reason=ACTIVE_TRANSACTION");
    KODI::VIDEO::LIBPLACEBO::LibplaceboRenderResult result;
    result.status = KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::RETRY_LATER;
    return result;
  }
  auto* importer = ImporterFor(picture);
  const bool softwareImporterPresent = m_softwareImporter != nullptr;
  const bool hardwareImporterPresent = m_vaapiImporter != nullptr;
  KODI_VIDEO_DIAGNOSTIC_LOGF(LOGINFO,
                             "VULKAN-VIDEO-SUBMIT stage=GRAPH_ADMISSION acceptingNewWork=true");
  KODI_VIDEO_DIAGNOSTIC_LOGF(
      LOGINFO,
      "VULKAN-VIDEO-SUBMIT stage=IMPORTER_ROUTE sourceLayout={} importerPresent={} "
      "importerKind={} importerKindNumeric={} softwareImporterPresent={} "
      "hardwareImporterPresent={}",
      LayoutKindName(picture.sourceColorState.layout.kind), importer != nullptr,
      importer ? ImporterKindName(importer->Kind()) : "UNKNOWN",
      importer ? static_cast<int>(importer->Kind()) : -1, softwareImporterPresent,
      hardwareImporterPresent);
  if (importer == nullptr)
  {
    KODI_VIDEO_DIAGNOSTIC_LOGF(
        LOGINFO, "VULKAN-VIDEO-SUBMIT stage=IMPORTER_ROUTE status=UNSUPPORTED_SOURCE_RESOURCE "
                 "reason=no_importer");
    KODI::VIDEO::LIBPLACEBO::LibplaceboRenderResult result;
    result.status = KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::UNSUPPORTED_SOURCE_RESOURCE;
    return result;
  }
  KODI_VIDEO_DIAGNOSTIC_LOGF(LOGINFO, "VULKAN-VIDEO-SUBMIT stage=ENTER_EXECUTE_PRODUCTION");
  admissionSpan.SetResult(1);
  admissionSpan.Finish();
  KODI::UTILS::FlightVideoSpan producerSpan{
      KODI::UTILS::FlightVideoStage::PRODUCER_EXECUTE_PRODUCTION, traceIdentity};
  // Secondary storage is negotiated independently of the primary decode route.
  const AVFrame* enhancement = picture.enhancementContributor
                                   ? picture.enhancementContributor->GetDecodedFrame()
                                   : nullptr;
  KODI::VIDEO::LIBPLACEBO::ILibplaceboFrameImporter* secondaryImporter =
      enhancement && enhancement->format == AV_PIX_FMT_VULKAN
          ? m_vulkanImporter.get()
          : enhancement && enhancement->format == AV_PIX_FMT_VAAPI
                ? m_vaapiImporter.get()
                : m_softwareImporter.get();
  auto result = m_producer->ExecuteProduction(picture, execution, field, color, *importer, width,
                                              height, m_runtimeGeneration, secondaryImporter,
                                              &m_preparationOwner, joined);
  producerSpan.SetResult(static_cast<uint16_t>(result.status));
  producerSpan.Finish();
  if (result.status == KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::SUCCESS)
  {
    SetPublicationSourceAuthority(picture.identity);
    using KODI::VIDEO::LIBPLACEBO::RendererCompletionState;
    const bool acceptedForSelectionTiming = result.completion &&
        result.completion->IsExactFor(ExecutionContext(), result.work) &&
        (result.completion->state == RendererCompletionState::PENDING ||
         result.completion->state == RendererCompletionState::COMPLETE);
    m_pendingSubmission = PendingSubmission{picture.identity, *execution.Handle(),
                                            ResolveCompositionColor(color),
                                            field.outputOperation, acceptedForSelectionTiming};
  }
  else if (m_producer->HasActiveTransaction())
  {
    // A failed render can follow GPU activity, so the producer keeps the transaction PENDING
    // for containment. This graph is its only reconciler: without the pending record the
    // transaction is never contained and every later submission waits behind it. The
    // publication source is not advanced, so reconciliation contains it, never publishes it.
    m_pendingSubmission = PendingSubmission{picture.identity, *execution.Handle(),
                                            ResolveCompositionColor(color),
                                            field.outputOperation, false};
  }
  return result;
}

KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileResult
VulkanRuntimeVideoGraph::ReconcilePendingSubmission() noexcept
{
  OperationClaim claim;
  if (TryAcquireOperationClaim(claim) != OperationClaimStatus::ACQUIRED)
    return {KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatus::CPU_BUSY, 0, 0, 0};
  return ReconcilePendingSubmissionOwned(claim, true);
}

KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileResult
VulkanRuntimeVideoGraph::ReconcilePendingSubmissionOwned(
    OperationClaim& claim, bool allowPendingRenderDeferral) noexcept
{
  if (!claim.IsFor(*this))
    return {KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatus::CPU_BUSY, 0, 0, 0};
  if (!m_producer)
    return {KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatus::STALE_CONTEXT, 0, 0, 0};

  // Published T reads are independent of whether another producer submission is pending.
  // Progress their exact completion records on every normal owner pass; otherwise the final
  // consumer of a source can remain retained indefinitely after its completion is signalled.
  m_producer->ProgressReadCompletions();
  ProgressProcessingReexecutionOwned(claim);
  if (!m_pendingSubmission)
  {
    // An unissued source is waiting for the existing scheduler preparation owner, not
    // a GPU marker. Generic producer progression must not materialize it or claim completion.
    if (m_deferredJoinedSource)
      return {KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatus::PENDING, 0, 1, 0};
    return ProgressPendingBobOperation(claim);
  }

  const auto pending = *m_pendingSubmission;
  // Ordinary owner passes can revisit the same pending render from several
  // compatibility entry points. Keep read completion and processing retirement
  // above this gate. With exactly one accepted, unsignalled render reservation,
  // the full completion coordinator cannot publish or terminalize anything.
  // Do not defer explicit completion consumers, submission-owned reconciliation,
  // BOB continuation, preparation reconciliation or inactive/draining graphs.
  if (allowPendingRenderDeferral && pending.acceptedForSelectionTiming &&
      !m_pendingBobOperation && m_runtimeValid &&
      m_runtimeValid->load(std::memory_order_acquire) && IsAcceptingNewWork() &&
      AttachmentState() == VulkanVideoGraphAttachmentState::ACTIVE)
  {
    const auto ticket = m_producer->PendingWorkTicket();
    if (ticket && ticket->IsValid() && ticket->source == pending.identity &&
        ticket->handle == pending.handle && m_producer->CanDeferPendingRenderReconciliation())
    {
      KODI::UTILS::FlightVideoSpan deferred{
          KODI::UTILS::FlightVideoStage::GRAPH_PENDING_RENDER_DEFER,
          m_producer->CurrentFlightIdentity()};
      using Status = KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatus;
      deferred.SetResult(static_cast<uint16_t>(Status::PENDING));
      return {Status::PENDING, 0, 1, 0};
    }
  }
  // Keep the authority snapshot serialized with the actual completion and
  // publication decision. A setter racing after a copied snapshot must not
  // leave this reconciliation authorized by an obsolete lifetime.
  std::unique_lock lifetimeLock(m_sourceLifetimeMutex);
  std::optional<::VideoSourceLifetimeIdentity> canonicalLifetime;
  canonicalLifetime = m_canonicalSourceLifetimeAuthority;
  const uint64_t canonicalAuthorityGeneration = m_canonicalSourceLifetimeAuthorityGeneration;
  const auto publicationSource = PublicationSourceAuthoritySnapshot();
  KODI_VIDEO_DIAGNOSTIC_LOGF(
      LOGINFO,
      "VULKAN-VIDEO-COMPLETION RECONCILE_ENTER source={}:{}:{} "
      "presentationSource={}:{}:{} presentationSourcePresent={} "
      "canonicalLifetime={}:{} canonicalLifetimePresent={} "
      "canonicalAuthorityGeneration={} handle={} "
      "owner=runtime_graph",
      pending.identity.epoch, pending.identity.sequence, pending.identity.timelineGeneration,
      publicationSource ? publicationSource->epoch : 0,
      publicationSource ? publicationSource->sequence : 0,
      publicationSource ? publicationSource->timelineGeneration : 0, publicationSource.has_value(),
      canonicalLifetime ? canonicalLifetime->epoch : 0,
      canonicalLifetime ? canonicalLifetime->timelineGeneration : 0, canonicalLifetime.has_value(),
      canonicalAuthorityGeneration, pending.handle.ToString());
  const auto currentSource = publicationSource.value_or(::VideoPictureIdentity{});
  const auto currentLifetime = canonicalLifetime.value_or(::VideoSourceLifetimeIdentity{});
  KODI::UTILS::FlightVideoSpan reconcileSpan{
      KODI::UTILS::FlightVideoStage::GRAPH_COMPLETION_RECONCILE,
      m_producer->CurrentFlightIdentity()};
  const auto result = m_producer->Reconcile(currentSource, currentLifetime, pending.color);
  reconcileSpan.SetResult(static_cast<uint16_t>(result.status));
  reconcileSpan.Finish();
  KODI_VIDEO_DIAGNOSTIC_LOGF(
      LOGINFO,
      "VULKAN-VIDEO-COMPLETION RECONCILE_RESULT source={}:{}:{} "
      "canonicalLifetime={}:{} canonicalAuthorityGeneration={} status={} pending={} "
      "completed={} contained={} owner=runtime_graph",
      pending.identity.epoch, pending.identity.sequence, pending.identity.timelineGeneration,
      currentLifetime.epoch, currentLifetime.timelineGeneration, canonicalAuthorityGeneration,
      KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatusName(result.status), result.pending,
      result.completed, result.contained);
  if (result.status == KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatus::SUCCESS ||
      result.status == KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatus::CONTAINED)
  {
    m_pendingSubmission.reset();
    if (!m_producer->JoinedReadyTicket())
      m_joinedIssuedGeometry.reset();
    KODI_VIDEO_DIAGNOSTIC_LOGF(LOGINFO,
                               "VULKAN-VIDEO-COMPLETION TRANSACTION_RELEASED source={}:{}:{} "
                               "owner=runtime_graph",
                               pending.identity.epoch, pending.identity.sequence,
                               pending.identity.timelineGeneration);
  }
  if (result.status == KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatus::SUCCESS)
  {
    lifetimeLock.unlock();
    if (m_pendingBobOperation)
    {
      const auto nextField = ProgressPendingBobOperation(claim);
      if (nextField.status ==
          KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatus::PENDING)
        return nextField;
    }
  }
  else if (result.status == KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatus::CONTAINED)
    m_pendingBobOperation.reset();
  return result;
}

KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileResult
VulkanRuntimeVideoGraph::ProgressPendingBobOperation(OperationClaim& claim) noexcept
{
  using KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileResult;
  using KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatus;
  using KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus;
  if (!claim.IsFor(*this) || !m_pendingBobOperation)
    return {RendererCompletionReconcileStatus::STALE_CONTEXT, 0, 0, 0};
  const auto dropBob = [this](const char* reason, RendererCompletionReconcileStatus status)
  {
    const auto& source = m_pendingBobOperation->picture.identity;
    const auto publicationSource = PublicationSourceAuthoritySnapshot();
    KODI_VIDEO_DIAGNOSTIC_LOG(LOGWARNING,
                              "VULKAN-VIDEO-BOB successor=DROPPED reason={} source={}:{}:{} "
                              "publicationSource={}:{}:{} publicationSourcePresent={}",
                              reason, source.epoch, source.sequence, source.timelineGeneration,
                              publicationSource ? publicationSource->epoch : 0,
                              publicationSource ? publicationSource->sequence : 0,
                              publicationSource ? publicationSource->timelineGeneration : 0,
                              publicationSource.has_value());
    m_pendingBobOperation.reset();
    return RendererCompletionReconcileResult{status, 0, 0, 0};
  };
  if (!m_producer || !m_runtimeValid || !m_runtimeValid->load(std::memory_order_acquire) ||
      AttachmentState() != VulkanVideoGraphAttachmentState::ACTIVE || !IsAcceptingNewWork())
    return dropBob("GRAPH_NOT_ACCEPTING", RendererCompletionReconcileStatus::STALE_CONTEXT);
  if (m_pendingSubmission || m_producer->HasActiveTransaction())
    return {RendererCompletionReconcileStatus::PENDING, 0, 1, 0};

  const auto ticket = m_pendingBobOperation->execution.contributors.presentationWorkTicket;
  if (!ticket || !ticket->IsValid() || ticket->source != m_pendingBobOperation->picture.identity ||
      ticket->runtimeGeneration != m_runtimeGeneration)
    return dropBob("WORK_TICKET_NOT_CURRENT", RendererCompletionReconcileStatus::STALE_IDENTITY);

  std::optional<::VideoSourceLifetimeIdentity> canonicalLifetime;
  {
    std::lock_guard lifetimeLock(m_sourceLifetimeMutex);
    canonicalLifetime = m_canonicalSourceLifetimeAuthority;
  }
  const auto source = m_pendingBobOperation->picture.identity;
  const bool lifetimeCurrent = canonicalLifetime && canonicalLifetime->IsValid() &&
                               canonicalLifetime->epoch == source.epoch &&
                               canonicalLifetime->timelineGeneration ==
                                   source.timelineGeneration;
  if (!lifetimeCurrent)
    return dropBob("SOURCE_LIFETIME_NOT_CURRENT",
                   RendererCompletionReconcileStatus::STALE_IDENTITY);

  // Field 1 continues the exact field-0 output of the same work ticket. Its
  // authority is that output's continued existence in the completed-target
  // publication, not the presented-frame projection held in
  // m_publicationSourceAuthority: production runs ahead of presentation, so
  // that projection names an older frame (or none, between selections) while
  // this source's field 0 is legitimately queued or already published.
  //
  // A queued preparation target remains owned by its exact ticket until
  // adoption. Never let field 1 replace that candidate before adoption.
  if (m_producer->HasPreparedCandidate(*ticket) ||
      m_pendingBobOperation->waitForFirstFieldAdoption)
    return {RendererCompletionReconcileStatus::PENDING, 0, 1, 0};
  if (!ObserveExactPublicationOwned(claim, source,
                                    m_pendingBobOperation->firstFieldOperation,
                                    m_pendingBobOperation->firstFieldOperation
                                        .rendererExecutionGeneration))
    return dropBob("FIRST_FIELD_OUTPUT_NOT_LIVE",
                   RendererCompletionReconcileStatus::STALE_IDENTITY);

  const auto result = SubmitOperation(claim, m_pendingBobOperation->picture,
                                      m_pendingBobOperation->execution,
                                      m_pendingBobOperation->successorField,
                                      m_pendingBobOperation->color,
                                      m_pendingBobOperation->width,
                                      m_pendingBobOperation->height);
  if (result.status == LibplaceboOperationStatus::SUCCESS)
    m_pendingBobOperation.reset();
  else if (result.status == LibplaceboOperationStatus::CPU_BUSY)
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(LOGDEBUG,
                              "VULKAN-VIDEO-BOB successor=DEFERRED reason=GRAPH_OPERATION_BUSY "
                              "source={}:{}:{} ticket={}",
                              source.epoch, source.sequence, source.timelineGeneration,
                              ticket->identity.value);
    return {RendererCompletionReconcileStatus::CPU_BUSY, 0, 0, 0};
  }
  else if (result.status != LibplaceboOperationStatus::RETRY_LATER)
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGERROR,
        "VULKAN-VIDEO-BOB successor=REJECTED source={}:{}:{} ticket={} status={} predicate={}",
        source.epoch, source.sequence, source.timelineGeneration, ticket->identity.value,
        static_cast<int>(result.status),
        result.rejectionPredicate.empty() ? "NONE" : result.rejectionPredicate);
    m_pendingBobOperation.reset();
    return {RendererCompletionReconcileStatus::STALE_IDENTITY, 0, 0, 0};
  }
  return {RendererCompletionReconcileStatus::PENDING, 0, 1, 0};
}

KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileResult VulkanRuntimeVideoGraph::
    ReconcilePendingSubmissionForPreparation(
        CRenderManager& renderManager,
        const KODI::VIDEO::VideoPresentationPreparationSnapshot& snapshot) noexcept
{
  OperationClaim claim;
  if (TryAcquireOperationClaim(claim) != OperationClaimStatus::ACQUIRED)
  {
    RequestProducerProgressOnOperationRelease();
    return {KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatus::CPU_BUSY, 0, 0, 0};
  }
  return ReconcilePendingSubmissionForPreparationOwned(claim, renderManager, snapshot);
}

KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileResult VulkanRuntimeVideoGraph::
    ReconcilePendingSubmissionForPreparationOwned(
        OperationClaim& claim,
        CRenderManager& renderManager,
        const KODI::VIDEO::VideoPresentationPreparationSnapshot& snapshot) noexcept
{
  using KODI::VIDEO::VideoPresentationWorkTicketState;
  using KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileResult;
  using KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatus;
  if (!claim.IsFor(*this))
    return {RendererCompletionReconcileStatus::CPU_BUSY, 0, 0, 0};
  if (!m_producer || !snapshot.IsValid() || !m_runtimeValid ||
      !m_runtimeValid->load(std::memory_order_acquire) ||
      AttachmentState() != VulkanVideoGraphAttachmentState::ACTIVE || !IsAcceptingNewWork())
    return {RendererCompletionReconcileStatus::STALE_IDENTITY, 0, 0, 0};

  // Joined results do not have a raw video publication or preparation read.
  if (m_deferredJoinedSource || m_producer->HasJoinedTransaction() ||
      m_producer->JoinedReadyTicket())
    return {RendererCompletionReconcileStatus::STALE_IDENTITY, 0, 0, 0};
  const auto pending = m_pendingSubmission;
  const auto producerTicket = m_producer->PendingWorkTicket();
  const auto current = renderManager.GetVideoPresentationInfo();
  if (current.valid == false || current.current == false ||
      current.identity == snapshot.workTicket.source ||
      renderManager.GetVideoPresentationWorkTicketState(snapshot.workTicket) !=
          VideoPresentationWorkTicketState::VALID ||
      !renderManager.ValidateVideoPresentationPreparationSnapshot(snapshot))
    return {RendererCompletionReconcileStatus::STALE_IDENTITY, 0, 0, 0};

  if (pending)
  {
    const bool submissionStillInFlight = producerTicket && *producerTicket == snapshot.workTicket;
    const bool alreadyReconciled =
        !producerTicket && m_producer->HasPreparedCandidate(snapshot.workTicket);
    if ((!submissionStillInFlight && !alreadyReconciled) ||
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

  // A previous producer reconciliation can complete before the graph retains
  // the exact preparation read. Keep m_pendingSubmission until that read is
  // acquired, so CPU_BUSY/PENDING never follows a terminalized graph request.
  // On retry, recognize the already prepared exact ticket and retry only the
  // read transfer instead of reconciling a producer transaction a second time.
  if (!pending || (!producerTicket && m_producer->HasPreparedCandidate(snapshot.workTicket)))
  {
    const auto read = RetainPreparedReadImpl(claim, renderManager, snapshot);
    if (read == VulkanCompletedVideoTargetReadStatus::CPU_BUSY)
      return {RendererCompletionReconcileStatus::CPU_BUSY, 0, 0, 0};
    if (read == VulkanCompletedVideoTargetReadStatus::STALE_SOURCE)
      static_cast<void>(RevokePreparedCandidate(claim, snapshot.workTicket));
    if (read == VulkanCompletedVideoTargetReadStatus::ACQUIRED && pending)
      m_pendingSubmission.reset();
    bool lifetimeStillCurrent{};
    {
      std::lock_guard lifetimeLock(m_sourceLifetimeMutex);
      lifetimeStillCurrent = canonicalGeneration == m_canonicalSourceLifetimeAuthorityGeneration &&
                             canonicalLifetime == m_canonicalSourceLifetimeAuthority;
    }
    if (!lifetimeStillCurrent)
    {
      static_cast<void>(RevokePreparedCandidate(claim, snapshot.workTicket));
      return {RendererCompletionReconcileStatus::STALE_IDENTITY, 0, 0, 0};
    }
    return read == VulkanCompletedVideoTargetReadStatus::ACQUIRED
               ? RendererCompletionReconcileResult{RendererCompletionReconcileStatus::SUCCESS, 0, 0,
                                                   0}
               : RendererCompletionReconcileResult{RendererCompletionReconcileStatus::PENDING, 0, 1,
                                                   0};
  }

  KODI::UTILS::FlightVideoSpan reconcileSpan{
      KODI::UTILS::FlightVideoStage::GRAPH_COMPLETION_RECONCILE,
      m_producer->CurrentFlightIdentity()};
  const auto result = m_producer->ReconcileForPreparation(renderManager, snapshot, current.identity,
                                                          pending->color);
  reconcileSpan.SetResult(static_cast<uint16_t>(result.status));
  reconcileSpan.Finish();
  if (result.status == RendererCompletionReconcileStatus::CONTAINED)
    m_pendingSubmission.reset();
  if (result.status == RendererCompletionReconcileStatus::SUCCESS)
  {
    const auto read = RetainPreparedReadImpl(claim, renderManager, snapshot);
    if (read == VulkanCompletedVideoTargetReadStatus::ACQUIRED)
      m_pendingSubmission.reset();
    if (read != VulkanCompletedVideoTargetReadStatus::ACQUIRED)
    {
      if (read == VulkanCompletedVideoTargetReadStatus::CPU_BUSY)
        return {RendererCompletionReconcileStatus::CPU_BUSY, result.completed, 0, result.contained};
      if (read == VulkanCompletedVideoTargetReadStatus::STALE_SOURCE)
        static_cast<void>(RevokePreparedCandidate(claim, snapshot.workTicket));
      return {read == VulkanCompletedVideoTargetReadStatus::PENDING
                  ? RendererCompletionReconcileStatus::PENDING
                  : RendererCompletionReconcileStatus::STALE_IDENTITY,
              result.completed, 1, result.contained};
    }
  }
  bool lifetimeStillCurrent{};
  {
    std::lock_guard lifetimeLock(m_sourceLifetimeMutex);
    lifetimeStillCurrent = canonicalGeneration == m_canonicalSourceLifetimeAuthorityGeneration &&
                           canonicalLifetime == m_canonicalSourceLifetimeAuthority;
  }
  if (!lifetimeStillCurrent)
  {
    static_cast<void>(RevokePreparedCandidate(claim, snapshot.workTicket));
    return {RendererCompletionReconcileStatus::STALE_IDENTITY, result.completed, result.pending,
            result.contained};
  }
  KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
      KODI::UTILS::VideoDiagnosticCategory::VIDEO,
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
  OperationClaim claim;
  if (TryAcquireOperationClaim(claim) != OperationClaimStatus::ACQUIRED)
    return VulkanCompletedVideoTargetReadStatus::CPU_BUSY;
  return AcquirePreparationReadImpl(claim, renderManager, snapshot, lease);
}

VulkanCompletedVideoTargetReadStatus VulkanRuntimeVideoGraph::AcquirePreparationReadImpl(
    OperationClaim& claim,
    CRenderManager& renderManager,
    const KODI::VIDEO::VideoPresentationPreparationSnapshot& snapshot,
    VulkanCompletedVideoTargetPreparationReadLease& lease) noexcept
{
  lease = {};
  if (!claim.IsFor(*this) || !m_producer || !m_runtimeValid ||
      !m_runtimeValid->load(std::memory_order_acquire) ||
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
  OperationClaim claim;
  if (TryAcquireOperationClaim(claim) != OperationClaimStatus::ACQUIRED)
    return VulkanCompletedVideoTargetReadStatus::CPU_BUSY;
  return RetainPreparedReadOwned(claim, renderManager, snapshot);
}

VulkanCompletedVideoTargetReadStatus VulkanRuntimeVideoGraph::RetainPreparedReadImpl(
    OperationClaim& claim,
    CRenderManager& renderManager,
    const KODI::VIDEO::VideoPresentationPreparationSnapshot& snapshot) noexcept
{
  if (!claim.IsFor(*this) || !snapshot.IsValid() ||
      renderManager.GetVideoPresentationWorkTicketState(snapshot.workTicket) !=
          KODI::VIDEO::VideoPresentationWorkTicketState::VALID ||
      !renderManager.ValidateVideoPresentationPreparationSnapshot(snapshot))
    return VulkanCompletedVideoTargetReadStatus::STALE_SOURCE;

  std::unique_lock preparedReadLock{m_preparationReadMutex, std::try_to_lock};
  if (!preparedReadLock.owns_lock())
    return VulkanCompletedVideoTargetReadStatus::CPU_BUSY;
  if (m_preparationRead && m_preparationRead->IsValid())
    return m_preparationRead->WorkTicket() == snapshot.workTicket
               ? VulkanCompletedVideoTargetReadStatus::ACQUIRED
               : VulkanCompletedVideoTargetReadStatus::STALE_SOURCE;
  VulkanCompletedVideoTargetPreparationReadLease lease;
  const auto status = AcquirePreparationReadImpl(claim, renderManager, snapshot, lease);
  if (status == VulkanCompletedVideoTargetReadStatus::ACQUIRED)
  {
    m_preparationRead.emplace(std::move(lease));
    if (m_pendingBobOperation &&
        m_pendingBobOperation->picture.identity == snapshot.workTicket.source &&
        snapshot.fieldOutputOperation &&
        snapshot.fieldOutputOperation->sample.identity.ordinal == 0)
      m_pendingBobOperation->waitForFirstFieldAdoption = true;
  }
  return status;
}

VulkanCompletedVideoTargetReadStatus VulkanRuntimeVideoGraph::RetainPreparedReadOwned(
    OperationClaim& claim,
    CRenderManager& renderManager,
    const KODI::VIDEO::VideoPresentationPreparationSnapshot& snapshot) noexcept
{
  return RetainPreparedReadImpl(claim, renderManager, snapshot);
}

VulkanPreparedReadObservation VulkanRuntimeVideoGraph::ObservePreparedRead() const noexcept
{
  OperationClaim claim;
  if (const_cast<VulkanRuntimeVideoGraph*>(this)->TryAcquireOperationClaim(claim) !=
      OperationClaimStatus::ACQUIRED)
    return {VulkanPreparedReadAccessStatus::BUSY, std::nullopt};
  std::unique_lock preparedReadLock{m_preparationReadMutex, std::try_to_lock};
  if (!preparedReadLock.owns_lock())
    return {VulkanPreparedReadAccessStatus::BUSY, std::nullopt};
  if (!m_preparationRead)
    return {VulkanPreparedReadAccessStatus::ABSENT, std::nullopt};
  if (!m_preparationRead->IsValid())
    return {VulkanPreparedReadAccessStatus::STALE, std::nullopt};

  const auto view = m_preparationRead->View();
  VulkanPreparedReadFacts facts{m_preparationRead->WorkTicket(),
                                m_preparationRead->Identity(),
                                view.source,
                                view.publicationIdentity,
                                view.targetGeneration,
                                view.imageGeneration,
                                view.extent};
  return {VulkanPreparedReadAccessStatus::ACQUIRED, std::move(facts)};
}

VulkanPreparedReadTransfer VulkanRuntimeVideoGraph::TakePreparedRead(
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket) noexcept
{
  OperationClaim claim;
  if (TryAcquireOperationClaim(claim) != OperationClaimStatus::ACQUIRED)
    return {VulkanPreparedReadAccessStatus::BUSY, std::nullopt};
  return TakePreparedReadOwned(claim, ticket);
}

VulkanPreparedReadTransfer VulkanRuntimeVideoGraph::TakePreparedReadOwned(
    OperationClaim& claim,
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket) noexcept
{
  if (!claim.IsFor(*this))
    return {VulkanPreparedReadAccessStatus::BUSY, std::nullopt};
  std::unique_lock preparedReadLock{m_preparationReadMutex, std::try_to_lock};
  if (!preparedReadLock.owns_lock())
    return {VulkanPreparedReadAccessStatus::BUSY, std::nullopt};
  if (!m_preparationRead)
    return {VulkanPreparedReadAccessStatus::ABSENT, std::nullopt};
  if (!m_preparationRead->IsValid() || m_preparationRead->WorkTicket() != ticket)
    return {VulkanPreparedReadAccessStatus::STALE, std::nullopt};
  auto lease = std::move(*m_preparationRead);
  m_preparationRead.reset();
  return {VulkanPreparedReadAccessStatus::ACQUIRED, std::move(lease)};
}

VulkanPreparedReadAccessStatus VulkanRuntimeVideoGraph::ProgressPreparedRead(
    CRenderManager& renderManager) noexcept
{
  OperationClaim claim;
  if (TryAcquireOperationClaim(claim) != OperationClaimStatus::ACQUIRED)
    return VulkanPreparedReadAccessStatus::BUSY;
  return ProgressPreparedReadOwned(claim, renderManager);
}

VulkanPreparedReadAccessStatus VulkanRuntimeVideoGraph::ProgressPreparedReadOwned(
    OperationClaim& claim,
    CRenderManager& renderManager) noexcept
{
  if (!claim.IsFor(*this))
    return VulkanPreparedReadAccessStatus::BUSY;
  std::unique_lock preparedReadLock{m_preparationReadMutex, std::try_to_lock};
  if (!preparedReadLock.owns_lock())
    return VulkanPreparedReadAccessStatus::BUSY;
  if (!m_preparationRead || !m_preparationRead->IsValid())
  {
    m_preparationRead.reset();
    return VulkanPreparedReadAccessStatus::ABSENT;
  }
  const auto& snapshot = m_preparationRead->PreparationSnapshot();
  if (renderManager.GetVideoPresentationWorkTicketState(snapshot.workTicket) ==
          KODI::VIDEO::VideoPresentationWorkTicketState::VALID &&
      renderManager.ValidateVideoPresentationPreparationSnapshot(snapshot))
    return VulkanPreparedReadAccessStatus::ACQUIRED;

  const auto source = snapshot.workTicket.source;
  const auto workTicket = snapshot.workTicket;
  const auto ticket = workTicket.identity.value;
  const auto release = m_preparationRead->ReleaseUnconsumed();
  if (release == VulkanCompletedVideoTargetReadStatus::CPU_BUSY)
    return VulkanPreparedReadAccessStatus::BUSY;
  if (release == VulkanCompletedVideoTargetReadStatus::ACQUIRED)
    m_preparationRead.reset();
  const bool candidateRevoked = release == VulkanCompletedVideoTargetReadStatus::ACQUIRED &&
                                RevokePreparedCandidateImpl(workTicket, preparedReadLock);
  KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
      KODI::UTILS::VideoDiagnosticCategory::VIDEO, candidateRevoked ? LOGDEBUG : LOGWARNING,
      "VULKAN-VIDEO-PREPARATION queued_read_revoked source={}:{}:{} ticket={} "
      "result={} candidateRetired={} targetRetainedByOtherOwners={}",
      source.epoch, source.sequence, source.timelineGeneration, ticket, static_cast<int>(release),
      candidateRevoked, !candidateRevoked);
  return release == VulkanCompletedVideoTargetReadStatus::ACQUIRED
             ? VulkanPreparedReadAccessStatus::STALE
             : VulkanPreparedReadAccessStatus::BUSY;
}

bool VulkanRuntimeVideoGraph::RevokePreparedCandidate(
    OperationClaim& claim,
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket) noexcept
{
  if (!claim.IsFor(*this))
    return false;
  std::unique_lock preparedReadLock{m_preparationReadMutex, std::try_to_lock};
  if (!preparedReadLock.owns_lock())
    return false;
  return RevokePreparedCandidateImpl(ticket, preparedReadLock);
}

bool VulkanRuntimeVideoGraph::RevokePreparedCandidateImpl(
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
    std::unique_lock<std::mutex>& preparedReadLock) noexcept
{
  if (!preparedReadLock.owns_lock())
    return false;
  if (!m_producer)
    return false;
  if (m_preparationRead && m_preparationRead->WorkTicket() == ticket)
  {
    const auto released = m_preparationRead->ReleaseUnconsumed();
    if (released != VulkanCompletedVideoTargetReadStatus::ACQUIRED)
      return false;
    m_preparationRead.reset();
  }
  const bool revoked = m_producer->RevokePreparedCandidate(ticket);
  if (revoked && m_pendingBobOperation &&
      m_pendingBobOperation->execution.contributors.presentationWorkTicket == ticket)
    m_pendingBobOperation.reset();
  // A prepared candidate exists only after the producer completed and cleared the
  // submission's transaction. Revoking it retires the last owner of that work, so the
  // graph's accepted submission for the same ticket is terminal here. Leaving it set
  // would block every later submission behind a transaction the producer no longer has.
  const auto producerTicket = m_producer->PendingWorkTicket();
  if (revoked && m_pendingSubmission && m_pendingSubmission->identity == ticket.source &&
      m_pendingSubmission->handle == ticket.handle &&
      (!producerTicket || *producerTicket != ticket))
  {
    KODI_VIDEO_DIAGNOSTIC_LOGF(LOGINFO,
                               "VULKAN-VIDEO-COMPLETION TRANSACTION_RELEASED source={}:{}:{} "
                               "reason=PREPARED_CANDIDATE_REVOKED owner=runtime_graph",
                               ticket.source.epoch, ticket.source.sequence,
                               ticket.source.timelineGeneration);
    m_pendingSubmission.reset();
  }
  return revoked;
}

VulkanCompletedVideoTargetPublicationStatus VulkanRuntimeVideoGraph::AdoptPrepared(
    CRenderManager& renderManager,
    const KODI::VIDEO::VideoPresentationPreparationSnapshot& snapshot) noexcept
{
  OperationClaim claim;
  if (TryAcquireOperationClaim(claim) != OperationClaimStatus::ACQUIRED)
    return VulkanCompletedVideoTargetPublicationStatus::CPU_BUSY;
  return AdoptPreparedOwned(claim, renderManager, snapshot);
}

VulkanCompletedVideoTargetPublicationStatus VulkanRuntimeVideoGraph::AdoptPreparedOwned(
    OperationClaim& claim,
    CRenderManager& renderManager,
    const KODI::VIDEO::VideoPresentationPreparationSnapshot& snapshot) noexcept
{
  if (!claim.IsFor(*this))
    return VulkanCompletedVideoTargetPublicationStatus::CPU_BUSY;
  std::unique_lock preparedReadLock{m_preparationReadMutex, std::try_to_lock};
  if (!preparedReadLock.owns_lock())
    return VulkanCompletedVideoTargetPublicationStatus::CPU_BUSY;
  return AdoptPreparedImpl(claim, renderManager, snapshot);
}

VulkanCompletedVideoTargetPublicationStatus VulkanRuntimeVideoGraph::AdoptPreparedImpl(
    OperationClaim& claim,
    CRenderManager& renderManager,
    const KODI::VIDEO::VideoPresentationPreparationSnapshot& snapshot) noexcept
{
  if (!claim.IsFor(*this))
    return VulkanCompletedVideoTargetPublicationStatus::CPU_BUSY;
  const auto current = renderManager.GetVideoPresentationInfo();
  if (!m_producer || !m_runtimeValid || !m_runtimeValid->load(std::memory_order_acquire) ||
      AttachmentState() != VulkanVideoGraphAttachmentState::ACTIVE || !current.valid ||
      !current.current || current.identity != snapshot.workTicket.source || !current.workTicket ||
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
      KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
          KODI::UTILS::VideoDiagnosticCategory::VIDEO, LOGWARNING,
          "VULKAN-VIDEO-PREPARATION selected_read_release_pending source={}:{}:{} ticket={} "
          "status={}",
          snapshot.workTicket.source.epoch, snapshot.workTicket.source.sequence,
          snapshot.workTicket.source.timelineGeneration, snapshot.workTicket.identity.value,
          static_cast<int>(released));
  }
  if (adopted == VulkanCompletedVideoTargetPublicationStatus::SUCCESS && m_pendingBobOperation &&
      m_pendingBobOperation->picture.identity == snapshot.workTicket.source &&
      snapshot.fieldOutputOperation &&
      snapshot.fieldOutputOperation->sample.identity.ordinal == 0)
    m_pendingBobOperation->waitForFirstFieldAdoption = false;
  return adopted;
}

RendererRetirementNotificationStatus VulkanRuntimeVideoGraph::RetireFrame(
    const RenderFrameHandle& handle, RendererRetirementReason reason)
{
  OperationClaim claim;
  if (TryAcquireOperationClaim(claim) != OperationClaimStatus::ACQUIRED)
    return RendererRetirementNotificationStatus::OPERATION_BUSY;
  return RetireFrameOwned(claim, handle, reason);
}

RendererRetirementNotificationStatus VulkanRuntimeVideoGraph::RetireFrameOwned(
    OperationClaim& claim,
    const RenderFrameHandle& handle,
    RendererRetirementReason reason)
{
  if (!claim.IsFor(*this))
    return RendererRetirementNotificationStatus::OPERATION_BUSY;
  if (!m_producer || !m_runtimeValid || !m_runtimeValid->load(std::memory_order_acquire))
    return RendererRetirementNotificationStatus::CONTEXT_UNAVAILABLE;
  const auto retained = m_retainedJoinedSources.find(handle.index);
  if (retained != m_retainedJoinedSources.end() && retained->second.ticket.handle == handle)
    m_retainedJoinedSources.erase(retained);
  if (m_deferredJoinedSource && m_deferredJoinedSource->ticket.handle == handle)
  {
    auto& source = *m_deferredJoinedSource;
    if (source.attempted)
    {
      const auto retained = m_producer->ObserveRetainedRendererFrame(handle);
      if (!retained)
        return RendererRetirementNotificationStatus::BACKEND_ERROR;
      if (*retained)
      {
        // The original producer now owns the source; use its ordinary retirement path.
        m_deferredJoinedSource.reset();
        return m_producer->RetireRendererFrame(handle, reason);
      }
    }
    if (source.retiring)
      return RendererRetirementNotificationStatus::ALREADY_RETIRING;
    source.retiring = true;
    return RendererRetirementNotificationStatus::ACCEPTED;
  }
  if (m_joinedIssuedGeometry && m_joinedIssuedGeometry->first.handle == handle)
    m_joinedIssuedGeometry.reset();
  return m_producer->RetireRendererFrame(handle, reason);
}

RendererReleaseStatus VulkanRuntimeVideoGraph::TryReleaseBuffer(const RenderFrameHandle& handle)
{
  OperationClaim claim;
  if (TryAcquireOperationClaim(claim) != OperationClaimStatus::ACQUIRED)
    return RendererReleaseStatus::PENDING_OPERATION;
  return TryReleaseBufferOwned(claim, handle);
}

RendererReleaseStatus VulkanRuntimeVideoGraph::TryReleaseBufferOwned(
    OperationClaim& claim, const RenderFrameHandle& handle)
{
  if (!claim.IsFor(*this))
    return RendererReleaseStatus::PENDING_OPERATION;
  if (!m_producer || !m_runtimeValid || !m_runtimeValid->load(std::memory_order_acquire))
    return RendererReleaseStatus::SYNC_ERROR;
  if (m_deferredJoinedSource && m_deferredJoinedSource->ticket.handle == handle)
  {
    const auto& source = *m_deferredJoinedSource;
    if (!source.retiring)
      return RendererReleaseStatus::PENDING;
    if (source.attempted &&
        m_producer->ObserveRetainedRendererFrame(handle) != std::optional{false})
      return RendererReleaseStatus::SYNC_ERROR;
    m_deferredJoinedSource.reset();
    return RendererReleaseStatus::RELEASED;
  }
  if (!m_softwareImporter || !m_vaapiImporter)
    return RendererReleaseStatus::BACKEND_ERROR;
  const auto result = m_producer->ReleaseRendererFrame(handle, *m_softwareImporter, *m_vaapiImporter,
                                                      m_vulkanImporter.get());
  if (result == RendererReleaseStatus::RELEASED)
  {
    const auto retained = m_retainedJoinedSources.find(handle.index);
    if (retained != m_retainedJoinedSources.end() && retained->second.ticket.handle == handle)
      m_retainedJoinedSources.erase(retained);
  }
  return result;
}

std::pair<VulkanRuntimeVideoGraphStatus, std::unique_ptr<VulkanRuntimeVideoGraph>>
VulkanRuntimeVideoGraph::Create(const VulkanRuntimeVideoGraphInput& input)
{
  if (input.outputPolicy && !input.outputPolicy->IsValid())
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(LOGINFO,
                              "VULKAN-VIDEO-PREPARE phase=VIDEO_GRAPH_CREATE status=INVALID_INPUT "
                              "reason=OUTPUT_POLICY_INVALID");
    return {VulkanRuntimeVideoGraphStatus::INVALID_INPUT, nullptr};
  }
  if (!input.foundation.HasDevice() || input.foundation.Device().Get() == VK_NULL_HANDLE)
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(LOGINFO,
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
    KODI_VIDEO_DIAGNOSTIC_LOG(LOGINFO,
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
