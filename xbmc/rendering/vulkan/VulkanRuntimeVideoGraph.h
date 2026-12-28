#pragma once

#include "VulkanLibplaceboProducerBundle.h"
#include "cores/VideoPlayer/VideoPresentationGeometry.h"
#include "VulkanNativeOutputPolicy.h"
#include "VulkanRuntimeFoundation.h"
#include "VulkanRuntimeVideoGraphProvider.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboFrameImporter.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboPeakDetectionCapability.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboResourcePreparationOwner.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/VaapiDmaBufFrameImporter.h"
#if defined(HAVE_LIBVA)
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/VaapiDmaBufExportAdapter.h"
#endif
#include "cores/VideoPlayer/VideoRenderers/BaseRenderer.h"
#include "rendering/GraphicsExecutionContext.h"

#include "VulkanOperationOrderGate.h"

#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>

namespace KODI::RENDERING::VULKAN
{
namespace TEST
{
class VulkanRuntimeVideoGraphTestAccess;
}

//! Exact visible-picture mapping for joined SDR. Partial destinations are rasterized
//! once, with the same rectangle used for reconstruction, GUI sampling and bar writes.
//! Cropped, clipped, rotated or warped source mappings remain on the ordinary route.
[[nodiscard]] std::optional<KODI::VIDEO::TargetPixelBounds> ResolveVulkanJoinedVideoRectangle(
    const KODI::VIDEO::VideoPresentationGeometryPublication& publication,
    KODI::VIDEO::PixelExtent outputExtent,
    bool allowPartialCanvas) noexcept;

enum class VulkanRuntimeVideoGraphStatus
{
  SUCCESS,
  INVALID_INPUT,
  PRODUCER_FAILED,
};

enum class VulkanPreparedReadAccessStatus
{
  ACQUIRED,
  BUSY,
  ABSENT,
  STALE,
};

//! Pointer-free facts observed while the graph's prepared-read lock was held.
//! These facts do not authorize use of the underlying Vulkan image; consumers
//! must obtain the move-only lease through TakePreparedRead().
struct VulkanPreparedReadFacts
{
  KODI::VIDEO::VideoPresentationWorkTicket workTicket;
  KODI::VIDEO::LIBPLACEBO::RendererPreparationReadIdentity readIdentity;
  VideoPictureIdentity source;
  uint64_t publicationIdentity{};
  uint64_t targetGeneration{};
  uint64_t imageGeneration{};
  VkExtent2D extent{};
};

struct VulkanPreparedReadObservation
{
  VulkanPreparedReadAccessStatus status{VulkanPreparedReadAccessStatus::ABSENT};
  std::optional<VulkanPreparedReadFacts> facts;
};

struct VulkanPreparedReadTransfer
{
  VulkanPreparedReadAccessStatus status{VulkanPreparedReadAccessStatus::ABSENT};
  std::optional<VulkanCompletedVideoTargetPreparationReadLease> lease;
};

// Topology admission is distinct from producer lifetime and GPU execution.
// A graph can be published to renderer creation while waiting for the existing
// coordinator transaction to reach its normal rearm boundary.
enum class VulkanVideoGraphAttachmentState
{
  ACTIVE,
  PENDING,
  CANCELLED,
  RETIRED,
};

struct VulkanRuntimeVideoGraphInput
{
  VulkanRuntimeFoundation& foundation;
  VulkanLibplaceboProducerBundleRequest request;
  uint64_t runtimeGeneration{};
  std::optional<VulkanNativeOutputPolicySnapshot> outputPolicy;

