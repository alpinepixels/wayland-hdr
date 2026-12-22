#pragma once

#include "rendering/vulkan/test/VulkanRuntimeGenerationControllerTestAccess.h"
#include "rendering/vulkan/VulkanVideoDiagnosticMode.h"
#include "windowing/GraphicContext.h"
#include "windowing/wayland/ColorManager.h"
#include "windowing/wayland/WinSystemWaylandVulkan.h"

#include <algorithm>
#include <ctime>
#include <array>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

namespace KODI::WINDOWING::WAYLAND
{
bool PromoteColorManagerReadyGuiParticipantAfterPresentedForTesting(
    CColorManager& manager,
    const KODI::VIDEO::CurrentOutputAuthorizationCommand& command);
}

namespace KODI::WINDOWING::WAYLAND::TEST
{
class WaylandVulkanOutputRealizationTestAccess
{
public:
  static void SetFullScreenVideoStateForTesting(CGraphicContext& context, bool enabled)
  {
    // This represents a completed GUI-window transition without invoking the
    // resolution-change messenger, which has no application thread in these tests.
    std::unique_lock lock(context);
    context.m_bFullScreenVideo = enabled;
  }

  static void SetColorManagerForTesting(CWinSystemWayland& system,
                                        std::unique_ptr<CColorManager> colorManager)
  {
    system.m_colorManager = std::move(colorManager);
  }

  static bool PromoteColorManagerReadyGuiParticipantAfterPresentedForTesting(
      CWinSystemWayland& system,
      const KODI::VIDEO::CurrentOutputAuthorizationCommand& command)
  {
    return system.m_colorManager &&
           KODI::WINDOWING::WAYLAND::PromoteColorManagerReadyGuiParticipantAfterPresentedForTesting(
               *system.m_colorManager, command);
  }

  static bool CloseColorManagerForTesting(CWinSystemWayland& system)
  {
    if (!system.m_colorManager)
      return true;

    auto& manager = *system.m_colorManager;
    manager.BeginOwnerAdmissionClose();
    const auto gui = manager.GetGuiCompositeParticipantSnapshot();
    if (gui)
    {
      for (const auto& retiring : gui->retiring)
      {
        if (manager.CompleteGuiCompositeRetirement(
                retiring.candidate.resource,
                KODI::VIDEO::GuiCompositeRetirementCompletion::COMPLETE) !=
            KODI::VIDEO::GuiCompositeParticipantStatus::COMPLETE)
          return false;
      }
    }
    return manager.WaitForOwnerAdmissionQuiescence();
  }

  static bool ShouldIssueSdrUnsetForTest(CWinSystemWaylandVulkan& system, bool isPqFrame)
  {
    return system.ShouldIssueVulkanSdrUnset(
        isPqFrame ? CWinSystemWaylandVulkan::PqFrameReadiness::STEADY_STATE
                  : CWinSystemWaylandVulkan::PqFrameReadiness::NOT_PQ);
  }

  static bool ShouldDeferSdrRetryCommitForTest(
      bool reservationOpen,
      PresentationSurfaceIdentity commitSurface,
      const std::optional<KODI::RENDERING::VULKAN::VulkanSdrDescriptionSettlementIdentity>&
          settlement)
  {
    return CWinSystemWaylandVulkan::ShouldDeferSdrNonSubmissionCommit(
        reservationOpen, commitSurface, settlement);
  }

  static bool RecordFrameCallbackRenderPermission(CWinSystemWayland& system, bool ready,
                                                 uint64_t generation)
  {
    return system.RecordRenderFrameCallbackPermission(ready, generation);
  }

  static bool ConsumeFrameCallbackRenderPermission(CWinSystemWayland& system, bool& ready,
                                                  uint64_t& generation)
  {
    return system.ConsumeRenderFrameCallbackPermission(ready, generation);
  }

  static void SeedOwnerFeedbackForTesting(CWinSystemWayland& system,
                                          uint64_t identity,
                                          PresentationSurfaceIdentity surface,
                                          bool terminal = false)
  {
    std::unique_lock lock(system.m_surfaceSubmissionsMutex);
    auto& submission = system.m_surfaceSubmissions.emplace_back(
        identity, timespec{}, wayland::presentation_feedback_t{}, surface);
    submission.nativePresentationFeedbackTerminal = terminal;
  }

  static bool AssociateOwnerFeedbackForTesting(CWinSystemWayland& system,
                                               uint64_t identity,
                                               uint64_t authority)
  {
    return system.AssociateNativePresentationFeedback(identity, authority, 0);
  }

  static bool CompleteOwnerFeedbackForTesting(CWinSystemWayland& system,
                                              uint64_t identity,
                                              PresentationSurfaceIdentity surface)
  {
    std::unique_lock lock(system.m_surfaceSubmissionsMutex);
    const auto submission = std::find_if(
        system.m_surfaceSubmissions.begin(), system.m_surfaceSubmissions.end(),
        [identity, surface](const auto& candidate) {
          return candidate.feedbackId == identity &&
                 candidate.surfaceIdentityAtSubmission == surface;
        });
    if (submission == system.m_surfaceSubmissions.end() ||
        !submission->nativePresentationAuthorityBound ||
        submission->nativePresentationFeedbackTerminal)
      return false;
    submission->nativePresentationFeedbackTerminal = true;
    return true;
  }

  static bool HasOnlyOutstandingOrdinaryFeedbackForTesting(
      CWinSystemWayland& system, uint64_t identity, PresentationSurfaceIdentity surface)
  {
    return system.HasOnlyOutstandingOrdinaryPresentationFeedback(identity, surface);
  }

  static void SeedOwnerFrameCallbackForTesting(CWinSystemWayland& system,
                                               wayland::callback_t callback,
                                               uint64_t generation = 47)
  {
    system.m_frameCallback = std::move(callback);
    system.m_frameCallbackGeneration.store(generation, std::memory_order_relaxed);
    system.m_frameCallbackOutstandingSinceNs.store(1, std::memory_order_release);
    system.m_frameCallbackEvent.Reset();
  }

  static void PublishOwnerFrameCallbackCompletionForTesting(CWinSystemWayland& system,
                                                           bool signalEvent)
  {
    system.m_frameCallbackOutstandingSinceNs.store(0, std::memory_order_release);
    if (signalEvent)
      system.m_frameCallbackEvent.Set();
  }

  static bool ReconcileCompletedOwnerFrameCallbackForTesting(CWinSystemWayland& system)
  {
    return system.ReconcileCompletedOwnerFrameCallback();
  }

  static bool ReconcileSteadyStateOwnerFrameCallbackForTesting(
      CWinSystemWaylandVulkan& system)
  {
    auto* const runtime = system.RuntimeBundle();
    const auto targets = system.GetPresentationTargetAuthority().Snapshot();
    return runtime && targets.active &&
           system.ReconcileSteadyStateOwnerFrameCallback(*runtime, *targets.active);
  }

  static bool HasOwnerFrameCallbackForTesting(const CWinSystemWayland& system)
  {
    return system.HasFrameCallbackTraceRequest();
  }

  static void InvalidateFrameCallback(CWinSystemWayland& system)
  {
    system.InvalidateFrameCallback(2);
  }

  static void SetVideoProducerRequestForTesting(
      CWinSystemWaylandVulkan& system,
      KODI::RENDERING::VULKAN::VulkanLibplaceboProducerBundleRequest request)
  {
    system.m_videoProducerRequestForTesting = std::move(request);
  }

  static bool RuntimeRecipeHasOutputTransitionCorrelation(
      const CWinSystemWaylandVulkan& system)
  {
    return system.m_runtimeRecipe.outputTransitionCorrelation.has_value();
  }

  static bool RuntimeRecipeHasVideoRequest(const CWinSystemWaylandVulkan& system)
  {
    return system.m_runtimeRecipe.videoRequest.has_value();
  }

  static bool RuntimeRecipeUpdatePending(const CWinSystemWaylandVulkan& system)
  {
    return system.m_runtimeRecipeUpdatePending;
  }

  static void SetRuntimeRecipeUpdatePendingForTesting(CWinSystemWaylandVulkan& system,
                                                     bool pending)
  {
    system.m_runtimeRecipeUpdatePending = pending;
  }

  static KODI::RENDERING::VULKAN::TEST::VulkanRuntimeGenerationControllerTestAccess::RecipeIdentity
  RuntimeControllerRecipeIdentity(const CWinSystemWaylandVulkan& system)
  {
    return system.m_runtimeController
               ? KODI::RENDERING::VULKAN::TEST::
                     VulkanRuntimeGenerationControllerTestAccess::CurrentRecipeIdentity(
                         *system.m_runtimeController)
               : KODI::RENDERING::VULKAN::TEST::VulkanRuntimeGenerationControllerTestAccess::
                     RecipeIdentity{};
  }

  // Isolate a synthetic future (or already due) selection latch from the remainder
  // of the joined runtime regression. The real output, ticket, producer and target
  // are untouched. Use a generous synthetic refresh period to avoid wall-clock
  // jitter between assertions in the headless fixture.
  static bool WithSelectedReleaseLatchForTesting(CWinSystemWaylandVulkan& system,
                                                const ::VideoPictureIdentity& source,
                                                bool future,
                                                const std::function<void()>& check)
  {
    if (system.m_ownerPresentationRelease || system.m_ownerPendingOutputRelease)
      return false;
    const auto oldTiming = system.ReadPresentationTiming();
    timespec now{};
    if (clock_gettime(static_cast<clockid_t>(oldTiming.clockId), &now) != 0)
      return false;
    const int64_t nowNs = static_cast<int64_t>(now.tv_sec) * 1'000'000'000 + now.tv_nsec;
    constexpr int64_t refreshNs = 100'000'000;
    auto timing = oldTiming;
    timing.sample = {nowNs, refreshNs};
    const auto oldLatch = system.m_latchWindowTarget;
    const auto oldDeadline = system.m_latchWindowReleaseDeadline;
    const auto oldDefer = system.m_idlePresentReleaseMayDeferQueueReplenishment;
    const auto oldPreparationNs = system.m_selectionPreparationNs.load();
    {
      std::lock_guard lock(system.m_presentationTimingMutex);
      system.m_presentationTiming = timing;
    }
    system.m_latchWindowTarget = CWinSystemWaylandVulkan::LatchWindowTarget{
        source, nowNs + (future ? 2 * refreshNs : 0), false, 0, nowNs};
    check();
    system.m_ownerPresentationRelease.reset();
    system.m_latchWindowTarget = oldLatch;
    system.m_latchWindowReleaseDeadline = oldDeadline;
    system.m_idlePresentReleaseMayDeferQueueReplenishment = oldDefer;
    system.m_selectionPreparationNs.store(oldPreparationNs);
    {
      std::lock_guard lock(system.m_presentationTimingMutex);
      system.m_presentationTiming = oldTiming;
    }
    return true;
  }

