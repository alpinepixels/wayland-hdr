#pragma once

#include "VulkanRuntimeCompositionGraph.h"
#include "VulkanGuiPresentationDemand.h"
#include "VulkanRuntimePqOutputGraph.h"
#include "VulkanRuntimeSdrOutputGraph.h"
#include "VulkanRuntimeVideoGraph.h"
#include "VulkanWaylandFrameLifecycle.h"
#include "cores/VideoPlayer/VideoRenderers/VideoPresentationWorkTicket.h"
#include "cores/VideoPlayer/VideoPresentationInfo.h"

#include <array>
#include <memory>
#include <optional>

class CRenderManager;
#include <optional>

namespace KODI::RENDERING::VULKAN
{
enum class VulkanRuntimeFrameCoordinatorStatus
{
  COMPLETE,
  COMPOSITION_COMPLETE,
  PENDING,
  // Temporary CPU-side graph operation contention. State remains at its
  // preceding retryable value; this is not GPU PENDING or VIDEO_UNAVAILABLE.
  CPU_BUSY,
  INVALID_INPUT,
  GUI_UNAVAILABLE,
  VIDEO_UNAVAILABLE,
  COMPOSITION_FAILED,
  OUTPUT_FAILED,
  WAITING_FOR_REALIZATION,
};

//! Reason for an actual rejected video composition start, not permission to wait.
//! Values 1-17 match the existing composition decision diagnostic codes.
enum class VulkanVideoAdmissionRejection
{
  NONE = 0,
  VIDEO_NOT_EXPECTED = 1,
  NO_VIDEO_FRAME = 2,
  INVALID_SOURCE_IDENTITY = 3,
  CANONICAL_GEOMETRY_CONTRACT_INVALID = 4,
  INVALID_PLACEMENT = 5,
  MISSING_RENDERER_EXECUTION_GENERATION = 6,
  MISSING_RUNTIME_GENERATION = 7,
  VIDEO_GRAPH_UNAVAILABLE = 8,
  PUBLICATION_SOURCE_MISMATCH = 9,
  PUBLICATION_CURRENT_ABSENT = 10,
  PUBLICATION_CURRENT_INVALID = 11,
  PUBLICATION_CONTEXT_MISMATCH = 12,
  COMPOSITION_RESOURCE_EXTENT_MISMATCH = 13,
  COMPOSITION_RESOURCE_IDENTITY_MISMATCH = 14,
  EXECUTION_TARGET_EXTENT_MISMATCH = 15,
  PUBLICATION_NOT_CURRENT = 16,
  WORK_TICKET_MISMATCH = 17,
  EXACT_PUBLICATION_LOST = 18,
  READ_LEASE_REJECTED = 19,
  READ_LEASE_OWNERSHIP_OR_IDENTITY_MISMATCH = 20,
  EXECUTOR_REJECTED = 21,
};

//! Caller-owned, single-call observation. NONE includes calls which only reconcile
//! existing work. Source and ticket describe the rejected input, not an accepted lease.
struct VulkanVideoAdmissionObservation
{
  VulkanVideoAdmissionRejection rejection{VulkanVideoAdmissionRejection::NONE};
  std::optional<VideoPictureIdentity> source;
  std::optional<KODI::VIDEO::VideoPresentationWorkTicket> workTicket;
};

[[nodiscard]] constexpr bool IsVideoCompositionExpected(bool renderManagerConfigured,
                                                       bool playerPlayingVideo) noexcept
{
  // Renderer configuration is the normal producer signal. Keep video a composition participant
  // while a video is actively playing even when its render manager is between configurations;
  // exact current-frame authority remains a separate admission requirement in the coordinator.
  return renderManagerConfigured || playerPlayingVideo;
}

// A candidate which has sealed its first compositor-admitted picture cannot admit a
// different picture until physical presentation takes over. This is an input-admission
// predicate only; pending GPU work and output publications retain their exact owners.
[[nodiscard]] inline bool CanAdmitCandidateVideoSourceAfterSealing(
    const std::optional<VideoPictureIdentity>& sealed,
    const std::optional<VideoPictureIdentity>& proposed) noexcept
{
  return !sealed || !proposed || *sealed == *proposed;
}

enum class VulkanRuntimeVideoGraphAttachDisposition
{
  IMMEDIATE_ACTIVE,
  DEFERRED_TRANSACTION,
  OPERATION_BUSY,
  REJECTED,
};

struct VulkanRuntimeVideoGraphAttachResult
{
  VulkanRuntimeVideoGraphAttachDisposition disposition{
      VulkanRuntimeVideoGraphAttachDisposition::REJECTED};
  const char* reason{"UNSPECIFIED"};

  [[nodiscard]] bool IsAccepted() const noexcept
  {
    return disposition == VulkanRuntimeVideoGraphAttachDisposition::IMMEDIATE_ACTIVE ||
           disposition == VulkanRuntimeVideoGraphAttachDisposition::DEFERRED_TRANSACTION;
  }
  [[nodiscard]] bool IsBusy() const noexcept
  {
    return disposition == VulkanRuntimeVideoGraphAttachDisposition::OPERATION_BUSY;
  }
  explicit operator bool() const noexcept { return IsAccepted(); }
};

struct VulkanRuntimeFrameInput
{
  struct VideoFrame
  {
    VideoFrame() = default;
    VideoFrame(VideoPictureIdentity sourceIn,
               VulkanCompositionVideoPlacement placementIn,
               uint64_t rendererExecutionGenerationIn,
               uint64_t runtimeGenerationIn,
               std::optional<KODI::VIDEO::ResolvedPresentationGeometry> geometryIn = std::nullopt,
               std::optional<KODI::VIDEO::VideoPresentationWorkTicket> workTicketIn = std::nullopt,
               std::optional<KODI::VIDEO::VideoFieldOutputOperationIdentity> fieldOperationIn =
                   std::nullopt,
               std::optional<KODI::VIDEO::CandidateFrameExecutionAuthorization>
                   candidateAuthorizationIn = std::nullopt)
      : source(sourceIn),
        placement(placementIn),
        rendererExecutionGeneration(rendererExecutionGenerationIn),
        runtimeGeneration(runtimeGenerationIn),
        geometry(geometryIn),
        workTicket(std::move(workTicketIn)),
        fieldOperation(std::move(fieldOperationIn)),
        candidateAuthorization(std::move(candidateAuthorizationIn))
    {
    }

    VideoPictureIdentity source;
    VulkanCompositionVideoPlacement placement;
    uint64_t rendererExecutionGeneration{};
    uint64_t runtimeGeneration{};
    std::optional<KODI::VIDEO::ResolvedPresentationGeometry> geometry;
    std::optional<KODI::VIDEO::VideoPresentationWorkTicket> workTicket{};
    std::optional<KODI::VIDEO::VideoFieldOutputOperationIdentity> fieldOperation{};
    //! Exact encoded output resource, not a processed video target or a read permit.
    std::optional<VulkanOutputTargetHandle> joinedOutput{};
    // Candidate execution authority travels with the exact admitted first frame while its
    // preparation completes. This exact RenderManager lease keeps its source slot alive until
    // the completed candidate output takes over retention; it grants no presentation authority.
    std::optional<KODI::VIDEO::CandidateFrameExecutionAuthorization> candidateAuthorization{};
    std::optional<KODI::VIDEO::VideoPresentationCandidateInputRetentionLease>
        candidateInputRetentionLease{};

