#pragma once

#include "cores/VideoPlayer/VideoPresentationInfo.h"
#include "cores/VideoPlayer/PresentationTargetUseCorrelation.h"
#include "cores/VideoPlayer/VideoOutputPreparationProducer.h"
#include "rendering/vulkan/CRenderSystemVulkan.h"
#include "rendering/vulkan/VulkanCompletionAuthority.h"
#include "rendering/vulkan/VulkanCompletedSdrOutput.h"
#include "rendering/vulkan/VulkanNativeOutputPolicy.h"
#include "rendering/vulkan/VulkanNativeRuntimeBuilder.h"
#include "rendering/vulkan/VulkanPqPresentationRpuFeedbackJoin.h"
#include "rendering/vulkan/wayland/VulkanPqSurfaceActivation.h"
#include "rendering/vulkan/VulkanRuntimeGenerationController.h"
#include "settings/lib/ISettingCallback.h"
#include "utils/FlightRecorder.h"
#include "utils/VideoDiagnosticKeys.h"
#include "windowing/wayland/PresentationFeedbackTiming.h"
#include "windowing/wayland/WinSystemWayland.h"

#include <chrono>
#include <array>
#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

class CRenderManager;

namespace KODI::WINDOWING::WAYLAND
{
class CVulkanVaapiProxy;
enum class OutputActivationDiagnosticStage
{
  NONE,
  DEFERRAL,
  PHYSICAL_ACTIVATION_PLAN,
  PLAN_LINEAGE,
  DESTRUCTIVE_BEGIN,
  PREDECESSOR_USE_VALIDATION,
  PREDECESSOR_ACTIVE_USE_CLOSE,
  PREDECESSOR_WSI_RELEASE,
  PREDECESSOR_DESTROY,
  PREVIOUS_SURFACE_DISPOSITION,
  CANDIDATE_SURFACE_TOKEN,
  COORDINATOR_PREPARE_ACTIVATION,
  OWNER_BINDING_PROMOTION,
  RESERVATION_VALIDITY,
  PLAN_LINEAGE_VALIDATION,
  READY,
};

struct OutputActivationDiagnosticSnapshot
{
  OutputActivationDiagnosticStage stage{OutputActivationDiagnosticStage::NONE};
  const char* failureReason{};
  int coordinatorResult{-1};
  int ownerBindingStatus{-1};
  int ownerBindingFailure{-1};
  int ownerBindingResourceKind{-1};
  uint64_t ownerBindingMatchCount{};
  bool reservationValid{};
  bool reservationCorrelationMatches{};
  bool reservationPhysicalPlanMatches{};
  uint64_t coordinatorPhysicalActivationPlanGeneration{};
  uint64_t candidateSurfaceTokenGeneration{};
  uint64_t activationAttemptGeneration{};
};

namespace TEST
{
class WaylandVulkanOutputRealizationTestAccess;
}

//! Native Vulkan Wayland candidate. Runtime admission is explicit: the
//! candidate is never active until a complete graph bundle is attached.
class CWinSystemWaylandVulkan final : public CWinSystemWayland,
                                      public KODI::RENDERING::VULKAN::CRenderSystemVulkan,
                                      public KODI::RENDERING::VULKAN::VulkanRuntimeGenerationHost,
                                      public ISettingCallback
{
public:
  using CWinSystemWayland::Register;
  static void Register();
  static std::unique_ptr<CWinSystemBase> CreateWinSystem();

  CWinSystemWaylandVulkan();
  ~CWinSystemWaylandVulkan() noexcept override;

  bool MessagePump() override;
  [[nodiscard]] std::optional<KODI::VIDEO::VideoRealizedOutputObservation>
  GetVideoRealizedOutputObservation() const override;
  //! Source-verified Gamescope report + exact owned Vulkan surface; read-only.
  //! Stage 2D must still independently revalidate before swapchain/presentation actions.
  [[nodiscard]] KODI::RENDERING::VULKAN::VulkanGamescopePqAuthorityDecision
  ProbeLiveGamescopePqAuthority() noexcept;
  [[nodiscard]] KODI::RENDERING::VULKAN::VulkanGamescopePqAuthorityDecision
  ProbeLiveGamescopePqAuthority(
      const KODI::RENDERING::VULKAN::VulkanRuntimeBundle& candidate,
      const KODI::RENDERING::VULKAN::VulkanRuntimeBundle* commitPredecessor = nullptr,
      bool predecessorSurfaceDestroyed = false) noexcept;
  [[nodiscard]] std::optional<KODI::RENDERING::VULKAN::VulkanGamescopePqAuthorityCandidate>
  RefreshGamescopePqAuthorityForCommit(
      const KODI::RENDERING::VULKAN::VulkanRuntimeBundle& candidate,
      const KODI::RENDERING::VULKAN::VulkanRuntimeBundle* commitPredecessor,
      bool predecessorSurfaceDestroyed) noexcept override;

  const std::string GetName() override { return "wayland-vulkan"; }
  CRenderSystemBase* GetRenderSystem() override { return this; }
  [[nodiscard]] bool UsesCompositorManagedHdrOutput() const noexcept override { return true; }

  bool InitWindowSystem() override;
  void OnSettingChanged(const std::shared_ptr<const CSetting>& setting) override;
  // The WSI-owned Gamescope HDR route is an output capability, not a signal that
  // the current SDR GUI swapchain has already entered HDR mode.
  [[nodiscard]] DisplayCapabilityQuery QueryDisplayCapabilities() const override;
  [[nodiscard]] KODI::VIDEO::VideoColorPolicySnapshots
  ResolveVideoColorPolicyEnvironment() override;
  [[nodiscard]] bool SupportsHDRGuiOutput() override;
  [[nodiscard]] bool IsHdrComposite() const override
  {
    const auto* runtime = RuntimeBundle();
    if (!runtime || !runtime->IsActive())
      return false;
    const auto& request = runtime->OutputTransform().runtimeOutputRequest;
    return request && request->domain == KODI::WINDOWING::RuntimeOutputDomain::HDR;
  }
  [[nodiscard]] KODI::WINDOWING::HDRGuiOutputCapability GetHDRGuiOutputCapability()
      override;
  [[nodiscard]] bool IsRuntimeOutputCandidateCurrent(
      const KODI::VIDEO::RuntimeOutputCandidateScope& scope) override;
  [[nodiscard]] bool IsRuntimeOutputCandidateArmCurrent(
      const KODI::VIDEO::RuntimeOutputCandidateScope& scope,
      KODI::VIDEO::OutputTransitionCorrelation correlation) noexcept override;
  [[nodiscard]] bool IsSdrVideoGuiCandidateCorrelationCurrent(
      const KODI::RENDERING::VULKAN::VulkanRuntimeBundle& candidate,
      const KODI::WINDOWING::RuntimeOutputRequest& request,
      KODI::VIDEO::OutputTransitionCorrelation correlation) noexcept override;
  [[nodiscard]] bool IsExactPqGeometryCandidateFrameCurrent(
      const KODI::RENDERING::VULKAN::VulkanRuntimeBundle& candidate,
      const KODI::RENDERING::VULKAN::VulkanVideoOutputPreparationIntent& intent) noexcept override;
  void OnRuntimeOutputRequestChanged(
      const KODI::WINDOWING::RuntimeOutputRequest& request) override;
  void OnRuntimeContentRequirementChanged(
      const KODI::WINDOWING::RuntimeContentRequirementPublication& publication) override;
  bool InitRenderSystem() override;
  [[nodiscard]] bool PrepareRenderFrame() override;
  [[nodiscard]] std::optional<bool> DispatchOwnerRuntimeLifecycle() override;
  float GetFrameLatencyAdjustment() override;
  [[nodiscard]] FrameSelectionTiming GetFrameSelectionTiming() override;
  [[nodiscard]] FrameSelectionTiming GetFrameSelectionTimingForHead(
      const CRenderManager* manager,
      const KODI::VIDEO::VideoPresentationWorkTicket& head) override;
  [[nodiscard]] std::optional<KODI::VIDEO::VideoPresentationOutputIdentity>
  ObserveExactPresentableVideoOutputForRetentionHandoff(
      const CRenderManager* manager,
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket) const noexcept override;
  //! The GUI is drawn into pooled offscreen targets, not a swapchain whose previous frames are
  //! known to be intact, so no earlier content can be relied on: a partial redraw would leave
  //! whatever the reused target held outside the dirty regions. Report undefined content, so
  //! the window manager redraws the whole GUI whenever it draws.
  int GetBufferAge() override { return 0; }
  bool IsFrameLatencyAdjustmentRefreshAnchored() const override
  {
    return m_frameLatencyRefreshAnchored.load(std::memory_order_relaxed);
  }
  [[nodiscard]] std::optional<PresentationRefreshPhase> GetPresentationRefreshPhase()
      const noexcept override;
  [[nodiscard]] std::optional<uint64_t> NextSelectionStepDelayNs() const noexcept override;
  void ReconcileOwnerPresentationPublications(
      const std::optional<OwnerVideoSelectionWaitIdentity>& selection = std::nullopt) noexcept override;
  [[nodiscard]] OwnerPresentationDeadlines GetOwnerPresentationDeadlines() const noexcept override;
  [[nodiscard]] uint64_t ObserveOwnerPendingReleaseWaitIdentity(const char** blocker = nullptr) override;
  [[nodiscard]] std::optional<OwnerVideoSelectionWaitIdentity>
  ObserveOwnerPqSelectionWaitIdentity() const noexcept override;
  [[nodiscard]] std::optional<KODI::VIDEO::VideoPresentationReleaseHold>
  GetOwnerVideoSelectionHold(const CRenderManager* manager) const noexcept override;
  [[nodiscard]] bool CanDeferVideoQueueReplenishmentForRelease() const noexcept override
  {
    return m_idlePresentReleaseMayDeferQueueReplenishment && IsOwnerPresentationReleaseCurrent();
  }
  [[nodiscard]] OwnerPresentationWaitDeferrals ObserveOwnerPresentationWaitDeferrals(
      uint64_t callbackIdentity, bool feedbackWait) override;
  [[nodiscard]] bool CanDeferVideoQueueReplenishmentForSelection(
      std::optional<std::chrono::steady_clock::time_point> deadline) override;
  [[nodiscard]] bool CanContinueOwnerPresentationWaitAfterCallback(
      const OwnerPresentationWaitDeferrals& deferrals) override;
  [[nodiscard]] bool CanSettleOwnerPresentationWaitFeedback(
      const OwnerPresentationWaitDeferrals& deferrals) override;
  [[nodiscard]] bool ReconcileOwnerPresentationWaitAfterFeedback(
      const OwnerPresentationWaitDeferrals& deferrals) override;
  [[nodiscard]] OwnerVideoWaitObservation ObserveOwnerVideoWait(
      bool* freshSelectionEvaluated = nullptr, bool staleTargetRecoveryOnly = false) override;
  [[nodiscard]] std::optional<std::chrono::steady_clock::time_point>
  ObserveOwnerPendingPqReleaseAfterRender() override;
  [[nodiscard]] bool ObserveOwnerSettledGui() override;
  [[nodiscard]] OwnerGuiPresentationResult ProgressOwnerGuiPresentation() override;
  [[nodiscard]] bool ObserveOwnerFrameExecutionBlocked(bool afterDispatch = false) override;
  [[nodiscard]] bool ObserveOwnerOutputCompletionObserved() override;
  [[nodiscard]] bool ProgressOwnerQueuedPreparationForFeedbackWait() override;
  [[nodiscard]] uint64_t ProgressOwnerPqCallbackQueuedPreparation(uint64_t callbackIdentity) override;
  [[nodiscard]] OwnerDirectCallbackSelection ProgressOwnerDirectCallbackSelection(
      uint64_t callbackIdentity) override;
  [[nodiscard]] uint64_t ObserveOwnerQueuedPreparationFeedback(uint64_t marker,
                                                               bool settled) override;
  [[nodiscard]] uint64_t ObserveOwnerVideoCallbackWait() override;
  void ArmOwnerExecutionCompletion(
      bool allowCallbackCopySettlement = false,
      std::optional<std::chrono::steady_clock::time_point> releaseDeadline = std::nullopt) noexcept override;
  [[nodiscard]] bool UsesNativeOwnerMediaExecution() const noexcept override { return true; }
  [[nodiscard]] bool ProgressOwnerExecutionCompletion(
      bool* selectedPublished = nullptr) noexcept override;
  bool ProgressOwnerPresentationFeedback() noexcept override;
  void ObserveOwnerWsiFenceReadiness() noexcept override;
  bool ProgressOwnerVideoPreparation() noexcept override;
  bool ProgressOwnerSelectedVideoPublication() noexcept override;
  bool ProgressOwnerVideoComposition(bool selectedContinuationOnly = false) noexcept override;
  [[nodiscard]] bool ProgressOwnerSelectedVideoReleaseHold() override;
  [[nodiscard]] bool ProgressOwnerVideoSelection() override;
  [[nodiscard]] bool ProgressOwnerPresentationFlip() override;
  [[nodiscard]] bool ProgressOwnerPresentationRelease(bool* submittedStepAdvanced = nullptr) override;
  [[nodiscard]] bool ProgressOwnerAcceptedVideoAcquire(
      bool* submittedStepAdvanced = nullptr) override;
  [[nodiscard]] IdlePresentProgressWait WaitForIdlePresentProgress(
      uint64_t boundNanoseconds,
      IdlePresentProgressObservation* observation = nullptr,
      uint64_t observedWorkGeneration = 0) noexcept override;
  [[nodiscard]] OwnerPresentationReadiness ConsumeOwnerPresentationReadiness() noexcept override
  {
    const auto readiness = m_ownerPresentationReadiness;
    m_ownerPresentationReadiness = {};
    return readiness;
  }
  bool PrepareVideoRenderer(CRenderManager& renderManager) override;
  InitialVideoPlaybackReadiness GetInitialVideoPlaybackReadiness() const override;
  [[nodiscard]] bool IsTerminalVideoOutputDetachReady(
      const CRenderManager& renderManager) noexcept override;
  void DetachVideoRenderManager(CRenderManager& renderManager) override;
  bool SetVideoOutput(const VideoPicture* videoPicture) override;
  [[nodiscard]] KODI::RENDERING::VULKAN::VulkanRuntimePresentationEligibility
  PresentationEligibility(
      const KODI::RENDERING::VULKAN::VulkanRuntimeBundle& candidate) const noexcept override;
  bool BeginRender() override;
  GuiCompositeRenderDisposition BeginGuiComposite(bool guiWillRender) override;
  bool TryBeginRetainedGuiComposite() override;
  bool TryBeginRetainedGuiOnlyComposite() override;
  bool BeginOwnerGuiPublication(bool videoExpected) override;
  void EndGuiComposite() override;
  void ObserveGuiRenderExecution(bool executed) override;
  void PresentRender(bool rendered, bool videoLayer) override;
  bool DestroyRenderSystem() override;
  bool PrepareWindowSystemDestruction() override;
  bool RetireGuiCompositeResourcesForWindowDestruction() override;
  bool DestroyWindow() override;
  bool DestroyWindowSystem() override;
  [[nodiscard]] KODI::RENDERING::VULKAN::VulkanRuntimeShutdownWaitStatus
  WaitForFinalShutdownOwnerTasks() noexcept override;
  [[nodiscard]] bool AuthorizeFinalShutdownRuntime(
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime) noexcept override;
  [[nodiscard]] bool HasFinalShutdownAuthority(
      const KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime) const noexcept override;
  [[nodiscard]] bool FinalizeRuntimeForFinalShutdown(
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime) noexcept override;
  [[nodiscard]] std::optional<
      KODI::RENDERING::VULKAN::VulkanRuntimeGenerationProgress>
  LastRuntimeShutdownProgress() const noexcept
  {
    return m_lastRuntimeShutdownProgress;
  }

  [[nodiscard]] KODI::RENDERING::VULKAN::VulkanRuntimeOutputRealizationResult
  RealizeNativeOutput(
      const KODI::RENDERING::VULKAN::VulkanRuntimeBundle::OutputRealizationInput& input) noexcept;
  [[nodiscard]] bool AdmitNativeVideo(
      const KODI::RENDERING::VULKAN::VulkanLibplaceboProducerBundleRequest& request,
      CRenderManager& renderManager) noexcept;
  //! Selects recipe policy before runtime construction; this never realizes or activates output.
  [[nodiscard]] bool RequestSystemNeutralOutputPolicy(
      KODI::VIDEO::OutputSurfaceEncoding encoding,
      KODI::VIDEO::OutputColorPrimaries outputPrimaries) noexcept;
  void OnVideoOutputTransitionRequested(
      const KODI::VIDEO::OutputCoordinatorResult& request,
      const KODI::VIDEO::OutputPresentationAuthorization& authorization,
      const KODI::VIDEO::VideoOutputColorState* desiredOutput,
      CRenderManager& renderManager) override;
  bool OnVideoOutputPreparationRequested(
      const KODI::VIDEO::VideoOutputPreparationRequest& request) override;
  bool IsPendingVideoOutputEnvironmentTransition(
      const KODI::VIDEO::VideoColorRenderRequest& request,
      const KODI::VIDEO::RendererOutputEnvironmentMismatchObservation& activeRuntime,
      const KODI::WINDOWING::RuntimeOutputRequest& applicationRequest) const override;
  [[nodiscard]] KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus
  SubmitCurrentOutputAuthorizationCommandWithStatus(
      const KODI::VIDEO::CurrentOutputAuthorizationCommand& command) override;

  [[nodiscard]] KODI::VIDEO::OutputSurfacePreparationProducerSnapshot
  GetOutputPreparationSurfaceSnapshot() const override;
  [[nodiscard]] KODI::VIDEO::GuiCompositePreparationProducerSnapshot
  GetOutputPreparationGuiSnapshot() const override;
  [[nodiscard]] std::optional<KODI::VIDEO::GuiCompositeParticipantSnapshot>
  GetGuiCompositeParticipantSnapshot() const override;
  [[nodiscard]] bool IsOutputPreparationCandidateCurrent(
      const KODI::VIDEO::VideoOutputPreparationCandidateScope& scope) const override;
  [[nodiscard]] bool IsOutputPreparationCandidateFrameCurrent(
      const KODI::VIDEO::CandidateFrameExecutionAuthorization& authorization) const override;
  [[nodiscard]] bool IsOutputPreparationCandidateFrameCompositionAdmitted(
      const KODI::VIDEO::CandidateFrameExecutionAuthorization& authorization) const override;

  [[nodiscard]] KODI::RENDERING::VULKAN::VulkanRuntimeBundle* RuntimeBundle() const noexcept
  {
    return m_runtimeController ? m_runtimeController->CurrentExecutionRuntime() : nullptr;
  }

  KODI::VIDEO::PresentationTargetCoordinatorResult PublishGuiPresentationTarget(
      const std::optional<KODI::WINDOWING::PresentationSurfaceIdentity>& surface,
      const std::optional<KODI::WINDOWING::PresentationDrawableGeneration>& drawable) override;
  KODI::VIDEO::PresentationTargetCoordinatorResult PublishGuiPresentationTarget(
      const std::optional<KODI::WINDOWING::PresentationSurfaceIdentity>& surface,
      const std::optional<KODI::WINDOWING::PresentationDrawableGeneration>& drawable,
      bool successorRequired);
  [[nodiscard]] bool UsesPlatformPresentationActivation() const noexcept override { return true; }

  [[nodiscard]] std::optional<KODI::RENDERING::VULKAN::VulkanNativeRuntimeSnapshot>
  AcquireSnapshot() noexcept override;
  [[nodiscard]] KODI::VIDEO::PresentationTargetCoordinatorSnapshot
  ObservePresentationTargets() const override;
  void ProgressRuntimeStateBeforeRender() noexcept override;
  [[nodiscard]] bool NativeDisplayMutationInProgress() const noexcept override;
  [[nodiscard]] bool IsTerminalVideoActivationWithdrawal(
      KODI::VIDEO::OutputTransitionCorrelation correlation) noexcept override;
  void OnOutputPreparationReady() noexcept override;
  [[nodiscard]] KODI::RENDERING::VULKAN::VulkanNativeRuntimeBuilderResult BuildCandidate(
      const KODI::RENDERING::VULKAN::VulkanNativeRuntimeRecipe& recipe,
      const KODI::RENDERING::VULKAN::VulkanNativeRuntimeSnapshot& snapshot,
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle* predecessor) noexcept override;
  [[nodiscard]] bool EnsureReplacementPresentationTarget(
      const KODI::RENDERING::VULKAN::VulkanNativeRuntimeRecipe& recipe,
      const KODI::RENDERING::VULKAN::VulkanNativeRuntimeSnapshot& snapshot,
      const KODI::RENDERING::VULKAN::VulkanRuntimeBundle* predecessor) noexcept override;
  [[nodiscard]] bool RetryDiscardedGuiGeometrySupersession(
      const KODI::RENDERING::VULKAN::VulkanNativeRuntimeSnapshot& snapshot) noexcept override;
  [[nodiscard]] bool CanPrepareSuccessorWhileActive(
      const KODI::RENDERING::VULKAN::VulkanRuntimeBundle& active,
      const KODI::RENDERING::VULKAN::VulkanNativeRuntimeRecipe& desired,
      const KODI::RENDERING::VULKAN::VulkanNativeRuntimeSnapshot& snapshot) noexcept override;
  // CanPrepareSuccessorWhileActive phases (facts in WinSystemWaylandVulkanPresentDiagnostics.h).
  struct SuccessorGateFacts;
  void ReportSuccessorGate(const SuccessorGateFacts& gate, const char* result, const char* reason,
                           bool routesEvaluated, bool routePqTransition, bool routePqPreparation,
                           bool routePqParticipant, bool routeSdrEnvironment, bool routeNonVideo);
  [[nodiscard]] const char* PendingTransitionIntentCandidateRejection(const SuccessorGateFacts& gate,
                                                                    bool preparationRequestCurrent);
  void QualifyPendingVideoTransitionOwnership(const SuccessorGateFacts& gate,
                                              bool& ownsPendingVideoTransition);
  [[nodiscard]] KODI::RENDERING::VULKAN::CandidateBuildReadiness
  EvaluateCandidateBuildReadiness(
      const KODI::RENDERING::VULKAN::VulkanRuntimeBundle& active,
      const KODI::RENDERING::VULKAN::VulkanNativeRuntimeRecipe& desired,
      const KODI::RENDERING::VULKAN::VulkanNativeRuntimeSnapshot& snapshot) noexcept override;
  [[nodiscard]] bool HasRevokedCandidateVideoWorkAuthority(
      const KODI::RENDERING::VULKAN::VulkanRuntimeBundle& candidate) noexcept override;
  [[nodiscard]] bool IsSealedCandidateVideoOutputOvertaken(
      const KODI::RENDERING::VULKAN::VulkanRuntimeBundle& candidate,
      KODI::VIDEO::OutputTransitionCorrelation correlation) noexcept override;
  [[nodiscard]] bool CancelFailedVideoOutputPreparation(
      const KODI::RENDERING::VULKAN::VulkanVideoOutputPreparationIntent& intent) noexcept override;
  [[nodiscard]] KODI::RENDERING::VULKAN::CandidatePublicationReadiness PrepareCandidatePublication(
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime) noexcept override;
  void CancelCandidatePublication(
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime) noexcept override;
  void RetireRevokedCandidateFrames(
      const KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime) noexcept override;
  [[nodiscard]] bool CancelUnsubmittedPqVideoGuiGeometryCandidate(
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime,
      const KODI::RENDERING::VULKAN::VulkanVideoOutputActivationAuthority& authority,
      const KODI::VIDEO::OutputActivationTransaction& reservation) noexcept
      override;
  [[nodiscard]] bool CompletePqVideoGuiGeometrySupersession(
      const KODI::VIDEO::PresentationTargetActivationTicket& ticket,
      const KODI::VIDEO::PresentationTargetInstance& oldCandidate,
      const KODI::VIDEO::PresentationTargetIdentity& successorIdentity,
      const std::optional<KODI::VIDEO::OutputTransitionCorrelation>& cancelledCorrelation,
      const char** rejectionReason = nullptr) noexcept override;
  [[nodiscard]] bool ReleaseRetiredPqVideoGuiActivation(
      const KODI::VIDEO::PresentationTargetActivationTicket& ticket,
      KODI::VIDEO::OutputTransitionCorrelation cancelledCorrelation,
      bool shutdown) noexcept override;
  void WakeApplicationOwnerForPqVideoGuiGeometrySupersession(
      KODI::VIDEO::PhysicalActivationRuntimeIdentity candidate,
      KODI::VIDEO::OutputTransitionCorrelation correlation) noexcept override;
  [[nodiscard]] std::optional<
      KODI::RENDERING::VULKAN::VulkanRuntimeGenerationHost::HostActivationTicket>
  PrepareHostActivation(
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime) noexcept override;
  void CommitHostActivation(
      KODI::RENDERING::VULKAN::VulkanRuntimeGenerationHost::HostActivationTicket ticket) noexcept override;
  void CancelHostActivation(
      KODI::RENDERING::VULKAN::VulkanRuntimeGenerationHost::HostActivationTicket ticket) noexcept override;
  [[nodiscard]] bool IsHostActivationCurrent(
      KODI::RENDERING::VULKAN::VulkanRuntimeGenerationHost::HostActivationTicket ticket) const noexcept override;
  [[nodiscard]] KODI::RENDERING::VULKAN::VulkanRuntimeGenerationHost::OutputActivationPreparation
  PrepareOutputActivation(
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle& candidate,
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle* predecessor,
      KODI::RENDERING::VULKAN::VulkanRuntimeGenerationHost::OutputActivationPreparationTicket& preparation,
      KODI::VIDEO::OutputActivationTransaction& reservation) noexcept override;
  [[nodiscard]] KODI::RENDERING::VULKAN::VulkanRuntimeGenerationHost::OutputActivationPreparation
  PrepareOutputActivationUnreported(
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle& candidate,
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle* predecessor,
      KODI::RENDERING::VULKAN::VulkanRuntimeGenerationHost::OutputActivationPreparationTicket& preparation,
      KODI::VIDEO::OutputActivationTransaction& reservation) noexcept;
  [[nodiscard]] bool PreparePhysicalActivationPlan(
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle& candidate,
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle* predecessor,
      KODI::RENDERING::VULKAN::VulkanRuntimeGenerationHost::OutputActivationPreparationTicket& preparation)
      noexcept override;
  [[nodiscard]] KODI::RENDERING::VULKAN::VulkanRuntimeGenerationHost::OutputActivationProgressIdentity
  OutputActivationProgressState() const noexcept override;
  [[nodiscard]] bool HasPendingOutputTransition() const noexcept override;
  [[nodiscard]] KODI::VIDEO::OutputActivationCommitGateResult CommitOutputActivation(
      const KODI::VIDEO::OutputActivationTransaction& reservation,
      KODI::VIDEO::OutputActivationCommitFunction commitHostAndRuntime,
      void* commitContext) noexcept override;
  [[nodiscard]] bool DefersPhysicalActivationPromotion() const noexcept override { return true; }
  [[nodiscard]] KODI::VIDEO::OutputActivationCommitGateResult PublishOutputExecution(
      const KODI::VIDEO::OutputActivationTransaction& reservation,
      KODI::VIDEO::OutputActivationCommitFunction publishExecution,
      void* publishContext) noexcept override;
  void OutputExecutionPublished(
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle* predecessor,
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle& candidate,
      const KODI::VIDEO::OutputActivationTransaction& reservation,
      const KODI::RENDERING::VULKAN::VulkanRuntimeGenerationHost::HostActivationTicket& hostTicket,
      const std::optional<KODI::VIDEO::RuntimeOutputCandidateScope>& runtimeOutputScope)
      noexcept override;
  [[nodiscard]] bool CommitPresentedOutputActivation(
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle& candidate,
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle* predecessor,
      const KODI::VIDEO::OutputActivationTransaction& reservation,
      const KODI::RENDERING::VULKAN::VulkanRuntimeGenerationHost::HostActivationTicket& hostTicket,
      const std::optional<KODI::VIDEO::RuntimeOutputCandidateScope>& runtimeOutputScope,
      const std::optional<KODI::RENDERING::VULKAN::VulkanVideoOutputActivationAuthority>&
          videoOutputActivationAuthority)
      noexcept override;
  [[nodiscard]] bool CommitPresentedInitialOutputActivation(
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle& candidate,
      const KODI::RENDERING::VULKAN::VulkanRuntimeGenerationHost::HostActivationTicket& hostTicket,
      const KODI::RENDERING::VULKAN::VulkanRuntimeRealizationKey& realization,
      const KODI::RENDERING::VULKAN::VulkanWaylandPresentationTargetIdentity& nativeTarget,
      const KODI::RENDERING::VULKAN::VulkanLogicalCompositionPreparation& compositionPreparation)
      noexcept override;
  [[nodiscard]] bool CommitPresentedGuiOnlySdrReplacement(
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle& candidate,
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle& predecessor,
      const KODI::RENDERING::VULKAN::VulkanRuntimeGenerationHost::HostActivationTicket& hostTicket,
      const KODI::VIDEO::PresentationTargetInstance& predecessorTarget,
      const KODI::RENDERING::VULKAN::VulkanRuntimeRealizationKey& realization,
      const KODI::RENDERING::VULKAN::VulkanWaylandPresentationTargetIdentity& predecessorNative,
      const KODI::RENDERING::VULKAN::VulkanWaylandPresentationTargetIdentity& successorNative,
      const KODI::RENDERING::VULKAN::VulkanLogicalCompositionPreparation& compositionPreparation)
      noexcept override;
  [[nodiscard]] bool CommitPresentedGuiOnlyGeometryReplacement(
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle& candidate,
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle& predecessor,
      const KODI::RENDERING::VULKAN::VulkanRuntimeGenerationHost::HostActivationTicket& hostTicket,
      const KODI::VIDEO::PresentationTargetInstance& predecessorTarget,
      const KODI::RENDERING::VULKAN::VulkanRuntimeRealizationKey& realization,
      const KODI::RENDERING::VULKAN::VulkanWaylandPresentationTargetIdentity& predecessorNative,
      const KODI::RENDERING::VULKAN::VulkanWaylandPresentationTargetIdentity& successorNative,
      const KODI::RENDERING::VULKAN::VulkanLogicalCompositionPreparation& compositionPreparation)
      noexcept override;
  [[nodiscard]] KODI::VIDEO::OutputActivationCommitGateResult
  AbandonPostExecutionPhysicalActivation(
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle& candidate,
      const KODI::VIDEO::OutputActivationTransaction& reservation,
      const KODI::RENDERING::VULKAN::VulkanRuntimeGenerationHost::HostActivationTicket& hostTicket,
      const std::optional<KODI::VIDEO::RuntimeOutputCandidateScope>& runtimeOutputScope)
      noexcept override;
  [[nodiscard]] KODI::RENDERING::VULKAN::VulkanRuntimeGenerationHost::
      FirstPresentationCancellationResult
      CancelFirstPresentationFeedback(uint64_t feedbackId,
                                      uint64_t authorityIdentity) noexcept override;
  [[nodiscard]] bool IsPresentationActivationCurrent(
      const KODI::VIDEO::PresentationTargetActivationTicket& ticket) const noexcept override;
  [[nodiscard]] bool IsOutputActivationTransactionCurrent(
      const KODI::VIDEO::OutputActivationTransaction& reservation) const noexcept override;
  void CancelOutputActivationTransaction(
      const KODI::RENDERING::VULKAN::VulkanRuntimeGenerationHost::OutputActivationPreparationTicket& preparation,
      const KODI::VIDEO::OutputActivationTransaction& reservation) noexcept override;
  void FinishOutputActivationCancellation(
      const KODI::RENDERING::VULKAN::VulkanRuntimeGenerationHost::OutputActivationPreparationTicket& preparation) noexcept override;
  void OutputActivationCommitted(
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle* predecessor,
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle& candidate,
      const KODI::VIDEO::OutputActivationTransaction& reservation,
      const KODI::RENDERING::VULKAN::VulkanRuntimeGenerationHost::HostActivationTicket& hostTicket) noexcept override;
  void RuntimePublished(
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime) noexcept override;
  void RuntimeExecutionWithdrawn(
      const KODI::RENDERING::VULKAN::VulkanRuntimeExecutionAuthority::RecordHandle& record)
      noexcept override;
  [[nodiscard]] bool RetiredRuntimeResourcesTerminal(
      const KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime) const noexcept override;
  void RevokeRetiringRuntimeUnpromotedGuiCandidate(
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime) noexcept;
  [[nodiscard]] bool RuntimeRequiredByPresentationAuthority(
      const KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime) noexcept override;
  [[nodiscard]] static bool RuntimeMatchesPresentationTarget(
      const KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime,
      const KODI::VIDEO::PresentationTargetInstance& target) noexcept;
  [[nodiscard]] bool ProgressRetiredRuntimeResources(
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime) noexcept override;
  [[nodiscard]] KODI::RENDERING::VULKAN::VulkanRuntimeRetiredResourcesProgress
  ProgressRetiredRuntimeResourcesWithStatus(
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime) noexcept override;
  [[nodiscard]] bool Attach(KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime) noexcept override;
  [[nodiscard]] bool Activate(KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime) noexcept override;
  [[nodiscard]] bool Retire(KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime) noexcept override;
  [[nodiscard]] bool RetireSupersededRuntime(
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime) noexcept override;
  void Detach(KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime) noexcept override;
  [[nodiscard]] bool BeginBaseRender() noexcept override;

private:
  friend class TEST::WaylandVulkanOutputRealizationTestAccess;

  //! Reconcile exact accepted native execution on the owner, without granting presentation.
  [[nodiscard]] bool ContinueIdlePresentProgress(
      const IdlePresentProgressObservation& observation) noexcept;

  [[nodiscard]] std::optional<KODI::RENDERING::VULKAN::VulkanGpuCompletionDependency>
  PendingOwnerExecutionCompletion(
      const KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime) noexcept;

  [[nodiscard]] std::optional<KODI::RENDERING::VULKAN::VulkanGpuCompletionDependency>
  PendingOwnerObservableCompletion(
      const KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime,
      bool& producerSelected) noexcept;

  bool CanUseSteadyStateGuiRuntime(const char** blocker = nullptr);
  bool IsOrdinaryGuiPresentationSettled(
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime);
  void TraceGuiOwnershipSnapshot(const char* path, const char* admission);
  bool TryBeginRetainedGuiCompositeForMode(bool videoExpected);

  enum class PqFrameReadiness
  {
    NOT_PQ,
    WAITING,
    FIRST_PRESENT_READY,
    STEADY_STATE,
    FAILED_CLOSED,
  };

  [[nodiscard]] static bool ShouldIssueVulkanSdrUnset(PqFrameReadiness readiness) noexcept;
  [[nodiscard]] static KODI::RENDERING::VULKAN::VulkanSdrDescriptionSettlementIdentity
  MakeVulkanSdrDescriptionSettlementIdentity(const WaylandSdrPresentationBinding& binding) noexcept;
  [[nodiscard]] static bool ShouldDeferSdrNonSubmissionCommit(
      bool reservationOpen,
      KODI::WINDOWING::PresentationSurfaceIdentity commitSurface,
      const std::optional<KODI::RENDERING::VULKAN::VulkanSdrDescriptionSettlementIdentity>&
          settlement) noexcept;

  [[nodiscard]] OwnerPresentationWaitDeferrals ObserveOwnerPresentationWaitDeferralsInternal(
      uint64_t callbackIdentity, bool feedbackWait, bool callbackDelivered,
      bool selectionWait = false, bool* lateVideoPreparation = nullptr,
      bool feedbackDelivered = false);
  [[nodiscard]] bool HasExactOrdinaryPresentedFeedbackInbox(
      uint64_t feedbackIdentity, KODI::WINDOWING::PresentationSurfaceIdentity surface);
  [[nodiscard]] std::optional<KODI::RENDERING::VULKAN::VulkanCompletionToken>
  ObserveOwnerPqCallbackCopy(
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime,
      const KODI::RENDERING::VULKAN::VulkanCompletionToken& completion,
      uint64_t callbackIdentity);
  bool ReconcileSteadyStateOwnerFrameCallback(
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime,
      const KODI::VIDEO::PresentationTargetInstance& target);
  [[nodiscard]] bool CheckRuntimeOwnerThread() noexcept;
  [[nodiscard]] static std::optional<
      KODI::RENDERING::VULKAN::VulkanVideoOutputPreparationIntent>
  RequalifyNativeSdrVideoPreparationForDrawableSuccessor(
      const KODI::RENDERING::VULKAN::VulkanVideoOutputPreparationIntent& intent,
      const KODI::VIDEO::PresentationTargetInstance& active,
      const KODI::VIDEO::PresentationTargetInstance& preparing) noexcept;
  [[nodiscard]] static std::optional<
      KODI::RENDERING::VULKAN::VulkanVideoOutputPreparationIntent>
  RequalifyPqVideoPreparationForDrawableSuccessor(
      const KODI::RENDERING::VULKAN::VulkanVideoOutputPreparationIntent& intent,
      const KODI::VIDEO::PresentationTargetInstance& supersededPreparing,
      const KODI::VIDEO::PresentationTargetInstance& active,
      const KODI::VIDEO::PresentationTargetInstance& preparing,
      const KODI::VIDEO::VideoColorPolicySnapshots& policySnapshots,
      const KODI::RENDERING::VULKAN::VulkanNativeOutputPolicyAuthority& outputPolicyAuthority,
      const KODI::RENDERING::VULKAN::VulkanNativeOutputPolicySnapshot& outputPolicy,
      const KODI::VIDEO::OutputEnvironmentSnapshot& outputEnvironment,
      const KODI::WINDOWING::RuntimeOutputRequest& applicationRequest,
      bool sourcePreparationCurrent,
      bool contentRequirementCurrent,
      bool allowClosedActiveUseAdmission) noexcept;
  //! Returns nullptr when the exact retained intent was rebound, "NOT_APPLICABLE" when there
  //! is no active native-SDR drawable successor, or the first failed owner-side gate otherwise.
  const char* RequalifyNativeSdrVideoPreparationForDrawableSuccessor() noexcept;
  //! Requalifies only an exact PQ VIDEO_GUI intent bound to the superseded PREPARING target.
  const char* RequalifyPqVideoPreparationForDrawableSuccessor(
      const KODI::VIDEO::PresentationTargetCoordinatorSnapshot& previous,
      const KODI::VIDEO::PresentationTargetCoordinatorSnapshot& current,
      bool activationTicketProvesClosedPredecessor,
      const std::optional<KODI::VIDEO::OutputTransitionCorrelation>& cancelledCorrelation)
      noexcept;
  // Owner-thread preparation only; grants no render or WSI authority.
  void ReconcileCompletedCandidateOutput();
  [[nodiscard]] bool ProgressOwnerPresentationRelease(bool acceptedAcquireOnly,
                                                       bool* submittedStepAdvanced,
                                                       bool selectedHoldOnly = false);
  [[nodiscard]] bool HasPendingOwnerRuntimeRequests(const char** blocker = nullptr,
                                                    bool includeVideoPublications = true,
                                                    bool* videoPreparationFirst = nullptr) const;
  [[nodiscard]] bool ObserveNativeRenderOpportunity();
  [[nodiscard]] bool ProgressNativeRenderLifecycle(bool callbackReady,
                                                    uint64_t completedCallbackGeneration);

  void RequalifyPersistentPreparationForPendingEnvironmentSuccessor() noexcept;
  [[nodiscard]] bool IsExactTransferredSurfaceBindingForActiveSuccessor(
      const KODI::RENDERING::VULKAN::VulkanRuntimeBundle& predecessor,
      const KODI::VIDEO::OutputOwnerResourceBinding& binding) const noexcept;
  [[nodiscard]] PqFrameReadiness PreparePqSurfaceActivation(
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime,
      const KODI::RENDERING::VULKAN::VulkanRuntimeGenerationController::
          FirstPresentationAuthority* firstPresentation = nullptr,
      bool acceptedVideoAcquire = false,
      const KODI::VIDEO::VideoPresentationWorkTicket* pendingTicket = nullptr) noexcept;
  //! Linear SDR (FP16 extended-linear storage, logical SDR policy) whose surface carries the
  //! runtime's own linear BT.709 image description. Not PQ; keeps SDR execution semantics.
  [[nodiscard]] bool RuntimeUsesLinearSdrDescription(
      const KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime) const noexcept;
  [[nodiscard]] std::optional<uint32_t> LinearSdrReferenceWhiteNits(
      const KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime) const noexcept;
  [[nodiscard]] std::optional<KODI::RENDERING::VULKAN::VulkanPqSurfaceActivationIdentity>
  MakeSurfaceDescriptionActivationIdentity(
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime) noexcept;
  //! True when the surface's committed description is this runtime's (or an equivalent)
  //! linear SDR description. Steady-state presenters may not arm a description.
  [[nodiscard]] bool IsLinearSdrDescriptionCommitted(
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime) noexcept;
  [[nodiscard]] bool IsNativeGuiDescriptionCommitted(
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime) noexcept;
  //! Description readiness for a linear SDR runtime, reported separately from PQ readiness.
  //! NOT_PQ for every other runtime. destinationReady is the caller's exact SDR output proof.
  [[nodiscard]] PqFrameReadiness PrepareLinearSdrSurfaceActivation(
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime, bool destinationReady) noexcept;
  using SurfaceDescriptionActivationWait =
      std::function<void(uint64_t gate, const char* reason, uint64_t descriptionState,
                         uint64_t attachmentState, bool outputAvailable, bool destinationReady)>;
  //! The one arm/attach/marshal/first-present protocol of VulkanPqSurfaceActivation, shared by
  //! PQ and linear SDR. Callers prove physical currentness and destination readiness.
  [[nodiscard]] PqFrameReadiness AdvanceSurfaceDescriptionActivation(
      const std::shared_ptr<KODI::WINDOWING::WAYLAND::CWaylandCandidateImageDescriptionOwner>&
          descriptionOwner,
      const KODI::RENDERING::VULKAN::VulkanPqSurfaceActivationIdentity& identity,
      const KODI::WINDOWING::WAYLAND::WaylandCandidateImageDescriptionSnapshot& snapshot,
      bool destinationReady,
      bool outputAvailable,
      std::function<void()> attachmentCompletionWake,
      const SurfaceDescriptionActivationWait& wait) noexcept;
  [[nodiscard]] uint64_t PrepareRuntimeFramePresentation(bool requestFeedback,
                                                         bool waitForFrameCallback,
                                                         uint64_t diagnosticOpportunityIdentity = 0,
                                                         bool reserveFeedbackOnly = false);
  [[nodiscard]] bool AssociateRuntimePresentationFeedback(
      uint64_t feedbackId, uint64_t authorityIdentity,
      uint64_t diagnosticOpportunityIdentity = 0);
  [[nodiscard]] bool SetRuntimeCandidatePqAttachmentAuthority(
      const WaylandCandidateImageDescriptionIdentity& identity);
  //! Marshals the runtime-owned unset for a nonlinear SDR successor of a description-carrying
  //! runtime when no output-authority transition exists. Does not commit.
  [[nodiscard]] bool UnsetRuntimeSurfaceDescriptionForSuccessor(
      KODI::WINDOWING::PresentationSurfaceIdentity surface,
      KODI::WINDOWING::PresentationDrawableGeneration drawable);
  [[nodiscard]] bool ReplaceRuntimeCandidatePqAttachmentAuthority(
      const WaylandCandidateImageDescriptionIdentity& previous,
      const WaylandCandidateImageDescriptionIdentity& successor);
  [[nodiscard]] bool IsInitialDescriptionSuccessor(
      const KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime) const noexcept;
  [[nodiscard]] bool ClearRuntimeCandidatePqAttachmentAuthority(
      const WaylandCandidateImageDescriptionIdentity& identity);
  void CancelPqSurfaceActivationBeforeMarshal() noexcept;
  void FailPqSurfaceActivation(
      KODI::WINDOWING::PresentationSurfaceIdentity surface,
      const char* reason) noexcept;
  [[nodiscard]] bool EnsureFinalShutdownAuthority(
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime) noexcept;
  [[nodiscard]] bool ConsumeFinalShutdownAuthorities() noexcept;
  void RefreshOutputEnvironmentOnOwnerThread() noexcept;
  void ClearVideoRuntimeIntentAfterRendererShutdown() noexcept;
  [[nodiscard]] bool CompleteAbandonedVideoPreparationCancellation() noexcept;
  void ConsumeVideoOutputPreparationRequest(bool steadyStateOnly = false) noexcept;
  [[nodiscard]] static bool IsRoutineSuccessorOfArmedVideoCandidate(
      const KODI::VIDEO::VideoOutputPreparationRequest& request,
      const KODI::RENDERING::VULKAN::VulkanVideoOutputPreparationIntent& armedIntent,
      KODI::RENDERING::VULKAN::VulkanRuntimePresentationArmState armState,
      std::optional<KODI::VIDEO::OutputTransitionCorrelation> candidateCorrelation,
      std::optional<KODI::VIDEO::OutputTransitionCorrelation> currentCorrelation,
      bool transitionStillPending) noexcept;
  void ReconcileReadyStagedVideoCandidatePreparation() noexcept;
  void ReportCandidateImageDescriptionPreparationState(
      const KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime,
      const KODI::RENDERING::VULKAN::VulkanVideoOutputPreparationIntent& intent,
      const WaylandCandidateImageDescriptionSnapshot& description,
      const char* stage,
      const char* reason) noexcept;
  [[nodiscard]] std::optional<KODI::VIDEO::VideoOutputPreparationCandidateScope>
  MakeVideoCandidatePreparationScope(
      const KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime,
      const KODI::RENDERING::VULKAN::VulkanVideoOutputPreparationIntent& intent) const noexcept;
  [[nodiscard]] bool PublishVideoCandidatePreparationFacts(
      const KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime,
      const KODI::RENDERING::VULKAN::VulkanVideoOutputPreparationIntent& intent) noexcept;
  void ConsumeRuntimeOutputRequest() noexcept;
  void ConsumeRuntimeContentRequirement(bool steadyStateOnly = false) noexcept;
#if defined(HAVE_LIBVA)
  void RegisterVulkanVaapiForCurrentDevice() noexcept;
#endif
  [[nodiscard]] bool PrepareInitialRuntimeOutputRequest(
      const WaylandNativeSurfaceSnapshot& snapshot,
      KODI::RENDERING::VULKAN::VulkanNativeRuntimeRecipe& recipe) noexcept;
  void HandleNativePresentationFeedback(
      const CWinSystemWayland::NativePresentationFeedback& feedback) noexcept;
  bool ConsumeNativePresentationFeedback() noexcept;
  [[nodiscard]] bool CancelRuntimePresentationFeedback(uint64_t feedbackId,
                                                       uint64_t authorityIdentity) noexcept;
  [[nodiscard]] static bool BeginVideoPresentationIssue(
      void* context, const KODI::VIDEO::VideoPresentationPermit& permit) noexcept;
  [[nodiscard]] static bool ValidateVideoPresentationIssue(
      void* context, const KODI::VIDEO::VideoPresentationPermit& permit) noexcept;
  static void CancelVideoPresentationIssue(
      void* context, const KODI::VIDEO::VideoPresentationPermit& permit) noexcept;
  static void FinishVideoPresentationIssue(
      void* context,
      const KODI::VIDEO::VideoPresentationPermit& permit,
      KODI::VIDEO::VideoPresentationIssueResult result,
      const KODI::VIDEO::VideoPresentationNativeAttemptIdentity& attempt) noexcept;
  void AdmitStagedRuntimeOutputCandidate() noexcept;
  void ProgressPresentationTargetRetirement() noexcept;
  void ProgressPendingVideoGraphDetach() noexcept;
  void ProgressTerminalVideoProducerBaseline() noexcept;
  //! Retire presentation roles only after terminal native-surface destruction succeeded.
  void RetirePresentationTargetsAfterSurfaceDestruction() noexcept;
  [[nodiscard]] bool UpdateRuntimeRecipeForVideoOutputTransition(
      KODI::VIDEO::OutputTransitionCorrelation correlation,
      const KODI::VIDEO::VideoOutputColorState* desiredOutput,
      std::optional<VideoPictureIdentity> authorizedSource = std::nullopt) noexcept;
  void UnregisterOutputEnvironmentSettingsCallback() noexcept;
  //! The compositor latch lead frame selection plans for: learned, or a default before then.
  struct PresentationTimingObservation
  {
    PresentedVblankSample sample;
    uint32_t clockId{0};
    uint64_t surfaceGeneration{0};
    int64_t learnedLeadNs{0};
  };
  [[nodiscard]] PresentationTimingObservation ReadPresentationTiming() const noexcept;
  [[nodiscard]] int64_t SelectionLatchLeadNs(int64_t refreshNs, int64_t learnedLeadNs) const noexcept;
  void UpdateSelectedVideoLatch(std::optional<VideoPictureIdentity> selectedSource,
                                bool retainedNearDueSelected) noexcept;
  [[nodiscard]] bool IsSelectedVideoLateForLatch(
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket) noexcept;
  bool m_latchLateUnheld{false}; // diagnostic transition key only
  [[nodiscard]] bool ShouldHoldVideoOutputForLatchWindow(
      const VideoPictureIdentity& source, bool samplePreparation = true,
      bool allowDuePendingPq = false, bool requireDuePendingPq = false,
      const KODI::VIDEO::VideoPresentationWorkTicket* readyTicket = nullptr) noexcept;
  [[nodiscard]] bool CanServiceSteadyStateOwnerRuntime() noexcept;
  [[nodiscard]] bool CanContinueQueuedVideoPreparationOnPq(
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime) const noexcept;
  //! Direct linear SDR: like direct PQ, the producer holds the queued head as a deferred
  //! CPU source and no presented composition frame names CURRENT.
  [[nodiscard]] bool IsDirectLinearSdrRoute(
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime) const noexcept;
  [[nodiscard]] KODI::RENDERING::VULKAN::VulkanRuntimeBundle*
  ObserveOwnerPqFeedbackWaitRuntime();
  [[nodiscard]] OwnerPresentationWaitDeferrals ObserveOwnerIndependentPqFeedbackWait(
      bool feedbackDelivered);
  [[nodiscard]] bool QualifyOwnerIndependentPqFeedbackComposition(
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime,
      const OwnerPresentationWaitDeferrals& deferrals) const;
  [[nodiscard]] uint64_t ObserveOwnerQueuedPreparationFeedbackPermit(
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime,
      const KODI::VIDEO::VideoPresentationWorkTicket& queued);
  [[nodiscard]] uint64_t ObserveOwnerQueuedPreparationFeedbackInternal(
      uint64_t marker, bool settled, bool allowPending);
  void RecordQueuedVideoPreparation(
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle* runtime,
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
      KODI::UTILS::FlightEvent event,
      uint16_t result,
      KODI::UTILS::FlightQueuedPreparationReason reason,
      uint64_t targetGeneration = 0) noexcept;
  void ProgressQueuedVideoPreparation(
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle* runtime,
      const KODI::VIDEO::VideoPresentationInfo& presentation,
      const std::optional<KODI::VIDEO::VideoPresentationWorkTicket>& requiredPendingProducer =
          std::nullopt,
      bool serviceDirectSelection = false) noexcept;
  bool ProgressOwnerSelectedVideoPublicationForTicket(
      const KODI::VIDEO::VideoPresentationWorkTicket* expectedTicket) noexcept;
  void PublishCurrentVideoFrame(
      bool* reconciledCurrentT = nullptr,
      bool recordCurrentTReconciliation = false,
      const KODI::VIDEO::VideoPresentationWorkTicket* ownerSelectedTicket = nullptr) noexcept;
  void PublishStagedVideoFrame(
      const KODI::RENDERING::VULKAN::VulkanRuntimeBundle* alreadyServicedRuntime) noexcept;
  enum class OutputPreparationFactsStatus
  {
    READY,
    WAITING_FOR_ACTIVE_PRESENTATION_RUNTIME,
    REJECTED,
  };
  struct OutputPreparationFactsDiagnostic
  {
    uint64_t calls{};
    uint64_t runtimeOwner{};
    uint64_t runtimeGeneration{};
    uint64_t activeTargetGeneration{};
    uint64_t preparingTargetGeneration{};
    int status{-1};
    int transitionStatus{-1};
    const char* reason{"NOT_CALLED"};
  };
  struct TerminalVideoProducerBaselineHandoff
  {
    KODI::VIDEO::PresentationTargetUseCorrelation target;
    KODI::VIDEO::OutputOwnerInstanceIdentity runtimeOwner;
    uint64_t runtimeGeneration{};
    uint64_t producerQualificationGeneration{};

    [[nodiscard]] bool IsValid() const noexcept
    {
      return target.IsValid() && runtimeOwner.IsValid() && runtimeGeneration != 0 &&
             producerQualificationGeneration != 0;
    }
  };
  [[nodiscard]] OutputPreparationFactsStatus PublishActiveOutputPreparationFacts(
      const KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime,
      const KODI::VIDEO::PresentationTargetUseCorrelation* presentedGuiSdrPredecessor = nullptr,
      const KODI::VIDEO::OutputPresentedGuiGeometryPredecessor*
          presentedGuiGeometryPredecessor = nullptr) noexcept;
  void RetireActiveOutputPreparationFacts(
      const KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime) noexcept;
  [[nodiscard]] std::optional<
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle::OutputRealizationInput>
  BuildOutputRealizationInput(KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime,
                              const WaylandNativeSurfaceSnapshot& snapshot,
                              std::optional<KODI::RENDERING::VULKAN::VulkanVideoOutputPreparationIntent>
                                  preparationIntent = std::nullopt,
                              std::optional<KODI::WINDOWING::RuntimeOutputRequest>
                                  runtimeOutputRequest = std::nullopt) noexcept;
  [[nodiscard]] std::optional<WaylandNativeSurfaceSnapshot> GetNativeSurfaceSnapshotForRuntime()
      const;
  void SetContextSize(CSizeInt size) override { m_contextSize = size; }

protected:
  [[nodiscard]] bool RuntimePresentationTransitionInFlight() const noexcept override;
  void OnOutputEnvironmentMayHaveChanged() override;

private:
  std::optional<KODI::UTILS::VideoGeometryDiagnosticKey> m_lastVideoGeometryDiagnosticKey;
  std::string m_lastVideoGeometryResolutionDiagnostic;
  int m_lastVideoGeometryRejectReason{-1};
  struct VideoGeometryConsumeDiagnosticKey
  {
    uint64_t frameEpoch{};
    uint64_t frameSequence{};
    uint64_t frameTimelineGeneration{};
    uint64_t semanticIdentity{};
    KODI::VIDEO::PresentationTargetIdentity target;
    KODI::VIDEO::PresentationTargetGeneration targetGeneration;
    uint8_t disposition{};
    bool operator==(const VideoGeometryConsumeDiagnosticKey&) const = default;
  };
  std::optional<VideoGeometryConsumeDiagnosticKey> m_lastVideoGeometryConsumeDiagnosticKey;
  KODI::UTILS::FlightRecorderTransitionDeduplicator m_queuedPreparationFlightDiagnostics;
  KODI::UTILS::FlightRecorderTransitionDeduplicator m_pqOutputSelectionFlightDiagnostics;

  KODI::VIDEO::OutputSurfacePreparationProducerOwner m_outputPreparationSurfaceOwner;
  KODI::VIDEO::GuiCompositePreparationProducerOwner m_outputPreparationGuiOwner;
  KODI::VIDEO::OutputOwnerInstanceIdentity m_outputPreparationRuntimeOwner;
  uint64_t m_outputPreparationSwapchainGeneration{};
  // A copied value for Media Info only. Readers do not borrow a runtime or swapchain.
  mutable std::mutex m_nativeOutputStorageMutex;
  std::optional<KODI::VIDEO::VideoNativeOutputStorageObservation> m_nativeOutputStorage;
  // Value-only native PQ observation, published with the exact storage snapshot.
  // Readers never inspect mutable runtime or transition records across threads.
  std::optional<KODI::VIDEO::VideoRealizedOutputObservation> m_nativePqOutputObservation;
  OutputPreparationFactsDiagnostic m_outputPreparationFactsDiagnostic;
  std::optional<TerminalVideoProducerBaselineHandoff> m_terminalVideoProducerBaselineHandoff;

  std::unique_ptr<KODI::RENDERING::VULKAN::VulkanRuntimeGenerationController> m_runtimeController;
#if defined(HAVE_LIBVA)
  std::unique_ptr<CVulkanVaapiProxy> m_vaapiProxy;
  std::optional<KODI::RENDERING::GraphicsPhysicalDeviceIdentity> m_vaapiDeviceIdentity;
  bool m_vaapiRegistrationAttempted{};
#endif
  std::mutex m_firstPresentationFeedbackMutex;
  //! Keep the clock, timestamp, period and latch evidence in one observation. The event
  //! thread publishes and the owner copies it under this short, independent lock.
  mutable std::mutex m_presentationTimingMutex;
  PresentationTimingObservation m_presentationTiming;
  //! Whether the last GetFrameSelectionTiming() used the presented vblank anchor.
  std::atomic<bool> m_frameLatencyRefreshAnchored{false};
  CPresentationLatchEstimator m_presentationLatchEstimator;
  int64_t m_presentationLatchLoggedLeadNs{0};
  //! Vblank the latest frame selection targeted, on the presentation clock (0 = none).
  std::atomic<int64_t> m_selectedTargetVblankNs{0};
  //! The vblank the current video frame was selected for, until that frame is submitted. Owner
  //! thread only; see ShouldHoldVideoOutputForLatchWindow().
  struct LatchWindowTarget
  {
    VideoPictureIdentity source;
    int64_t targetVblankNs{};
    bool submitted{};
    uint32_t holds{};
    //! Presentation-clock time of the selection, and whether its preparation time was sampled.
    int64_t selectedNs{};
    bool preparationSampled{};
    // A deadline-owned observation is not a preparation-time sample.
    bool preparationObservationDeferred{};
    // The selection is written by the direct route; its sample also feeds the direct estimate.
    bool direct{};
    // Set only by the exact successful prepared-output adoption handoff.
    std::optional<KODI::VIDEO::VideoPresentationWorkTicket> adoptedPreparationTicket{};
    // Original selection lineage for a one-shot, pre-permit readiness refinement.
    std::optional<KODI::VIDEO::VideoPresentationWorkTicket> retimeTicket{};
    uint64_t retimePlaybackGeneration{};
    bool retimeClockSyncEnabled{};
    uint64_t retimeSurfaceGeneration{};
    uint32_t retimeClockId{};
    int64_t retimeRefreshNs{};
  };
  std::optional<LatchWindowTarget> m_latchWindowTarget;
  //! Learned time from a frame's selection until its output is presentable (fast rise, slow
  //! decay). Selection plans its target vblank with it, so a target the output cannot reach in
  //! time is never chosen. 0 until measured.
  std::atomic<int64_t> m_selectionPreparationNs{0};
  // Keep the legacy mixed observation as the conservative fallback. The fast
  // prediction learns only from a successful, still-exact prepared adoption.
  std::atomic<int64_t> m_adoptedSelectionPreparationNs{0};
  //! The direct write route's own preparation estimate (owner thread updates the window), and
  //! whether the latest selection was a direct write, so the next one plans with it.
  KODI::WINDOWING::WAYLAND::DirectPreparationWindow m_directPreparationWindow;
  std::atomic<int64_t> m_directSelectionPreparationNs{0};
  std::atomic<bool> m_directPreparationPlanning{false};
  [[nodiscard]] int64_t SelectionSubmitMarginNs(int64_t refreshNs,
                                               bool preparedHead = false) const noexcept;
  [[nodiscard]] bool HasExactPreparedSelectionHead(
      const KODI::VIDEO::VideoPresentationWorkTicket& head) const noexcept;
  [[nodiscard]] FrameSelectionTiming GetQualifiedFrameSelectionTiming(bool preparedHead);
  //! Owner-thread observations of the latest backend pass, consumed together.
  OwnerPresentationReadiness m_ownerPresentationReadiness;
  //! Exact held output observation, not a second presentation authority.
  struct OwnerPresentationRelease
  {
    const CRenderManager* manager;
    KODI::VIDEO::OutputOwnerInstanceIdentity runtimeOwner;
    uint64_t runtimeGeneration;
    KODI::VIDEO::PresentationTargetGeneration presentationGeneration;
    KODI::VIDEO::PresentationTargetIdentity presentationTarget;
    KODI::RENDERING::VULKAN::VulkanHeldVideoOutputIdentity output;
    int64_t targetVblankNs;
    bool pq;
    std::chrono::steady_clock::time_point deadline;
    //! F15 direct write: the exact acquired WSI image held for the latch. A direct image has
    //! no pool publication, so output.target stays empty and this serial (never zero for a
    //! real acquire) plus output.completion identify it. Zero for pool-backed outputs.
    uint64_t directAcquireSerial{};

    bool operator==(const OwnerPresentationRelease&) const = default;
  };
  // Synchronous native-attempt transaction shared by prepared-output presentation routes.
  struct NativePresentationAttemptInput;
  struct NativePresentationAttemptResult;
  struct NativePresentationCloseoutResult;
  [[nodiscard]] uint64_t ArmNativePresentationCallback(
      const std::optional<KODI::VIDEO::PresentationTargetInstance>& target);
  [[nodiscard]] NativePresentationCloseoutResult CompleteNativePresentationAttempt(
      const NativePresentationAttemptInput& input,
      const NativePresentationAttemptResult& attempt,
      bool armNativeFrameCallback, bool rendered, bool videoLayer, uint64_t newCallbackIdentity);
  [[nodiscard]] NativePresentationAttemptResult AttemptNativePresentation(
      const NativePresentationAttemptInput& input);
  // PresentRender recorder diagnostics (WinSystemWaylandVulkanPresentDiagnostics.cpp).
  // Observation only; PresentRender owns the guards and the call order.
  struct PresentRenderLateTDiagnosticFacts;
  struct PresentRenderEligibilityDiagnosticFacts;
  struct PresentRenderCloseoutDiagnosticFacts;
  struct PresentRenderOwnerStopDiagnosticFacts;
  void RecordPresentRenderOwnerEntry(bool rendered, bool videoLayer,
                                     uint64_t presentOpportunityIdentity,
                                     uint64_t presentOpportunityStartNs);
  void RecordPresentRenderFrameCallbackGate(uint64_t presentOpportunityIdentity,
                                            uint64_t completedFrameCallbackGeneration,
                                            bool frameCallbackReady);
  void RecordPresentRenderRuntimeSelection(
      uint64_t presentOpportunityIdentity, KODI::RENDERING::VULKAN::VulkanRuntimeBundle* runtime,
      const std::optional<KODI::VIDEO::PresentationTargetInstance>& presentationTarget,
      bool firstCandidatePresentation);
  void RecordPresentRenderFirstPresentRecovery();
  void RecordPresentRenderVideoGuiOwnerSnapshot(
      uint64_t presentOpportunityIdentity, KODI::RENDERING::VULKAN::VulkanRuntimeBundle* runtime,
      uint64_t videoGuiCoordinatorStateAtOwnerEntry);
  void RecordPresentRenderLateTContinuation(PresentRenderLateTDiagnosticFacts facts);
  void RecordPresentRenderPqReadiness(
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle* runtime,
      const std::optional<KODI::VIDEO::PresentationTargetInstance>& presentationTarget,
      PqFrameReadiness pqReadiness, bool firstCandidatePresentation);
  void RecordPresentRenderSchedulerEligibility(
      const PresentRenderEligibilityDiagnosticFacts& facts);
  void RecordPresentRenderCloseout(const PresentRenderCloseoutDiagnosticFacts& facts);
  void RecordPresentRenderOwnerStop(const PresentRenderOwnerStopDiagnosticFacts& facts);
  // PublishCurrentVideoFrame diagnostics (WinSystemWaylandVulkanPresentDiagnostics.cpp).
  struct PublishVideoFrameInputFacts;
  void NoteVideoGeometryResolutionRejection(
      const KODI::VIDEO::VideoPresentationInfo& presentation,
      KODI::UTILS::FlightVideoFrameResolutionReason& videoFrameResolutionReason,
      const char* reason, KODI::RENDERING::VULKAN::VulkanRuntimeBundle& owner);
  void RecordPublishVideoFrameInput(const PublishVideoFrameInputFacts& facts);
  void LogVideoGeometryRejection(
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle* runtime, const KODI::VIDEO::VideoPresentationInfo& presentation,
      KODI::UTILS::FlightVideoFrameResolutionReason videoFrameResolutionReason);
  // PublishCurrentVideoFrame phases.
  void AdoptCurrentProducerTarget(
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle* runtime, const KODI::VIDEO::VideoPresentationInfo& presentation,
      std::optional<KODI::VIDEO::VideoPresentationWorkTicket>& adoptedCurrentTarget);
  [[nodiscard]] std::optional<KODI::RENDERING::VULKAN::VulkanRuntimeFrameInput::VideoFrame>
  ResolveVideoFrameForRuntime(
      const KODI::VIDEO::VideoPresentationInfo& sourcePresentation, KODI::RENDERING::VULKAN::VulkanRuntimeBundle& owner,
      std::optional<KODI::VIDEO::CandidateFrameExecutionAuthorization> candidateAuthorization,
      const KODI::VIDEO::VideoPresentationInfo& presentation,
      KODI::UTILS::FlightVideoFrameResolutionReason& videoFrameResolutionReason,
      const KODI::VIDEO::VideoPresentationWorkTicket* ownerSelectedTicket);
  // PresentRender steady-state runtime selection and GUI_ONLY owner continuations.
  [[nodiscard]] KODI::RENDERING::VULKAN::VulkanRuntimeBundle* ObserveSteadyStateVideoRuntime(
      bool requireVideoOnly);
  [[nodiscard]] KODI::RENDERING::VULKAN::VulkanRuntimeBundle* ObserveSteadyStateNormalVideoGuiRuntime();
  void ReconcilePresentRenderNormalSdrGuiOnly(
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle* runtime, bool firstCandidatePresentation,
      uint64_t presentOpportunityIdentity);
  void ProgressPresentRenderSteadyStateGuiOnlyPq(
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle* runtime, bool firstCandidatePresentation,
      uint64_t presentOpportunityIdentity);
  // PresentRender readiness phases (inputs in WinSystemWaylandVulkanPresentPhases.h).
  struct PresentRenderFirstCandidateSdrInput;
  struct PresentRenderSettledGuiInput;
  struct PresentRenderVideoAdmissionInput;
  struct PresentRenderVideoAdmissionObservation;
  struct PresentRenderEarlySelectionInput;
  [[nodiscard]] bool ResolvePresentRenderFirstCandidateSdrOutput(
      const PresentRenderFirstCandidateSdrInput& input);
  [[nodiscard]] bool IsPresentRenderOrdinaryGuiSettled(const PresentRenderSettledGuiInput& input);
  [[nodiscard]] bool ObservePresentRenderVideoAdmissionIdle(
      const PresentRenderVideoAdmissionInput& input,
      PresentRenderVideoAdmissionObservation& observation);
  [[nodiscard]] bool QualifyPresentRenderEarlyVideoSelection(
      const PresentRenderEarlySelectionInput& input,
      KODI::UTILS::FlightVideoSelectionWaitQualification& selectionQualification,
      KODI::WINDOWING::WAYLAND::EarlyVideoSelectionDelayFailure& selectionDeadlineFailure);

  std::optional<OwnerPresentationRelease> m_ownerPresentationRelease;
  [[nodiscard]] bool IsOwnerPresentationReleaseCurrent() const noexcept;
  // A prospective scheduling witness, not a completed publication or native permit.
  struct OwnerPendingOutputRelease
  {
    const CRenderManager* manager;
    KODI::VIDEO::VideoPresentationWorkTicket ticket;
    KODI::RENDERING::VULKAN::VulkanCompletionToken completion;
    int64_t targetVblankNs;
    std::chrono::steady_clock::time_point deadline;
    bool pq{};
    bool observationDeferred{};
    uint64_t waitIdentity{};
  };
  std::optional<OwnerPendingOutputRelease> m_ownerPendingOutputRelease;
  uint64_t m_nextOwnerPendingOutputReleaseIdentity{};
  [[nodiscard]] bool IsOwnerPendingOutputReleaseCurrent() const noexcept;
  [[nodiscard]] bool AdmitOwnerPendingOutputRelease();
  struct OwnerVideoSelectionDeadline
  {
    const CRenderManager* manager;
    KODI::VIDEO::OutputOwnerInstanceIdentity runtimeOwner;
    uint64_t runtimeGeneration;
    KODI::VIDEO::VideoSelectionDeadline observation;
    // If the queued head is still producer-owned, the due owner opportunity
    // services its exact preparation before selection. This is not completion.
    std::optional<KODI::VIDEO::VideoPresentationWorkTicket> pendingProducerHead;
  };
  std::optional<OwnerVideoSelectionDeadline> m_ownerVideoSelectionDeadline;
  bool CommitOwnerEarlyVideoSelection(
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime,
      const KODI::VIDEO::EarlyVideoSelectionWindow& timing,
      KODI::UTILS::FlightVideoSelectionWaitQualification& selectionQualification,
      KODI::WINDOWING::WAYLAND::EarlyVideoSelectionDelayFailure& selectionDeadlineFailure,
      std::optional<KODI::VIDEO::VideoPresentationWorkTicket> pendingProducerHead = std::nullopt,
      bool* liveTargetChanged = nullptr);
  bool ProgressOwnerVideoSelectionAt(std::chrono::steady_clock::time_point now);
  //! F15 direct PQ writes the joined frame straight into the WSI image, so the runtime holds
  //! no presented composition frame. While the direct producer holds the queued head, the
  //! RenderManager's native submission frontier is the existing owner of what is on screen.
  [[nodiscard]] std::optional<KODI::VIDEO::VideoPresentationWorkTicket>
  ObserveDirectPresentedVideoTicket(KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime) const;
  bool AdmitOwnerSelectionWithPendingProducer(
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime,
      const std::optional<KODI::VIDEO::EarlyVideoSelectionWindow>& timing,
      KODI::UTILS::FlightVideoSelectionWaitQualification& selectionQualification,
      KODI::WINDOWING::WAYLAND::EarlyVideoSelectionDelayFailure& selectionDeadlineFailure,
      std::optional<KODI::VIDEO::VideoPresentationWorkTicket> retainedQueued = std::nullopt,
      bool* freshSelectionEvaluated = nullptr,
      bool existingSelectionOnly = false,
      bool staleTargetRecoveryOnly = false);
  OwnerVideoWaitObservation ObserveOwnerVideoWaitInternal(bool* freshSelectionEvaluated,
                                                         bool existingSelectionOnly,
                                                         bool staleTargetRecoveryOnly = false);
  void ResetOwnerVideoSelectionDeadline() noexcept;
  [[nodiscard]] bool IsOwnerVideoSelectionRuntimeCurrent() const noexcept;
  bool m_idlePresentReleaseMayDeferQueueReplenishment{false};
  KODI::RENDERING::VULKAN::VulkanExactCompletionWakeState m_idleExactCompletionWake;
  // Wake bookkeeping only. The compatibility path remains responsible for a
  // producer not reconciled on its first wake until C2 backpressure is qualified.
  std::optional<KODI::RENDERING::VULKAN::VulkanCompletionToken> m_observedProducerCompletion;
  // The frame callback paces the native target submitted when it was armed. Retain that exact
  // identity so a genuine drawable replacement can retire only an obsolete callback hint.
  std::optional<KODI::VIDEO::PresentationTargetInstance> m_frameCallbackPacingTargetIdentity;
  // Set only at an accepted native issue using the newly armed callback, not at
  // a callback-only retry or feedback reservation. Owner-thread-only witness.
  struct SubmittedCallbackFeedback
  {
    uint64_t callbackIdentity;
    uint64_t feedbackIdentity;
    KODI::VIDEO::VideoPresentationWorkTicket ticket;
    KODI::VIDEO::VideoPresentationPermit permit;
    KODI::RENDERING::VULKAN::VulkanCompletionToken copyCompletion;
  };
  std::optional<SubmittedCallbackFeedback> m_submittedCallbackFeedback;
  std::optional<KODI::RENDERING::VULKAN::VulkanRuntimeStagedPreparationObservation>
      m_pendingArmedCandidateOwnerWake;
  std::optional<std::array<uint64_t, 12>> m_lastArmedCandidateWakeDispatchFacts;
  std::optional<std::array<uint64_t, 12>> m_lastArmedCandidateProgressFacts;
  std::optional<std::array<uint64_t, 12>> m_lastCallbackIndependentFirstPresentationFacts;
  std::optional<std::array<uint64_t, 12>> m_callbackIndependentFirstPresentationPermit;
  bool m_lastCallbackIndependentFirstPresentationValidation{};
  std::optional<std::array<uint64_t, 12>> m_lastCallbackIndependentPresenterFacts;
  std::optional<std::array<uint64_t, 16>> m_lastFirstCandidatePqReadinessFacts;
  std::string m_lastFirstCandidatePqReadinessDiagnostic;
  //! Owner thread: deadline from the latest latch-window clock observation.
  std::chrono::steady_clock::time_point m_latchWindowReleaseDeadline{};
  std::deque<CWinSystemWayland::NativePresentationFeedback> m_pendingNativePresentationFeedback;
  // Latest arrival/dequeue identities only; not presentation or retirement authority.
  std::atomic<uint64_t> m_diagnosticLastFeedback{0};
  std::atomic<uint64_t> m_diagnosticLastPresentedFeedback{0};
  std::atomic<uint64_t> m_diagnosticLastDequeuedFeedback{0};
  // Owner-thread-only evidence; not a second output or presentation owner.
  // The owner writes on its presentation thread; Media Info may read on another.
  mutable std::mutex m_pqRpuObservationMutex;
  KODI::RENDERING::VULKAN::VulkanPqPresentationRpuFeedbackJoin m_pqRpuFeedbackJoin;
  std::optional<KODI::RENDERING::VULKAN::VulkanPqPresentationRpuFeedbackJoin::Presented>
      m_lastPresentedPqRpuEvidence;
  KODI::CSignalRegistration m_nativePresentationFeedbackRegistration;
  std::vector<uint64_t> m_lastSuccessorGateDiagnostic;
  const char* m_lastOutputResolveFailureReason{};
  int m_lastOutputResolveFailureDetail{-1};
  std::optional<KODI::RENDERING::VULKAN::VulkanRuntimeGenerationProgress>
      m_lastRuntimeShutdownProgress;
  OutputActivationDiagnosticSnapshot m_lastOutputActivationDiagnostic;
  // Static rejection label from the most recent sealed PRESENTED promotion validation. This is
  // diagnostic state only; the authority decision remains in CommitPresentedOutputActivation().
  const char* m_lastPhysicalPromotionRejection{};
  KODI::RENDERING::VULKAN::VulkanPqSurfaceActivation m_pqSurfaceActivation;
  std::string m_lastPqSteadyStateReadinessDiagnostic;
  std::string m_lastLinearSdrActivationWaitDiagnostic;
  // Process-wide opt-in fallback reasons already reported (one INFO line per distinct reason).
  std::string m_lastLinearSdrSelectionDiagnostic;
  std::string m_lastLinearHdrSelectionDiagnostic;
  // Diagnostics only; no permission to present and no WSI swapchain authority.
  std::optional<GamescopeHdrOutputObservation> m_lastGamescopeControlObservation;
  uint64_t m_lastGamescopeProbeRuntimeGeneration{};
  uint64_t m_lastGamescopeProbeRuntimeOwner{};
  KODI::RENDERING::VULKAN::VulkanRuntimeState m_lastGamescopeProbeRuntimeState{
      KODI::RENDERING::VULKAN::VulkanRuntimeState::UNINITIALIZED};
  std::optional<KODI::RENDERING::GraphicsExecutionContextIdentity>
      m_lastGamescopeProbeExecutionContext;
  uint64_t m_lastGamescopeProbeSurfaceIdentity{};
  uint64_t m_lastGamescopeProbeDrawableGeneration{};
  std::optional<KODI::RENDERING::VULKAN::VulkanGamescopePqAuthorityCandidate>
      m_lastGamescopeObservedCandidate;
  // Only owner-thread-validated Gamescope observations reach VideoPlayer's
  // capability policy. Keep the copied candidate coherent for concurrent readers;
  // it cannot serve as WSI commit, frame or presentation authority.
  mutable std::mutex m_gamescopeHdrPolicyMutex;
  std::optional<KODI::RENDERING::VULKAN::VulkanGamescopePqAuthorityCandidate>
      m_gamescopeHdrPolicyCandidate;
  void PublishGamescopeHdrPolicyCandidate(
      std::optional<KODI::RENDERING::VULKAN::VulkanGamescopePqAuthorityCandidate> candidate);
  [[nodiscard]] bool HasQualifiedGamescopeHdrPolicyRoute() const noexcept;
  [[nodiscard]] KODI::RENDERING::VULKAN::VulkanRuntimeBundle*
  GamescopePresentedSurfaceOwner() noexcept;
  std::optional<PresentationSurfaceIdentity> m_gamescopePresentedSurface;
  uint64_t m_gamescopePresentedRuntimeOwner{};
  uint64_t m_gamescopePresentedRuntimeGeneration{};
  std::string m_lastPresentRenderDiagnostic;
  // Recorder correlation only for one existing pacing-wrapper invocation.
  uint64_t m_framePacingTraceIdentity{};
  // Diagnostic decision identity only; does not participate in any WSI or activation authority.
  uint64_t m_wsiEligibilityTraceIdentity{};
  // Flight-local correlation only: one monotonic identity for each PresentRender opportunity.
  uint64_t m_genericSdrPresentOpportunityIdentity{};
  uint16_t m_wsiEligibilityPqReadiness{};
  std::array<uint64_t, 8> m_lastFirstPresentRecoveryDiagnosticKey{};
  // Candidate handoff diagnostics are emitted only when readiness/reason changes for the same
  // exact transition and runtime target.
  std::array<uint64_t, 8> m_lastCandidatePublicationDiagnosticKey{};
  bool m_lastCandidatePublicationDiagnosticKeyValid{};
  // Bounded first-failure state for candidate arming. The key distinguishes a GUI readiness
  // rejection from a registration attempt that was actually rejected by the output coordinator.
  std::array<uint64_t, 12> m_lastVideoOutputArmFailureDiagnosticKey{};
  bool m_lastVideoOutputArmFailureDiagnosticKeyValid{};
  std::optional<KODI::VIDEO::OutputEnvironmentIdentity>
      m_lastOutputEnvironmentDiagnosticIdentity;
  std::shared_ptr<KODI::WINDOWING::WAYLAND::CWaylandCandidateImageDescriptionOwner>
      m_pqSurfaceActivationOwner;
  std::optional<KODI::RENDERING::VULKAN::VulkanRuntimeGenerationController::
                    FirstPresentationAuthority>
      m_claimedFirstPresentationAuthority;
  // Diagnostic only: the exact reason the last linear SDR reservation was failed by the
  // native-present issue hook. It has no authority over any decision.
  const char* m_lastLinearSdrReservationFailure{};
  struct FinalShutdownFoundationAuthority
  {
    std::shared_ptr<KODI::RENDERING::VULKAN::VulkanRuntimeFoundation> foundation;
    std::optional<KODI::RENDERING::VULKAN::VulkanTerminalDeviceTeardownAuthority> authority;
    bool consumed{};
  };
  std::vector<FinalShutdownFoundationAuthority> m_finalShutdownAuthorities;
  bool RequestTerminalDirectWriteShutdown() noexcept;
  bool m_directTerminalShutdownPosted{};
  bool m_finalShutdownRequested{};
  bool m_finalWindowDestructionPrepared{};
  CRenderManager* m_renderManager{};
  std::optional<KODI::VIDEO::PresentationTargetUseCorrelation> m_pendingVideoGraphDetach;
  KODI::RENDERING::VULKAN::VulkanNativeRuntimeRecipe m_runtimeRecipe;
  KODI::RENDERING::VULKAN::VulkanNativeOutputPolicyAuthority m_outputPolicyAuthority;
  std::optional<KODI::RENDERING::VULKAN::CRenderSystemVulkan::HostActivationTicket>
      m_stagedHostActivation;
  // Exact no-transition startup ticket retained only so an authoritative drawable advance can
  // supersede its PREPARING target before any first-present feedback authority exists.
  std::optional<KODI::VIDEO::PresentationTargetActivationTicket>
      m_unpresentedInitialActivationTicket;
  // Exact PREPARING target authorized by successful unsubmitted initial geometry supersession.
  // The previous marshalled description remains behind the shared commit barrier until replaced.
  std::optional<KODI::VIDEO::PresentationTargetInstance> m_initialDescriptionSuccessor;
  KODI::RENDERING::VULKAN::VulkanRuntimeBundle* m_stagedHostBundle{};
  uint64_t m_hostActivationTicketGeneration{};
  std::thread::id m_runtimeOwnerThread;
  std::atomic<bool> m_outputEnvironmentRefreshRequested{false};
  mutable std::mutex m_videoOutputPreparationMutex;
  std::optional<KODI::VIDEO::VideoOutputPreparationRequest> m_pendingVideoOutputPreparation;
  std::optional<KODI::VIDEO::VideoOutputPreparationRequest>
      m_currentNativeSdrVideoPreparationRequest;
  struct ParkedNativeSdrVideoPreparation
  {
    KODI::VIDEO::VideoOutputPreparationRequest request;
    KODI::WINDOWING::PresentationSurfaceIdentity surface;
    KODI::WINDOWING::PresentationDrawableGeneration drawable;
  };
  std::optional<ParkedNativeSdrVideoPreparation> m_parkedNativeSdrVideoPreparation;
  bool m_nativeSdrDisplayRequalificationPending{}; // runtime owner thread
  mutable std::mutex m_runtimeOutputRequestMutex;
  std::optional<KODI::WINDOWING::RuntimeOutputRequest> m_pendingRuntimeOutputRequest;
  mutable std::mutex m_runtimeContentRequirementMutex;
  std::optional<KODI::WINDOWING::RuntimeContentRequirementPublication>
      m_pendingRuntimeContentRequirement;
  bool m_outputEnvironmentSettingsCallbackRegistered{};
  bool m_runtimeRecipeUpdatePending{};
  struct AbandonedVideoPreparationTarget
  {
    KODI::VIDEO::PresentationTargetGeneration generation;
    KODI::VIDEO::PresentationTargetIdentity identity;
  };
  std::optional<AbandonedVideoPreparationTarget> m_abandonedVideoPreparationTarget;
  bool m_loggedRuntimeStateProgression{};
  // Diagnostic deduplication only; physical presentation authority remains canonical.
  uint64_t m_lastUnresolvedPresentationTargetGeneration{};
  // Deterministic native-runtime test seams. Production leaves these unset; they replace only
  // platform/native inputs while the real request, controller, candidate, and admission paths run.
  std::optional<KODI::RENDERING::VULKAN::VulkanNativeRuntimeSnapshot>
      m_nativeRuntimeSnapshotForTesting;
  std::optional<KODI::RENDERING::VULKAN::VulkanNativeRuntimeApis>
      m_nativeRuntimeApisForTesting;
  std::optional<KODI::RENDERING::VULKAN::VulkanLibplaceboProducerBundleRequest>
      m_videoProducerRequestForTesting;
  std::function<std::shared_ptr<CWaylandCandidateImageDescriptionOwner>(
      KODI::VIDEO::OutputOwnerInstanceIdentity,
      uint64_t,
      KODI::VIDEO::OutputPolicyGenerationIdentity,
      KODI::VIDEO::OutputImageDescriptionContract,
      PresentationSurfaceIdentity,
      PresentationDrawableGeneration)>
      m_prepareCandidateImageDescriptionForTesting;
  std::function<void(KODI::RENDERING::VULKAN::VulkanRuntimeBundle::OutputRealizationInput&)>
      m_configureOutputApisForTesting;
  std::optional<bool> m_imageDescriptionPlatformAvailableForTesting;
  std::optional<WaylandCandidateImageDescriptionAuthoritySnapshot>
      m_candidateImageDescriptionAuthorityForTesting;
  std::function<uint64_t(bool, bool)> m_prepareFramePresentationForTesting;
  std::function<bool(uint64_t&)> m_prepareFrameCallbackForTesting;
  std::function<bool(uint64_t, uint64_t)> m_associatePresentationFeedbackForTesting;
  std::function<bool(uint64_t, uint64_t)> m_cancelPresentationFeedbackForTesting;
  std::function<bool(uint64_t)> m_cancelUncommittedPresentationFeedbackForTesting;
  std::function<void()> m_armFrameCallbackForTesting;
  std::function<uint64_t()> m_armFrameCallbackIdentityForTesting;
  std::function<void()> m_cancelFrameCallbackForTesting;
  std::function<void()> m_commitMainSurfaceForTesting;
  std::function<KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus(
      const KODI::VIDEO::CurrentOutputAuthorizationCommand&)>
      m_submitOutputAuthorizationCommandForTesting;
  std::function<bool(const KODI::VIDEO::GuiCompositePreparationRequest&,
                     KODI::VIDEO::GuiCompositeResourceIdentity)>
      m_prepareGuiCompositeForTesting;
  std::function<std::optional<KODI::VIDEO::GuiCompositeParticipantSnapshot>()>
      m_guiCompositeSnapshotForTesting;
  std::function<bool(const KODI::VIDEO::GuiCompositeResourceIdentity&)>
      m_guiCompositeResourceTerminalForTesting;
  std::function<bool(const WaylandCandidateImageDescriptionIdentity&)>
      m_setCandidatePqAttachmentAuthorityForTesting;
  std::function<bool(const WaylandCandidateImageDescriptionIdentity&)>
      m_clearCandidatePqAttachmentAuthorityForTesting;
  std::function<bool(const WaylandCandidateImageDescriptionIdentity&,
                     const WaylandCandidateImageDescriptionIdentity&)>
      m_replaceCandidatePqAttachmentAuthorityForTesting;
  std::function<bool(KODI::WINDOWING::PresentationSurfaceIdentity,
                     KODI::WINDOWING::PresentationDrawableGeneration)>
      m_unsetRuntimeSurfaceDescriptionForTesting;
  // Joined tests model the protocol submission record, not the settlement decision.
  std::function<bool(const WaylandSdrPresentationBinding&, uint64_t)>
      m_prepareRuntimeUnsetFeedbackForTesting;
  std::function<void(uint64_t)> m_applicationCandidateWakeForTesting;
  std::function<KODI::RENDERING::VULKAN::VulkanRuntimeShutdownWaitStatus()>
      m_waitForFinalShutdownOwnerTasksForTesting;
  bool m_beginBaseRenderForTesting{};
  CSizeInt m_contextSize;
  bool m_guiCompositeAdmitted{};
  bool m_guiRenderExecuted{};
  uint64_t m_guiTargetGeneration{1};
  uint64_t m_guiPoolGeneration{1};
  uint64_t m_compositionPoolGeneration{1};
  std::string m_lastPresentationRetirementEvidenceDiagnostic;
  std::string m_lastCandidateImageDescriptionDiagnostic;
  std::string m_lastCandidateImageDescriptionRetryDiagnostic;
};
} // namespace KODI::WINDOWING::WAYLAND