  // Diagnostic only: sample existing owner predicates without progressing execution.
  static std::string SelectedPqContinuationBlockers(CWinSystemWaylandVulkan& system,
                                                    const ::VideoPictureIdentity& source)
  {
    using namespace KODI::RENDERING::VULKAN;
    std::string result;
    const auto note = [&result](const auto& blocked, const char* name) {
      if (blocked)
      {
        if (!result.empty())
          result += ",";
        result += name;
      }
    };
    const char* steadyBlocker = "unspecified";
    const bool steady = system.CanUseSteadyStateGuiRuntime(&steadyBlocker);
    note(!steady, steadyBlocker);
    note(system.IsFrameOpen(), "frame_open");
    note(!system.m_renderManager, "manager_missing");
    note(GetVulkanVideoDiagnosticMode() != VulkanVideoDiagnosticMode::NORMAL, "diagnostic_mode");
    note(system.m_pendingVideoGraphDetach, "detach");
    note(system.m_runtimeRecipeUpdatePending, "recipe_update");
    note(system.m_pendingArmedCandidateOwnerWake, "candidate_wake");
    note(system.HasPendingOutputTransition(), "output_transition");
    note(system.HasPendingOwnerRuntimeRequests(), "owner_requests");
    note(system.HasFrameCallbackTraceRequest(), "callback_trace");
    if (system.m_runtimeController)
    {
      note(system.m_runtimeController->NeedsTerminalVideoActivationProgress(), "terminal_activation");
      note(system.m_runtimeController->HasRetainedPredecessorAwaitingRetirement(), "predecessor");
      note(system.m_runtimeController->HasPendingPqVideoGuiGeometrySupersession(), "geometry_supersession");
    }
    note(system.IsOwnerPresentationReleaseCurrent(), "presentation_release");
    note(system.IsOwnerPendingOutputReleaseCurrent(), "pending_output_release");
    note(system.OutstandingNativePresentationFeedbackCount() != 0, "feedback");
    note(!system.CheckRuntimeOwnerThread(), "owner_thread");
    note(!system.GetGfxContext().IsFullScreenVideo(), "not_fullscreen");
    note(!system.CanServiceSteadyStateOwnerRuntime(), "steady_runtime");
    note(system.m_latchWindowTarget && !system.m_latchWindowTarget->submitted &&
             system.m_latchWindowTarget->source != source, "latch_source");
    auto* runtime = system.RuntimeBundle();
    const auto surface = system.GetPresentationSurfaceIdentity();
    note(!surface, "surface_missing");
    note(surface && system.HasOpenVulkanSdrReservation(*surface), "sdr_reservation");
    note(!runtime, "runtime_missing");
    if (runtime)
    {
      note(!system.CanContinueQueuedVideoPreparationOnPq(*runtime), "pq_chain");
      note(!runtime->WaylandTarget() || !runtime->WaylandTarget()->Target().IsReady(), "native_target");
      if (const auto* graph = runtime->PqPresentationGraph())
      {
        note(static_cast<bool>(graph->ReadyOutput()), "presenter_ready_output");
        note(static_cast<bool>(graph->ActivePermit()), "presenter_permit");
        note(graph->IsWaitingForPresentRelease(), "presenter_release");
        note(graph->IsPending(), "presenter_pending");
        note(graph->HasPendingAcquire(), "presenter_acquire");
      }
    }
    return result.empty() ? "none" : result;
  }

  static bool RuntimeCandidateCanStageBesideActive(const CWinSystemWaylandVulkan& system)
  {
    return system.m_runtimeController &&
           KODI::RENDERING::VULKAN::TEST::
               VulkanRuntimeGenerationControllerTestAccess::CanStageBesideActive(
                   *system.m_runtimeController);
  }

  static OutputActivationDiagnosticSnapshot OutputActivationDiagnostics(
      const CWinSystemWaylandVulkan& system)
  {
    return system.m_lastOutputActivationDiagnostic;
  }

  static const std::string& LastVideoGeometryResolutionDiagnostic(
      const CWinSystemWaylandVulkan& system)
  {
    return system.m_lastVideoGeometryResolutionDiagnostic;
  }

  static const char* PhysicalPromotionRejection(const CWinSystemWaylandVulkan& system)
  {
    return system.m_lastPhysicalPromotionRejection;
  }

  static void MarkPhysicalPromotionNotEnteredForTesting(CWinSystemWaylandVulkan& system)
  {
    system.m_lastPhysicalPromotionRejection = "NOT_ENTERED";
  }

  static void ConfigureJoinedOutputRequestTest(
      CWinSystemWaylandVulkan& system,
      const KODI::RENDERING::VULKAN::VulkanNativeRuntimeSnapshot& snapshot,
      KODI::RENDERING::VULKAN::VulkanNativeRuntimeApis nativeApis,
      std::function<std::shared_ptr<CWaylandCandidateImageDescriptionOwner>(
          KODI::VIDEO::OutputOwnerInstanceIdentity,
          uint64_t,
          KODI::VIDEO::OutputPolicyGenerationIdentity,
          KODI::VIDEO::OutputImageDescriptionContract,
          PresentationSurfaceIdentity,
          PresentationDrawableGeneration)> prepareDescription,
      std::function<void(
          KODI::RENDERING::VULKAN::VulkanRuntimeBundle::OutputRealizationInput&)> configureOutputApis)
  {
    system.m_nativeRuntimeSnapshotForTesting = snapshot;
    system.m_nativeRuntimeApisForTesting = std::move(nativeApis);
    system.m_prepareCandidateImageDescriptionForTesting = std::move(prepareDescription);
    system.m_configureOutputApisForTesting = std::move(configureOutputApis);
    system.m_imageDescriptionPlatformAvailableForTesting = true;
    system.m_beginBaseRenderForTesting = true;
  }

  static void SeedPresentationGeometryForTesting(
      CWinSystemWaylandVulkan& system,
      PresentationSurfaceIdentity surface,
      const PresentationGeometry& geometry)
  {
    system.m_presentationSurfaceIdentity = surface;
    system.m_presentationGeometry = geometry;
    system.m_surfaceSize = geometry.logicalSurfaceExtent;
    system.m_bufferSize = geometry.drawableExtent;
    system.m_configuredSize = geometry.configuredExtent;
    system.m_scale = geometry.scale;
    system.m_nextPresentationGeneration = geometry.generation ? geometry.generation->value : 0;
    system.m_nextPresentationDrawableGeneration =
        geometry.drawableGeneration ? geometry.drawableGeneration->value : 0;
    system.m_shellSurfaceState.set(IShellSurface::STATE_FULLSCREEN);
  }

  static void UpdateSizeVariablesForTesting(CWinSystemWaylandVulkan& system,
                                            CSizeInt size,
                                            double scale,
                                            bool sizeIncludesDecoration)
  {
    static_cast<void>(system.UpdateSizeVariables(size, scale, system.m_shellSurfaceState,
                                                 sizeIncludesDecoration));
  }

  static KODI::VIDEO::PresentationTargetCoordinatorResult
  PublishGuiPresentationTargetForTesting(
      CWinSystemWaylandVulkan& system,
      const std::optional<PresentationSurfaceIdentity>& surface,
      const std::optional<PresentationDrawableGeneration>& drawable,
      bool successorRequired)
  {
    return system.PublishGuiPresentationTarget(surface, drawable, successorRequired);
  }

  static void SetCurrentNativeSdrVideoPreparationRequestForTesting(
      CWinSystemWaylandVulkan& system,
      std::optional<KODI::VIDEO::VideoOutputPreparationRequest> request)
  {
    system.m_currentNativeSdrVideoPreparationRequest = std::move(request);
  }

  static void ClearPendingVideoOutputPreparationForTesting(CWinSystemWaylandVulkan& system)
  {
    std::lock_guard lock(system.m_videoOutputPreparationMutex);
    system.m_pendingVideoOutputPreparation.reset();
  }

  static void PublishCurrentVideoFrameForTesting(CWinSystemWaylandVulkan& system)
  {
    system.PublishCurrentVideoFrame();
  }

  static void ReconcileCompletedCandidateOutputForTesting(CWinSystemWaylandVulkan& system)
  {
    system.ReconcileCompletedCandidateOutput();
  }

  static void ProgressRuntimeStateBeforeRenderForTesting(CWinSystemWaylandVulkan& system)
  {
    system.ProgressRuntimeStateBeforeRender();
  }

  static void DrainRuntimeWaylandStateForTesting(CWinSystemWaylandVulkan& system)
  {
    system.ProcessRuntimeWaylandState();
  }

  static void UpdateNativeRuntimeSnapshotForTesting(
      CWinSystemWaylandVulkan& system,
      const KODI::RENDERING::VULKAN::VulkanNativeRuntimeSnapshot& snapshot)
  {
    system.m_nativeRuntimeSnapshotForTesting = snapshot;
    if (system.m_colorManager && snapshot.geometry.drawableGeneration)
      system.m_colorManager->UpdateSurfacePresentationTarget(
          snapshot.surfaceIdentity, *snapshot.geometry.drawableGeneration);
  }

  static void SetSurfaceFormatQueryForTesting(
      CWinSystemWaylandVulkan& system,
      PFN_vkGetPhysicalDeviceSurfaceFormatsKHR query)
  {
    if (system.m_nativeRuntimeApisForTesting)
      system.m_nativeRuntimeApisForTesting->surfaceFacts.getFormats = query;
  }

  static bool NativeSdrPreparationIsParkedForTesting(
      const CWinSystemWaylandVulkan& system)
  {
    return system.m_parkedNativeSdrVideoPreparation.has_value();
  }

  static void UseProductionBaseRenderForTesting(CWinSystemWaylandVulkan& system)
  {
    system.m_beginBaseRenderForTesting = false;
  }

  static void UseFakeBaseRenderForTesting(CWinSystemWaylandVulkan& system)
  {
    system.m_beginBaseRenderForTesting = true;
  }

  static bool UsesFakeBaseRenderForTesting(const CWinSystemWaylandVulkan& system)
  {
    return system.m_beginBaseRenderForTesting;
  }

  static bool MarkFirstPresentationSubmitted(CWinSystemWaylandVulkan& system,
                                            uint64_t feedbackId,
                                            uint64_t feedbackProvenanceIdentity)
  {
    return system.m_runtimeController &&
           system.m_runtimeController->MarkFirstPresentationSubmitted(
               feedbackId, feedbackProvenanceIdentity);
  }

  static bool SetRuntimeRecipe(CWinSystemWaylandVulkan& system,
                               KODI::RENDERING::VULKAN::VulkanNativeRuntimeRecipe recipe)
  {
    system.m_runtimeRecipe = std::move(recipe);
    return system.m_runtimeController &&
           system.m_runtimeController->SetRecipe(system.m_runtimeRecipe);
  }

  static bool TryControllerRecipeForTesting(
      CWinSystemWaylandVulkan& system,
      const KODI::RENDERING::VULKAN::VulkanNativeRuntimeRecipe& recipe)
  {
    return system.m_runtimeController && system.m_runtimeController->SetRecipe(recipe);
  }