    // Only the terminal runtime retirement path may use this operation.
    // Release the local lifetime reference, never the execution record.
    bool ReleaseCandidateInputRetentionForTerminalRuntime(
        uint64_t owner,
        uint64_t generation,
        uint64_t targetGeneration,
        const KODI::VIDEO::PresentationTargetIdentity& target) noexcept
    {
      if (!candidateInputRetentionLease || !workTicket ||
          !candidateInputRetentionLease->IsValid() ||
          !candidateInputRetentionLease->WorkTicket() ||
          *candidateInputRetentionLease->WorkTicket() != *workTicket ||
          !workTicket->IsValid() || workTicket->source != source ||
          workTicket->runtimeOwnerIdentity != owner ||
          workTicket->runtimeGeneration != generation ||
          workTicket->presentationTargetGeneration != targetGeneration ||
          workTicket->presentationTargetIdentity != target)
        return false;

      candidateInputRetentionLease.reset();
      return true;
    }

    [[nodiscard]] bool IsValid() const noexcept
    {
      return source.IsPresentationAdmissible() && geometry && placement.IsStructurallyValid() &&
             rendererExecutionGeneration != 0 && runtimeGeneration != 0 &&
             geometry->visible && geometry->frameIdentity == source &&
             placement.canonicalGeometry == geometry &&
             geometry->targetIdentity.IsValid() && geometry->targetGeneration.IsValid() &&
             geometry->compositionResourceIdentity.IsValid() &&
             geometry->compositionResourceExtent.IsValid() && geometry->targetExtent.IsValid() &&
             (!fieldOperation ||
              (fieldOperation->IsValid() && fieldOperation->source == source && workTicket &&
               fieldOperation->rendererExecutionGeneration ==
                   rendererExecutionGeneration &&
               fieldOperation->runtimeGeneration == runtimeGeneration)) &&
             (!workTicket ||
              (workTicket->IsValid() && workTicket->source == source &&
               workTicket->handle.HasGeneration() &&
               workTicket->runtimeGeneration == runtimeGeneration &&
               geometry->targetIdentity == workTicket->presentationTargetIdentity &&
               geometry->targetGeneration.value == workTicket->presentationTargetGeneration &&
               workTicket->rendererExecutionGeneration == rendererExecutionGeneration)) &&
             (!joinedOutput ||
              (joinedOutput->IsValid() && workTicket && !fieldOperation &&
               !candidateAuthorization && !candidateInputRetentionLease &&
               joinedOutput->executionContext.contextGeneration ==
                   workTicket->executionContextGeneration &&
               geometry->compositionResourceIdentity.targetGeneration == joinedOutput->targetGeneration &&
               geometry->compositionResourceIdentity.imageGeneration == joinedOutput->imageGeneration &&
               geometry->compositionResourceExtent == geometry->targetExtent)) &&
             (!candidateAuthorization ||
              (candidateAuthorization->IsValid() && workTicket &&
               candidateAuthorization->frameIdentity == source &&
               candidateAuthorization->frameHandle == workTicket->handle &&
               candidateAuthorization->rendererExecutionGeneration ==
                   rendererExecutionGeneration &&
               candidateAuthorization->executionBinding.owner.value ==
                   workTicket->runtimeOwnerIdentity &&
               candidateAuthorization->executionBinding.runtimeGeneration == runtimeGeneration &&
               candidateAuthorization->executionBinding.presentationIdentity ==
                   workTicket->presentationTargetIdentity &&
               candidateAuthorization->executionBinding.presentationGeneration.value ==
                   workTicket->presentationTargetGeneration)) &&
             (!candidateInputRetentionLease ||
              (candidateInputRetentionLease->IsValid() && workTicket &&
               candidateInputRetentionLease->WorkTicket() &&
               *candidateInputRetentionLease->WorkTicket() == *workTicket));
    }
    //! Revalidate exact source, semantic geometry and completed resource after resolution.
    //! This is observation only; no resource use, callback or presentation permit is granted.
    [[nodiscard]] bool MatchesIndependentSelectedPublication(
        const KODI::VIDEO::VideoPresentationInfo& current,
        const KODI::VIDEO::VideoPresentationWorkTicket& requested,
        const VulkanCompletedVideoTargetSnapshot& exact,
        bool retainedPredecessor = false) const noexcept
    {
      const bool selectedRole = retainedPredecessor
          ? current.IsValid() && !current.current &&
                current.presentationEligibility == KODI::VIDEO::VideoPresentationEligibilityState::ELIGIBLE &&
                KODI::VIDEO::IsSchedulerRetainedPresentationReason(
                    current.presentationEligibilityReason)
          : current.IsCurrent();
      return IsValid() && !joinedOutput && !fieldOperation && selectedRole && !current.selectedFieldSample &&
             current.fieldRequirement.deinterlace != KODI::VIDEO::VideoScanDeinterlaceIntent::RENDER_BOB &&
             current.workTicket == std::optional{requested} && workTicket == current.workTicket &&
             current.geometryPublication && current.geometryPublication->IsStructurallyValid() &&
             current.geometryPublication->frame == source &&
             current.geometryPublication->semantic.identity == geometry->semanticIdentity &&
             exact.IsStructurallyValid() && exact.key.workTicket == workTicket &&
             exact.key.source == source && !exact.key.fieldOutputOperation &&
             exact.key.runtimeGeneration == runtimeGeneration &&
             exact.key.rendererExecutionGeneration == rendererExecutionGeneration &&
             exact.key.executionContext.contextGeneration == requested.executionContextGeneration &&
             exact.key.targetGeneration == geometry->compositionResourceIdentity.targetGeneration &&
             exact.key.imageGeneration == geometry->compositionResourceIdentity.imageGeneration &&
             exact.extent.width == geometry->compositionResourceExtent.width &&
             exact.extent.height == geometry->compositionResourceExtent.height;
    }
  };

  bool videoExpected{};
  std::optional<VideoFrame> videoFrame;
  KODI::VIDEO::GuiCompositionColorDomain guiColor;
  bool guiReferenceWhiteIsSdr{true};
  bool guiPremultipliedAlpha{true};
  std::optional<float> guiReferenceWhiteNits;
  VulkanOutputTransformContract outputTransform;
  uint64_t outputTransformGeneration{};
  uint64_t realizationGeneration{};
  VulkanCompositionMode compositionMode{VulkanCompositionMode::GUI_ONLY};
  // Only the ordinary ACTIVE owner supplies this exact native target. Candidate, video and
  // drain progression retain their existing admission contracts.
  std::optional<VulkanWaylandPresentationTargetIdentity> ordinaryGuiDemandTarget;
  // Exact ticket supplied only by the independently qualified selected progressive owner.
  // Compatibility, candidate, GUI refresh and drain admissions do not supply this witness.
  std::optional<KODI::VIDEO::VideoPresentationWorkTicket> selectedSdrDependencyContinuation;
  // Ordinary ACTIVE progression alone may discard a pre-issue PQ signal rejection.
  // Candidate first-present, preparation, diagnostic and drain admission remain conservative.
  bool allowRejectedPqVideoRetirement{};
};

//! Immutable identity of the controller-owned candidate for first-present SDR completion.
//! This is provenance only; FPA/PTA remain the authorities for validity and presentation.
struct VulkanFirstCandidateSdrBinding
{
  uint64_t activationTicket{};
  uint64_t feedbackProvenance{};
  KODI::VIDEO::PhysicalActivationRuntimeIdentity runtime;
  KODI::VIDEO::PresentationTargetInstance target;