  VulkanRuntimeVideoGraphInput(
      VulkanRuntimeFoundation& foundation,
      VulkanLibplaceboProducerBundleRequest request,
      uint64_t runtimeGeneration = 0,
      std::optional<VulkanNativeOutputPolicySnapshot> outputPolicy = std::nullopt)
    : foundation(foundation),
      request(std::move(request)),
      runtimeGeneration(runtimeGeneration),
      outputPolicy(std::move(outputPolicy))
  {
  }
};

class VulkanRuntimeVideoGraph final : public VulkanRuntimeVideoGraphProvider,
                                      private IVulkanCompletedVideoTargetOperationOrder
{
public:
  //! Nonblocking reservation for this graph's synchronous producer transaction. It owns CPU
  //! operation ordering only and never represents GPU completion or resource lifetime.
  class OperationClaim final
  {
  public:
    OperationClaim() = default;
    ~OperationClaim() { Reset(); }
    OperationClaim(const OperationClaim&) = delete;
    OperationClaim& operator=(const OperationClaim&) = delete;
    OperationClaim(OperationClaim&& other) noexcept { *this = std::move(other); }
    OperationClaim& operator=(OperationClaim&& other) noexcept
    {
      if (this == &other)
        return *this;
      Reset();
      m_graph = std::exchange(other.m_graph, nullptr);
      m_runtimeGeneration = std::exchange(other.m_runtimeGeneration, 0);
      m_executionContext = std::exchange(other.m_executionContext, {});
      return *this;
    }
    [[nodiscard]] explicit operator bool() const noexcept { return m_graph != nullptr; }
    [[nodiscard]] bool IsFor(const VulkanRuntimeVideoGraph& graph) const noexcept
    {
      return m_graph == &graph && m_runtimeGeneration == graph.m_runtimeGeneration &&
             m_executionContext == graph.m_identity &&
             graph.m_operationOrder.IsHeld();
    }

  private:
    friend class VulkanRuntimeVideoGraph;
    explicit OperationClaim(VulkanRuntimeVideoGraph* graph) noexcept
      : m_graph(graph), m_runtimeGeneration(graph->m_runtimeGeneration),
        m_executionContext(graph->m_identity)
    {
    }
    void Reset() noexcept
    {
      if (m_graph)
      {
        m_graph->ReleaseOperationOrder();
        m_graph = nullptr;
        m_runtimeGeneration = 0;
        m_executionContext = {};
      }
    }
    VulkanRuntimeVideoGraph* m_graph{};
    uint64_t m_runtimeGeneration{};
    GraphicsExecutionContextIdentity m_executionContext;
  };

  enum class OperationClaimStatus : uint8_t
  {
    ACQUIRED,
    BUSY,
  };

  enum class AttachmentPendingStatus : uint8_t
  {
    PENDING,
    BUSY,
    NOT_PRISTINE,
  };

  struct ProducerStateFacts
  {
    bool producerTransactionActive{};
    bool outstandingPreparationResource{};
    std::optional<KODI::VIDEO::VideoPresentationWorkTicket> pendingWorkTicket;
    std::optional<KODI::VIDEO::VideoPresentationWorkTicket> preparedCandidateTicket;
    KODI::UTILS::FlightVideoWorkIdentity flightIdentity;
    bool pendingSubmission{};
    bool pendingSubmissionAccepted{};
    // An admitted CPU source has no GPU marker and is not a selection timing witness.
    std::optional<KODI::VIDEO::VideoPresentationWorkTicket> deferredJoinedTicket;
    bool deferredJoinedAttempted{};
    bool deferredJoinedRetiring{};
    bool joinedSubmission{};
    std::optional<KODI::VIDEO::VideoPresentationWorkTicket> joinedReadyTicket;
    std::optional<VideoPictureIdentity> pendingSource;
    std::optional<RenderFrameHandle> pendingHandle;
    bool pendingBobOperation{};
    bool preparedRead{};
    bool outstandingReadOwnership{};

    //! Selection timing may retain an exact completed queued candidate. It may
    //! not defer active execution, unresolved reads or resource preparation.
    [[nodiscard]] bool HasOnlySelectionInputs(bool qualifiedPreparedCandidate) const noexcept
    {
      return !deferredJoinedTicket && !joinedReadyTicket && !pendingWorkTicket &&
             (!preparedCandidateTicket || qualifiedPreparedCandidate) &&
             !producerTransactionActive && !pendingSubmission && !pendingBobOperation &&
             !preparedRead && !outstandingReadOwnership && !outstandingPreparationResource;
    }

    //! Timing-only certificate. The active transaction stays owned; a failed
    //! submission, missing marker, other read or resource obligation cannot
    //! share the scheduler deadline. Queue role and ordering are independently
    //! validated by the scheduler, never inferred from this certificate.
    [[nodiscard]] bool HasAcceptedSelectionTimingSubmission() const noexcept
    {
      return !joinedSubmission && !deferredJoinedTicket && !joinedReadyTicket &&
             pendingSubmission && pendingSubmissionAccepted &&
             producerTransactionActive && pendingWorkTicket && pendingWorkTicket->IsValid() &&
             pendingSource == pendingWorkTicket->source && pendingHandle == pendingWorkTicket->handle &&
             !pendingBobOperation && !preparedRead && !outstandingReadOwnership &&
             !outstandingPreparationResource;
    }

    //! The direct joined producer holds the exact scheduler head as an admitted,
    //! never-attempted CPU source. It has no GPU marker, read, resource or
    //! transaction, so it supplies no timing; it certifies only that waiting for
    //! the scheduler's own selection witness hides no producer obligation. The
    //! source stays owned until selection makes it CURRENT.
    [[nodiscard]] bool HasOnlyDeferredSelectionHead(RenderFrameHandle next) const noexcept
    {
      return next.HasGeneration() && deferredJoinedTicket && deferredJoinedTicket->IsValid() &&
             deferredJoinedTicket->handle == next && !deferredJoinedAttempted &&
             !deferredJoinedRetiring && !joinedSubmission && !joinedReadyTicket &&
             !pendingWorkTicket && !preparedCandidateTicket && !producerTransactionActive &&
             !pendingSubmission && !pendingBobOperation && !preparedRead &&
             !outstandingReadOwnership && !outstandingPreparationResource;
    }

    //! A completed queued composition retained for the scheduler head may coexist with the
    //! joined producer's admitted, never-attempted CPU source for a later frame of the same
    //! timeline. That source has no GPU marker, read, resource or transaction, and is prepared
    //! only after selection makes the retained head CURRENT, so it adds no obligation before
    //! the head's selection deadline. It never certifies the head itself.
    [[nodiscard]] bool HasOnlyDeferredSuccessorOf(
        const KODI::VIDEO::VideoPresentationWorkTicket& retained) const noexcept
    {
      return retained.IsValid() && deferredJoinedTicket && deferredJoinedTicket->IsValid() &&
             deferredJoinedTicket->handle != retained.handle &&
             deferredJoinedTicket->source.epoch == retained.source.epoch &&
             deferredJoinedTicket->source.timelineGeneration ==
                 retained.source.timelineGeneration &&
             deferredJoinedTicket->source.sequence > retained.source.sequence &&
             !deferredJoinedAttempted && !deferredJoinedRetiring && !joinedSubmission &&
             !joinedReadyTicket && !pendingWorkTicket && !preparedCandidateTicket &&
             !producerTransactionActive && !pendingSubmission && !pendingBobOperation &&
             !preparedRead && !outstandingReadOwnership && !outstandingPreparationResource;
    }

    //! With a retained candidate, the queued head must be that candidate.
    [[nodiscard]] bool HasAcceptedQueuedSelectionInput(RenderFrameHandle next) const noexcept
    {
      if (!next.HasGeneration() || !HasAcceptedSelectionTimingSubmission())
        return false;
      if (!preparedCandidateTicket)
        return pendingWorkTicket->handle == next;
      return preparedCandidateTicket->IsValid() && preparedCandidateTicket->handle == next &&
             pendingWorkTicket->handle != next &&
             preparedCandidateTicket->source.epoch == pendingWorkTicket->source.epoch &&
             preparedCandidateTicket->source.timelineGeneration == pendingWorkTicket->source.timelineGeneration &&
             preparedCandidateTicket->source.sequence < pendingWorkTicket->source.sequence;
    }
  };

  struct ProducerStateObservation
  {
    OperationClaimStatus status{OperationClaimStatus::BUSY};
    std::optional<ProducerStateFacts> facts;
  };

  struct PublicationObservation
  {
    OperationClaimStatus status{OperationClaimStatus::BUSY};
    std::optional<VulkanCompletedVideoTargetSnapshot> current;
    std::optional<VulkanCompletedVideoTargetSnapshot> exact;
  };

  VulkanRuntimeVideoGraph(const VulkanRuntimeVideoGraph&) = delete;
  VulkanRuntimeVideoGraph& operator=(const VulkanRuntimeVideoGraph&) = delete;
  ~VulkanRuntimeVideoGraph()
  {
    if (m_producer)
      m_producer->Publication().BindOperationOrder(nullptr);
    m_attachmentState.store(VulkanVideoGraphAttachmentState::RETIRED,
                            std::memory_order_release);
  }

  [[nodiscard]] static std::pair<VulkanRuntimeVideoGraphStatus,
                                 std::unique_ptr<VulkanRuntimeVideoGraph>>
  Create(const VulkanRuntimeVideoGraphInput& input);

  [[nodiscard]] OperationClaimStatus TryAcquireOperationClaim(OperationClaim& claim) noexcept;
  [[nodiscard]] KODI::VIDEO::LIBPLACEBO::LibplaceboResourcePreparationEvidence
  PrepareResourceForQualification(
      OperationClaim& claim,
      std::shared_ptr<const VideoPicture> picture,
      const KODI::VIDEO::LIBPLACEBO::LibplaceboResourcePreparationIdentity& identity);
  [[nodiscard]] KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus CommitPreparedResource(
      OperationClaim& claim,
      const KODI::VIDEO::LIBPLACEBO::LibplaceboResourcePreparationIdentity& identity) noexcept;
  [[nodiscard]] KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus RetirePreparedResource(
      OperationClaim& claim);
  [[nodiscard]] KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus
  CloseAndRetirePreparedResource();
  //! Owner-thread retirement observation. A false result keeps this graph and its
  //! producer/backend alive for the existing detach retry.
  [[nodiscard]] bool CanRetireBackend() const noexcept;
  //! Owner-thread retirement step. Succeeds only when CanRetireBackend() holds and the
  //! idle plane textures the software importer keeps between frames have been destroyed
  //! against this graph's backend. Those textures have no implicit destruction path, so
  //! this must run before the graph is reset. A false result keeps the graph alive for
  //! the caller's existing retry.
  [[nodiscard]] bool RetireBackendResources() noexcept;
  //! Terminal device-loss route. Retains the graph/backend owner while invalidating
  //! every wrapped native allocation under the exact device-loss authority.
  [[nodiscard]] bool AbandonLibplaceboImagesForDeviceLoss(
      const VulkanTerminalDeviceTeardownAuthority& authority) noexcept;
  [[nodiscard]] ProducerStateObservation ObserveProducerState() const noexcept;
  enum class ProducerAdmissionDependencyStatus : uint8_t
  {
    CLAIM_BUSY,
    NO_EXACT_ACCEPTED_WORK,
    GPU_PENDING,
    GPU_COMPLETE,
    GPU_QUERY_UNQUALIFIED,
  };
  //! Narrow capacity observation: accepted work with an unsignalled render marker
  //! cannot admit a new picture. Other states retain ordinary reconciliation.
  //! This is not a selection-timing certificate or an indefinite-wait guarantee.
  [[nodiscard]] ProducerAdmissionDependencyStatus ObserveProducerAdmissionDependency() const noexcept;
  [[nodiscard]] std::optional<VulkanGpuCompletionDependency>
  ObservePendingProducerCompletion() const noexcept;
  // Reconcile only the exact completed CURRENT input. Queued inputs retain
  // their existing preparation-aware consumer.
  [[nodiscard]] bool ReconcileCompletedCurrentProducer(
      const VulkanCompletionToken& token, ::CRenderManager& renderManager) noexcept;
  [[nodiscard]] ProducerStateObservation ObserveProducerStateOwned(
      const OperationClaim& claim) const noexcept;
  [[nodiscard]] PublicationObservation ObserveCurrentAndExactPublication(
      const VideoPictureIdentity& source,
      std::optional<KODI::VIDEO::VideoFieldOutputOperationIdentity> operation,
      uint64_t rendererExecutionGeneration) const noexcept;
  [[nodiscard]] bool ProducerTransactionMayBeActive() const noexcept;
  //! A bounded observation of actual joined producer ownership, not a new grant.
  //! Contended observations are unknown and must not park the decoder.
  [[nodiscard]] bool JoinedSubmissionBlocksCapacity() const noexcept;
  [[nodiscard]] constexpr KODI::VIDEO::VideoRenderTargetColorState::TargetMode RenderTargetMode()
      const noexcept
  {
    return KODI::VIDEO::VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT;
  }

  [[nodiscard]] std::shared_ptr<std::atomic_bool> RuntimeValidityToken() const noexcept
  {
    return m_runtimeValid;
  }
  void SetAcceptingNewWork(bool accepting) noexcept
  {
    m_acceptingNewWork.store(accepting, std::memory_order_release);
  }
  [[nodiscard]] VulkanVideoGraphAttachmentState AttachmentState() const noexcept
  {
    return m_attachmentState.load(std::memory_order_acquire);
  }
  [[nodiscard]] bool IsAcceptingNewWork() const noexcept
  {
    return m_acceptingNewWork.load(std::memory_order_acquire);
  }
  void SetPublicationSourceAuthority(
      std::optional<::VideoPictureIdentity> source) noexcept
  {
    if (source && !source->IsPresentationAdmissible())
      source.reset();
    std::lock_guard lock(m_publicationSourceAuthorityMutex);
    m_publicationSourceAuthority = std::move(source);
  }
  [[nodiscard]] std::optional<::VideoPictureIdentity>
  PublicationSourceAuthoritySnapshot() const noexcept
  {
    std::lock_guard lock(m_publicationSourceAuthorityMutex);
    return m_publicationSourceAuthority;
  }
  void SetCanonicalSourceLifetimeAuthority(
      ::VideoSourceLifetimeIdentity lifetime) noexcept
  {
    SetCanonicalSourceLifetimeAuthorityPair(this, nullptr, lifetime);
  }
  //! Atomically applies one source lifetime to the exact selected graph pair. A null graph is
  //! ignored and a shared graph identity is locked and updated only once.
  static void SetCanonicalSourceLifetimeAuthorityPair(
      VulkanRuntimeVideoGraph* first,
      VulkanRuntimeVideoGraph* second,
      ::VideoSourceLifetimeIdentity lifetime) noexcept;
  [[nodiscard]] AttachmentPendingStatus SetAttachmentPending() noexcept;
  [[nodiscard]] bool ActivateAttachment() noexcept
  {
    auto expected = VulkanVideoGraphAttachmentState::PENDING;
    return m_attachmentState.compare_exchange_strong(
        expected, VulkanVideoGraphAttachmentState::ACTIVE, std::memory_order_acq_rel);
  }
  [[nodiscard]] bool CancelPendingAttachment() noexcept
  {
    auto expected = VulkanVideoGraphAttachmentState::PENDING;
    return m_attachmentState.compare_exchange_strong(
        expected, VulkanVideoGraphAttachmentState::CANCELLED, std::memory_order_acq_rel);
  }
  void Invalidate() noexcept
  {
    if (m_runtimeValid)
      m_runtimeValid->store(false, std::memory_order_release);
  }
  [[nodiscard]] bool SupportsSoftwareImport() const noexcept
  {
    return m_softwareImporter != nullptr;
  }
  [[nodiscard]] bool SupportsHardwareImport() const noexcept
  {
    return m_vaapiImporter != nullptr || m_vulkanImporter != nullptr;
  }
  [[nodiscard]] bool SupportsFieldAwareExecution() const noexcept
  {
    return m_supportsFieldAwareExecution;
  }
  [[nodiscard]] bool SupportsHdr10SignalContainment() const noexcept
  {
    return m_supportsHdr10SignalContainment;
  }
  // The producer's libplacebo GPU can run the immediate peak-detection histogram path.
  [[nodiscard]] bool SupportsPeakDetection() const noexcept { return m_supportsPeakDetection; }
  [[nodiscard]] KODI::VIDEO::DolbyVisionProcessingCapability DolbyVisionCapability() const noexcept
  {
    return m_dolbyVisionCapability;
  }
  [[nodiscard]] uint32_t PresentationBufferCapacity() const noexcept
  {
    return m_presentationBufferCapacity;
  }
  [[nodiscard]] static KODI::VIDEO::SourceImportCapability ResolveSourceImportCapability(
      bool software, bool hardware, bool fieldAwareExecution) noexcept
  {
    if (fieldAwareExecution && (software || hardware))
      return KODI::VIDEO::SourceImportCapability::FIELD_AWARE_IMPORTABLE;
    if (software || hardware)
      return KODI::VIDEO::SourceImportCapability::PROGRESSIVE_IMPORTABLE;
    return KODI::VIDEO::SourceImportCapability::UNSUPPORTED;
  }
  [[nodiscard]] static constexpr bool IsImportRouteRuntimeEligible(
      std::optional<KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImporterKind> route,
      bool nativeVulkanRuntimeActive) noexcept
  {
    return route.has_value() &&
           (*route != KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImporterKind::VULKAN_FRAME ||
            nativeVulkanRuntimeActive);
  }
  [[nodiscard]] KODI::VIDEO::LIBPLACEBO::LibplaceboRenderResult Submit(
      const VideoPicture& picture,
      const KODI::VIDEO::QualifiedVideoExecution& execution,
      KODI::VIDEO::LIBPLACEBO::RendererFieldRealizationIdentity field,
      const KODI::VIDEO::VideoColorRenderRequest& color,
      uint32_t width,
      uint32_t height,
      std::optional<KODI::VIDEO::LIBPLACEBO::RendererFieldRealizationIdentity>
          successorField = std::nullopt) noexcept;
  [[nodiscard]] KODI::VIDEO::LIBPLACEBO::LibplaceboRenderResult SubmitOwned(
      OperationClaim& claim,
      const VideoPicture& picture,
      const KODI::VIDEO::QualifiedVideoExecution& execution,
      KODI::VIDEO::LIBPLACEBO::RendererFieldRealizationIdentity field,
      const KODI::VIDEO::VideoColorRenderRequest& color,
      uint32_t width,
      uint32_t height,
      std::optional<KODI::VIDEO::LIBPLACEBO::RendererFieldRealizationIdentity>
          successorField = std::nullopt) noexcept;
  struct ProcessingReexecutionInputs;
  //! Retain the exact scheduler-admitted source without importing or rendering it. This
  //! grants only source lifetime; no GPU completion, raw target, or presentation authority.
  //! The renderer may use this only when its runtime owner supports joined preparation.
  [[nodiscard]] KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus AdmitDeferredJoinedSourceOwned(
      OperationClaim& claim,
      const VideoPicture& picture,
      const KODI::VIDEO::QualifiedVideoExecution& execution,
      KODI::VIDEO::LIBPLACEBO::RendererFieldRealizationIdentity field,
      uint32_t width,
      uint32_t height,
      std::shared_ptr<const ProcessingReexecutionInputs>* retainedInputs = nullptr) noexcept;
  //! Observe the exact retired product under the graph claim; no execution permit.
  [[nodiscard]] std::optional<VulkanOutputTargetHandle> ObserveJoinedRecoveryOutput(
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
      const VulkanOutputTargetPool& pool) noexcept;
  //! A later picture's unattempted deferred CPU source of the same timeline may wait while
  //! the exact CURRENT picture recovers. Any other deferred source keeps recovery shut.
  [[nodiscard]] bool DeferredSourceYieldsToRecovery(
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket) const noexcept;
  //! False only when the graph provably no longer retains a recoverable CPU source for this
  //! exact ticket. A busy graph claim answers true: the caller waits for the next pass.
  [[nodiscard]] bool MayRetainJoinedRecoverySource(
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket) noexcept;
  //! True when the producer could now re-render this exact ticket from the CPU source retained
  //! after its direct write. Only the latest directly written picture keeps such a source; the
  //! next direct write or its renderer-slot retirement releases it. No execution permit.
  [[nodiscard]] bool ObserveHeldDirectRecoverySource(
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket) noexcept;
  //! The existing preparation/selection owner supplies the authentic QUEUED or CURRENT
  //! snapshot. A null destination explicitly chooses the ordinary route before issue.
  [[nodiscard]] KODI::VIDEO::LIBPLACEBO::LibplaceboRenderResult ExecuteDeferredJoinedSource(
      ::CRenderManager& renderManager,
      const KODI::VIDEO::VideoPresentationPreparationSnapshot& snapshot,
      VulkanJoinedProducerDestination* destination) noexcept;
  //! Reconcile only the joined transaction belonging to this preparation owner.
  [[nodiscard]] KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileResult
  ReconcileJoinedPreparation(const KODI::VIDEO::VideoPresentationWorkTicket& ticket) noexcept;
  enum class JoinedReceiptDisposition { BUSY, NOT_READY, ACCEPTED, REVOKED };
  struct JoinedReceiptTransfer
  {
    JoinedReceiptDisposition disposition{JoinedReceiptDisposition::NOT_READY};
    std::optional<VulkanJoinedProducerCompletion> receipt{};
  };
  //! Consume or discard the exact terminal receipt atomically. A null RenderManager means
  //! the caller is draining or has revoked the preparation, not a presentation permit.
  [[nodiscard]] JoinedReceiptTransfer TransferJoinedPreparationReceipt(
      ::CRenderManager* renderManager,
      const KODI::VIDEO::VideoPresentationPreparationSnapshot& snapshot,
      const VulkanOutputTargetHandle& output) noexcept;
  //! Same source/geometry authority, with an additional CURRENT selection check.
  //! REVOKED may carry the exact terminal direct receipt for release only. Only
  //! ACCEPTED may enter the native presentation permit path.
  [[nodiscard]] JoinedReceiptTransfer TransferDirectJoinedPreparationReceipt(
      ::CRenderManager* renderManager,
      const KODI::VIDEO::VideoPresentationPreparationSnapshot& snapshot,
      const KODI::VIDEO::VideoPresentationDirectOutputIdentity& output) noexcept;
  [[nodiscard]] const GraphicsExecutionContextIdentity& ExecutionContext() const noexcept override
  {
    return m_identity;
  }
  [[nodiscard]] uint64_t RuntimeGeneration() const noexcept override { return m_runtimeGeneration; }
  [[nodiscard]] const std::optional<VulkanNativeOutputPolicySnapshot>& OutputPolicy() const noexcept
  {
    return m_outputPolicy;
  }
  [[nodiscard]] bool HasOutstandingOwnership() const noexcept;
  [[nodiscard]] bool HasOutstandingPublicationOwnership() const noexcept;
  [[nodiscard]] std::optional<VulkanCompletedVideoTargetSnapshot> ObserveExactPublication(
      const VideoPictureIdentity& source,
      std::optional<KODI::VIDEO::VideoFieldOutputOperationIdentity> operation = std::nullopt,
      uint64_t rendererExecutionGeneration = 0) const noexcept;
  [[nodiscard]] std::optional<VulkanCompletedVideoTargetSnapshot> ObserveCurrentPublication(
      uint64_t rendererExecutionGeneration = 0) const noexcept;
  [[nodiscard]] std::optional<VulkanCompletedVideoTargetSnapshot>
  ObserveForOutputPreparation(const VideoPictureIdentity& source,
                             uint64_t rendererExecutionGeneration = 0) const noexcept;

  // Exact inputs of one executed single-primary FRAME operation, retained by the frame's owner
  // for its slot lifetime so the same picture can be re-executed with new processing.
  [[nodiscard]] static std::shared_ptr<const ProcessingReexecutionInputs>
  MakeProcessingReexecutionInputs(const VideoPicture& picture,
                                  const KODI::VIDEO::QualifiedVideoExecution& execution,
                                  const KODI::VIDEO::VideoColorRenderRequest& color,
                                  uint32_t width,
                                  uint32_t height,
                                  bool joinedLayeredSource = false) noexcept;
  // Queue a re-execution of inputs (executed under predecessor) as successor with processing.
  // Latest request wins; the graph's owner pass submits it.
  [[nodiscard]] bool RequestProcessingReexecution(
      std::shared_ptr<const ProcessingReexecutionInputs> inputs,
      const KODI::VIDEO::VideoPresentationWorkTicket& predecessor,
      const KODI::VIDEO::VideoPresentationWorkTicket& successor,
      const KODI::VIDEO::VideoProcessingColorState& processing) noexcept;
  [[nodiscard]] RendererProcessingReexecutionStatus ObserveProcessingReexecution(
      const VideoPictureIdentity& source,
      const KODI::VIDEO::VideoPresentationWorkTicket& successor) noexcept;
  // Retire, on the next owner pass, every publication of source older than successor's.
  void RequestSupersededProcessingRetirement(
      const VideoPictureIdentity& source,
      const KODI::VIDEO::VideoPresentationWorkTicket& successor) noexcept;
  [[nodiscard]] std::optional<VulkanCompletedVideoTargetSnapshot> ObserveCompletedWork(
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
      const std::optional<KODI::VIDEO::VideoFieldOutputOperationIdentity>& field) const noexcept;
  [[nodiscard]] std::optional<VulkanCompletedVideoTargetSnapshot> ObserveExactCurrent(
      const KODI::VIDEO::VideoPresentationInfo& current) const noexcept;
  [[nodiscard]] std::optional<VulkanCompletedVideoTargetSnapshot> ObserveExactCurrent(
      const KODI::VIDEO::VideoPresentationInfo& current,
      const KODI::VIDEO::VideoFieldOutputOperationIdentity& operation) const noexcept;
  [[nodiscard]] std::optional<VulkanCompletedVideoTargetSnapshot> ObserveExactCurrentSource(
      const KODI::VIDEO::VideoPresentationInfo& current) const noexcept;
  [[nodiscard]] VulkanCompletedVideoTargetReadStatus AcquireExactRead(
      const VulkanCompletedVideoTargetSnapshot& snapshot,
      VulkanCompletionAuthority& completion,
      VulkanCompletedVideoTargetReadLease& lease) noexcept;
  [[nodiscard]] VulkanVideoReadLeaseOwnership ObserveReadLeaseOwnership(
      const VulkanCompletedVideoTargetSnapshot& snapshot,
      const VulkanCompletedVideoTargetReadLease& lease) const noexcept override;
  [[nodiscard]] VulkanCompletedVideoTargetReadStatus PollReadCompletions() noexcept override;
  [[nodiscard]] bool HasPendingSubmission() const noexcept;
  [[nodiscard]] KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileResult
  ReconcilePendingSubmission() noexcept;
  [[nodiscard]] KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileResult
  ReconcilePendingSubmissionOwned(OperationClaim& claim,
                                  bool allowPendingRenderDeferral = false) noexcept;
  [[nodiscard]] KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileResult
  ReconcilePendingSubmissionForPreparation(
      ::CRenderManager& renderManager,
      const KODI::VIDEO::VideoPresentationPreparationSnapshot& snapshot) noexcept;
  [[nodiscard]] VulkanCompletedVideoTargetReadStatus AcquirePreparationRead(
      ::CRenderManager& renderManager,
      const KODI::VIDEO::VideoPresentationPreparationSnapshot& snapshot,
      VulkanCompletedVideoTargetPreparationReadLease& lease) noexcept;
  [[nodiscard]] VulkanCompletedVideoTargetReadStatus RetainPreparedRead(
      ::CRenderManager& renderManager,
      const KODI::VIDEO::VideoPresentationPreparationSnapshot& snapshot) noexcept;
  [[nodiscard]] VulkanPreparedReadObservation ObservePreparedRead() const noexcept;
  //! Read-only projection of the producer publication's exact retained preparation candidate.
  [[nodiscard]] std::optional<KODI::VIDEO::VideoPresentationWorkTicket> PreparedCandidateTicket()
      const noexcept;
  //! Read-only projection of the one bounded queued-preparation source: prefer a retained
  //! completed candidate, otherwise expose the exact in-flight producer ticket for completion
  //! reconciliation. This does not create or retain candidate state.
  [[nodiscard]] std::optional<KODI::VIDEO::VideoPresentationWorkTicket> PreparationCandidateTicket()
      const noexcept;
  [[nodiscard]] VulkanPreparedReadTransfer TakePreparedRead(
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket) noexcept;
  [[nodiscard]] VulkanPreparedReadAccessStatus ProgressPreparedRead(
      ::CRenderManager& renderManager) noexcept;
  [[nodiscard]] VulkanCompletedVideoTargetPublicationStatus AdoptPrepared(
      ::CRenderManager& renderManager,
      const KODI::VIDEO::VideoPresentationPreparationSnapshot& snapshot) noexcept;
  [[nodiscard]] RendererRetirementNotificationStatus RetireFrame(const RenderFrameHandle& handle,
                                                                 RendererRetirementReason reason);
  [[nodiscard]] RendererReleaseStatus TryReleaseBuffer(const RenderFrameHandle& handle);

private:
  [[nodiscard]] KODI::VIDEO::LIBPLACEBO::LibplaceboRenderResult SubmitImpl(
      OperationClaim& claim,
      const VideoPicture& picture,
      const KODI::VIDEO::QualifiedVideoExecution& execution,
      KODI::VIDEO::LIBPLACEBO::RendererFieldRealizationIdentity field,
      const KODI::VIDEO::VideoColorRenderRequest& color,
      uint32_t width,
      uint32_t height,
      std::optional<KODI::VIDEO::LIBPLACEBO::RendererFieldRealizationIdentity>
          successorField) noexcept;
  [[nodiscard]] KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileResult
  ReconcilePendingSubmissionForPreparationOwned(
      OperationClaim& claim,
      ::CRenderManager& renderManager,
      const KODI::VIDEO::VideoPresentationPreparationSnapshot& snapshot) noexcept;
  [[nodiscard]] VulkanCompletedVideoTargetReadStatus RetainPreparedReadImpl(
      OperationClaim& claim,
      ::CRenderManager& renderManager,
      const KODI::VIDEO::VideoPresentationPreparationSnapshot& snapshot) noexcept;
  [[nodiscard]] bool RevokePreparedCandidateImpl(
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
      std::unique_lock<std::mutex>& preparedReadLock) noexcept;
  [[nodiscard]] VulkanCompletedVideoTargetPublicationStatus AdoptPreparedImpl(
      OperationClaim& claim,
      ::CRenderManager& renderManager,
      const KODI::VIDEO::VideoPresentationPreparationSnapshot& snapshot) noexcept;
  [[nodiscard]] std::optional<VulkanCompletedVideoTargetSnapshot> ObserveExactPublicationOwned(
      const OperationClaim& claim,
      const VideoPictureIdentity& source,
      std::optional<KODI::VIDEO::VideoFieldOutputOperationIdentity> operation,
      uint64_t rendererExecutionGeneration) const noexcept;
  [[nodiscard]] std::optional<VulkanCompletedVideoTargetSnapshot> ObserveCurrentPublicationOwned(
      const OperationClaim& claim,
      uint64_t rendererExecutionGeneration) const noexcept;
  [[nodiscard]] std::optional<VulkanCompletedVideoTargetSnapshot>
  ObserveForOutputPreparationOwned(const OperationClaim& claim,
                                   const VideoPictureIdentity& source,
                                   uint64_t rendererExecutionGeneration) const noexcept;
  [[nodiscard]] VulkanCompletedVideoTargetReadStatus AcquirePreparationReadImpl(
      OperationClaim& claim,
      ::CRenderManager& renderManager,
      const KODI::VIDEO::VideoPresentationPreparationSnapshot& snapshot,
      VulkanCompletedVideoTargetPreparationReadLease& lease) noexcept;
  [[nodiscard]] VulkanCompletedVideoTargetReadStatus AcquireExactReadImpl(
      const VulkanCompletedVideoTargetSnapshot& snapshot,
      VulkanCompletionAuthority& completion,
      VulkanCompletedVideoTargetReadLease& lease) noexcept;
  [[nodiscard]] VulkanCompletedVideoTargetPublicationStatus AdoptPreparedOwned(
      OperationClaim& claim,
      ::CRenderManager& renderManager,
      const KODI::VIDEO::VideoPresentationPreparationSnapshot& snapshot) noexcept;
  [[nodiscard]] VulkanCompletedVideoTargetReadStatus RetainPreparedReadOwned(
      OperationClaim& claim,
      ::CRenderManager& renderManager,
      const KODI::VIDEO::VideoPresentationPreparationSnapshot& snapshot) noexcept;
  [[nodiscard]] VulkanPreparedReadAccessStatus ProgressPreparedReadOwned(
      OperationClaim& claim,
      ::CRenderManager& renderManager) noexcept;
  [[nodiscard]] VulkanPreparedReadTransfer TakePreparedReadOwned(
      OperationClaim& claim,
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket) noexcept;
  [[nodiscard]] RendererRetirementNotificationStatus RetireFrameOwned(
      OperationClaim& claim,
      const RenderFrameHandle& handle,
      RendererRetirementReason reason);
  [[nodiscard]] RendererReleaseStatus TryReleaseBufferOwned(
      OperationClaim& claim,
      const RenderFrameHandle& handle);

  void SetCanonicalSourceLifetimeAuthorityLocked(::VideoSourceLifetimeIdentity lifetime) noexcept;

  friend class TEST::VulkanRuntimeVideoGraphTestAccess;

  struct PendingBobOperation;
  [[nodiscard]] KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileResult
  ProgressPendingBobOperation(OperationClaim& claim) noexcept;
  [[nodiscard]] JoinedReceiptTransfer TransferJoinedPreparationReceiptImpl(
      ::CRenderManager* renderManager,
      const KODI::VIDEO::VideoPresentationPreparationSnapshot& snapshot,
      const VulkanOutputTargetHandle* output,
      const KODI::VIDEO::VideoPresentationDirectOutputIdentity* direct) noexcept;
  struct PendingProcessingReexecution;
  void ProgressProcessingReexecutionOwned(OperationClaim& claim) noexcept;
  [[nodiscard]] KODI::VIDEO::LIBPLACEBO::LibplaceboRenderResult SubmitOperation(
      OperationClaim& claim,
      const VideoPicture& picture,
      const KODI::VIDEO::QualifiedVideoExecution& execution,
      KODI::VIDEO::LIBPLACEBO::RendererFieldRealizationIdentity field,
      const KODI::VIDEO::VideoColorRenderRequest& color,
      uint32_t width,
      uint32_t height,
      VulkanJoinedProducerDestination* joined = nullptr) noexcept;
  [[nodiscard]] KODI::VIDEO::LIBPLACEBO::ILibplaceboFrameImporter* ImporterFor(
      const VideoPicture& picture) noexcept;

  [[nodiscard]] bool RevokePreparedCandidate(
      OperationClaim& claim,
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket) noexcept;

  VulkanRuntimeVideoGraph(
      VulkanRuntimeFoundation& foundation,
      std::unique_ptr<VulkanLibplaceboProducerBundle> producer,
      std::unique_ptr<KODI::RENDERING::IGraphicsExecutionContextObserver> contextObserver,
      std::unique_ptr<KODI::VIDEO::LIBPLACEBO::ILibplaceboFrameImporter> softwareImporter,
      std::unique_ptr<KODI::VIDEO::LIBPLACEBO::ILibplaceboFrameImporter> vaapiImporter,
      std::unique_ptr<KODI::VIDEO::LIBPLACEBO::ILibplaceboFrameImporter> vulkanImporter,
#if defined(HAVE_LIBVA)
      std::unique_ptr<KODI::VIDEO::LIBPLACEBO::IVaapiDmaBufExportAdapter> vaapiExporter,
#endif
      GraphicsExecutionContextIdentity identity,
      uint64_t runtimeGeneration,
      std::optional<VulkanNativeOutputPolicySnapshot> outputPolicy) noexcept
    : m_foundation(&foundation),
      m_producer(std::move(producer)),
      m_contextObserver(std::move(contextObserver)),
      m_softwareImporter(std::move(softwareImporter)),
      m_vaapiImporter(std::move(vaapiImporter)),
      m_vulkanImporter(std::move(vulkanImporter)),
      m_preparationOwner(runtimeGeneration),
#if defined(HAVE_LIBVA)
      m_vaapiExporter(std::move(vaapiExporter)),
#endif
      m_identity(identity),
      m_runtimeGeneration(runtimeGeneration),
      m_outputPolicy(std::move(outputPolicy))
  {
    m_supportsFieldAwareExecution = m_producer && m_producer->SupportsFieldAwareExecution();
    m_supportsHdr10SignalContainment = m_producer && m_producer->SupportsHdr10SignalContainment();
    m_supportsPeakDetection =
        m_producer && KODI::VIDEO::LIBPLACEBO::CanExecuteLibplaceboPeakDetection(
                          m_producer->Backend().Snapshot().gpu);
    m_dolbyVisionCapability = m_producer
                                  ? m_producer->DolbyVisionCapability()
                                  : KODI::VIDEO::DolbyVisionProcessingCapability::NONE;
    m_presentationBufferCapacity = m_producer ? m_producer->PresentationBufferCapacity() : 0;
    // Composition holds read leases into this producer's publication on the render thread
    // while this graph's producer transactions run on the decoder thread. Both now take the
    // same operation order.
    if (m_producer)
      m_producer->Publication().BindOperationOrder(this);
  }

  [[nodiscard]] bool EnterLeaseOperation() noexcept override
  {
    return m_operationOrder.EnterLeaseOperation();
  }
  void LeaveLeaseOperation() noexcept override { ReleaseOperationOrder(); }
  void ReleaseOperationOrder() noexcept;
  void RequestProducerProgressOnOperationRelease() const noexcept;
  void NotifyProducerProgress() const noexcept;

  VulkanRuntimeFoundation* m_foundation{};
  std::unique_ptr<VulkanLibplaceboProducerBundle> m_producer;
  bool m_supportsFieldAwareExecution{};
  bool m_supportsHdr10SignalContainment{};
  bool m_supportsPeakDetection{};
  KODI::VIDEO::DolbyVisionProcessingCapability m_dolbyVisionCapability{
      KODI::VIDEO::DolbyVisionProcessingCapability::NONE};
  uint32_t m_presentationBufferCapacity{};
  std::unique_ptr<KODI::RENDERING::IGraphicsExecutionContextObserver> m_contextObserver;
  std::unique_ptr<KODI::VIDEO::LIBPLACEBO::ILibplaceboFrameImporter> m_softwareImporter;
  std::unique_ptr<KODI::VIDEO::LIBPLACEBO::ILibplaceboFrameImporter> m_vaapiImporter;
  std::unique_ptr<KODI::VIDEO::LIBPLACEBO::ILibplaceboFrameImporter> m_vulkanImporter;
  KODI::VIDEO::LIBPLACEBO::CLibplaceboResourcePreparationOwner m_preparationOwner;
#if defined(HAVE_LIBVA)
  std::unique_ptr<KODI::VIDEO::LIBPLACEBO::IVaapiDmaBufExportAdapter> m_vaapiExporter;
#endif
  GraphicsExecutionContextIdentity m_identity;
  const uint64_t m_runtimeGeneration{};
  const std::optional<VulkanNativeOutputPolicySnapshot> m_outputPolicy;
  std::shared_ptr<std::atomic_bool> m_runtimeValid{std::make_shared<std::atomic_bool>(true)};
  std::atomic_bool m_acceptingNewWork{true};
  mutable VulkanOperationOrderGate m_operationOrder;
  // Per-runtime, one-record-per-rejection-class diagnostics for Bob graph admission. This is
  // consulted only on a rejected submission, so normal frame admission has no extra work.
  std::atomic<uint32_t> m_bobAdmissionDiagnosticMask{0};
  std::atomic<VulkanVideoGraphAttachmentState> m_attachmentState{
      VulkanVideoGraphAttachmentState::ACTIVE};

  struct PendingSubmission
  {
    ::VideoPictureIdentity identity;
    RenderFrameHandle handle;
    KODI::VIDEO::GuiCompositionColorDomain color;
    std::optional<KODI::VIDEO::VideoFieldOutputOperationIdentity> fieldOperation;
    bool acceptedForSelectionTiming{};
  };
  std::optional<PendingSubmission> m_pendingSubmission;
  // One source reservation under the graph operation claim, not a second queue.
  // Keep a failed, untransferred source reachable until exact scheduler retirement.
  struct DeferredJoinedSource
  {
    std::shared_ptr<const ProcessingReexecutionInputs> inputs;
    KODI::VIDEO::LIBPLACEBO::RendererFieldRealizationIdentity field;
    KODI::VIDEO::VideoPresentationWorkTicket ticket;
    bool attempted{};
    bool retiring{};
    //! Retained after a successful direct write of the CURRENT picture, for a paused refresh.
    bool direct{};
  };
  std::optional<DeferredJoinedSource> m_deferredJoinedSource;
  // At most one reference per renderer handle, bounded by its existing slot capacity.
  // The renderer record shares the input reference; recovery never imports a second source.
  std::map<int, DeferredJoinedSource> m_retainedJoinedSources;
  // Geometry under which the exact joined product was issued; not a selection authority.
  std::optional<std::pair<KODI::VIDEO::VideoPresentationWorkTicket,
                          KODI::VIDEO::VideoSemanticGeometrySnapshot>> m_joinedIssuedGeometry;
  std::shared_ptr<PendingBobOperation> m_pendingBobOperation;
  // Processing re-execution mailbox (any thread) and its claim-owned progression.
  std::mutex m_processingReexecutionMutex;
  std::shared_ptr<PendingProcessingReexecution> m_requestedProcessingReexecution;
  std::optional<std::pair<VideoPictureIdentity, KODI::VIDEO::VideoPresentationWorkTicket>>
      m_requestedSupersededRetirement;
  std::optional<KODI::VIDEO::VideoPresentationWorkTicket> m_submittedProcessingReexecution;
  // Presentation-source context is distinct from the canonical source-lifetime
  // commit mutex. This protects only the optional snapshot; graph transaction
  // ordering remains the responsibility of the C4 operation reservation.
  mutable std::mutex m_publicationSourceAuthorityMutex;
  std::optional<::VideoPictureIdentity> m_publicationSourceAuthority;
  std::mutex m_sourceLifetimeMutex;
  std::optional<::VideoSourceLifetimeIdentity> m_canonicalSourceLifetimeAuthority;
  // Serializes only the optional prepared-read lease's observation and transfer.
  // It is not the graph transaction reservation and is never held through GPU
  // completion. Public graph operations remain the future P2D claim boundary;
  // nested graph helpers call their private Impl form rather than re-entering
  // a public operation wrapper.
  mutable std::mutex m_preparationReadMutex;
  std::optional<VulkanCompletedVideoTargetPreparationReadLease> m_preparationRead;
  // One-shot deterministic fault injection used only by Vulkan runtime tests.
  // It sits at the same boundary as the real publication read result.
  std::optional<VulkanCompletedVideoTargetReadStatus> m_testNextExactReadStatus;
  uint64_t m_canonicalSourceLifetimeAuthorityGeneration{0};
};
} // namespace KODI::RENDERING::VULKAN