  static void SetCandidateImageDescriptionAuthorityForTesting(
      CWinSystemWaylandVulkan& system,
      WaylandCandidateImageDescriptionAuthoritySnapshot authority)
  {
    system.m_candidateImageDescriptionAuthorityForTesting = std::move(authority);
  }

  static std::optional<KODI::WINDOWING::RuntimeOutputRequest> PendingRuntimeOutputRequest(
      CWinSystemWaylandVulkan& system)
  {
    std::lock_guard lock(system.m_runtimeOutputRequestMutex);
    return system.m_pendingRuntimeOutputRequest;
  }

  static std::array<uint64_t, 3> AbandonedVideoPreparationTarget(
      const CWinSystemWaylandVulkan& system)
  {
    if (!system.m_abandonedVideoPreparationTarget)
      return {};
    const auto& target = *system.m_abandonedVideoPreparationTarget;
    const bool cancellable =
        system.m_runtimeController &&
        system.m_runtimeController->CanCancelPreparingPresentationTarget(target.generation,
                                                                          target.identity);
    return {target.generation.value, target.identity.surface.generation,
            static_cast<uint64_t>(cancellable)};
  }

  static std::optional<KODI::WINDOWING::RuntimeContentRequirementPublication>
  PendingRuntimeContentRequirement(CWinSystemWaylandVulkan& system)
  {
    std::lock_guard lock(system.m_runtimeContentRequirementMutex);
    return system.m_pendingRuntimeContentRequirement;
  }

  static void SetFirstPresentationPlatformHooksForTesting(
      CWinSystemWaylandVulkan& system,
      std::function<uint64_t(bool, bool)> prepareFramePresentation,
      std::function<bool(uint64_t, uint64_t)> associatePresentationFeedback,
      std::function<bool(uint64_t, uint64_t)> cancelPresentationFeedback,
      std::function<bool(const WaylandCandidateImageDescriptionIdentity&)>
          setCandidateAttachmentAuthority,
      std::function<bool(const WaylandCandidateImageDescriptionIdentity&)>
          clearCandidateAttachmentAuthority)
  {
    system.m_prepareFramePresentationForTesting = std::move(prepareFramePresentation);
    // These joined tests mock native presentation and do not own a Wayland callback proxy.
    // Model the shared gate as ready unless a test explicitly installs a pending callback.
    system.m_prepareFrameCallbackForTesting = [](uint64_t& completedGeneration) {
      completedGeneration = 0;
      return true;
    };
    system.m_associatePresentationFeedbackForTesting =
        std::move(associatePresentationFeedback);
    system.m_cancelPresentationFeedbackForTesting =
        std::move(cancelPresentationFeedback);
    system.m_setCandidatePqAttachmentAuthorityForTesting =
        std::move(setCandidateAttachmentAuthority);
    system.m_clearCandidatePqAttachmentAuthorityForTesting =
        std::move(clearCandidateAttachmentAuthority);
  }

  static void SetCandidateAttachmentReplacementForTesting(
      CWinSystemWaylandVulkan& system,
      std::function<bool(const WaylandCandidateImageDescriptionIdentity&,
                         const WaylandCandidateImageDescriptionIdentity&)> replace)
  {
    system.m_replaceCandidatePqAttachmentAuthorityForTesting = std::move(replace);
  }

  // Change only protocol feedback hooks. Keep the existing frame-callback,
  // first-candidate attachment and uncommitted-request cancellation seams.
  static void SetOrdinaryPresentationFeedbackHooksForTesting(
      CWinSystemWaylandVulkan& system,
      std::function<uint64_t(bool, bool)> prepareFeedback,
      std::function<bool(uint64_t, uint64_t)> associateFeedback,
      std::function<bool(uint64_t, uint64_t)> cancelFeedback)
  {
    system.m_prepareFramePresentationForTesting = std::move(prepareFeedback);
    system.m_associatePresentationFeedbackForTesting = std::move(associateFeedback);
    system.m_cancelPresentationFeedbackForTesting = std::move(cancelFeedback);
  }

  //! Models the runtime-owned unset_image_description() marshal for an SDR successor.
  static void SetRuntimeSurfaceDescriptionUnsetForTesting(
      CWinSystemWaylandVulkan& system,
      std::function<bool(PresentationSurfaceIdentity, PresentationDrawableGeneration)> unset)
  {
    system.m_unsetRuntimeSurfaceDescriptionForTesting = std::move(unset);
    system.m_prepareRuntimeUnsetFeedbackForTesting = [&system](
        const WaylandSdrPresentationBinding& binding, uint64_t authority) {
      if (!binding.IsValid() || binding.settlementOwner !=
              WaylandSdrPresentationSettlementOwner::RUNTIME_DESCRIPTION_UNSET)
        return false;
      // The native-feedback hook has already admitted this request. Model the real
      // protocol submission record, then let production AssociateVulkanSdrPresentationFeedback
      // bind it. Do not manufacture the settlement witness at feedback delivery.
      std::unique_lock lock(system.m_surfaceSubmissionsMutex);
      auto existing = std::find_if(system.m_surfaceSubmissions.begin(),
                                  system.m_surfaceSubmissions.end(),
                                  [&binding](const auto& submission) {
                                    return submission.feedbackId == binding.feedbackId;
                                  });
      if (existing != system.m_surfaceSubmissions.end())
        return existing->surfaceIdentityAtSubmission == binding.surface &&
               existing->nativePresentationAuthorityBound &&
               existing->nativePresentationAuthorityIdentity == authority &&
               !existing->nativePresentationFeedbackTerminal && !existing->sdrPresentationBinding;
      auto& submission = system.m_surfaceSubmissions.emplace_back(
          binding.feedbackId, timespec{}, wayland::presentation_feedback_t{}, binding.surface);
      submission.nativePresentationAuthorityBound = true;
      submission.nativePresentationAuthorityIdentity = authority;
      return true;
    };
  }

  static std::optional<WaylandSdrPresentationBinding> RuntimeUnsetFeedbackBindingForTesting(
      CWinSystemWaylandVulkan& system, uint64_t feedbackId)
  {
    std::unique_lock lock(system.m_surfaceSubmissionsMutex);
    for (const auto& submission : system.m_surfaceSubmissions)
      if (submission.feedbackId == feedbackId && submission.sdrPresentationBinding &&
          submission.sdrPresentationBinding->settlementOwner ==
              WaylandSdrPresentationSettlementOwner::RUNTIME_DESCRIPTION_UNSET)
        return submission.sdrPresentationBinding;
    return std::nullopt;
  }

  static void SetApplicationCandidateWakeForTesting(
      CWinSystemWaylandVulkan& system, std::function<void(uint64_t)> wake)
  {
    system.m_applicationCandidateWakeForTesting = std::move(wake);
  }

  static void NotifyApplicationCandidateWakeForTesting(CWinSystemWaylandVulkan& system,
                                                        uint64_t transitionGeneration)
  {
    if (system.m_applicationCandidateWakeForTesting)
      system.m_applicationCandidateWakeForTesting(transitionGeneration);
  }

  static void SetFrameCallbackGateForTesting(CWinSystemWaylandVulkan& system,
                                             std::function<bool(uint64_t&)> gate)
  {
    system.m_prepareFrameCallbackForTesting = std::move(gate);
  }

  static void SetFrameCallbackIdentityArmForTesting(
      CWinSystemWaylandVulkan& system, std::function<uint64_t()> arm)
  {
    system.m_armFrameCallbackIdentityForTesting = std::move(arm);
  }

  static bool HasSubmittedFrameCallbackFeedbackForTesting(
      const CWinSystemWaylandVulkan& system, uint64_t callbackIdentity, uint64_t feedbackIdentity,
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket)
  {
    return system.m_submittedCallbackFeedback &&
           system.m_submittedCallbackFeedback->callbackIdentity == callbackIdentity &&
           system.m_submittedCallbackFeedback->feedbackIdentity == feedbackIdentity &&
           system.m_submittedCallbackFeedback->ticket == ticket;
  }

  static bool HasCallbackIndependentFirstPresentationPermitForTesting(
      const CWinSystemWaylandVulkan& system)
  {
    return system.m_callbackIndependentFirstPresentationPermit.has_value();
  }

  static std::optional<KODI::VIDEO::PresentationTargetInstance>
  FrameCallbackPacingTargetForTesting(const CWinSystemWaylandVulkan& system)
  {
    return system.m_frameCallbackPacingTargetIdentity;
  }

  static void SetFrameCallbackPacingTargetForTesting(
      CWinSystemWaylandVulkan& system,
      std::optional<KODI::VIDEO::PresentationTargetInstance> target)
  {
    system.m_frameCallbackPacingTargetIdentity = std::move(target);
  }

  static std::optional<std::array<uint64_t, 12>>
  LastArmedCandidateProgressFactsForTesting(const CWinSystemWaylandVulkan& system)
  {
    return system.m_lastArmedCandidateProgressFacts;
  }

  static bool HasPendingArmedCandidateWakeForTesting(const CWinSystemWaylandVulkan& system)
  {
    return system.m_pendingArmedCandidateOwnerWake.has_value();
  }

  static bool LastCallbackIndependentFirstPresentationValidationForTesting(
      const CWinSystemWaylandVulkan& system)
  {
    return system.m_lastCallbackIndependentFirstPresentationValidation;
  }

  static std::optional<std::array<uint64_t, 12>>
  LastCallbackIndependentPresenterFactsForTesting(const CWinSystemWaylandVulkan& system)
  {
    return system.m_lastCallbackIndependentPresenterFacts;
  }

  static std::optional<std::array<uint64_t, 16>>
  LastFirstCandidatePqReadinessFactsForTesting(const CWinSystemWaylandVulkan& system)
  {
    return system.m_lastFirstCandidatePqReadinessFacts;
  }

  static bool HasMainSurfaceCommitForTesting(const CWinSystemWaylandVulkan& system)
  {
    return static_cast<bool>(system.m_commitMainSurfaceForTesting);
  }

  static void SetMainSurfaceCommitForTesting(CWinSystemWaylandVulkan& system,
                                             std::function<void()> commit)
  {
    system.m_commitMainSurfaceForTesting = std::move(commit);
  }

  static void SetWsiAcquireRetryHooksForTesting(
      CWinSystemWaylandVulkan& system,
      std::function<uint64_t(bool, bool)> prepareFeedback,
      std::function<bool(uint64_t, uint64_t)> associateFeedback,
      std::function<bool(uint64_t)> cancelUncommittedFeedback,
      std::function<void()> armCallback,
      std::function<void()> cancelCallback)
  {
    system.m_prepareFramePresentationForTesting = std::move(prepareFeedback);
    system.m_associatePresentationFeedbackForTesting = std::move(associateFeedback);
    system.m_cancelUncommittedPresentationFeedbackForTesting =
        std::move(cancelUncommittedFeedback);
    system.m_armFrameCallbackForTesting = std::move(armCallback);
    system.m_cancelFrameCallbackForTesting = std::move(cancelCallback);
  }