  [[nodiscard]] bool IsValid() const noexcept
  {
    return activationTicket != 0 && feedbackProvenance != 0 && runtime.IsValid() &&
           target.IsStructurallyValid() &&
           target.lifecycle == KODI::VIDEO::PresentationTargetLifecycle::PREPARING;
  }
  friend bool operator==(const VulkanFirstCandidateSdrBinding& a,
                         const VulkanFirstCandidateSdrBinding& b) noexcept
  {
    return a.activationTicket == b.activationTicket &&
           a.feedbackProvenance == b.feedbackProvenance && a.runtime == b.runtime &&
           a.target.identity == b.target.identity && a.target.generation == b.target.generation &&
           a.target.lifecycle == b.target.lifecycle &&
           a.target.useAdmission == b.target.useAdmission;
  }
};

//! A candidate-admitted frame may become ordinary work after its exact runtime is physically
//! promoted. This comparison grants no execution, input retention or native presentation permit.
[[nodiscard]] bool MatchesPromotedCandidateVideoFrame(
    const KODI::VIDEO::CandidateFrameExecutionAuthorization& authorization,
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
    const KODI::VIDEO::PresentationTargetInstance& activeTarget,
    KODI::VIDEO::OutputOwnerInstanceIdentity activeOwner,
    uint64_t activeRuntimeGeneration,
    uint64_t activeExecutionContextGeneration,
    KODI::VIDEO::OutputPolicyGenerationIdentity activePolicy,
    KODI::VIDEO::OutputEnvironmentIdentity activeEnvironment) noexcept;

//! Resolve one published frame against the exact resources and sealed execution target of a
//! consuming runtime. This is geometry construction only; it does not consult or mutate PTA/FPA.
[[nodiscard]] std::optional<VulkanRuntimeFrameInput::VideoFrame> ResolveVulkanRuntimeVideoFrame(
    const KODI::VIDEO::VideoPresentationGeometryPublication& publication,
    uint64_t rendererExecutionGeneration,
    uint64_t runtimeGeneration,
    const KODI::VIDEO::PresentationTargetIdentity& targetIdentity,
    KODI::VIDEO::PresentationTargetGeneration targetGeneration,
    KODI::VIDEO::PixelExtent outputExtent,
    const KODI::VIDEO::CompositionResourceGeometry& compositionResource,
    std::optional<KODI::VIDEO::VideoPresentationWorkTicket> workTicket = std::nullopt,
    std::optional<KODI::VIDEO::VideoFieldOutputOperationIdentity> fieldOperation =
        std::nullopt,
    std::optional<KODI::VIDEO::CandidateFrameExecutionAuthorization> candidateAuthorization =
        std::nullopt) noexcept;

//! Resolve geometry from an actual joined destination; the result is explicitly
//! tagged and cannot be used as a processed-video target.
[[nodiscard]] std::optional<VulkanRuntimeFrameInput::VideoFrame> ResolveVulkanJoinedOutputVideoFrame(
    const KODI::VIDEO::VideoPresentationGeometryPublication& publication,
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
    const VulkanOutputTargetView& output) noexcept;

//! Advances the existing graph owners without duplicating device, queue,
//! command-pool or completion authority.
//! Exact accepted producer transaction for a prospective native transfer read.
//! This is neither a completed publication nor a scheduler presentation permit.
struct VulkanPendingFusedVideoOutputRead
{
  KODI::VIDEO::VideoPresentationWorkTicket ticket;
  uint64_t transactionIdentity{};
  VulkanOutputTargetHandle handle;
  VulkanGpuCompletionDependency producer;
  uint64_t outputTransformGeneration{};
  uint64_t realizationGeneration{};
  bool pq{};

  bool operator==(const VulkanPendingFusedVideoOutputRead&) const = default;
};

class VulkanRuntimeFrameCoordinator final
{
public:
  VulkanRuntimeFrameCoordinator(VulkanRuntimeGuiGraph& gui,
                                VulkanRuntimeVideoGraph& video,
                                VulkanRuntimeCompositionGraph& composition,
                                VulkanRuntimeSdrOutputGraph& output) noexcept
    : m_gui(&gui), m_video(&video), m_composition(&composition), m_output(&output)
  {
  }
  VulkanRuntimeFrameCoordinator(VulkanRuntimeGuiGraph& gui,
                                VulkanRuntimeVideoGraph& video,
                                VulkanRuntimeCompositionGraph& composition,
                                VulkanRuntimePqOutputGraph& output) noexcept
    : m_gui(&gui), m_video(&video), m_composition(&composition), m_pqOutput(&output)
  {
  }
  VulkanRuntimeFrameCoordinator(VulkanRuntimeGuiGraph& gui,
                                VulkanRuntimeCompositionGraph& composition) noexcept
    : m_gui(&gui), m_composition(&composition)
  {
  }
  VulkanRuntimeFrameCoordinator(VulkanRuntimeGuiGraph& gui,
                                VulkanRuntimeCompositionGraph& composition,
                                VulkanRuntimeSdrOutputGraph& output) noexcept
    : m_gui(&gui), m_composition(&composition), m_output(&output)
  {
  }
  VulkanRuntimeFrameCoordinator(VulkanRuntimeGuiGraph& gui,
                                VulkanRuntimeCompositionGraph& composition,
                                VulkanRuntimePqOutputGraph& output) noexcept
    : m_gui(&gui), m_composition(&composition), m_pqOutput(&output)
  {
  }
  VulkanRuntimeFrameCoordinator(VulkanRuntimeGuiGraph& gui,
                                VulkanRuntimeVideoGraph& video,
                                VulkanRuntimeCompositionGraph& composition) noexcept
    : m_gui(&gui), m_video(&video), m_composition(&composition)
  {
  }
  VulkanRuntimeFrameCoordinator(const VulkanRuntimeFrameCoordinator&) = delete;
  VulkanRuntimeFrameCoordinator& operator=(const VulkanRuntimeFrameCoordinator&) = delete;
  ~VulkanRuntimeFrameCoordinator();

