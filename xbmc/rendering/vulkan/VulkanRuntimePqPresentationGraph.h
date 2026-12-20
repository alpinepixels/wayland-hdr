#pragma once

#include "VulkanRuntimePqOutputGraph.h"
#include "rendering/vulkan/wayland/VulkanRuntimeWaylandTarget.h"
#include "VulkanPqWaylandPresentationExecutor.h"
#include "VulkanPqPresentationRpuEvidence.h"

namespace KODI::RENDERING::VULKAN
{
enum class VulkanRuntimePqPresentationGraphStatus
{
  SUCCESS,
  INVALID_INPUT,
  TARGET_NOT_READY,
  NO_COMPLETED_OUTPUT,
  PENDING,
  SUBMITTED,
  COMPLETE,
  CANCELLED,
  WAITING_FOR_ACQUIRE,
  FAILED,
  NO_IMAGE_AVAILABLE,
};

enum class VulkanPqDiscardedPresentationRetirementStatus
{
  WAITING_FOR_GPU,
  WAITING_FOR_PRESENT_RELEASE,
  TERMINAL,
  STALE_IDENTITY,
  UNSUPPORTED_RELEASE,
  UNRESOLVED_NATIVE_ISSUE,
  FAILED,
};

struct VulkanRuntimePqPresentationGraphInput
{
  VulkanRuntimeFoundation& foundation;
  VulkanRuntimeWaylandTarget& wayland;
  VulkanRuntimePqOutputGraph& output;
  VulkanWaylandPresentationNativeApi presentationApi{};
};

//! Candidate-owned, PQ-only presentation handoff. It may be constructed while
//! the candidate is presentation-free; frame submission is possible only after
//! the matching Wayland target has been committed and is ready.
class VulkanRuntimePqPresentationGraph final
{
public:
  VulkanRuntimePqPresentationGraph(const VulkanRuntimePqPresentationGraph&) = delete;
  VulkanRuntimePqPresentationGraph& operator=(const VulkanRuntimePqPresentationGraph&) = delete;

  [[nodiscard]] static std::pair<VulkanRuntimePqPresentationGraphStatus,
                                 std::unique_ptr<VulkanRuntimePqPresentationGraph>>
  Create(const VulkanRuntimePqPresentationGraphInput& input);

  [[nodiscard]] VulkanRuntimePqPresentationGraphStatus PresentCompletedOutput(
      uint32_t semaphoreIndex = 0,
      uint64_t timeoutNanoseconds = 0,
      std::optional<KODI::VIDEO::VideoPresentationPermit> permit = {},
      KODI::VIDEO::VideoPresentationPermitCallbacks permitCallbacks = {},
      uint64_t presentationFeedbackId = 0,
      std::optional<VulkanWaylandPresentOperation>* nativePresentOperation = nullptr,
      const std::function<bool(const VulkanWaylandPresentOperationIdentity&)>&
          beforeNativePresent = {},
      const VulkanWaylandNativeFeedbackOwner& feedbackOwner = {}) noexcept;
  //! The same presentation owner can consume a qualified direct linear HDR write instead
  //! of a completed pool publication. No first-candidate or copy transaction may coexist.
  [[nodiscard]] bool CanAcceptDirect() const noexcept;
  //! Observe only an accepted, earlier native video submission in the successor's
  //! exact lineage. No permit, completion or resource release is inferred.
  [[nodiscard]] std::optional<KODI::VIDEO::VideoPresentationWorkTicket>
  SubmittedPredecessorForDirectPreparation(
      const KODI::VIDEO::VideoPresentationWorkTicket& successor) const noexcept;
  [[nodiscard]] VulkanRuntimePqPresentationGraphStatus PresentDirect(
      const VulkanWaylandAcquiredImage& acquired,
      const VulkanGpuCompletionDependency& writerCompletion,
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
      uint64_t outputTransformGeneration,
      const std::shared_ptr<KODI::WINDOWING::WAYLAND::CWaylandCandidateImageDescriptionOwner>&
          linearDescription,
      KODI::VIDEO::VideoPresentationPermitCallbacks permitCallbacks,
      uint64_t presentationFeedbackId,
      const VulkanWaylandNativeFeedbackOwner& feedbackOwner,
      const std::function<bool(const VulkanWaylandPresentOperationIdentity&)>& beforeNativePresent,
      std::optional<VulkanWaylandPresentOperation>* nativePresentOperation = nullptr,
      std::optional<bool> qualifiedRpuRenderInputAttached = {}) noexcept;
  //! Ordinary GUI-only HDR work shares the same exclusive native presentation owner.
  //! The pipeline must remain alive until reconciliation; descriptor ownership transfers on issue.
  [[nodiscard]] VulkanRuntimePqPresentationGraphStatus PresentNativeGui(
      const VulkanWaylandAcquiredImage& acquired,
      VulkanGuiTargetPool& guiPool, VulkanGuiCompletedTargetLease& lease,
      const VulkanGuiCurrentContentIdentity& content,
      const VulkanFusedOutputPipelineResult& pipeline,
      std::unique_ptr<VulkanCompositionDescriptorSet>& descriptor,
      VulkanFusedOutputRecordRequest draw,
      const std::shared_ptr<KODI::WINDOWING::WAYLAND::CWaylandCandidateImageDescriptionOwner>& description,
      uint64_t presentationFeedbackId,
      const VulkanWaylandNativeFeedbackOwner& feedbackOwner,
      const std::function<bool(const VulkanWaylandPresentOperationIdentity&)>& beforeNativePresent,
      std::optional<VulkanWaylandPresentOperation>* nativePresentOperation = nullptr) noexcept;