  static void SetOutputAuthorizationHandoffForTesting(
      CWinSystemWaylandVulkan& system,
      std::function<KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus(
          const KODI::VIDEO::CurrentOutputAuthorizationCommand&)> handoff)
  {
    system.m_submitOutputAuthorizationCommandForTesting = std::move(handoff);
  }

  static void SetGuiCompositePreparationForTesting(
      CWinSystemWaylandVulkan& system,
      std::function<bool(const KODI::VIDEO::GuiCompositePreparationRequest&,
                         KODI::VIDEO::GuiCompositeResourceIdentity)> prepare,
      std::function<std::optional<KODI::VIDEO::GuiCompositeParticipantSnapshot>()> snapshot)
  {
    system.m_prepareGuiCompositeForTesting = std::move(prepare);
    system.m_guiCompositeSnapshotForTesting = std::move(snapshot);
  }

  static void SetGuiCompositeSnapshotObserverForTesting(
      CWinSystemWaylandVulkan& system,
      std::function<std::optional<KODI::VIDEO::GuiCompositeParticipantSnapshot>()> snapshot)
  {
    system.m_guiCompositeSnapshotForTesting = std::move(snapshot);
  }

  static void SetGuiCompositeResourceTerminalForTesting(
      CWinSystemWaylandVulkan& system,
      std::function<bool(const KODI::VIDEO::GuiCompositeResourceIdentity&)> isTerminal)
  {
    system.m_guiCompositeResourceTerminalForTesting = std::move(isTerminal);
  }

  static void SetGuiCompositeRetirementCoordinatorForTesting(
      CWinSystemWaylandVulkan& system,
      std::shared_ptr<CWaylandActiveOutputTransactionCoordinator> coordinator)
  {
    system.m_guiCompositeSnapshotForTesting = [coordinator]
    { return coordinator->GetGuiParticipantSnapshot(); };
    system.m_guiCompositeResourceTerminalForTesting =
        [coordinator](const KODI::VIDEO::GuiCompositeResourceIdentity& resource)
    { return coordinator->IsGuiResourceTerminal(resource); };
  }

  static bool IsGuiCompositeResourceTerminal(
      const CWinSystemWaylandVulkan& system,
      const KODI::VIDEO::GuiCompositeResourceIdentity& resource)
  {
    return system.IsGuiCompositeResourceTerminal(resource);
  }

  static std::optional<KODI::RENDERING::VULKAN::VulkanRuntimeStagedOutputRequestObservation>
  StagedOutputRequestObservation(const CWinSystemWaylandVulkan& system)
  {
    return system.m_runtimeController
               ? system.m_runtimeController->StagedOutputRequestObservation()
               : std::nullopt;
  }

  static std::optional<KODI::RENDERING::VULKAN::VulkanRuntimeStagedOutputRequestObservation>
  CandidateOutputRequestObservation(const CWinSystemWaylandVulkan& system)
  {
    return system.m_runtimeController
               ? system.m_runtimeController->CandidateOutputRequestObservation()
               : std::nullopt;
  }

  static std::optional<KODI::RENDERING::VULKAN::VulkanRuntimeStagedPreparationObservation>
  StagedPreparationObservation(const CWinSystemWaylandVulkan& system)
  {
    return system.m_runtimeController
               ? system.m_runtimeController->StagedPreparationObservation()
               : std::nullopt;
  }

  static const KODI::RENDERING::VULKAN::VulkanRuntimeBundle* StagedCandidate(
      const CWinSystemWaylandVulkan& system)
  {
    return system.m_runtimeController ? system.m_runtimeController->StagedExecutionRuntime()
                                     : nullptr;
  }

  static uint64_t StagedExecutionOutstandingLeases(const CWinSystemWaylandVulkan& system)
  {
    return system.m_runtimeController
               ? KODI::RENDERING::VULKAN::TEST::
                     VulkanRuntimeGenerationControllerTestAccess::
                         StagedExecutionOutstandingLeases(*system.m_runtimeController)
               : 0;
  }

  static bool CanPrepareDesiredRecipeBesideCurrentRuntime(CWinSystemWaylandVulkan& system)
  {
    if (!system.m_runtimeController)
      return false;
    auto* const active = system.m_runtimeController->CurrentExecutionRuntime();
    const auto snapshot = system.AcquireSnapshot();
    return active && snapshot && system.CanPrepareSuccessorWhileActive(
                                     *active, system.m_runtimeRecipe, *snapshot);
  }

  static bool HasRetainedPredecessor(const CWinSystemWaylandVulkan& system)
  {
    return system.m_runtimeController &&
           KODI::RENDERING::VULKAN::TEST::VulkanRuntimeGenerationControllerTestAccess::
               RetainedPredecessorRuntime(*system.m_runtimeController) != nullptr;
  }

  static std::array<uint64_t, 13> RetainedPredecessorOwnership(
      const CWinSystemWaylandVulkan& system)
  {
    return system.m_runtimeController
               ? KODI::RENDERING::VULKAN::TEST::
                     VulkanRuntimeGenerationControllerTestAccess::RetainedPredecessorOwnership(
                         *system.m_runtimeController)
               : std::array<uint64_t, 13>{};
  }

  static std::vector<std::array<uint64_t, 6>> RetainedPredecessorBindings(
      const CWinSystemWaylandVulkan& system)
  {
    std::vector<std::array<uint64_t, 6>> result;
    if (!system.m_runtimeController)
      return result;
    const auto* const runtime = KODI::RENDERING::VULKAN::TEST::
        VulkanRuntimeGenerationControllerTestAccess::RetainedPredecessorRuntime(
            *system.m_runtimeController);
    if (!runtime)
      return result;
    const auto bindings = runtime->OutputTransitionProvenance()
                              ? system.GetVideoOutputTransitionService().OwnerBindingsFor(
                                    *runtime->OutputTransitionProvenance())
                              : system.GetVideoOutputTransitionService().OwnerBindingsForRuntimeOwner(
                                    runtime->OwnerInstanceIdentity());
    for (const auto& binding : bindings)
      result.push_back(std::array<uint64_t, 6>{
          static_cast<uint64_t>(binding.kind),
          static_cast<uint64_t>(binding.lifecycle),
          binding.requirement.token ? binding.requirement.token->generation : 0,
          binding.ownerInstanceIdentity ? binding.ownerInstanceIdentity->value : 0,
          binding.currentOwner.value,
          binding.ownerResourceGeneration.value_or(0)});
    return result;
  }

  static std::optional<KODI::VIDEO::GuiCompositeParticipantSnapshot>
  GuiCompositeParticipant(const CWinSystemWaylandVulkan& system)
  {
    return system.GetGuiCompositeParticipantSnapshot();
  }

  static std::optional<KODI::VIDEO::GuiCompositeParticipantSnapshot>
  PlatformGuiCompositeParticipant(const CWinSystemWaylandVulkan& system)
  {
    return system.CWinSystemWayland::GetGuiCompositeParticipantSnapshot();
  }

  static std::string LastSuccessorGateReason(const CWinSystemWaylandVulkan& system)
  {
    static constexpr const char* reasons[]{
        "WRONG_OWNER_THREAD", "RUNTIME_NOT_ACTIVE", "RUNTIME_NOT_ACCEPTING_WORK",
        "FOUNDATION_UNAVAILABLE", "DEVICE_UNAVAILABLE", "PRESENTATION_GRAPH_UNAVAILABLE",
        "WAYLAND_TARGET_NOT_READY", "SURFACE_DOMAIN_UNAVAILABLE", "REALIZATION_KEY_UNAVAILABLE",
        "ACTIVE_SURFACE_MISMATCH", "DESIRED_SURFACE_MISMATCH",
        "OUTPUT_TRANSITION_PENDING", "OUTPUT_TRANSITION_PENDING_NO_EXACT_OWNER",
        "OUTPUT_TRANSITION_PENDING_RECORD_MISSING",
        "OUTPUT_TRANSITION_PENDING_CORRELATION_MISSING",
        "OUTPUT_TRANSITION_PENDING_FOREIGN_CORRELATION",
        "OUTPUT_TRANSITION_PENDING_STATE_NOT_STAGEABLE",
        "OUTPUT_TRANSITION_PENDING_ACTIVATION_RESERVED",
        "OUTPUT_TRANSITION_PENDING_PRESENTATION_AUTHORITY_MISMATCH",
        "OUTPUT_TRANSITION_PENDING_PREPARATION_INTENT_INVALID",
        "OUTPUT_TRANSITION_PENDING_SOURCE_EXECUTION_NOT_CURRENT",
        "OUTPUT_TRANSITION_PENDING_TARGET_NOT_PREPARING",
        "OUTPUT_TRANSITION_PENDING_EXACT_CONTRACT_MISMATCH",
        "ACTIVE_TRANSITION_PROVENANCE_PRESENT",
        "NO_QUALIFIED_SUCCESSOR_ROUTE",
        "PHYSICAL_DEVICE_IDENTITY_MISMATCH", "ACTIVE_REALIZATION_STALE",
        "QUALIFIED_COEXISTENCE"};
    const auto& key = system.m_lastSuccessorGateDiagnostic;
    for (const char* reason : reasons)
    {
      const std::size_t length = std::char_traits<char>::length(reason);
      if (key.size() >= length &&
          std::equal(key.end() - static_cast<std::ptrdiff_t>(length), key.end(), reason,
                     [](uint64_t value, char expected) {
                       return value == static_cast<uint64_t>(expected);
                     }))
        return reason;
    }
    return {};
  }

  static std::vector<uint64_t> LastSuccessorGateDiagnosticKey(
      const CWinSystemWaylandVulkan& system)
  {
    return system.m_lastSuccessorGateDiagnostic;
  }

  static KODI::RENDERING::VULKAN::VulkanRuntimeBundle* CurrentExecutionRuntime(
      const CWinSystemWaylandVulkan& system)
  {
    return system.m_runtimeController ? system.m_runtimeController->CurrentExecutionRuntime()
                                      : nullptr;
  }

  static KODI::RENDERING::VULKAN::VulkanRuntimeBundle* ControllerCurrentRuntime(
      const CWinSystemWaylandVulkan& system)
  {
    return system.m_runtimeController
               ? KODI::RENDERING::VULKAN::TEST::
                     VulkanRuntimeGenerationControllerTestAccess::ControllerCurrentRuntime(
                         *system.m_runtimeController)
               : nullptr;
  }

  static bool HasActivationTransaction(const CWinSystemWaylandVulkan& system)
  {
    return system.m_runtimeController &&
           KODI::RENDERING::VULKAN::TEST::
               VulkanRuntimeGenerationControllerTestAccess::HasActivationTransaction(
                   *system.m_runtimeController);
  }

  static std::optional<
      KODI::RENDERING::VULKAN::VulkanRuntimeGenerationController::FirstPresentationAuthority>
  PendingFirstPresentationAuthority(const CWinSystemWaylandVulkan& system)
  {
    return system.m_runtimeController
               ? system.m_runtimeController->PendingFirstPresentationAuthority()
               : std::nullopt;
  }