  [[nodiscard]] VulkanRuntimeFrameCoordinatorStatus Advance(
      const VulkanRuntimeFrameInput& input, uint64_t diagnosticOpportunityIdentity = 0) noexcept;
  //! Progresses work already accepted by the GUI/video producer owners. This
  //! may consume a completed GUI lease and create downstream composition or
  //! output work, but it never begins a producer frame or admits source work.
  [[nodiscard]] VulkanGuiPresentationDemand& GuiPresentationDemand() noexcept
  {
    return m_guiPresentationDemand;
  }
  [[nodiscard]] const VulkanGuiPresentationDemand& GuiPresentationDemand() const noexcept
  {
    return m_guiPresentationDemand;
  }
  [[nodiscard]] VulkanRuntimeFrameCoordinatorStatus ProgressAccepted(
      const VulkanRuntimeFrameInput& input,
      uint64_t diagnosticOpportunityIdentity = 0,
      VulkanVideoAdmissionObservation* admission = nullptr) noexcept;
  //! Admit an exact next owner-selected transaction while existing fused work remains pending.
  //! Callers must establish current work-ticket and runtime authority before using this route.
  [[nodiscard]] VulkanRuntimeFrameCoordinatorStatus ProgressOwnerSelectedSecondTransaction(
      const VulkanRuntimeFrameInput& input,
      uint64_t diagnosticOpportunityIdentity = 0,
      VulkanVideoAdmissionObservation* admission = nullptr) noexcept;
  //! True if input carries a valid VIDEO_GUI frame identity that has not yet
  //! been accepted by this coordinator. Stable GUI content is intentionally not
  //! an admission token.
  [[nodiscard]] bool HasUnconsumedAcceptedVideoInput(
      const VulkanRuntimeFrameInput& input) const noexcept;
  //! Positive certificate that the current video and GUI content tuple has already
  //! been composed. Unlike a failed refresh-admission predicate, this proves an
  //! exact completed baseline; it does not prove native presentation.
  [[nodiscard]] bool HasCurrentVideoGuiComposition(
      const VulkanRuntimeFrameInput& input,
      const std::optional<KODI::VIDEO::VideoPresentationWorkTicket>& retainedQueued =
          std::nullopt) const noexcept;
  //! A GUI-content change is not a new decoded video input. This separate, read-only
  //! gate recognizes a refresh of the *same* exact current video target/ticket when the
  //! coordinator is idle and new immutable GUI content is available. The runtime owner
  //! still supplies physical-output eligibility; this grants no presentation permit.
  [[nodiscard]] bool HasEligibleCurrentGuiRefresh(
      const VulkanRuntimeFrameInput& input) const noexcept;
  //! Start only a gate-qualified same-video GUI refresh. Ordinary video, candidate and
  //! drain admissions continue through ProgressAccepted without changing their meaning.
  [[nodiscard]] VulkanRuntimeFrameCoordinatorStatus ProgressCurrentGuiRefresh(
      const VulkanRuntimeFrameInput& input,
      uint64_t diagnosticOpportunityIdentity = 0,
      VulkanVideoAdmissionObservation* admission = nullptr) noexcept;
  //! Read-only source/ticket provenance for a completed VIDEO_GUI transaction. A queued
  //! preparation becomes the accepted baseline at adoption, even though StartImpl is skipped.
  [[nodiscard]] bool HasExactVideoGuiBaselineForDiagnostics(
      const VideoPictureIdentity& source,
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket) const noexcept
  {
    return m_lastVideoGuiTransaction && m_lastVideoGuiTransaction->source == source &&
           m_lastVideoGuiTransaction->workTicket == std::optional{ticket};
  }
  [[nodiscard]] VulkanRuntimeFrameCoordinatorStatus Reconcile(
      uint64_t diagnosticOpportunityIdentity = 0) noexcept;
  static constexpr std::size_t MAX_PENDING_FUSED_TRANSACTIONS =
      VulkanRuntimePqOutputGraph::MAX_NORMAL_FUSED_EXECUTIONS;
  static_assert(MAX_PENDING_FUSED_TRANSACTIONS ==
                VulkanRuntimeSdrOutputGraph::MAX_NORMAL_FUSED_EXECUTIONS);
  [[nodiscard]] std::size_t PendingFusedTransactionCount() const noexcept;
  [[nodiscard]] bool HasPendingFusedTransactions() const noexcept
  {
    return PendingFusedTransactionCount() != 0;
  }
  //! Capacity plus exact-input de-duplication for a second currently selected transaction.
  //! This creates no readiness or presentation authority.
  [[nodiscard]] bool CanAcceptTransactionInput(
      const VulkanRuntimeFrameInput& input) const noexcept;
  //! Narrow late-CURRENT PQ admission: exactly one older ordinary VIDEO_GUI transaction,
  //! a strictly newer exact source and existing independent execution capacity.
  //! This is a read-only qualification, not permission to issue or retire presentation.
  [[nodiscard]] bool CanAcceptFreshOwnerPqSecondTransaction(
      const VulkanRuntimeFrameInput& input) const noexcept;
  [[nodiscard]] bool OwnsPendingFrameExecutionCompletion(
      const VulkanCompletionToken& completion) const noexcept;
  [[nodiscard]] std::optional<VulkanGpuCompletionDependency>
  ObservePendingFusedExecutionDependency(
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket) const noexcept;
  //! Earliest exact accepted composition/output dependency of the ordinary frame transaction.
  //! Queued preparation, first-candidate and graph attachment have separate authority.
  [[nodiscard]] std::optional<VulkanCompletionToken> ObservePendingFrameExecutionCompletion()
      const noexcept;
  //! Observe accepted exact fused output, never presentation authority.
  [[nodiscard]] std::optional<VulkanCompletionToken> ObservePendingSdrOutputForTicket(
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket) const noexcept;
  [[nodiscard]] std::optional<VulkanCompletionToken> ObservePendingPqOutputForTicket(
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket) const noexcept;
  //! Observe only the oldest exact ordinary video producer with no older publication.
  //! All operations below belong to the serialized runtime owner; the binding grants
  //! no scheduler, acquire or native present authority.
  [[nodiscard]] std::optional<VulkanPendingFusedVideoOutputRead> ObservePendingVideoOutputRead(
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket) const noexcept;
  //! Reserve the future PQ publication identity, without publishing completed pixels.
  //! The exact transaction owns this reservation until publication or retirement.
  [[nodiscard]] std::optional<KODI::VIDEO::VideoPresentationOutputIdentity>
  ReservePendingPqPresentationIdentity(const VulkanPendingFusedVideoOutputRead& binding) noexcept;
  //! Only the exact reserved pending producer can supply native feedback provenance.
  [[nodiscard]] std::optional<VulkanPqPresentationRpuEvidence> ObservePendingPqRpuEvidence(
      const KODI::VIDEO::VideoPresentationPermit& permit) noexcept;
  //! Reserve a native copy against the exact ordinary one-shot permit. This does not
  //! begin native issue or claim completed pixels. The caller still owns live permit validation.
  [[nodiscard]] bool ReservePendingPqPresentationCopy(
      const VulkanPendingFusedVideoOutputRead& binding,
      const KODI::VIDEO::VideoPresentationPermit& permit, VulkanOutputTargetView& view) noexcept;
  //! A successful accepted native copy consumes this output's publication opportunity.
  //! It does not establish vkQueuePresentKHR acceptance or compositor feedback.
  [[nodiscard]] bool MarkPendingPqPresentationCopySubmitted(
      const VulkanPendingFusedVideoOutputRead& binding,
      const KODI::VIDEO::VideoPresentationPermit& permit,
      const VulkanAcceptedTransferContinuation& accepted) noexcept;
  [[nodiscard]] bool ReservePendingVideoOutputRead(
      const VulkanPendingFusedVideoOutputRead& binding, VulkanOutputTargetView& view) noexcept;
  [[nodiscard]] bool RecordPendingVideoOutputReadBarrier(
      const VulkanPendingFusedVideoOutputRead& binding, const VulkanCommandRecording& recording,
      VkImageLayout oldLayout, VkImageLayout newLayout) noexcept;
  //! Caller has established that the recording was never submitted.
  [[nodiscard]] bool CancelUnsubmittedPendingVideoOutputRead(
      const VulkanPendingFusedVideoOutputRead& binding) noexcept;
  [[nodiscard]] bool MarkPendingVideoOutputReadSubmitted(
      const VulkanPendingFusedVideoOutputRead& binding,
      const VulkanAcceptedTransferContinuation& accepted) noexcept;
  void ContainPendingVideoOutputReadAfterIssue(
      const VulkanPendingFusedVideoOutputRead& binding) noexcept;
  //! Qualification for ordinary source-bearing SDR reconciliation only. Does not grant
  //! new input admission, completion, or native presentation authority.
  [[nodiscard]] bool CanReconcileAcceptedSdrVideo(uint64_t runtimeGeneration) const noexcept;
  //! Reconcile only accepted work after the runtime owner revokes an unpresented candidate.
  [[nodiscard]] VulkanRuntimeFrameCoordinatorStatus ReconcileRevokedCandidate(
      uint64_t diagnosticOpportunityIdentity) noexcept;
  [[nodiscard]] bool HasPendingGuiOnlySdr() const noexcept;
  //! Exact coordinator-owned GUI-only PQ composition with an already submitted output.
  [[nodiscard]] bool HasPendingGuiOnlyPq() const noexcept;
  //! One nonblocking observation of already-submitted first-candidate NORMAL SDR work.
  //! Reconciles only accepted fused work and transfers its exact completed publication.
  [[nodiscard]] bool CanObserveFirstCandidateGuiOnlySdr(
      const VulkanFirstCandidateSdrBinding& binding) const noexcept;
  //! Retire an unread, completed GUI publication only when an exact newer first-candidate
  //! fused transaction owns a different GUI snapshot under the same output contract.
  [[nodiscard]] bool RetireSupersededFirstCandidateGuiOnlySdrPublication(
      const VulkanFirstCandidateSdrBinding& binding) noexcept;
  [[nodiscard]] VulkanRuntimeFrameCoordinatorStatus ObserveFirstCandidateGuiOnlySdr(
      const VulkanFirstCandidateSdrBinding& binding,
      uint64_t diagnosticOpportunityIdentity = 0) noexcept;
  //! Read-only qualification for moving the exact completed ordinary SDR output to the candidate.
  [[nodiscard]] bool CanAdoptPublishedFirstCandidateGuiOnlySdr(
      const VulkanFirstCandidateSdrBinding& binding) const noexcept;
  //! True only when the exact candidate-owned output publication is available for presentation.
  [[nodiscard]] bool IsFirstCandidateGuiOnlySdrOutputReady(
      const VulkanFirstCandidateSdrBinding& binding) const noexcept;
  //! Move an exact already-published, unread SDR result into the candidate-only route.
  [[nodiscard]] bool AdoptPublishedFirstCandidateGuiOnlySdr(
      const VulkanFirstCandidateSdrBinding& binding) noexcept;
  //! Revoke the exact observed candidate; retain issued work and readers until completion.
  [[nodiscard]] bool CancelFirstCandidateGuiOnlySdr(
      const VulkanFirstCandidateSdrBinding& binding) noexcept;
  //! True only for the exact unread first-candidate publication whose target/runtime has been
  //! superseded by an authorized geometry-only transition. This is a preflight; it grants no
  //! presentation authority and does not mutate the publication.
  [[nodiscard]] bool CanCancelFirstCandidateGuiOnlySdrForSupersededTarget(
      const KODI::VIDEO::PhysicalActivationRuntimeIdentity& runtime,
      uint64_t targetGeneration,
      const KODI::VIDEO::PresentationTargetIdentity& targetIdentity,
      const VulkanOutputTargetHandle& output) const noexcept;
  //! Retire that exact candidate-scoped output after the caller has established native WSI
  //! release. Returns true only after the candidate publication is gone.
  [[nodiscard]] bool CancelFirstCandidateGuiOnlySdrForSupersededTarget(
      const KODI::VIDEO::PhysicalActivationRuntimeIdentity& runtime,
      uint64_t targetGeneration,
      const KODI::VIDEO::PresentationTargetIdentity& targetIdentity,
      const VulkanOutputTargetHandle& output) noexcept;
  //! Candidate-scoped publication used only by the exact first-present route. This is not
  //! generic output visibility or presentation authority; the binding must match exactly.
  [[nodiscard]] VulkanCompletedSdrOutputPublication* FirstCandidateSdrPublication(
      const VulkanFirstCandidateSdrBinding& binding) noexcept
  {
    return m_firstCandidateSdrPublishedBinding == std::optional{binding} &&
                   m_firstCandidateSdrPublication.Current()
               ? &m_firstCandidateSdrPublication
               : nullptr;
  }
  [[nodiscard]] const VulkanCompletedSdrOutputPublication* FirstCandidateSdrPublication(
      const VulkanFirstCandidateSdrBinding& binding) const noexcept
  {
    return m_firstCandidateSdrPublishedBinding == std::optional{binding} &&
                   m_firstCandidateSdrPublication.Current()
               ? &m_firstCandidateSdrPublication
               : nullptr;
  }
  //! Runtime drain cancellation for the exact binding already captured by observation.
  [[nodiscard]] bool CancelObservedFirstCandidateGuiOnlySdr() noexcept;
  //! Retry only a previously requested exact candidate-output retirement after its readers drain.
  void ProgressFirstCandidateSdrCancellation() noexcept;
  //! Submit one authentic queued-source VIDEO_GUI composition. This owns only the new
  //! composition command/result; ticket validity and T completion remain owned by RM/video graph.
  [[nodiscard]] VulkanRuntimeFrameCoordinatorStatus PrepareQueuedVideoGui(
      CRenderManager& renderManager,
      const KODI::VIDEO::VideoPresentationPreparationSnapshot& snapshot,
      const VulkanRuntimeFrameInput& input,
      VulkanCompletedVideoTargetPreparationReadLease&& videoLease) noexcept;
  //! Issue an admitted deferred source through the existing prepared-output owner.
  //! INVALID_INPUT/GUI_UNAVAILABLE are pre-issue route decisions; no fallback after issue.
  [[nodiscard]] VulkanRuntimeFrameCoordinatorStatus PrepareDeferredJoinedVideoGui(
      CRenderManager& renderManager,
      const KODI::VIDEO::VideoPresentationPreparationSnapshot& snapshot,
      const VulkanRuntimeFrameInput& input,
      std::optional<VulkanOutputTargetHandle> retiredOutput = std::nullopt,
      std::optional<KODI::VIDEO::PresentationTargetUseCorrelation> activeTarget =
          std::nullopt,
      VulkanWaylandPresentationTarget* directTarget = nullptr,
      VulkanCompletionAuthority* directCompletion = nullptr,
      bool heldDirectRecovery = false) noexcept;
  struct ReadyDirectJoinedOutput
  {
    KODI::VIDEO::VideoPresentationWorkTicket ticket;
    VulkanWaylandAcquiredImage acquired;
    VulkanGpuCompletionDependency dependency;
    uint64_t outputTransformGeneration{};
    uint64_t realizationGeneration{};
    std::optional<bool> qualifiedRpuRenderInputAttached{};
    bool operator==(const ReadyDirectJoinedOutput&) const = default;
  };
  [[nodiscard]] bool HasDirectJoinedPreparation() const noexcept;
  [[nodiscard]] std::optional<ReadyDirectJoinedOutput> ObserveReadyDirectJoinedOutput() const noexcept;
  //! Only the shared native executor can take over settlement. Otherwise the
  //! preparation owner retains the claim for release-only reconciliation.
  //! submitted records the exact direct transaction (ticket, GUI content, generations) as the
  //! held picture's last presentation; a pending or failed presentation records nothing.
  void FinishDirectJoinedPresentation(bool executorOwnsAcquisition, bool submitted = false) noexcept;
  //! A native submission is an observation, not a new output or presentation permit.
  void NoteJoinedNativeSubmission(const VulkanCompletedSdrOutput& output) noexcept;
  void NoteJoinedNativeSubmission(const VulkanCompletedPqOutput& output) noexcept;
  [[nodiscard]] bool JoinedSelectionAlreadySubmitted(
      const KODI::VIDEO::VideoPresentationPreparationSnapshot& snapshot,
      const VulkanRuntimeFrameInput& input) const noexcept;
  //! Diagnostic name of the first failed JoinedSelectionAlreadySubmitted predicate, or
  //! nullptr when the selection was already submitted. Never consulted for admission.
  [[nodiscard]] const char* JoinedSelectionSubmissionMismatch(
      const KODI::VIDEO::VideoPresentationPreparationSnapshot& snapshot,
      const VulkanRuntimeFrameInput& input) const noexcept;
  //! True when the last VIDEO_GUI transaction (adopted or refreshed) or the last submitted direct
  //! write is for this exact ticket: the picture has been shown with a GUI composition.
  [[nodiscard]] bool HasVideoGuiTransactionFor(
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket) const noexcept
  {
    return (m_lastVideoGuiTransaction &&
            m_lastVideoGuiTransaction->workTicket == std::optional{ticket}) ||
           (m_lastDirectPresentation && m_lastDirectPresentation->ticket == ticket);
  }
  //! Paused GUI refresh. RenderManager holds the exact CURRENT picture (paused hold) and the
  //! GUI content has changed since that picture's last VIDEO_GUI transaction. A completed,
  //! never-submitted joined product for a later queued picture is the only owner of the
  //! preparation lane; retire it through its ordinary completed-lease retirement so the
  //! held picture's existing joined recovery can run. The later picture keeps its retained
  //! joined source and becomes recoverable through the same path once it is CURRENT.
  //! Returns COMPLETE when retired, PENDING while the lease cannot yet retire, and
  //! INVALID_INPUT when the preconditions do not hold (nothing is changed).
  [[nodiscard]] VulkanRuntimeFrameCoordinatorStatus RetireHeldJoinedLookaheadForGuiRefresh(
      const KODI::VIDEO::VideoPresentationWorkTicket& current) noexcept;
  //! True only when the accepted joined output of this exact ticket was natively submitted
  //! and already composes the current GUI content under the given output generations: a
  //! held picture then owes no refresh. Observation only; grants no execution.
  [[nodiscard]] bool HeldJoinedOutputCurrent(const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
                                             uint64_t outputTransformGeneration,
                                             uint64_t realizationGeneration) const noexcept;
  //! Direct-route counterpart: the last presentation of this exact ticket was a submitted direct
  //! write that already composes the current GUI content under the given output generations.
  [[nodiscard]] bool HeldDirectOutputCurrent(const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
                                             uint64_t outputTransformGeneration,
                                             uint64_t realizationGeneration) const noexcept;
  //! True when the latest presentation of this exact ticket was a submitted direct write, so a
  //! paused GUI refresh must re-render it into a pool output (it has no retired pool output).
  //! Observation only; RenderManager's paused hold and the graph's retained source still decide.
  [[nodiscard]] bool LastPresentedDirect(
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket) const noexcept
  {
    return m_lastDirectPresentation && m_lastDirectPresentation->ticket == ticket;
  }
  //! The exact look-ahead ticket whose completed output RetireHeldJoinedLookaheadForGuiRefresh
  //! retired. Its picture is still queued and must be recovered before any later deferred
  //! source is prepared. Observation only; recovery still requires the graph's retained
  //! source and retired output for this exact ticket.
  [[nodiscard]] const std::optional<KODI::VIDEO::VideoPresentationWorkTicket>&
  RetiredJoinedLookahead() const noexcept
  {
    return m_retiredJoinedLookahead;
  }
  //! Release the record for this exact ticket (adopted, superseded, revoked or unrecoverable).
  void ReleaseRetiredJoinedLookahead(const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
                                     const char* reason) noexcept;
  //! Reconcile/cancel the bounded preparation transaction using exact existing authorities.
  [[nodiscard]] VulkanRuntimeFrameCoordinatorStatus ProgressQueuedVideoGuiPreparation(
      CRenderManager& renderManager,
      uint64_t outputTransformGeneration = 0,
      uint64_t realizationGeneration = 0) noexcept;
  //! Drain and discard the exact queued VIDEO_GUI preparation during video detach. This
  //! preserves accepted GPU/resource ownership while no longer requiring the dying RenderManager.
  [[nodiscard]] VulkanRuntimeFrameCoordinatorStatus ProgressQueuedVideoGuiPreparationForDetach()
      noexcept;
  [[nodiscard]] bool AdoptPreparedVideoGui(
      CRenderManager& renderManager, const VulkanRuntimeFrameInput& selectedInput) noexcept;
  //! Drop only the matching source-lifetime pin after the completed candidate output owns its
  //! exact presentation retention lease.
  [[nodiscard]] bool ReleaseCandidateVideoInputRetentionLease(
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
      KODI::VIDEO::VideoPresentationCandidateInputRetentionLeaseIdentity identity) noexcept;
  // Called only after the owning runtime has fully quiesced.
  bool ReleaseTerminalCandidateVideoInputRetention(
      uint64_t owner,
      uint64_t generation,
      uint64_t targetGeneration,
      const KODI::VIDEO::PresentationTargetIdentity& target) noexcept;

