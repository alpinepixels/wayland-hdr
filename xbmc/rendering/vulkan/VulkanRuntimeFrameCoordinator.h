#pragma once

#include "VulkanRuntimeCompositionGraph.h"
#include "VulkanGuiPresentationDemand.h"
#include "VulkanRuntimePqOutputGraph.h"
#include "VulkanRuntimeSdrOutputGraph.h"
#include "VulkanRuntimeVideoGraph.h"
#include "cores/VideoPlayer/VideoRenderers/VideoPresentationWorkTicket.h"
#include "cores/VideoPlayer/VideoPresentationInfo.h"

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
        bool retainedNearDue = false) const noexcept
    {
      const bool selectedRole = retainedNearDue
          ? current.IsValid() && !current.current &&
                current.presentationEligibility == KODI::VIDEO::VideoPresentationEligibilityState::ELIGIBLE &&
                current.presentationEligibilityReason ==
                    KODI::VIDEO::VideoPresentationEligibilityReason::SCHEDULER_RETAINED_NEAR_DUE
          : current.IsCurrent();
      return IsValid() && !fieldOperation && selectedRole && !current.selectedFieldSample &&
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

//! Advances the existing graph owners without duplicating device, queue,
//! command-pool or completion authority.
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
  //! Earliest exact accepted composition/output dependency of the ordinary frame transaction.
  //! Queued preparation, first-candidate and graph attachment have separate authority.
  [[nodiscard]] std::optional<VulkanCompletionToken> ObservePendingFrameExecutionCompletion()
      const noexcept;
  //! Exact accepted downstream dependency, or no consolidation authority.
  [[nodiscard]] std::optional<VulkanGpuCompletionDependency> ObservePendingSdrVideoContinuation()
      const noexcept;
  //! Exact accepted downstream dependency of an ordinary source-bearing PQ transaction.
  [[nodiscard]] std::optional<VulkanGpuCompletionDependency> ObservePendingPqVideoContinuation()
      const noexcept;
  //! The accepted chained output must belong to this exact selected work ticket.
  [[nodiscard]] std::optional<VulkanCompletionToken> ObservePendingSdrOutputForTicket(
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket) const noexcept;
  //! Exact accepted PQ output; never a publication or presentation permit.
  [[nodiscard]] std::optional<VulkanCompletionToken> ObservePendingPqOutputForTicket(
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket) const noexcept;
  //! Qualification for ordinary source-bearing SDR reconciliation only. Does not grant
  //! new input admission, completion, or native presentation authority.
  [[nodiscard]] bool CanReconcileAcceptedSdrVideo(uint64_t runtimeGeneration) const noexcept;
  //! The narrower owner-wait continuation excludes earlier output and queued work.
  [[nodiscard]] bool CanContinueAcceptedSdrComposition(
      const VulkanRuntimeFrameInput::VideoFrame& current) const noexcept;
  //! Reconcile only accepted work after the runtime owner revokes an unpresented candidate.
  [[nodiscard]] VulkanRuntimeFrameCoordinatorStatus ReconcileRevokedCandidate(
      uint64_t diagnosticOpportunityIdentity) noexcept;
  //! Exact, derived gate for the one-shot NORMAL SDR GUI PresentRender observation.
  //! The exact SDR output transaction can remain owned by the output executor
  //! after the composition executor has lawfully rearmed. This is NOT native
  //! presentation permission and does not qualify another composition by itself.
  [[nodiscard]] bool HasPendingSdrOutputFlight() const noexcept
  {
    return m_sdrOutputFlight.has_value();
  }
  [[nodiscard]] bool HasPendingGuiOnlySdr() const noexcept;
  //! Exact coordinator-owned GUI-only PQ composition with an already submitted output.
  [[nodiscard]] bool HasPendingGuiOnlyPq() const noexcept;
  //! True only while the PQ executor owns the exact submitted source-bearing transaction.
  //! A completed result waiting for publication is still owned by that transaction.
  [[nodiscard]] bool OwnsSubmittedVideoPqOutput() const noexcept;
  //! Retire only the exact completed, unpublished ordinary SDR result after runtime revocation.
  [[nodiscard]] bool CancelRetainedGuiOnlySdr() noexcept;
  [[nodiscard]] std::optional<VulkanOutputTargetHandle>
  RetainedGuiOnlySdrHandleForDiagnostics() const noexcept
  {
    return m_retainedGuiOnlySdr ? std::optional{m_retainedGuiOnlySdr->view.handle} : std::nullopt;
  }
  //! One nonblocking observation of already-submitted first-candidate NORMAL SDR work.
  //! It cannot submit, publish, rearm, reset the transaction, or activate video.
  [[nodiscard]] VulkanRuntimeFrameCoordinatorStatus ObserveFirstCandidateGuiOnlySdr(
      const VulkanFirstCandidateSdrBinding& binding,
      uint64_t diagnosticOpportunityIdentity = 0) noexcept;
  //! Transfer the exact held result into candidate-scoped SDR presentation storage after the
  //! caller has revalidated FPA/PTA and associated the exact native feedback request.
  [[nodiscard]] bool FinalizeFirstCandidateGuiOnlySdr(
      const VulkanFirstCandidateSdrBinding& binding,
      uint64_t diagnosticOpportunityIdentity = 0) noexcept;
  //! Move an exact already-published, unread SDR result into the candidate-only route.
  [[nodiscard]] bool AdoptPublishedFirstCandidateGuiOnlySdr(
      const VulkanFirstCandidateSdrBinding& binding) noexcept;
  //! Retire an exact held, unpublished output after caller-proven candidate invalidation.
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
  [[nodiscard]] bool CancelHeldFirstCandidateGuiOnlySdr() noexcept;
  //! Retry only a previously requested exact candidate-output retirement after its readers drain.
  void ProgressFirstCandidateSdrCancellation() noexcept;
  [[nodiscard]] bool HasHeldFirstCandidateGuiOnlySdr() const noexcept
  {
    return m_heldFirstCandidateSdr.has_value();
  }
  [[nodiscard]] VulkanOutputTargetHandle HeldFirstCandidateSdrOutputHandleForDiagnostics()
      const noexcept
  {
    return m_heldFirstCandidateSdr ? m_heldFirstCandidateSdr->output.view.handle
                                   : VulkanOutputTargetHandle{};
  }
  //! Submit one authentic queued-source VIDEO_GUI composition. This owns only the new
  //! composition command/result; ticket validity and T completion remain owned by RM/video graph.
  [[nodiscard]] VulkanRuntimeFrameCoordinatorStatus PrepareQueuedVideoGui(
      CRenderManager& renderManager,
      const KODI::VIDEO::VideoPresentationPreparationSnapshot& snapshot,
      const VulkanRuntimeFrameInput& input,
      VulkanCompletedVideoTargetPreparationReadLease&& videoLease) noexcept;
  //! Reconcile/cancel the bounded preparation transaction using exact existing authorities.
  [[nodiscard]] VulkanRuntimeFrameCoordinatorStatus ProgressQueuedVideoGuiPreparation(
      CRenderManager& renderManager) noexcept;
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
  //! Exact accepted queued preparation, independent of current-frame execution.
  //! No polling, resource transfer or adoption authority is granted.
  [[nodiscard]] std::optional<VulkanCompletionToken> ObservePendingQueuedVideoGuiCompletion(
      const CRenderManager& renderManager, uint64_t outputTransformGeneration,
      uint64_t realizationGeneration) const noexcept;
  //! Completion observation only: queued preparation has no independent outstanding
  //! execution obligation. This grants neither adoption nor retirement authority.
  [[nodiscard]] bool CanObservePqContinuationWithQueuedPreparation() const noexcept;
  //! Owner-local scheduling observation: the exact retained composition is physically
  //! complete, still queued and authoritative. It conveys no adoption or release right.
  [[nodiscard]] std::optional<KODI::VIDEO::VideoPresentationWorkTicket>
  ObserveCompletedQueuedVideoGui(const CRenderManager& renderManager,
                                uint64_t outputTransformGeneration,
                                uint64_t realizationGeneration) const noexcept;
  //! Given the qualified retained ticket, prove that composition ownership consists
  //! solely of that completed lease. All other lifecycle ownership queries are unchanged.
  [[nodiscard]] bool HasOnlyRetainedQueuedVideoGuiOwnership(
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket) const noexcept;
  [[nodiscard]] const VulkanCompletedCompositionTarget* PreparedVideoGuiOutput() const noexcept
  {
    return HasPreparedVideoGuiOutput() ? &*m_preparedVideoGui->completed : nullptr;
  }
  [[nodiscard]] const VulkanCompletedCompositionTarget* CompletedCompositionForDiagnostics()
      const noexcept
  {
    return m_compositionTarget ? &*m_compositionTarget : nullptr;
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
  //! Admit an already-completed, adopted VIDEO_GUI producer to the coordinator-owned PQ path.
  //! This observes only the exact retained lease and input; it submits no work.
  [[nodiscard]] bool CanProgressAdoptedVideoPqOutput(
      const VulkanRuntimeFrameInput& currentInput) const noexcept;
  [[nodiscard]] std::optional<VulkanCompletedCompositionTarget> TakeCompletedComposition() noexcept;
  //! Read-only source identity for the exact completed VIDEO_GUI composition retained by this
  //! coordinator. It does not transfer the composition target or its lease.
  [[nodiscard]] bool HasRetainedComposition() const noexcept
  {
    return m_compositionTarget.has_value();
  }
  [[nodiscard]] bool HasPendingCompositionTargetForDiagnostics() const noexcept
  {
    return m_pendingCompositionTarget.has_value();
  }
  [[nodiscard]] std::optional<VulkanCompositionTargetIdentity>
  PendingCompositionTargetIdentityForDiagnostics() const noexcept
  {
    return m_pendingCompositionTarget
               ? std::optional{m_pendingCompositionTarget->view.identity}
               : std::nullopt;
  }
  [[nodiscard]] bool PendingSdrSubmittedForDiagnostics() const noexcept
  {
    return m_pendingSdrSubmitted;
  }
  [[nodiscard]] VulkanRuntimeFrameCoordinatorStatus State() const noexcept { return m_state; }
  [[nodiscard]] VulkanCompositionMode LastAcceptedCompositionMode() const noexcept
  {
    return m_lastAcceptedCompositionMode;
  }
  //! Candidate T must refer to a picture actually accepted by this composition owner,
  //! not just a newer renderer result that the candidate has not (and may never) compose.
  //! This is a read-only admission proof, not a completed-output or presentation permit.
  [[nodiscard]] bool HasAcceptedVideoCompositionSource(const VideoPictureIdentity& source) const noexcept
  {
    return source.IsPresentationAdmissible() && m_input.videoFrame &&
           m_input.videoFrame->source == source &&
           (m_lastAcceptedCompositionMode == VulkanCompositionMode::VIDEO_GUI ||
            m_lastAcceptedCompositionMode == VulkanCompositionMode::VIDEO_ONLY) &&
           m_state != VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED &&
           m_state != VulkanRuntimeFrameCoordinatorStatus::OUTPUT_FAILED &&
           m_state != VulkanRuntimeFrameCoordinatorStatus::VIDEO_UNAVAILABLE;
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

  struct PreparedVideoGuiTransaction
  {
    KODI::VIDEO::VideoPresentationPreparationSnapshot snapshot;
    VulkanRuntimeFrameInput input;
    VulkanGuiCurrentContentIdentity guiContent;
    std::optional<VulkanCompletedCompositionTarget> completed;
  };

  //! Immutable lineage and descriptor lifetime for one SDR output after the
  //! exact composition lease was transferred to the output executor. No
  //! composition or output target lease is duplicated by this record.
  struct SdrOutputFlight
  {
    VulkanRuntimeFrameInput input;
    std::optional<VideoPictureIdentity> videoSource;
    uint64_t compositionTargetGeneration{};
    std::unique_ptr<VulkanRuntimeSdrOutputDescriptor> descriptor;
    uint64_t diagnosticTransactionIdentity{};
    int compositionDecision{};
  };

  struct HeldFirstCandidateSdr
  {
    VulkanFirstCandidateSdrBinding binding;
    VulkanCompletedSdrOutput output;
    bool compositionLeaseReleased{};
  };

  [[nodiscard]] VulkanRuntimeFrameCoordinatorStatus Start(
      const VulkanRuntimeFrameInput& input,
      uint64_t diagnosticOpportunityIdentity = 0,
      VulkanVideoAdmissionObservation* admission = nullptr) noexcept;
  [[nodiscard]] VulkanRuntimeFrameCoordinatorStatus StartImpl(
      const VulkanRuntimeFrameInput& input,
      uint64_t diagnosticOpportunityIdentity,
      VulkanVideoAdmissionRejection& rejection) noexcept;
  [[nodiscard]] VulkanRuntimeFrameCoordinatorStatus ReconcileImpl(
      uint64_t diagnosticOpportunityIdentity) noexcept;
  [[nodiscard]] VulkanRuntimeFrameCoordinatorStatus ReconcileComposition(
      bool allowOutputSubmission = true) noexcept;
  [[nodiscard]] VulkanRuntimeFrameCoordinatorStatus ReconcileOutput(
      uint64_t diagnosticOpportunityIdentity) noexcept;
  [[nodiscard]] bool HasCompletedProducerWithIdleExecutor(
      const VulkanCompositionTargetLease& lease,
      const VulkanCompletionToken& producer) const noexcept;
  [[nodiscard]] VulkanRuntimeFrameCoordinatorStatus ReconcilePendingVideoGui(
      uint64_t diagnosticOpportunityIdentity) noexcept;
  [[nodiscard]] VulkanRuntimeFrameCoordinatorStatus ReconcilePendingGuiOnlySdr(
      uint64_t diagnosticOpportunityIdentity) noexcept;
  [[nodiscard]] VulkanRuntimeFrameCoordinatorStatus SubmitPendingGuiOnlyPq(
      uint64_t diagnosticOpportunityIdentity) noexcept;
  [[nodiscard]] VulkanRuntimeFrameCoordinatorStatus ReconcilePendingGuiOnlyPq(
      uint64_t diagnosticOpportunityIdentity) noexcept;
  [[nodiscard]] bool IsExactPendingSdrVideo() const noexcept;
  [[nodiscard]] VulkanRuntimeFrameCoordinatorStatus ReconcilePendingVideoSdr(
      uint64_t diagnosticOpportunityIdentity) noexcept;
  [[nodiscard]] VulkanRuntimeFrameCoordinatorStatus SubmitPendingSdr(
      uint64_t diagnosticOpportunityIdentity) noexcept;
  [[nodiscard]] bool ActivatePendingVideoGraph() noexcept;
  [[nodiscard]] bool HasValidPendingTransaction() const noexcept;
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
  std::unique_ptr<VulkanRuntimeSdrOutputDescriptor> m_outputDescriptor;
  //! Output-stage record independent of the current composition transaction.
  std::optional<SdrOutputFlight> m_sdrOutputFlight;
  std::unique_ptr<VulkanCompositionDescriptorSet> m_preparationDescriptor;
  std::optional<VulkanCompletedCompositionTarget> m_compositionTarget;
  std::optional<VulkanPendingCompositionTarget> m_pendingCompositionTarget;
  //! Single move-only owner of a completed ordinary SDR output awaiting publication capacity.
  std::optional<VulkanCompletedSdrOutput> m_retainedGuiOnlySdr;
  std::optional<LastVideoGuiTransaction> m_lastVideoGuiTransaction;
  std::optional<PreparedVideoGuiTransaction> m_preparedVideoGui;
  std::optional<HeldFirstCandidateSdr> m_heldFirstCandidateSdr;
  std::optional<VulkanFirstCandidateSdrBinding> m_firstCandidateSdrObservationBinding;
  VulkanCompletedSdrOutputPublication m_firstCandidateSdrPublication;
  std::optional<VulkanFirstCandidateSdrBinding> m_firstCandidateSdrPublishedBinding;
  bool m_firstCandidateSdrCancellationRequested{};
  bool m_pendingPqSubmitted{};
  bool m_pendingSdrSubmitted{};
  bool m_pendingGuiOnlyPqSubmitted{};
  int m_lastCompositionDecision{-1};
  // Recorder-only correlation identity for the single coordinator transaction. It carries no
  // source, readiness, publication, or presentation authority.
  uint64_t m_diagnosticTransactionIdentity{};
};
} // namespace KODI::RENDERING::VULKAN