  static bool IsPendingFirstPresentationAuthorityCurrent(
      const CWinSystemWaylandVulkan& system,
      const KODI::RENDERING::VULKAN::VulkanRuntimeGenerationController::FirstPresentationAuthority&
          authority)
  {
    return system.m_runtimeController &&
           system.m_runtimeController->IsPendingFirstPresentationAuthorityCurrent(authority);
  }

  static bool IsExactRetiredPredecessorProvenanceCurrent(
      const CWinSystemWaylandVulkan& system,
      const KODI::RENDERING::VULKAN::VulkanRuntimeGenerationController::FirstPresentationAuthority&
          authority)
  {
    return system.m_runtimeController &&
           system.m_runtimeController->IsExactRetiredPredecessorProvenanceCurrent(authority);
  }

  static bool IsFirstPresentationPending(const CWinSystemWaylandVulkan& system)
  {
    return system.m_runtimeController &&
           system.m_runtimeController->IsFirstPresentationPending();
  }

  static bool HasFirstPresentationBeenSubmitted(const CWinSystemWaylandVulkan& system)
  {
    return system.m_runtimeController &&
           system.m_runtimeController->HasFirstPresentationBeenSubmitted();
  }

  static KODI::RENDERING::VULKAN::VulkanRuntimeGenerationController::FirstPresentationAttemptState
  FirstPresentationAttemptStatus(const CWinSystemWaylandVulkan& system)
  {
    return system.m_runtimeController
               ? system.m_runtimeController->FirstPresentationAttemptStatus()
               : KODI::RENDERING::VULKAN::VulkanRuntimeGenerationController::
                     FirstPresentationAttemptState::READY;
  }

  static bool FirstPresentationPromotionConsumed(const CWinSystemWaylandVulkan& system)
  {
    return system.m_runtimeController &&
           system.m_runtimeController->FirstPresentationPromotionConsumed();
  }

  static void DeliverNativePresentationFeedback(
      CWinSystemWaylandVulkan& system,
      const CWinSystemWayland::NativePresentationFeedback& feedback)
  {
    auto delivered = feedback;
    if (system.m_prepareRuntimeUnsetFeedbackForTesting)
    {
      std::unique_lock lock(system.m_surfaceSubmissionsMutex);
      const auto submission = std::find_if(
          system.m_surfaceSubmissions.begin(), system.m_surfaceSubmissions.end(),
          [&feedback](const auto& candidate) {
            return candidate.feedbackId == feedback.feedbackId &&
                   candidate.nativePresentationAuthorityBound &&
                   candidate.nativePresentationAuthorityIdentity == feedback.authorityIdentity &&
                   !candidate.nativePresentationFeedbackTerminal &&
                   candidate.sdrPresentationBinding &&
                   candidate.sdrPresentationBinding->settlementOwner ==
                       WaylandSdrPresentationSettlementOwner::RUNTIME_DESCRIPTION_UNSET &&
                   (!feedback.surfaceIdentityAtSubmission.IsValid() ||
                    feedback.surfaceIdentityAtSubmission == candidate.surfaceIdentityAtSubmission) &&
                   (!feedback.sdrPresentationBinding ||
                    feedback.sdrPresentationBinding == candidate.sdrPresentationBinding);
          });
      if (submission != system.m_surfaceSubmissions.end())
      {
        delivered.surfaceIdentityAtSubmission = submission->surfaceIdentityAtSubmission;
        delivered.sdrPresentationBinding = submission->sdrPresentationBinding;
        system.m_surfaceSubmissions.erase(submission);
      }
    }
    system.HandleNativePresentationFeedback(delivered);
  }

  static void SetFeedbackContinuationInboxForTesting(
      CWinSystemWaylandVulkan& system,
      std::deque<CWinSystemWayland::NativePresentationFeedback> feedbacks)
  {
    std::lock_guard lock(system.m_firstPresentationFeedbackMutex);
    system.m_pendingNativePresentationFeedback = std::move(feedbacks);
  }

  static bool HasExactOrdinaryPresentedFeedbackInboxForTesting(
      CWinSystemWaylandVulkan& system, uint64_t identity,
      KODI::WINDOWING::PresentationSurfaceIdentity surface)
  {
    return system.HasExactOrdinaryPresentedFeedbackInbox(identity, surface);
  }

  static size_t PendingNativePresentationFeedbackCount(
      CWinSystemWaylandVulkan& system)
  {
    std::lock_guard lock(system.m_firstPresentationFeedbackMutex);
    return system.m_pendingNativePresentationFeedback.size();
  }

  static void ConsumeNativePresentationFeedback(CWinSystemWaylandVulkan& system)
  {
    system.ConsumeNativePresentationFeedback();
  }

  static KODI::RENDERING::VULKAN::VulkanRuntimeBundle* RetainedPredecessorRuntime(
      CWinSystemWaylandVulkan& system)
  {
    return system.m_runtimeController
               ? KODI::RENDERING::VULKAN::TEST::
                     VulkanRuntimeGenerationControllerTestAccess::RetainedPredecessorRuntime(
                         *system.m_runtimeController)
               : nullptr;
  }

  static bool RenderManagerAttached(const CWinSystemWaylandVulkan& system)
  {
    return system.m_renderManager != nullptr;
  }

  static void ProgressPresentationTargetRetirement(CWinSystemWaylandVulkan& system)
  {
    system.ProgressPresentationTargetRetirement();
  }

  static KODI::RENDERING::VULKAN::VulkanRuntimeRetiredResourcesProgress
  ReapRetainedPredecessor(CWinSystemWaylandVulkan& system)
  {
    return system.m_runtimeController
               ? KODI::RENDERING::VULKAN::TEST::
                     VulkanRuntimeGenerationControllerTestAccess::ReapRetainedPredecessor(
                         *system.m_runtimeController)
               : KODI::RENDERING::VULKAN::VulkanRuntimeRetiredResourcesProgress::FAILED;
  }

  static uint64_t RetainedExecutionOutstandingLeases(
      const CWinSystemWaylandVulkan& system)
  {
    return system.m_runtimeController
               ? KODI::RENDERING::VULKAN::TEST::
                     VulkanRuntimeGenerationControllerTestAccess::
                         RetainedExecutionOutstandingLeases(*system.m_runtimeController)
               : 0;
  }

  static uint64_t ActiveExecutionOutstandingLeases(const CWinSystemWaylandVulkan& system)
  {
    return system.m_runtimeController
               ? KODI::RENDERING::VULKAN::TEST::
                     VulkanRuntimeGenerationControllerTestAccess::
                         ActiveExecutionOutstandingLeases(*system.m_runtimeController)
               : 0;
  }

  static uint64_t DiscardedGeometryRetirementOutstandingLeases(
      const CWinSystemWaylandVulkan& system)
  {
    return system.m_runtimeController
               ? KODI::RENDERING::VULKAN::TEST::
                     VulkanRuntimeGenerationControllerTestAccess::
                         DiscardedGeometryRetirementOutstandingLeases(
                             *system.m_runtimeController)
               : 0;
  }

  static bool HasDiscardedGeometryRetirement(const CWinSystemWaylandVulkan& system)
  {
    return system.m_runtimeController &&
           KODI::RENDERING::VULKAN::TEST::
               VulkanRuntimeGenerationControllerTestAccess::HasDiscardedGeometryRetirement(
                   *system.m_runtimeController);
  }

  static KODI::RENDERING::VULKAN::VulkanRuntimeOutstandingOwnership
  CurrentRuntimeOutstandingOwnership(const CWinSystemWaylandVulkan& system)
  {
    return system.m_runtimeController
               ? KODI::RENDERING::VULKAN::TEST::
                     VulkanRuntimeGenerationControllerTestAccess::
                         CurrentRuntimeOutstandingOwnership(*system.m_runtimeController)
               : KODI::RENDERING::VULKAN::VulkanRuntimeOutstandingOwnership{};
  }

  static KODI::RENDERING::VULKAN::VulkanRuntimeCommandObservation
  CurrentRuntimeCommandObservation(const CWinSystemWaylandVulkan& system)
  {
    return system.m_runtimeController
               ? KODI::RENDERING::VULKAN::TEST::
                     VulkanRuntimeGenerationControllerTestAccess::
                         CurrentRuntimeCommandObservation(*system.m_runtimeController)
               : KODI::RENDERING::VULKAN::VulkanRuntimeCommandObservation{};
  }

  static bool HasClaimedFirstPresentationAuthority(const CWinSystemWaylandVulkan& system)
  {
    return system.m_claimedFirstPresentationAuthority.has_value();
  }

  static std::optional<
      KODI::RENDERING::VULKAN::VulkanRuntimeGenerationController::FirstPresentationAuthority>
  ClaimedFirstPresentationAuthority(const CWinSystemWaylandVulkan& system)
  {
    return system.m_claimedFirstPresentationAuthority;
  }

  static std::optional<KODI::RENDERING::VULKAN::VulkanPqSurfaceActivationPhase>
  PqActivationPhase(const CWinSystemWaylandVulkan& system)
  {
    return system.m_pqSurfaceActivation.Phase();
  }

  static const KODI::RENDERING::VULKAN::VulkanPqSurfaceActivation& PqSurfaceActivation(
      const CWinSystemWaylandVulkan& system)
  {
    return system.m_pqSurfaceActivation;
  }

  static void ClearPqSurfaceDescriptionForTesting(CWinSystemWaylandVulkan& system)
  {
    system.m_pqSurfaceActivation = {};
  }

  static bool IsSteadyPqPresentationReady(
      CWinSystemWaylandVulkan& system,
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime)
  {
    return system.PreparePqSurfaceActivation(runtime, nullptr) ==
           CWinSystemWaylandVulkan::PqFrameReadiness::STEADY_STATE;
  }

  static uint16_t ObservePqReadinessForTesting(
      CWinSystemWaylandVulkan& system,
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime,
      const KODI::RENDERING::VULKAN::VulkanRuntimeGenerationController::
          FirstPresentationAuthority& authority)
  {
    return static_cast<uint16_t>(system.PreparePqSurfaceActivation(runtime, &authority));
  }

  static std::optional<
      KODI::RENDERING::VULKAN::VulkanRuntimeGenerationController::FirstPresentationOutcome>
  FirstPresentationOutcome(const CWinSystemWaylandVulkan& system)
  {
    return system.m_runtimeController
               ? system.m_runtimeController->PendingFirstPresentationOutcome()
               : std::nullopt;
  }

  static std::optional<
      KODI::RENDERING::VULKAN::VulkanRuntimeGenerationController::ActivationTransactionPhase>
  ActivationPhase(const CWinSystemWaylandVulkan& system)
  {
    return system.m_runtimeController ? system.m_runtimeController->ActivationPhase()
                                      : std::nullopt;
  }

  static KODI::RENDERING::VULKAN::TEST::
      VulkanRuntimeGenerationControllerTestAccess::ActivationTransactionDiagnostics
      ActivationTransactionState(const CWinSystemWaylandVulkan& system)
  {
    return system.m_runtimeController
               ? KODI::RENDERING::VULKAN::TEST::
                     VulkanRuntimeGenerationControllerTestAccess::ActivationTransactionState(
                         *system.m_runtimeController)
               : KODI::RENDERING::VULKAN::TEST::
                     VulkanRuntimeGenerationControllerTestAccess::
                         ActivationTransactionDiagnostics{};
  }