  [[nodiscard]] bool HasPreparedVideoGuiOutput() const noexcept;
  [[nodiscard]] std::optional<VulkanRuntimeFrameInput::VideoFrame> ResolveSelectedJoinedVideoFrame(
      CRenderManager& renderManager,
      const KODI::VIDEO::VideoPresentationInfo& current,
      uint64_t outputTransformGeneration, uint64_t realizationGeneration) const noexcept;
  //! Read-only exact accepted/completed queued preparation observations.
  [[nodiscard]] std::optional<VulkanCompletionToken> ObservePendingQueuedVideoGuiCompletion(
      const CRenderManager& renderManager, uint64_t outputTransformGeneration,
      uint64_t realizationGeneration) const noexcept;
  [[nodiscard]] bool CanObservePqContinuationWithQueuedPreparation() const noexcept;
  [[nodiscard]] std::optional<KODI::VIDEO::VideoPresentationWorkTicket>
  ObserveCompletedQueuedVideoGui(const CRenderManager& renderManager,
                                uint64_t outputTransformGeneration,
                                uint64_t realizationGeneration) const noexcept;
  [[nodiscard]] bool HasOnlyRetainedQueuedVideoGuiOwnership(
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket) const noexcept;
  //! The same exact observations for the SDR output lane. They are separate entry points so
  //! that the PQ continuation consumers above keep their PQ-only scope; only the owner's
  //! selection-wait qualification uses these.
  [[nodiscard]] bool CanObserveSdrContinuationWithQueuedPreparation() const noexcept;
  [[nodiscard]] std::optional<KODI::VIDEO::VideoPresentationWorkTicket>
  ObserveCompletedQueuedSdrVideoGui(const CRenderManager& renderManager,
                                   uint64_t outputTransformGeneration,
                                   uint64_t realizationGeneration) const noexcept;
  [[nodiscard]] bool HasOnlyRetainedQueuedSdrVideoGuiOwnership(
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket) const noexcept;
  //! Exact already-published output; adoption requires no second GPU command.
  [[nodiscard]] bool HasAdoptedVideoPqOutput(const VulkanRuntimeFrameInput& currentInput)
      const noexcept;
  [[nodiscard]] const VulkanCompletedFusedOutput* PreparedVideoGuiOutput() const noexcept
  {
    return HasPreparedVideoGuiOutput() ? &*m_preparedVideoGui->completed : nullptr;
  }
  [[nodiscard]] bool HasQueuedVideoGuiTransaction() const noexcept
  {
    return m_preparedVideoGui.has_value();
  }
  //! Read-only identity of the exact composition transaction already owned by the preparation lane.
  [[nodiscard]] std::optional<KODI::VIDEO::VideoPresentationWorkTicket>
  QueuedVideoGuiWorkTicket() const noexcept;
  //! Binds a newly admitted video graph without replacing the coordinator.
  //! Existing GUI-only work may already be pending in the shared composition
  //! executor and must retain its original reconciliation owner.
  [[nodiscard]] VulkanRuntimeVideoGraphAttachResult AttachVideoGraph(
      VulkanRuntimeVideoGraph& video, uint64_t runtimeGeneration) noexcept;
  [[nodiscard]] bool AttachPqOutputGraph(VulkanRuntimePqOutputGraph& output) noexcept;
  [[nodiscard]] bool CancelPendingVideoGraph(VulkanRuntimeVideoGraph& video) noexcept;
  //! Revoke publication for exact source transactions owned by the video graph being detached.
  //! Accepted commands retain their leases and must still complete before their output targets
  //! can be retired.
  [[nodiscard]] bool RevokePendingVideoTransactionsForDetach(
      VulkanRuntimeVideoGraph& video) noexcept;
  //! Removes an exact ACTIVE video participant after its transaction and producer ownership
  //! have drained. GUI/composition/output authorities remain in this coordinator.
  [[nodiscard]] bool DetachActiveVideoGraph(VulkanRuntimeVideoGraph& video) noexcept;
  //! Exact first detach guard, exposed for lifecycle diagnostics and regression assertions.
  [[nodiscard]] int VideoGraphDetachBlockerForDiagnostics(
      const VulkanRuntimeVideoGraph& video) const noexcept;
  [[nodiscard]] bool HasPendingVideoGraphAttachment() const noexcept
  {
    return m_pendingVideo != nullptr;
  }
  [[nodiscard]] uint64_t PendingVideoGraphRuntimeGeneration() const noexcept
  {
    return m_pendingVideoRuntimeGeneration;
  }
  [[nodiscard]] VulkanRuntimeFrameCoordinatorStatus State() const noexcept { return m_state; }
  [[nodiscard]] VulkanCompositionMode LastAcceptedCompositionMode() const noexcept
  {
    return m_lastAcceptedCompositionMode;
  }
  [[nodiscard]] std::optional<VulkanFusedOutputExecutorStatus>
  LastFusedOutputStatusForDiagnostics() const noexcept
  {
    return m_lastFusedOutputStatusForDiagnostics;
  }
  [[nodiscard]] const char* LastFusedOutputFailureForDiagnostics() const noexcept
  {
    return m_lastFusedOutputFailureForDiagnostics;
  }
  [[nodiscard]] const char* LastFusedOutputJoinFailureForDiagnostics() const noexcept
  {
    return m_lastFusedOutputJoinFailureForDiagnostics;
  }
  //! Candidate T must refer to a picture actually accepted by this composition owner,
  //! not just a newer renderer result that the candidate has not (and may never) compose.
  //! This is a read-only admission proof, not a completed-output or presentation permit.
  [[nodiscard]] bool HasAcceptedVideoCompositionSource(const VideoPictureIdentity& source) const noexcept
  {
    if (!source.IsPresentationAdmissible() ||
        m_state == VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED ||
        m_state == VulkanRuntimeFrameCoordinatorStatus::OUTPUT_FAILED ||
        m_state == VulkanRuntimeFrameCoordinatorStatus::VIDEO_UNAVAILABLE)
      return false;
    const auto videoMode = [](VulkanCompositionMode mode) {
      return mode == VulkanCompositionMode::VIDEO_GUI ||
             mode == VulkanCompositionMode::VIDEO_ONLY;
    };
    for (const auto& transaction : m_fusedTransactions)
      if (transaction && videoMode(transaction->input.compositionMode) &&
          transaction->input.videoFrame && transaction->input.videoFrame->source == source &&
          !IsRejectedPqVideoInput(transaction->input))
        return true;
    return m_input.videoFrame && m_input.videoFrame->source == source &&
           !IsRejectedPqVideoInput(m_input) && videoMode(m_lastAcceptedCompositionMode);
  }