  //! Nonblocking acquisition for one exact reserved pending output. A successful
  //! native acquire remains graph-owned even while its fence or prior present
  //! release is pending. Only the same permit may resume or submit it.
  [[nodiscard]] bool SupportsPendingOutputAcquire() const noexcept;
  [[nodiscard]] VulkanWaylandFrameStatus AcquirePendingOutputImage(
      VulkanRuntimeFrameCoordinator& coordinator,
      const VulkanPendingFusedVideoOutputRead& binding,
      const KODI::VIDEO::VideoPresentationPermit& permit,
      const KODI::VIDEO::VideoPresentationPermitCallbacks& callbacks,
      VulkanWaylandAcquiredImage& acquired) noexcept;
  //! The caller owns a ready, exact WSI acquire until this returns SUBMITTED or
  //! CONTAINED. On acceptance this graph exclusively owns copy settlement; a
  //! rejected recording leaves the original acquire with the caller.
  [[nodiscard]] VulkanPendingPqNativeCopyStatus SubmitPendingOutputCopy(
      VulkanRuntimeFrameCoordinator& coordinator,
      const VulkanPendingFusedVideoOutputRead& binding,
      const KODI::VIDEO::VideoPresentationPermit& permit,
      const KODI::VIDEO::VideoPresentationPermitCallbacks& callbacks,
      const VulkanWaylandAcquiredImage& acquired) noexcept;
  //! Only the same accepted copy may issue. No completed source is manufactured.
  [[nodiscard]] VulkanWaylandPresentationStatus IssuePendingOutputCopy(
      const KODI::VIDEO::VideoPresentationPermit& permit,
      const KODI::VIDEO::VideoPresentationPermitCallbacks& callbacks,
      const VulkanWaylandAcquiredImage& acquired,
      VulkanWaylandPresentOperation& operation,
      const VulkanWaylandNativeFeedbackOwner& feedbackOwner = {},
      const std::function<bool(const VulkanWaylandPresentOperationIdentity&)>&
          beforeNativePresent = {}) noexcept;
  [[nodiscard]] const VulkanPendingPqNativeCopyResult* PendingOutputCopy() const noexcept
  {
    return m_pendingCopy ? &*m_pendingCopy : nullptr;
  }
  [[nodiscard]] VulkanRuntimePqPresentationGraphStatus Reconcile(
      const std::function<bool(const VulkanWaylandPresentOperationIdentity&)>&
          beforeNativePresent = {},
      std::optional<VulkanWaylandPresentOperation>* nativePresentOperation = nullptr) noexcept;
  [[nodiscard]] VulkanRuntimePqPresentationGraphStatus CancelPendingAcquire() noexcept;
  //! Only advance an already-authorized cancellation; never revoke a live presentation permit.
  void ProgressAcceptedAcquireCancellation() noexcept;
  [[nodiscard]] bool HasOutstandingOwnership() const noexcept;
  //! Emit a read-only, exact request snapshot for a quiescence diagnostic.
  void RecordShutdownOwnership(uint64_t runtimeOwner, uint64_t runtimeGeneration) const noexcept;
  [[nodiscard]] const std::optional<KODI::VIDEO::VideoPresentationPermit>& ActivePermit() const noexcept
  {
    static const std::optional<KODI::VIDEO::VideoPresentationPermit> empty;
    return m_pendingCopy ? m_pendingCopy->permit : m_pendingAcquirePermit ? m_pendingAcquirePermit
                         : m_executor ? m_executor->Permit() : empty;
  }
  //! Distinguish the dependent pre-submit acquire from the completed-output executor.
  [[nodiscard]] const std::optional<KODI::VIDEO::VideoPresentationPermit>&
  PendingOutputAcquirePermit() const noexcept
  {
    return m_pendingAcquirePermit;
  }
  [[nodiscard]] bool PendingOutputOperationBusy() const noexcept { return m_pendingCopyBusy; }
  //! Observe the exact graph-owned acquire without issuing another acquisition.
  [[nodiscard]] bool ObservePendingOutputAcquireReady() noexcept;
  [[nodiscard]] bool IsPending() const noexcept;
  [[nodiscard]] bool OwnsNativeGuiSubmission() const noexcept
  {
    return m_directExecutor && m_directExecutor->OwnsNativeGuiSubmission();
  }
  [[nodiscard]] bool HasSubmittedPresentationWork() const noexcept
  {
    return m_pendingCopy.has_value() || (m_directExecutor && m_directExecutor->IsPending()) ||
           (m_executor &&
            (m_executor->State() == VulkanWaylandPresentationStatus::PENDING ||
             m_executor->State() == VulkanWaylandPresentationStatus::CONTAINED));
  }
  [[nodiscard]] bool HasPendingAcquire() const noexcept
  {
    return m_pendingAcquirePermit.has_value() || (m_executor &&
           (m_executor->State() == VulkanWaylandPresentationStatus::ACQUIRE_PENDING ||
            m_executor->State() == VulkanWaylandPresentationStatus::ACQUIRE_CANCEL_PENDING ||
            m_executor->IsWaitingForPresentRelease()));
  }
  [[nodiscard]] bool IsWaitingForPresentRelease() const noexcept
  {
    return m_executor && m_executor->IsWaitingForPresentRelease();
  }
  //! Exact completed output retained for a first-present retry or awaiting its initial acquire.
  //! This is distinct from Publication().Current() after ownership has moved into the executor.
  [[nodiscard]] const VulkanCompletedPqOutput* ReadyOutput() const noexcept;
  [[nodiscard]] const VulkanCompletedPqOutput* RetainedFirstCandidateVideoOutput() const noexcept
  {
    if (m_firstCandidateVideoOutput)
      return &*m_firstCandidateVideoOutput;
    if (m_firstCandidateVideoOutputIdentity && m_executor)
    {
      const auto* const output = m_executor->CompletedSource();
      const auto identity = output ? output->ExactPresentationOutputIdentity() : std::nullopt;
      if (output && identity && *identity == *m_firstCandidateVideoOutputIdentity &&
          output->presentationOutputRetentionLease &&
          m_firstCandidateVideoRetentionLeaseIdentity &&
          output->presentationOutputRetentionLease->Identity() ==
              *m_firstCandidateVideoRetentionLeaseIdentity)
        return output;
    }
    return nullptr;
  }
  //! Move the first completed VIDEO_GUI output matching the retained source/work ticket out of
  //! the rolling producer publication. The graph owns the output lease until presentation takes
  //! it or the runtime is retired.
  [[nodiscard]] bool RetainFirstCandidateVideoOutput(
      const ::VideoPictureIdentity& source,
      const KODI::VIDEO::VideoPresentationWorkTicket& workTicket) noexcept;
  //! Bind RenderManager's exact one-shot presentation authorization to the same output, whether
  //! it remains in the publication or was already moved into this graph's transaction lease.
  [[nodiscard]] bool RetainFirstCandidateVideoOutput(
      const ::VideoPictureIdentity& source,
      const KODI::VIDEO::VideoPresentationWorkTicket& workTicket,
      const KODI::VIDEO::VideoPresentationOutputRetentionLease& retentionLease) noexcept;
  //! Release only the immutable transaction seal after its exact feedback promoted the candidate.
  [[nodiscard]] bool CompleteFirstCandidateVideoOutputPresentation(
      const KODI::VIDEO::VideoPresentationOutputIdentity& output,
      KODI::VIDEO::VideoPresentationOutputRetentionLeaseIdentity identity) noexcept;
  //! Retire an exact, completed first-candidate output that was never submitted. This is only
  //! valid after runtime cancellation/quiescence and never releases an in-flight presentation.
  [[nodiscard]] bool RetireUnsubmittedFirstCandidateVideoOutput() noexcept;
  [[nodiscard]] bool CanRetireUnsubmittedFirstCandidateVideoOutput() const noexcept;
  [[nodiscard]] VulkanPqDiscardedPresentationRetirementStatus
  ProgressDiscardedFirstCandidateVideoOutputRetirement(
      const KODI::VIDEO::VideoPresentationOutputIdentity& output,
      const KODI::VIDEO::VideoPresentationWorkTicket& workTicket,
      KODI::VIDEO::VideoPresentationOutputRetentionLeaseIdentity retentionLease) noexcept;
  //! Ordinary video only: the immutable source and original permit remain executor-owned.
  [[nodiscard]] const VulkanCompletedPqOutput* AcceptedVideoAcquireOutput() const noexcept;
  //! Nonblocking exact WSI readiness observation, not native issue authority.
  [[nodiscard]] bool ObserveAcceptedVideoAcquireReady() noexcept;
  //! Source owned by an accepted native submission whose copy has not retired yet.
  //! This observation grants no permission to present it again. Acquire-pending and
  //! uncertain/contained submissions deliberately do not satisfy this contract.
  [[nodiscard]] const VulkanCompletedPqOutput* SubmittedOutput() const noexcept
  {
    return m_executor && m_executor->State() == VulkanWaylandPresentationStatus::PENDING
               ? m_executor->CompletedSource()
               : nullptr;
  }
  //! Exact immutable render-input evidence for an accepted native submission only.
  //! This accessor does not claim compositor PRESENTED or update Media Info.
  [[nodiscard]] std::optional<VulkanPqPresentationRpuEvidence>
  SubmittedRpuEvidence() const noexcept
  {
    if (m_directExecutor)
      return m_submittedDirectRpuEvidence;
    const auto* output = SubmittedOutput();
    const auto& permit = ActivePermit();
    return output && permit && permit->IsValid()
               ? MakeVulkanPqPresentationRpuEvidence(*output, permit->feedbackId)
               : std::nullopt;
  }
  [[nodiscard]] const VulkanCompletionToken* PendingCopyCompletionToken() const noexcept
  {
    if (m_pendingCopy)
      return m_pendingCopy->status == VulkanPendingPqNativeCopyStatus::SUBMITTED
                 ? &m_pendingCopy->presentationCompletion : nullptr;
    return m_executor ? &m_executor->CompletionToken() : nullptr;
  }
  //! Exact accepted handoff of a direct-written swapchain image (writer wait, render-finished
  //! signal). It settles only through Reconcile() and grants no presentation authority.
  [[nodiscard]] const VulkanCompletionToken* SubmittedDirectHandoffCompletionToken() const noexcept
  {
    return m_directExecutor &&
                   m_directExecutor->Status() == VulkanWaylandPresentationStatus::PENDING &&
                   !m_directExecutor->IsWaitingForPresentRelease() &&
                   m_directExecutor->CompletionToken().IsValid()
               ? &m_directExecutor->CompletionToken()
               : nullptr;
  }
  [[nodiscard]] bool CanPresent(bool acceptedVideoAcquire = false) const noexcept;
  [[nodiscard]] const GraphicsExecutionContextIdentity& ExecutionContext() const noexcept
  {
    return m_identity;
  }
  [[nodiscard]] bool UsesSdrRoute() const noexcept { return false; }
  void SetCommandOrigin(VulkanCommandOrigin origin) noexcept
  {
    m_commandOrigin = origin;
    if (m_executor)
      m_executor->SetCommandOrigin(origin);
    if (m_directExecutor)
      m_directExecutor->SetCommandOrigin(origin);
  }

private:
  //! Drop an executor that has already returned its acquired image and source lease.
  //! Returns true when an inert executor was retired.
  bool ReleaseInertExecutor() noexcept;
  [[nodiscard]] VulkanRuntimePqPresentationGraphStatus ReconcilePendingOutputCopy() noexcept;
  struct ReadyOutputDiagnosticState
  {
    int reason{-1};
    uint64_t owner{};
    uint64_t runtimeGeneration{};
    uint64_t frameEpoch{};
    uint64_t frameSequence{};
    uint64_t frameTimeline{};
    uint64_t targetGeneration{};