  static std::optional<KODI::RENDERING::VULKAN::VulkanRuntimeGenerationState::State>
  RuntimeControllerState(const CWinSystemWaylandVulkan& system)
  {
    return system.m_runtimeController
               ? std::optional{system.m_runtimeController->CurrentState()}
               : std::nullopt;
  }

  static uint64_t RuntimeControllerOutputRequestGeneration(
      const CWinSystemWaylandVulkan& system)
  {
    return system.m_runtimeController
               ? KODI::RENDERING::VULKAN::TEST::
                     VulkanRuntimeGenerationControllerTestAccess::RuntimeOutputRequestGeneration(
                         *system.m_runtimeController)
               : 0;
  }

  static uint64_t RuntimeControllerAdmittedGeneration(
      const CWinSystemWaylandVulkan& system)
  {
    return system.m_runtimeController ? system.m_runtimeController->AdmittedGeneration() : 0;
  }

  static uint64_t RuntimeControllerLatestRequestedGeneration(
      const CWinSystemWaylandVulkan& system)
  {
    return system.m_runtimeController ? system.m_runtimeController->LatestRequestedGeneration() : 0;
  }

  static std::shared_ptr<KODI::RENDERING::VULKAN::VulkanRuntimeExecutionAuthority>
  RuntimeExecutionAuthority(CWinSystemWaylandVulkan& system)
  {
    return system.m_runtimeController
               ? KODI::RENDERING::VULKAN::TEST::
                     VulkanRuntimeGenerationControllerTestAccess::ExecutionAuthority(
                         *system.m_runtimeController)
               : nullptr;
  }

  static const char* RuntimeControllerLastProgressFailureReason(
      const CWinSystemWaylandVulkan& system)
  {
    return system.m_runtimeController
               ? KODI::RENDERING::VULKAN::TEST::
                     VulkanRuntimeGenerationControllerTestAccess::LastProgressFailureReason(
                         *system.m_runtimeController)
               : "RUNTIME_CONTROLLER_MISSING";
  }

  static std::optional<KODI::RENDERING::VULKAN::VulkanNativeRuntimeSnapshot>
  RuntimeControllerNativeSnapshot(const CWinSystemWaylandVulkan& system)
  {
    return system.m_runtimeController
               ? KODI::RENDERING::VULKAN::TEST::
                     VulkanRuntimeGenerationControllerTestAccess::NativeSnapshot(
                         *system.m_runtimeController)
               : std::nullopt;
  }

  static int RuntimeControllerLastProgressFailureCode(const CWinSystemWaylandVulkan& system)
  {
    return system.m_runtimeController
               ? KODI::RENDERING::VULKAN::TEST::
                     VulkanRuntimeGenerationControllerTestAccess::LastProgressFailureCode(
                         *system.m_runtimeController)
               : -1;
  }

  static const char* LastOutputResolveFailureReason(const CWinSystemWaylandVulkan& system)
  {
    return system.m_lastOutputResolveFailureReason;
  }

  static int LastOutputResolveFailureDetail(const CWinSystemWaylandVulkan& system)
  {
    return system.m_lastOutputResolveFailureDetail;
  }

  static KODI::RENDERING::VULKAN::TEST::VulkanRuntimeGenerationControllerTestAccess::
      StagedOutputProgressionState OutputProgressionState(
          const CWinSystemWaylandVulkan& system)
  {
    return system.m_runtimeController
               ? KODI::RENDERING::VULKAN::TEST::
                     VulkanRuntimeGenerationControllerTestAccess::OutputProgressionState(
                         *system.m_runtimeController)
               : KODI::RENDERING::VULKAN::TEST::
                     VulkanRuntimeGenerationControllerTestAccess::StagedOutputProgressionState{};
  }

  static KODI::RENDERING::VULKAN::VulkanRuntimeGenerationProgress ProgressRuntimeController(
      CWinSystemWaylandVulkan& system)
  {
    return system.m_runtimeController ? system.m_runtimeController->Progress()
                                      : KODI::RENDERING::VULKAN::
                                            VulkanRuntimeGenerationProgress::UNAVAILABLE;
  }

  static KODI::RENDERING::VULKAN::VulkanRuntimeGenerationHost::OutputActivationProgressIdentity
  OutputActivationProgressState(const CWinSystemWaylandVulkan& system)
  {
    return system.OutputActivationProgressState();
  }

  static const char* LastRuntimeProgressFailureReason(
      const CWinSystemWaylandVulkan& system)
  {
    return system.m_runtimeController
               ? KODI::RENDERING::VULKAN::TEST::
                     VulkanRuntimeGenerationControllerTestAccess::LastProgressFailureReason(
                         *system.m_runtimeController)
               : nullptr;
  }

  static bool CurrentRuntimeOutputRequestMatchesRecipe(
      const CWinSystemWaylandVulkan& system)
  {
    const auto* runtime = system.m_runtimeController
                              ? system.m_runtimeController->CurrentExecutionRuntime()
                              : nullptr;
    return runtime && runtime->OutputTransform().runtimeOutputRequest ==
                          system.m_runtimeRecipe.runtimeOutputRequest;
  }

  static KODI::RENDERING::VULKAN::VulkanRuntimeBundle* StagedSuccessorCandidateIncludingStale(
      const CWinSystemWaylandVulkan& system)
  {
    return system.m_runtimeController
               ? KODI::RENDERING::VULKAN::TEST::
                     VulkanRuntimeGenerationControllerTestAccess::
                         StagedSuccessorCandidateIncludingStale(*system.m_runtimeController)
               : nullptr;
  }

  static void RequestRuntimeShutdown(CWinSystemWaylandVulkan& system)
  {
    if (system.m_runtimeController)
      system.m_runtimeController->RequestShutdown();
  }

  static void SetFinalShutdownOwnerTaskWaitForTesting(
      CWinSystemWaylandVulkan& system,
      std::function<KODI::RENDERING::VULKAN::VulkanRuntimeShutdownWaitStatus()> wait)
  {
    system.m_waitForFinalShutdownOwnerTasksForTesting = std::move(wait);
  }

  static KODI::RENDERING::VULKAN::VulkanRuntimeBundle* ResolveCommittedPresentationOwner(
      const CWinSystemWaylandVulkan& system,
      KODI::VIDEO::PresentationTargetGeneration generation,
      const KODI::VIDEO::PresentationTargetIdentity& identity)
  {
    return system.m_runtimeController
               ? system.m_runtimeController->FindCommittedRuntimeForPresentationTarget(
                     generation, identity)
               : nullptr;
  }

  static bool ConsumeRuntimeOutputRequest(CWinSystemWaylandVulkan& system)
  {
    const auto before = system.m_pendingRuntimeOutputRequest;
    system.ConsumeRuntimeOutputRequest();
    return before && !system.m_pendingRuntimeOutputRequest;
  }

  static bool ArmStagedRuntimeOutputCandidate(
      CWinSystemWaylandVulkan& system,
      const KODI::VIDEO::RuntimeOutputCandidateScope& scope,
      KODI::VIDEO::OutputTransitionCorrelation correlation)
  {
    return system.m_runtimeController &&
           system.m_runtimeController->ArmStagedRuntimeOutputCandidate(scope, correlation);
  }

  static KODI::RENDERING::VULKAN::VulkanRuntimeExecutionHandoffResult
  HandoffArmedRuntimeOutputCandidate(
      CWinSystemWaylandVulkan& system,
      const KODI::VIDEO::RuntimeOutputCandidateScope& scope,
      KODI::VIDEO::OutputTransitionCorrelation correlation)
  {
    return system.m_runtimeController
               ? system.m_runtimeController->HandoffArmedRuntimeOutputCandidate(scope,
                                                                                 correlation)
               : KODI::RENDERING::VULKAN::VulkanRuntimeExecutionHandoffResult::
                     REJECTED_CONTROLLER_STATE;
  }

  static void SetDisplayCapabilityQueryForTesting(
      CWinSystemWaylandVulkan& system,
      const DisplayCapabilityQuery& query)
  {
    system.m_displayCapabilityQueryForTesting = query;
  }

  static void SetImageDescriptionPlatformAvailableForTesting(
      CWinSystemWaylandVulkan& system, bool available)
  {
    system.m_imageDescriptionPlatformAvailableForTesting = available;
  }

  static void PublishGamescopeHdrPolicyForTesting(
      CWinSystemWaylandVulkan& system,
      std::optional<KODI::RENDERING::VULKAN::VulkanGamescopePqAuthorityCandidate> candidate)
  {
    system.PublishGamescopeHdrPolicyCandidate(std::move(candidate));
  }

  static bool EstablishOwnerThread(CWinSystemWaylandVulkan& system)
  {
    return system.CheckRuntimeOwnerThread();
  }

  static bool AdoptRuntimeControllerForOwnerWsiTest(
      CWinSystemWaylandVulkan& system,
      std::unique_ptr<KODI::RENDERING::VULKAN::VulkanRuntimeGenerationController> controller)
  {
    if (system.m_runtimeController || !controller)
      return false;
    system.m_runtimeController = std::move(controller);
    return true;
  }

  static void ObserveOwnerWsiFenceReadinessForTesting(CWinSystemWaylandVulkan& system)
  {
    system.ObserveOwnerWsiFenceReadiness();
  }

  static std::vector<uint64_t> RuntimeControllerLastBeginRenderDiagnostic(
      const CWinSystemWaylandVulkan& system)
  {
    return system.m_runtimeController
               ? KODI::RENDERING::VULKAN::TEST::
                     VulkanRuntimeGenerationControllerTestAccess::LastBeginRenderDiagnostic(
                         *system.m_runtimeController)
               : std::vector<uint64_t>{};
  }

  static bool RuntimeControllerCanBeginUncorrelatedPqGeometryVideoFrame(
      const CWinSystemWaylandVulkan& system)
  {
    return system.m_runtimeController &&
           KODI::RENDERING::VULKAN::TEST::
               VulkanRuntimeGenerationControllerTestAccess::
                   CanBeginUncorrelatedPqGeometryVideoFrame(*system.m_runtimeController);
  }

  static void RequestOutputEnvironmentRefresh(CWinSystemWaylandVulkan& system)
  {
    system.OnOutputEnvironmentMayHaveChanged();
  }

  static std::optional<WaylandNativeSurfaceSnapshot> NativeSurfaceSnapshotForRuntime(
      const CWinSystemWaylandVulkan& system)
  {
    return system.GetNativeSurfaceSnapshotForRuntime();
  }

  static WaylandCandidateImageDescriptionAuthoritySnapshot CandidateImageDescriptionAuthority(
      const CWinSystemWaylandVulkan& system)
  {
    return system.m_candidateImageDescriptionAuthorityForTesting.value_or(
        system.GetCandidateImageDescriptionAuthoritySnapshot());
  }