  //! Diagnostic-only view of the exact input currently owned by this coordinator transaction.
  [[nodiscard]] VulkanCompositionMode InputCompositionModeForDiagnostics() const noexcept
  {
    return m_input.compositionMode;
  }
  [[nodiscard]] std::optional<VideoPictureIdentity> InputVideoSourceForDiagnostics() const noexcept
  {
    return m_input.videoFrame ? std::optional{m_input.videoFrame->source} : std::nullopt;
  }
  [[nodiscard]] std::optional<KODI::VIDEO::VideoPresentationWorkTicket>
  InputVideoWorkTicketForDiagnostics() const noexcept
  {
    return m_input.videoFrame ? m_input.videoFrame->workTicket : std::nullopt;
  }
  [[nodiscard]] int LastCompositionDecisionForDiagnostics() const noexcept
  {
    return m_lastCompositionDecision;
  }

private:
  //! One output lane's view for the queued-preparation observations: its targets, fused
  //! preparation executor, publication state and output encoding.
  struct QueuedPreparationLane
  {
    const VulkanOutputTargetPool* targets{};
    const VulkanFusedOutputExecutor* executor{};
    bool publicationCurrent{};
    KODI::VIDEO::OutputSurfaceEncoding encoding{};
    bool exclusive{}; // the other output lane is absent
  };
  [[nodiscard]] std::optional<QueuedPreparationLane> PqQueuedPreparationLane() const noexcept;
  [[nodiscard]] std::optional<QueuedPreparationLane> SdrQueuedPreparationLane() const noexcept;
  [[nodiscard]] bool CanObserveContinuationWithQueuedPreparation(
      const std::optional<QueuedPreparationLane>& lane) const noexcept;
  [[nodiscard]] std::optional<KODI::VIDEO::VideoPresentationWorkTicket>
  ObserveCompletedQueuedVideoGuiIn(bool continuation, const CRenderManager& renderManager,
                                   uint64_t outputTransformGeneration,
                                   uint64_t realizationGeneration) const noexcept;
  [[nodiscard]] bool HasOnlyRetainedQueuedVideoGuiOwnershipIn(
      const std::optional<QueuedPreparationLane>& lane, bool continuation,
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket) const noexcept;
  [[nodiscard]] VulkanRuntimeFrameCoordinatorStatus ProgressAcceptedImpl(
      const VulkanRuntimeFrameInput& input,
      uint64_t diagnosticOpportunityIdentity,
      VulkanVideoAdmissionObservation* admission,
      bool allowSecondTransaction) noexcept;
  [[nodiscard]] VulkanRuntimeFrameCoordinatorStatus ProgressQueuedVideoGuiPreparationImpl(
      CRenderManager* renderManager, bool videoDetach) noexcept;
  struct LastVideoGuiTransaction
  {
    VideoPictureIdentity source;
    std::optional<KODI::VIDEO::VideoPresentationWorkTicket> workTicket;
    std::optional<KODI::VIDEO::VideoFieldOutputOperationIdentity> fieldOutputOperation;
    VulkanCompositionVideoPlacement placement;
    VulkanGuiTargetSlotIdentity guiTarget;
    uint64_t guiContentGeneration{};
    uint64_t rendererExecutionGeneration{};
    uint64_t runtimeGeneration{};
    uint64_t outputTransformGeneration{};
    uint64_t realizationGeneration{};
  };