    bool operator==(const ReadyOutputDiagnosticState&) const = default;
  };

  VulkanRuntimePqPresentationGraph(VulkanRuntimeFoundation& foundation,
                                   VulkanRuntimeWaylandTarget& wayland,
                                   VulkanRuntimePqOutputGraph& output,
                                   VulkanWaylandPresentationNativeApi api,
                                   GraphicsExecutionContextIdentity identity) noexcept;
  void ClearFirstCandidateVideoOutputSealIfReleased() noexcept;
  void CaptureFirstCandidatePresentOperation() noexcept;

  VulkanRuntimeFoundation* m_foundation{};
  VulkanRuntimeWaylandTarget* m_wayland{};
  VulkanRuntimePqOutputGraph* m_output{};
  VulkanWaylandPresentationNativeApi m_api;
  GraphicsExecutionContextIdentity m_identity;
  VulkanCommandOrigin m_commandOrigin;
  std::unique_ptr<VulkanPqWaylandPresentationExecutor> m_executor;
  // Mutually exclusive alternative of the existing PQ owner, not a second scheduler.
  std::unique_ptr<VulkanWaylandPresentationExecutor> m_directExecutor;
  std::optional<VulkanPqPresentationRpuEvidence> m_submittedDirectRpuEvidence;

  // Mutually exclusive with m_executor and m_directExecutor. The frame coordinator owns the source
  // target; this graph owns the exact command recording and acquired WSI image.
  std::optional<VulkanPendingPqNativeCopyResult> m_pendingCopy;
  std::optional<KODI::VIDEO::VideoPresentationPermit> m_pendingAcquirePermit;
  KODI::VIDEO::VideoPresentationPermitCallbacks m_pendingAcquireCallbacks;
  VulkanWaylandAcquiredImage m_pendingAcquireImage;
  bool m_pendingAcquireCancelling{};
  bool m_pendingCopyBusy{};
  bool m_pendingCopyCommandSettled{};
  std::optional<VulkanCompletedPqOutput> m_firstCandidateVideoOutput;
  std::optional<KODI::VIDEO::VideoPresentationWorkTicket> m_firstCandidateVideoWorkTicket;
  std::optional<KODI::VIDEO::VideoPresentationOutputIdentity>
      m_firstCandidateVideoOutputIdentity;
  std::optional<KODI::VIDEO::VideoPresentationOutputRetentionLeaseIdentity>
      m_firstCandidateVideoRetentionLeaseIdentity;
  std::optional<VulkanWaylandPresentOperation> m_firstCandidateVideoPresentOperation;
  // Terminal evidence is not a resource lease. Keep it until this candidate graph is
  // destroyed, including across deferred host cancellation and local quiescence.
  struct DiscardedFirstOutputRetirementReceipt
  {
    KODI::VIDEO::VideoPresentationOutputIdentity output;
    KODI::VIDEO::VideoPresentationWorkTicket workTicket;
    KODI::VIDEO::VideoPresentationOutputRetentionLeaseIdentity retentionLease;
  };
  std::optional<DiscardedFirstOutputRetirementReceipt> m_discardedFirstOutputRetirement;
  bool m_firstCandidateVideoOutputPromoted{};
  bool m_firstCandidateVideoCancellationStarted{};
  mutable ReadyOutputDiagnosticState m_lastReadyOutputDiagnostic;
  uint64_t m_nextDiagnosticInvocation{}; // tracing correlation only
};
} // namespace KODI::RENDERING::VULKAN