  static bool PrepareAndDestroyWindowForTesting(CWinSystemWaylandVulkan& system)
  {
    return system.PrepareWindowSystemDestruction() && system.DestroyWindow();
  }

  static bool InstallCommittedRuntime(
      CWinSystemWaylandVulkan& system,
      std::unique_ptr<KODI::RENDERING::VULKAN::VulkanRuntimeBundle> runtime)
  {
    if (system.m_runtimeController || !runtime)
      return false;
    auto controller = std::make_unique<
        KODI::RENDERING::VULKAN::VulkanRuntimeGenerationController>(system);
    if (!KODI::RENDERING::VULKAN::TEST::VulkanRuntimeGenerationControllerTestAccess::
            InstallCommittedRuntime(*controller, std::move(runtime)))
      return false;
    system.m_runtimeController = std::move(controller);
    return true;
  }

  static std::shared_ptr<KODI::RENDERING::VULKAN::VulkanRuntimeBundle>
  TakeCommittedRuntime(CWinSystemWaylandVulkan& system)
  {
    if (!system.m_runtimeController)
      return {};
    auto runtime = KODI::RENDERING::VULKAN::TEST::
        VulkanRuntimeGenerationControllerTestAccess::TakeCommittedRuntime(
            *system.m_runtimeController);
    system.m_runtimeController.reset();
    return runtime;
  }

  static void CommitOutputActivation(
      CWinSystemWaylandVulkan& system,
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime)
  {
    static_cast<void>(system.PublishActiveOutputPreparationFacts(runtime));
  }

  static int RevalidateActiveOutputPreparationFacts(
      CWinSystemWaylandVulkan& system,
      const KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime)
  {
    return static_cast<int>(system.PublishActiveOutputPreparationFacts(runtime));
  }

  static void ResetOutputPreparationFactsDiagnostic(CWinSystemWaylandVulkan& system)
  {
    system.m_outputPreparationFactsDiagnostic = {};
  }

  static auto OutputPreparationFactsDiagnostic(const CWinSystemWaylandVulkan& system)
  {
    const auto& trace = system.m_outputPreparationFactsDiagnostic;
    return std::tuple{trace.calls, trace.runtimeOwner, trace.runtimeGeneration,
                      trace.activeTargetGeneration, trace.preparingTargetGeneration,
                      trace.status, trace.transitionStatus, std::string{trace.reason}};
  }

  static bool RefreshRequested(const CWinSystemWaylandVulkan& system)
  {
    return system.m_outputEnvironmentRefreshRequested.load(std::memory_order_acquire);
  }

  static bool InstallEnvironmentRecipe(CWinSystemWaylandVulkan& system,
                                      const KODI::VIDEO::OutputEnvironmentSnapshot& environment)
  {
    system.m_runtimeRecipe.outputEnvironment = environment;
    system.m_runtimeController =
        std::make_unique<KODI::RENDERING::VULKAN::VulkanRuntimeGenerationController>(system);
    return system.m_runtimeController->SetRecipe(system.m_runtimeRecipe);
  }

  static bool InstallRuntimeControllerWithRecipe(
      CWinSystemWaylandVulkan& system,
      KODI::RENDERING::VULKAN::VulkanNativeRuntimeRecipe recipe)
  {
    if (system.m_runtimeController)
      return false;
    system.m_runtimeRecipe = std::move(recipe);
    auto controller = std::make_unique<
        KODI::RENDERING::VULKAN::VulkanRuntimeGenerationController>(system);
    if (!controller->SetRecipe(system.m_runtimeRecipe))
      return false;
    system.m_runtimeController = std::move(controller);
    if (system.m_runtimeRecipe.runtimeOutputRequest)
    {
      std::lock_guard lock(system.m_runtimeOutputRequestMutex);
      if (system.m_pendingRuntimeOutputRequest == system.m_runtimeRecipe.runtimeOutputRequest)
        system.m_pendingRuntimeOutputRequest.reset();
    }
    return true;
  }

  static bool PrepareInitialRuntimeOutputRequest(
      CWinSystemWaylandVulkan& system,
      const WaylandNativeSurfaceSnapshot& snapshot,
      KODI::RENDERING::VULKAN::VulkanNativeRuntimeRecipe& recipe)
  {
    return system.PrepareInitialRuntimeOutputRequest(snapshot, recipe);
  }

  static const KODI::RENDERING::VULKAN::VulkanNativeRuntimeRecipe& DesiredRecipe(
      const CWinSystemWaylandVulkan& system)
  {
    return system.m_runtimeRecipe;
  }

  static std::optional<
      KODI::RENDERING::VULKAN::VulkanRuntimePendingEnvironmentTransitionObservation>
  PendingEnvironmentTransition(const CWinSystemWaylandVulkan& system)
  {
    return system.m_runtimeController
               ? system.m_runtimeController->ObservePendingEnvironmentTransition()
               : std::nullopt;
  }

  static bool RecipeUpdatePending(const CWinSystemWaylandVulkan& system)
  {
    return system.m_runtimeRecipeUpdatePending;
  }

  static bool HasVideoRequest(const CWinSystemWaylandVulkan& system)
  {
    return system.m_runtimeRecipe.videoRequest.has_value();
  }

  static bool HasVideoOutputPreparationIntent(const CWinSystemWaylandVulkan& system)
  {
    return system.m_runtimeRecipe.videoOutputPreparationIntent.has_value();
  }

  static bool ObservePendingRuntimeRequest(CWinSystemWaylandVulkan& system,
                                           bool& videoPreparationFirst)
  {
    return system.HasPendingOwnerRuntimeRequests(nullptr, true, &videoPreparationFirst);
  }

  static std::optional<KODI::VIDEO::VideoOutputPreparationRequest>
  PendingVideoOutputPreparation(const CWinSystemWaylandVulkan& system)
  {
    std::unique_lock lock(system.m_videoOutputPreparationMutex);
    return system.m_pendingVideoOutputPreparation;
  }

  static std::optional<KODI::VIDEO::OutputTransitionCorrelation>
  RuntimeRecipeOutputTransitionCorrelation(const CWinSystemWaylandVulkan& system)
  {
    return system.m_runtimeRecipe.outputTransitionCorrelation;
  }

  static std::optional<KODI::VIDEO::OutputTransitionCorrelation>
  CurrentPendingOutputCorrelation(CWinSystemWaylandVulkan& system)
  {
    auto& service = system.GetVideoOutputTransitionService();
    std::lock_guard lock(service.Mutex());
    const auto& coordinator = service.Authority().Coordinator();
    const auto& pending = coordinator.GetPending();
    return pending ? coordinator.Correlate(pending->transitionGeneration) : std::nullopt;
  }

  static void ConsumeRuntimeContentRequirementForTesting(CWinSystemWaylandVulkan& system)
  {
    system.ConsumeRuntimeContentRequirement();
  }

  static void ConsumeVideoOutputPreparationForTesting(CWinSystemWaylandVulkan& system)
  {
    system.ConsumeVideoOutputPreparationRequest();
  }

  static bool PublishVideoCandidatePreparationFactsForTesting(
      CWinSystemWaylandVulkan& system,
      const KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime,
      const KODI::RENDERING::VULKAN::VulkanVideoOutputPreparationIntent& intent)
  {
    return system.PublishVideoCandidatePreparationFacts(runtime, intent);
  }

  static bool IsRoutineSuccessorOfArmedVideoCandidate(
      const KODI::VIDEO::VideoOutputPreparationRequest& request,
      const KODI::RENDERING::VULKAN::VulkanVideoOutputPreparationIntent& armedIntent,
      KODI::RENDERING::VULKAN::VulkanRuntimePresentationArmState armState,
      std::optional<KODI::VIDEO::OutputTransitionCorrelation> candidateCorrelation,
      std::optional<KODI::VIDEO::OutputTransitionCorrelation> currentCorrelation,
      bool transitionStillPending) noexcept
  {
    return CWinSystemWaylandVulkan::IsRoutineSuccessorOfArmedVideoCandidate(
        request, armedIntent, armState, candidateCorrelation, currentCorrelation,
        transitionStillPending);
  }

  static void RefreshOutputEnvironmentForTesting(CWinSystemWaylandVulkan& system)
  {
    system.RefreshOutputEnvironmentOnOwnerThread();
  }

  static void SetVideoRuntimeIntent(CWinSystemWaylandVulkan& system)
  {
    using namespace KODI::VIDEO;
    system.m_runtimeRecipe.outputPolicy = system.m_outputPolicyAuthority.Current();
    system.m_runtimeRecipe.videoRequest =
        KODI::RENDERING::VULKAN::VulkanLibplaceboProducerBundleRequest{};
    system.m_runtimeRecipe.outputTransitionCorrelation =
        KODI::VIDEO::OutputTransitionCorrelation{{7}, 9};
    system.m_runtimeRecipe.videoOutputPreparationIntent.emplace();

    const PresentationTargetOutputProjection output{
        OutputSurfaceEncoding::PQ, OutputColorPrimaries::BT2020, OutputColorTransfer::PQ,
        OutputColorRange::FULL, OutputEncoding::PQ_BT2020};
    const auto alpha = BuildPresentationTargetFormatAlphaRequirements(output);
    if (!alpha)
      return;
    const auto identity = BuildPresentationTargetIdentity(
        KODI::WINDOWING::PresentationSurfaceIdentity{2},
        KODI::WINDOWING::PresentationDrawableGeneration{2}, output, *alpha);
    if (!identity)
      return;
    const auto generation = system.GetPresentationTargetAuthority().BeginPreparing(*identity);
    if (!generation)
      return;

    auto& intent = *system.m_runtimeRecipe.videoOutputPreparationIntent;
    intent.sourceIdentity = {7, 9, 1};
    intent.intentGeneration = 1;
    intent.rendererLifecycleGeneration = 1;
    intent.rendererExecutionGeneration = 1;
    intent.rendererPolicyGeneration = 1;
    intent.displayPolicyGeneration = 1;
    intent.settingsPolicyGeneration = 1;
    intent.outputPolicyAuthorityIdentity = system.m_runtimeRecipe.outputPolicy.authorityIdentity;
    intent.outputPolicyGeneration = system.m_runtimeRecipe.outputPolicy.generation;
    intent.presentationTargetGeneration = *generation;
    intent.presentationTargetIdentity = *identity;
    intent.desiredEncoding = OutputEncoding::PQ_BT2020;
    intent.desiredMode = VideoOutputMode::HDR_PQ;
    intent.desiredOutputState.encoding = OutputEncoding::PQ_BT2020;
    intent.desiredOutputState.mode = VideoOutputMode::HDR_PQ;
    intent.desiredOutputState.renderTarget.peakLuminanceNits = 1000.0F;
    intent.desiredOutputState.renderTarget.luminanceSource =
        HdrOutputLuminanceSource::ACTIVE_DISPLAY;
    intent.desiredOutputState.outputSignal.decision = OutputStaticMetadataDecision::OMIT;
    intent.outputImageDescription = OutputImageDescriptionContract{
        OutputSurfaceEncoding::PQ, OutputColorPrimaries::BT2020, OutputColorTransfer::PQ,
        OutputColorRange::FULL, {}};
  }