  struct DirectJoinedPreparation
  {
    VulkanWaylandPresentationTarget* owner{};
    VulkanCompletionAuthority* completion{};
    VulkanWaylandDirectWriteTarget target;
    std::optional<VulkanGpuCompletionDependency> ready{};
    bool producerSettled{};
    bool discard{};
    std::optional<bool> qualifiedRpuRenderInputAttached{};
  };

  struct PreparedVideoGuiTransaction
  {
    KODI::VIDEO::VideoPresentationPreparationSnapshot snapshot;
    VulkanRuntimeFrameInput input;
    VulkanGuiCurrentContentIdentity guiContent;
    std::optional<VulkanCompletedFusedOutput> completed;
    // The same preparation owner holds the original output allocation until the joined
    // producer's exact receipt is transferred. Never publish a raw video target for it.
    std::optional<VulkanOutputTargetLease> joinedOutput{};
    std::optional<DirectJoinedPreparation> direct{};
  };

  [[nodiscard]] VulkanRuntimeFrameCoordinatorStatus ProgressDirectJoinedPreparation(
      CRenderManager* renderManager, bool videoDetach) noexcept;
  [[nodiscard]] VulkanRuntimeFrameCoordinatorStatus ProgressJoinedPreparation(
      CRenderManager* renderManager, bool videoDetach) noexcept;

  //! One issued fused transaction retains its own complete input snapshot, descriptor owner,
  //! lane, and presentation-independent correlation identity until exact completion/publication.
  struct PendingFusedOutputTransaction
  {
    uint64_t identity{};
    VulkanRuntimeFrameInput input;
    std::unique_ptr<VulkanCompositionDescriptorSet> descriptor;
    bool pq{};
    std::optional<VulkanGuiCurrentContentIdentity> expectedGuiContent;
    uint64_t diagnosticTransactionIdentity{};
    std::size_t outputLane{};
    VulkanOutputTargetHandle outputHandle;
    VulkanCompletionToken completion;
    VulkanGpuCompletionDependency completionDependency;
    std::optional<VulkanCompletedFusedOutput> completedForRetirement;
    std::optional<VulkanCompletedPqOutput> pqOutputForRetirement;
    bool outputPublished{};
    bool publicationRevokedForVideoDetach{};
    std::optional<KODI::VIDEO::VideoPresentationOutputIdentity> pqPublicationReservation{};
    std::optional<KODI::VIDEO::VideoPresentationPermit> pqNativeCopyPermit{};
    bool pqNativeCopySubmitted{};
  };

  [[nodiscard]] bool IsExactDeferredPreparedVideoGuiSelection(
      const VulkanRuntimeFrameInput& input) const noexcept;

  [[nodiscard]] VulkanRuntimeFrameCoordinatorStatus Start(
      const VulkanRuntimeFrameInput& input,
      uint64_t diagnosticOpportunityIdentity = 0,
      VulkanVideoAdmissionObservation* admission = nullptr) noexcept;
  [[nodiscard]] VulkanRuntimeFrameCoordinatorStatus StartImpl(
      const VulkanRuntimeFrameInput& input,
      uint64_t diagnosticOpportunityIdentity,
      VulkanVideoAdmissionRejection& rejection) noexcept;
  [[nodiscard]] VulkanRuntimeFrameCoordinatorStatus ReconcileImpl() noexcept;
  [[nodiscard]] VulkanRuntimeFrameCoordinatorStatus ReconcileFusedOutput() noexcept;
  [[nodiscard]] VulkanRuntimeFrameCoordinatorStatus ReconcileFusedOutput(
      PendingFusedOutputTransaction& transaction, bool mayPublish) noexcept;
  void ReleasePqPublicationReservation(PendingFusedOutputTransaction& transaction) noexcept;
  [[nodiscard]] PendingFusedOutputTransaction* OldestPendingFusedTransaction() noexcept;
  [[nodiscard]] const PendingFusedOutputTransaction* OldestPendingFusedTransaction() const noexcept;
  [[nodiscard]] PendingFusedOutputTransaction* FindPendingFusedTransaction(
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket) noexcept;
  [[nodiscard]] const PendingFusedOutputTransaction* FindPendingFusedTransaction(
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket) const noexcept;
  [[nodiscard]] bool IsDuplicatePendingInput(const VulkanRuntimeFrameInput& input) const noexcept;
  void SyncFusedTransactionSummary() noexcept;
  [[nodiscard]] bool IsRejectedPqVideoInput(const VulkanRuntimeFrameInput& input) const noexcept;
  [[nodiscard]] bool ActivatePendingVideoGraph() noexcept;
  [[nodiscard]] bool HasValidPendingTransaction() const noexcept;
  [[nodiscard]] bool HasPendingFusedGuiOnlyOutput(bool pq) const noexcept;
  [[nodiscard]] std::optional<VulkanCompletionToken> ObserveExactFusedVideoOutput(
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket) const noexcept;
  [[nodiscard]] VulkanFusedOutputExecutor* FindPendingVideoOutputReadExecutor(
      const VulkanPendingFusedVideoOutputRead& binding) noexcept;
  [[nodiscard]] bool IsValidFirstCandidateGuiOnlySdrOutput(
      const VulkanCompletedSdrOutput& output) const noexcept;
  void ResetTransient() noexcept;

  VulkanRuntimeGuiGraph* m_gui{};
  VulkanRuntimeVideoGraph* m_video{};
  VulkanRuntimeVideoGraph* m_pendingVideo{};
  GraphicsExecutionContextIdentity m_pendingVideoExecutionContext{};
  uint64_t m_pendingVideoRuntimeGeneration{};
  int m_lastVideoDetachBlocker{-1};
  VulkanRuntimeCompositionGraph* m_composition{};
  VulkanRuntimeSdrOutputGraph* m_output{};
  VulkanRuntimePqOutputGraph* m_pqOutput{};
  VulkanRuntimeFrameCoordinatorStatus m_state{
      VulkanRuntimeFrameCoordinatorStatus::COMPLETE};
  VulkanRuntimeFrameInput m_input;
  VulkanGuiPresentationDemand m_guiPresentationDemand;
  VulkanCompositionMode m_lastAcceptedCompositionMode{VulkanCompositionMode::GUI_ONLY};
  std::unique_ptr<VulkanCompositionDescriptorSet> m_compositionDescriptor;
  std::unique_ptr<VulkanCompositionDescriptorSet> m_preparationDescriptor;
  std::optional<LastVideoGuiTransaction> m_lastVideoGuiTransaction;
  std::optional<VulkanOutputTargetHandle> m_lastSubmittedJoinedOutput;
  std::optional<PreparedVideoGuiTransaction> m_preparedVideoGui;
  std::optional<KODI::VIDEO::VideoPresentationWorkTicket>
      m_deferredPreparedVideoGuiTicket;
  std::optional<KODI::VIDEO::VideoPresentationWorkTicket> m_retiredJoinedLookahead;
  //! The latest presentation was a submitted direct write of this exact transaction. Cleared by
  //! any joined native submission (which then becomes the latest presentation) and on detach.
  struct DirectPresentation
  {
    KODI::VIDEO::VideoPresentationWorkTicket ticket;
    VulkanGuiCurrentContentIdentity guiContent;
    uint64_t outputTransformGeneration{};
    uint64_t realizationGeneration{};
  };
  std::optional<DirectPresentation> m_lastDirectPresentation;
  std::optional<VulkanFirstCandidateSdrBinding> m_firstCandidateSdrObservationBinding;
  VulkanCompletedSdrOutputPublication m_firstCandidateSdrPublication;
  std::optional<VulkanFirstCandidateSdrBinding> m_firstCandidateSdrPublishedBinding;
  bool m_firstCandidateSdrCancellationRequested{};
  // A rejected exact ticket cannot become eligible through a GUI refresh.
  std::optional<KODI::VIDEO::VideoPresentationWorkTicket> m_rejectedPqVideoTicket;
  std::array<std::optional<PendingFusedOutputTransaction>,
             MAX_PENDING_FUSED_TRANSACTIONS> m_fusedTransactions;
  uint64_t m_nextFusedTransactionIdentity{1};
  bool m_fusedOutputPending{};
  bool m_fusedOutputPq{};
  std::optional<VulkanFusedOutputExecutorStatus> m_lastFusedOutputStatusForDiagnostics;
  const char* m_lastFusedOutputFailureForDiagnostics{"NONE"};
  const char* m_lastFusedOutputJoinFailureForDiagnostics{"NOT_EVALUATED"};
  std::optional<VulkanGuiCurrentContentIdentity> m_fusedExpectedGuiContent;
  int m_lastCompositionDecision{-1};
  // Recorder-only correlation summary for the oldest pending coordinator transaction. It carries
  // no source, readiness, publication, or presentation authority.
  uint64_t m_diagnosticTransactionIdentity{};
};
} // namespace KODI::RENDERING::VULKAN