  static bool SelectSystemNeutralPolicyForTesting(
      CWinSystemWaylandVulkan& system,
      KODI::VIDEO::OutputSurfaceEncoding encoding,
      KODI::VIDEO::OutputColorPrimaries primaries)
  {
    return system.m_outputPolicyAuthority.RequestSystemNeutral(encoding, primaries).Succeeded();
  }

  static bool EstablishActiveSdrPresentationTarget(CWinSystemWaylandVulkan& system)
  {
    using namespace KODI::VIDEO;
    const PresentationTargetOutputProjection output{
        OutputSurfaceEncoding::SDR, OutputColorPrimaries::BT709, OutputColorTransfer::SDR,
        OutputColorRange::FULL, OutputEncoding::SDR_BT709};
    const auto alpha = BuildPresentationTargetFormatAlphaRequirements(output);
    if (!alpha)
      return false;
    const auto identity = BuildPresentationTargetIdentity(
        KODI::WINDOWING::PresentationSurfaceIdentity{1},
        KODI::WINDOWING::PresentationDrawableGeneration{1}, output, *alpha);
    if (!identity)
      return false;
    auto& authority = system.GetPresentationTargetAuthority();
    const auto generation = authority.BeginPreparing(*identity);
    if (!generation)
      return false;
    const PresentationTargetActivationEvidence evidence{
        *generation, *identity, PresentationTargetReadiness::READY,
        PresentationTargetReadiness::READY, PresentationTargetReadiness::READY};
    const auto ticket = authority.PrepareActivation(evidence, std::nullopt);
    return ticket && authority.CommitActivation(*ticket) ==
                         PresentationTargetCoordinatorResult::ACCEPTED;
  }

  static std::optional<KODI::VIDEO::PresentationTargetGeneration>
  BeginPreparingPresentationTargetForTesting(
      CWinSystemWaylandVulkan& system,
      const KODI::VIDEO::PresentationTargetIdentity& identity)
  {
    return system.GetPresentationTargetAuthority().BeginPreparing(identity);
  }

  static KODI::VIDEO::PresentationTargetCoordinatorSnapshot PresentationTargetSnapshot(
      const CWinSystemWaylandVulkan& system)
  {
    return system.GetPresentationTargetAuthority().Snapshot();
  }

  static void ClearVideoRuntimeIntentAfterRendererShutdown(CWinSystemWaylandVulkan& system)
  {
    system.ClearVideoRuntimeIntentAfterRendererShutdown();
  }

  static bool HasRenderManager(const CWinSystemWaylandVulkan& system)
  {
    return system.m_renderManager != nullptr;
  }

  static bool CanContinueQueuedVideoPreparationOnPqForTesting(
      CWinSystemWaylandVulkan& system,
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime)
  {
    return system.CanContinueQueuedVideoPreparationOnPq(runtime);
  }

  // The live vblank phase varies within one display period even when the test's
  // media clock is frozen. Use the centre of the real anchored latency range
  // to place a synthetic media time strictly inside the intended selection interval.
  static std::optional<double> SelectionLatencyMidpointUsForTesting(
      CWinSystemWaylandVulkan& system)
  {
    const auto timing = system.ReadPresentationTiming();
    const auto refresh = timing.sample.refreshNs;
    if (refresh <= 0 || timing.sample.presentedNs <= 0)
      return std::nullopt;
    // GetFrameSelectionTiming targets the centre of the first reachable vblank:
    // lead + margin + refresh/2 <= latency < lead + margin + 3*refresh/2.
    return static_cast<double>(system.SelectionLatchLeadNs(refresh, timing.learnedLeadNs) +
                               system.SelectionSubmitMarginNs(refresh) + refresh) / 1000.0;
  }

  // Supply only expired compositor timing evidence, not a live feedback or render event.
  static bool SeedExpiredSelectionTimingForTesting(CWinSystemWaylandVulkan& system)
  {
    timespec now{};
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0)
      return false;
    const int64_t nowNs = static_cast<int64_t>(now.tv_sec) * 1'000'000'000 + now.tv_nsec;
    if (nowNs <= 1'000'000'000)
      return false;
    std::lock_guard lock(system.m_presentationTimingMutex);
    system.m_presentationTiming.sample = {nowNs - 1'000'000'000, 16'666'667};
    system.m_presentationTiming.clockId = CLOCK_MONOTONIC;
    system.m_selectedTargetVblankNs.store(nowNs - 500'000'000, std::memory_order_relaxed);
    return true;
  }

  // Fault injection at the timing boundary only: leave the real scheduler
  // witness, feedback, queue and retained composition untouched.
  static void InvalidateSelectionVblankTargetForTesting(CWinSystemWaylandVulkan& system)
  {
    system.m_selectedTargetVblankNs.store(0, std::memory_order_relaxed);
  }

  static auto ObserveOwnerVideoWaitForTesting(
      CWinSystemWaylandVulkan& system,
      bool* freshSelectionEvaluated = nullptr)
  {
    bool localFreshSelectionEvaluated = false;
    return system.ObserveOwnerVideoWait(freshSelectionEvaluated ? freshSelectionEvaluated
                                                                : &localFreshSelectionEvaluated);
  }

  static std::optional<KODI::VIDEO::VideoPresentationWorkTicket>
  OwnerSelectionPendingProducerHeadForTesting(const CWinSystemWaylandVulkan& system)
  {
    return system.m_ownerVideoSelectionDeadline
               ? system.m_ownerVideoSelectionDeadline->pendingProducerHead
               : std::nullopt;
  }

  static bool ProgressOwnerVideoSelectionAtForTesting(
      CWinSystemWaylandVulkan& system, std::chrono::steady_clock::time_point now)
  {
    return system.ProgressOwnerVideoSelectionAt(now);
  }

  static KODI::RENDERING::VULKAN::VulkanNativeOutputPolicySnapshot CurrentOutputPolicy(
      const CWinSystemWaylandVulkan& system)
  {
    return system.m_outputPolicyAuthority.Current();
  }

  static bool InstallRuntimeRecipeController(CWinSystemWaylandVulkan& system)
  {
    system.m_runtimeRecipe.outputPolicy = system.m_outputPolicyAuthority.Current();
    system.m_runtimeController =
        std::make_unique<KODI::RENDERING::VULKAN::VulkanRuntimeGenerationController>(system);
    return system.m_runtimeController->SetRecipe(system.m_runtimeRecipe);
  }

  static bool ApplyVideoOutputTransition(
      CWinSystemWaylandVulkan& system,
      KODI::VIDEO::OutputTransitionCorrelation correlation,
      const KODI::VIDEO::VideoOutputColorState* output,
      std::optional<VideoPictureIdentity> authorizedSource = std::nullopt)
  {
    return system.UpdateRuntimeRecipeForVideoOutputTransition(correlation, output, authorizedSource);
  }

  static std::optional<KODI::RENDERING::VULKAN::VulkanRuntimeBundle::OutputRealizationInput>
  BuildOutputRealizationInput(CWinSystemWaylandVulkan& system,
                              KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime,
                              const WaylandNativeSurfaceSnapshot& snapshot,
                              std::optional<KODI::RENDERING::VULKAN::VulkanVideoOutputPreparationIntent>
                                  preparationIntent = std::nullopt,
                              std::optional<KODI::WINDOWING::RuntimeOutputRequest>
                                  runtimeOutputRequest = std::nullopt)
  {
    return system.BuildOutputRealizationInput(runtime, snapshot, std::move(preparationIntent),
                                              std::move(runtimeOutputRequest));
  }

  static std::optional<KODI::RENDERING::VULKAN::VulkanVideoOutputPreparationIntent>
  RequalifyNativeSdrVideoPreparationForDrawableSuccessor(
      const CWinSystemWaylandVulkan&,
      const KODI::RENDERING::VULKAN::VulkanVideoOutputPreparationIntent& intent,
      const KODI::VIDEO::PresentationTargetInstance& active,
      const KODI::VIDEO::PresentationTargetInstance& preparing) noexcept
  {
    return CWinSystemWaylandVulkan::RequalifyNativeSdrVideoPreparationForDrawableSuccessor(
        intent, active, preparing);
  }

  static std::optional<KODI::RENDERING::VULKAN::VulkanVideoOutputPreparationIntent>
  RequalifyPqVideoPreparationForDrawableSuccessor(
      const CWinSystemWaylandVulkan& system,
      const KODI::RENDERING::VULKAN::VulkanVideoOutputPreparationIntent& intent,
      const KODI::VIDEO::PresentationTargetInstance& supersededPreparing,
      const KODI::VIDEO::PresentationTargetInstance& active,
      const KODI::VIDEO::PresentationTargetInstance& preparing,
      const KODI::VIDEO::VideoColorPolicySnapshots& policySnapshots,
      const KODI::RENDERING::VULKAN::VulkanNativeOutputPolicySnapshot& outputPolicy,
      const KODI::VIDEO::OutputEnvironmentSnapshot& outputEnvironment,
      const KODI::WINDOWING::RuntimeOutputRequest& applicationRequest,
      bool sourcePreparationCurrent = true,
      bool contentRequirementCurrent = true,
      bool allowClosedActiveUseAdmission = false) noexcept
  {
    return CWinSystemWaylandVulkan::RequalifyPqVideoPreparationForDrawableSuccessor(
        intent, supersededPreparing, active, preparing, policySnapshots,
        system.m_outputPolicyAuthority, outputPolicy, outputEnvironment, applicationRequest,
        sourcePreparationCurrent, contentRequirementCurrent, allowClosedActiveUseAdmission);
  }

  static KODI::RENDERING::VULKAN::CandidateBuildReadiness EvaluateCandidateBuildReadiness(
      CWinSystemWaylandVulkan& system,
      const KODI::RENDERING::VULKAN::VulkanRuntimeBundle& active,
      const KODI::RENDERING::VULKAN::VulkanNativeRuntimeRecipe& desired,
      const KODI::RENDERING::VULKAN::VulkanNativeRuntimeSnapshot& snapshot) noexcept
  {
    return system.EvaluateCandidateBuildReadiness(active, desired, snapshot);
  }

  static bool CanPrepareSuccessorWhileActive(
      CWinSystemWaylandVulkan& system,
      const KODI::RENDERING::VULKAN::VulkanRuntimeBundle& active,
      const KODI::RENDERING::VULKAN::VulkanNativeRuntimeRecipe& desired,
      const KODI::RENDERING::VULKAN::VulkanNativeRuntimeSnapshot& snapshot) noexcept
  {
    return system.CanPrepareSuccessorWhileActive(active, desired, snapshot);
  }

  static bool RuntimeMatchesPresentationTarget(
      const CWinSystemWaylandVulkan& system,
      const KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime,
      const KODI::VIDEO::PresentationTargetInstance& target) noexcept
  {
    return system.RuntimeMatchesPresentationTarget(runtime, target);
  }

};
} // namespace KODI::WINDOWING::WAYLAND::TEST
