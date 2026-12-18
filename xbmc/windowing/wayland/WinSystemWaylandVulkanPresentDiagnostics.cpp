/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

// Flight-recorder diagnostics for CWinSystemWaylandVulkan::PresentRender. Every method here
// is observation only: it records facts the owner pass has already decided and never
// acquires, progresses, submits or releases presentation work. PresentRender keeps the
// guards and the call positions, so a recorder-off pass evaluates nothing here.

#include "utils/RenderEligibilityDiagnostics.h"
#include "WinSystemWaylandVulkan.h"
#include "WinSystemWaylandVulkanPresentDiagnostics.h"

#include "GamescopeHdrPolicyBridge.h"
#include "ImageDescriptionPreparationWayland.h"
#include "ServiceBroker.h"
#include "WaylandGraphicsDeviceFeedback.h"
#include "WinEventsWayland.h"
#include "application/AppInboundProtocol.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "application/ApplicationPresentationPolicy.h"
#include "application/ApplicationRenderWaitPolicy.h"
#include "cores/VideoPlayer/VideoColorPolicySnapshots.h"
#include "cores/VideoPlayer/VideoOutputContractBuilder.h"
#include "cores/VideoPlayer/VideoOutputPreparationCollector.h"
#include "cores/VideoPlayer/VideoRenderers/RenderManager.h"
#include "cores/VideoPlayer/VideoRenderers/RendererQualifiedExecution.h"
#include "messaging/ApplicationMessenger.h"
#include "rendering/vulkan/wayland/VulkanGamescopePqActivation.h"
#include "rendering/vulkan/VulkanOutputTransformContract.h"
#include "rendering/vulkan/VulkanRuntimeVideoGraph.h"
#include "rendering/vulkan/VulkanVideoDiagnosticMode.h"
#include "rendering/vulkan/VulkanVideoRenderTargetPreparation.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/lib/Setting.h"
#include "utils/FlightRecorder.h"
#include "utils/GpuTelemetryStore.h"
#include "utils/StringUtils.h"
#include "utils/VideoDiagnosticControl.h"
#include "utils/log.h"
#include "windowing/GraphicContext.h"
#include "windowing/WindowSystemFactory.h"
#include "windowing/wayland/PresentationFeedbackTiming.h"
#include "windowing/wayland/VulkanGamescopePresentedPredecessorPolicy.h"

#if defined(HAVE_LIBVA)
#include "cores/VideoPlayer/DVDCodecs/Video/VAAPI.h"
#include <chrono>
#include <atomic>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cassert>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <limits>
#include <thread>
#include <utility>
#include <string_view>

using namespace KODI::RENDERING::VULKAN;

namespace KODI::WINDOWING::WAYLAND
{

// Owner-entry snapshot (OWNER_ENTRY and the 327 surface/activation record).
void CWinSystemWaylandVulkan::RecordPresentRenderOwnerEntry(
    bool rendered,
    bool videoLayer,
    uint64_t presentOpportunityIdentity,
    uint64_t presentOpportunityStartNs)
{
  const auto opportunityTargets = GetPresentationTargetAuthority().Snapshot();
  const auto* const opportunityExecution = m_runtimeController
                                               ? m_runtimeController->CurrentExecutionRuntime()
                                               : nullptr;
  const auto surface = GetPresentationSurfaceIdentity();
  const auto callbackGeneration = FrameCallbackTraceGeneration();
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE,
      1, static_cast<uint16_t>(KODI::UTILS::FlightGenericSdrPresentReason::
                                   PRESENT_RENDER_OWNER_ENTRY),
      {presentOpportunityIdentity, presentOpportunityStartNs,
       KODI::UTILS::CurrentFlightApplicationIteration(), static_cast<uint64_t>(rendered),
       static_cast<uint64_t>(videoLayer), callbackGeneration,
       static_cast<uint64_t>(HasFrameCallbackTraceRequest()),
       m_runtimeController ? static_cast<uint64_t>(m_runtimeController->CurrentState()) + 1 : 0,
       opportunityExecution ? opportunityExecution->OwnerInstanceIdentity().value : 0,
       opportunityExecution ? opportunityExecution->Generation() : 0,
       opportunityTargets.active ? opportunityTargets.active->generation.value : 0,
       opportunityTargets.preparing ? opportunityTargets.preparing->generation.value : 0});
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE,
      1, 327,
      {presentOpportunityIdentity, surface ? surface->generation : 0,
       opportunityTargets.active ? opportunityTargets.active->identity.drawable.value : 0,
       opportunityExecution && opportunityExecution->WaylandTarget() &&
               opportunityExecution->WaylandTarget()->Target().IsReady()
           ? opportunityExecution->WaylandTarget()->Target().Identity().swapchainGeneration
           : 0,
       static_cast<uint64_t>(m_runtimeController && m_runtimeController->ActivationPhase()),
       static_cast<uint64_t>(m_runtimeController && m_runtimeController->StagedExecutionRuntime()),
       static_cast<uint64_t>(m_pqSurfaceActivation.HasTransition()),
       static_cast<uint64_t>(m_runtimeController &&
                            m_runtimeController->PendingFirstPresentationAuthority()),
       static_cast<uint64_t>(m_runtimeController &&
                            m_runtimeController->FirstPresentationPromotionConsumed()),
       static_cast<uint64_t>(opportunityTargets.active.has_value()),
       static_cast<uint64_t>(opportunityTargets.preparing.has_value()),
       OutstandingNativePresentationFeedbackCount()});
}

// Frame-callback presentation gate outcome.
void CWinSystemWaylandVulkan::RecordPresentRenderFrameCallbackGate(
    uint64_t presentOpportunityIdentity,
    uint64_t completedFrameCallbackGeneration,
    bool frameCallbackReady)
{
  const auto callbackSurface = GetPresentationSurfaceIdentity();
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::WAYLAND_PRESENT,
      frameCallbackReady ? KODI::UTILS::FlightEvent::COMPLETE
                         : KODI::UTILS::FlightEvent::DEFER,
      static_cast<uint16_t>(frameCallbackReady),
      static_cast<uint16_t>(KODI::UTILS::FlightGenericSdrPresentReason::
                                FRAME_CALLBACK_PRESENTATION_GATE),
      {presentOpportunityIdentity, completedFrameCallbackGeneration,
       KODI::UTILS::CurrentFlightApplicationIteration(),
       static_cast<uint64_t>(HasFrameCallbackTraceRequest()),
       static_cast<uint64_t>(frameCallbackReady),
       callbackSurface ? callbackSurface->generation : 0, 0, 0, 0, 0, 0});
}

// Runtime/target selection predicate mask for this owner opportunity.
void CWinSystemWaylandVulkan::RecordPresentRenderRuntimeSelection(
    uint64_t presentOpportunityIdentity,
    VulkanRuntimeBundle* runtime,
    const std::optional<KODI::VIDEO::PresentationTargetInstance>& presentationTarget,
    bool firstCandidatePresentation)
{
  const auto opportunityTargets = GetPresentationTargetAuthority().Snapshot();
  const auto* const opportunityExecution = m_runtimeController
                                               ? m_runtimeController->CurrentExecutionRuntime()
                                               : nullptr;
  const auto committed = opportunityTargets.active && m_runtimeController
      ? m_runtimeController->FindCommittedRuntimeForPresentationTarget(
            opportunityTargets.active->generation, opportunityTargets.active->identity)
      : nullptr;
  uint64_t selectionFlags{};
  const auto flag = [&selectionFlags](unsigned bit, bool value) {
    if (value)
      selectionFlags |= uint64_t{1} << bit;
  };
  flag(0, m_runtimeController && m_runtimeController->CurrentState() ==
              VulkanRuntimeGenerationState::State::ACTIVE);
  flag(1, m_runtimeController && m_runtimeController->IsActive());
  flag(2, m_runtimeController && m_runtimeController->ActivationPhase().has_value());
  flag(3, m_runtimeController && m_runtimeController->StagedExecutionRuntime());
  flag(4, m_pqSurfaceActivation.HasTransition());
  flag(5, m_runtimeController && m_runtimeController->PendingFirstPresentationAuthority());
  flag(6, m_runtimeController && m_runtimeController->FirstPresentationPromotionConsumed());
  flag(7, opportunityTargets.active.has_value());
  flag(8, opportunityTargets.preparing.has_value());
  flag(9, opportunityTargets.active && opportunityTargets.active->lifecycle ==
              KODI::VIDEO::PresentationTargetLifecycle::ACTIVE);
  flag(10, committed != nullptr);
  flag(11, committed && committed == opportunityExecution);
  flag(12, runtime != nullptr);
  flag(13, runtime && runtime->IsActive());
  flag(14, runtime && runtime->IsVideoOnlyDiagnosticActive());
  flag(15, runtime && runtime->IsVideoFrameExpected());
  flag(16, runtime && presentationTarget &&
               runtime->OutputPresentationTargetGeneration() == presentationTarget->generation.value);
  flag(17, runtime && presentationTarget &&
               runtime->OutputPresentationTargetIdentity() == presentationTarget->identity);
  flag(18, firstCandidatePresentation);
  flag(19, presentationTarget.has_value());
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE,
      static_cast<uint16_t>(runtime != nullptr),
      static_cast<uint16_t>(KODI::UTILS::FlightGenericSdrPresentReason::
                                PRESENT_RENDER_RUNTIME_SELECTION),
      {presentOpportunityIdentity, static_cast<uint64_t>(selectionFlags),
       m_runtimeController ? static_cast<uint64_t>(m_runtimeController->CurrentState()) + 1 : 0,
       opportunityExecution ? opportunityExecution->OwnerInstanceIdentity().value : 0,
       opportunityExecution ? opportunityExecution->Generation() : 0,
       committed ? committed->OwnerInstanceIdentity().value : 0,
       committed ? committed->Generation() : 0,
       runtime ? runtime->OwnerInstanceIdentity().value : 0,
       runtime ? runtime->Generation() : 0,
       presentationTarget ? presentationTarget->generation.value : 0,
       presentationTarget ? presentationTarget->identity.drawable.value : 0,
       static_cast<uint64_t>(firstCandidatePresentation)});
}

// Revoked first-presentation authority with no recovery edge (reasons 292/293).
void CWinSystemWaylandVulkan::RecordPresentRenderFirstPresentRecovery()
{
  const auto& sealed = *m_claimedFirstPresentationAuthority;
  const auto* const candidate = m_runtimeController->CurrentExecutionRuntime();
  const auto* const replacement = candidate && candidate->PqPresentationGraph()
                                      ? candidate->PqPresentationGraph()->ReadyOutput()
                                      : nullptr;
  const auto current = m_renderManager ? m_renderManager->GetVideoPresentationInfo()
                                       : KODI::VIDEO::VideoPresentationInfo{};
  const bool authorityCurrent =
      m_runtimeController->IsPendingFirstPresentationAuthorityCurrent(sealed);
  const auto sealedVideo = sealed.videoOutputActivationAuthority
                               ? std::optional{sealed.videoOutputActivationAuthority
                                                   ->candidatePreparation
                                                   .composedVideoSourceIdentity}
                               : std::nullopt;
  const auto replacementVideo = replacement ? replacement->videoSourceIdentity : std::nullopt;
  const auto replacementTicket = replacement ? replacement->workTicket : std::nullopt;
  const bool sourceAdvanced = sealedVideo && current.IsCurrent() &&
                              current.identity != *sealedVideo;
  const bool outputMismatch = sealedVideo && replacementVideo &&
                              *replacementVideo != *sealedVideo;
  const std::array<uint64_t, 8> recoveryKey{
      sealed.feedbackProvenanceIdentity,
      current.IsCurrent() ? current.identity.epoch : 0,
      current.IsCurrent() ? current.identity.sequence : 0,
      current.IsCurrent() ? current.identity.timelineGeneration : 0,
      current.workTicket ? current.workTicket->identity.authorityGeneration : 0,
      current.workTicket ? current.workTicket->identity.value : 0,
      replacement ? replacement->publicationGeneration : 0,
      static_cast<uint64_t>(authorityCurrent)};
  const bool recoveryStateChanged = recoveryKey != m_lastFirstPresentRecoveryDiagnosticKey;
  if (recoveryStateChanged && !authorityCurrent)
  {
    m_lastFirstPresentRecoveryDiagnosticKey = recoveryKey;
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::REJECT,
      1, 292,
      {sealed.feedbackProvenanceIdentity, sealed.candidateRuntime.owner.value,
       sealed.candidateRuntime.runtimeGeneration, sealed.candidateTarget.generation.value,
       sealed.candidateTarget.identity.drawable.value,
       sealedVideo ? sealedVideo->epoch : 0,
       sealedVideo ? sealedVideo->sequence : 0,
       sealedVideo ? sealedVideo->timelineGeneration : 0,
       sealed.videoOutputActivationAuthority
           ? sealed.videoOutputActivationAuthority->candidatePreparation.correlation
                 .coordinatorLifetimeIdentity.value
           : sealed.reservation.correlation.coordinatorLifetimeIdentity.value,
       sealed.videoOutputActivationAuthority
           ? sealed.videoOutputActivationAuthority->candidatePreparation.correlation
                 .transitionGeneration
           : sealed.reservation.correlation.transitionGeneration,
       static_cast<uint64_t>(m_runtimeController->ActivationPhase().value_or(
           static_cast<VulkanRuntimeGenerationController::ActivationTransactionPhase>(255))),
       static_cast<uint64_t>(authorityCurrent)});
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::DEFER,
      1, 293,
      {sealed.feedbackProvenanceIdentity,
       replacementVideo ? replacementVideo->epoch : 0,
       replacementVideo ? replacementVideo->sequence : 0,
       replacementVideo ? replacementVideo->timelineGeneration : 0,
       replacementTicket ? replacementTicket->identity.authorityGeneration : 0,
       replacementTicket ? replacementTicket->identity.value : 0,
       current.IsCurrent() ? current.identity.epoch : 0,
       current.IsCurrent() ? current.identity.sequence : 0,
       current.IsCurrent() ? current.identity.timelineGeneration : 0,
       current.workTicket ? current.workTicket->identity.authorityGeneration : 0,
       current.workTicket ? current.workTicket->identity.value : 0,
       // Candidate rebindingLegal=0, candidate bindingSealed=1, and
       // result=NO_RECOVERY_EDGE_AVAILABLE for revoked target authority only.
       uint64_t{0} | (uint64_t{1} << 1U) |
           (static_cast<uint64_t>(replacement && (sourceAdvanced || outputMismatch)) << 2U) |
           (uint64_t{1} << 3U) | (static_cast<uint64_t>(!sealedVideo) << 4U)});
  }
}

// Read-only NORMAL VIDEO_GUI source, capacity, generation and authority snapshots.
void CWinSystemWaylandVulkan::RecordPresentRenderVideoGuiOwnerSnapshot(
    uint64_t presentOpportunityIdentity,
    VulkanRuntimeBundle* runtime,
    uint64_t videoGuiCoordinatorStateAtOwnerEntry)
{
  const auto current = m_renderManager->GetVideoPresentationInfo();
  const bool ticketPresent = current.workTicket.has_value();
  const bool ticketValid = current.IsCurrent() && ticketPresent &&
      m_renderManager->ValidateVideoPresentationWorkTicket(*current.workTicket);
  auto* const videoGraph = runtime->VideoGraph();
  const bool exactT = videoGraph && videoGraph->ObserveExactCurrent(current).has_value();
  const bool exactGeometry = current.geometryPublication &&
      current.geometryPublication->IsStructurallyValid() &&
      current.geometryPublication->frame == current.identity;
  auto* const gui = runtime->GuiGraph();
  const auto* const output = runtime->OutputGraph();
  const auto* const coordinator = runtime->FrameCoordinator();
  const bool hasCurrentPublication = output && output->Publication().Current().has_value();
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE, 1,
      static_cast<uint16_t>(KODI::UTILS::FlightGenericSdrPresentReason::
                                VIDEO_GUI_OWNER_SOURCE_SNAPSHOT),
      {presentOpportunityIdentity, KODI::UTILS::CurrentFlightApplicationIteration(),
       current.identity.epoch, current.identity.sequence, current.identity.timelineGeneration,
       ticketPresent ? current.workTicket->identity.value : 0,
       static_cast<uint64_t>(current.IsCurrent()), static_cast<uint64_t>(ticketPresent),
       static_cast<uint64_t>(ticketValid), static_cast<uint64_t>(exactT),
       static_cast<uint64_t>(exactGeometry), runtime->OwnerInstanceIdentity().value});
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE, 1,
      static_cast<uint16_t>(KODI::UTILS::FlightGenericSdrPresentReason::
                                VIDEO_GUI_OWNER_CAPACITY_SNAPSHOT),
      {presentOpportunityIdentity, runtime->Generation(),
       runtime->OutputPresentationTargetGeneration(),
       videoGuiCoordinatorStateAtOwnerEntry,
       coordinator ? static_cast<uint64_t>(coordinator->State()) + 1 : 0,
       0 /* retired split composition state */,
       0, // retired physical composition capacity (historical recorder field)
       0, // retired split SDR executor state
       output ? static_cast<uint64_t>(output->Targets().HasFreeTarget()) : 0,
       0, // retired split SDR result
       0, // retired split SDR lease
       hasCurrentPublication ? output->Publication().ReaderCount() : 0});
  const auto guiContent = gui ? gui->Targets().CurrentContentIdentity() : std::nullopt;
  const auto guiFrameState = gui ? static_cast<uint64_t>(gui->Frame().State()) + 1 : 0;
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE, 1,
      static_cast<uint16_t>(KODI::UTILS::FlightGenericSdrPresentReason::
                                VIDEO_GUI_OWNER_GENERATION_SNAPSHOT),
      {presentOpportunityIdentity, runtime->OutputTransformGeneration(),
       runtime->RealizationGeneration(), guiFrameState,
       static_cast<uint64_t>(gui && gui->Targets().HasDefinedContent()),
       static_cast<uint64_t>(guiContent.has_value()),
       guiContent ? guiContent->contentGeneration : 0,
       guiContent ? guiContent->target.poolGeneration : 0,
       guiContent ? guiContent->target.slot : 0,
       guiContent ? guiContent->target.slotGeneration : 0,
       guiContent ? guiContent->target.targetGeneration : 0,
       static_cast<uint64_t>(hasCurrentPublication)});
  const auto activeTargets = GetPresentationTargetAuthority().Snapshot();
  const bool exactCommittedRuntime = m_runtimeController &&
      runtime == m_runtimeController->CurrentExecutionRuntime();
  const bool activeTargetExact = activeTargets.active && !activeTargets.preparing &&
      activeTargets.active->lifecycle == KODI::VIDEO::PresentationTargetLifecycle::ACTIVE &&
      runtime->OutputPresentationTargetGeneration() == activeTargets.active->generation.value &&
      runtime->OutputPresentationTargetIdentity() == activeTargets.active->identity;
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE, 1,
      static_cast<uint16_t>(KODI::UTILS::FlightGenericSdrPresentReason::
                                VIDEO_GUI_OWNER_AUTHORITY_SNAPSHOT),
      {presentOpportunityIdentity,
       static_cast<uint64_t>(exactCommittedRuntime), static_cast<uint64_t>(runtime->IsActive()),
       static_cast<uint64_t>(runtime->IsVideoFrameExpected()),
       static_cast<uint64_t>(!runtime->PqOutputContract()),
       static_cast<uint64_t>(m_runtimeController && m_runtimeController->IsActive() &&
                             m_runtimeController->CurrentState() ==
                                 VulkanRuntimeGenerationState::State::ACTIVE),
       static_cast<uint64_t>(m_runtimeController && !m_runtimeController->ActivationPhase()),
       static_cast<uint64_t>(m_runtimeController &&
                             !m_runtimeController->StagedExecutionRuntime()),
       static_cast<uint64_t>(m_runtimeController &&
                             !m_runtimeController->PendingFirstPresentationAuthority()),
       static_cast<uint64_t>(m_runtimeController &&
                             m_runtimeController->FirstPresentationPromotionConsumed()),
       static_cast<uint64_t>(activeTargetExact),
       static_cast<uint64_t>(!m_pqSurfaceActivation.HasTransition())});
}

// Late-T continuation predicate mask (passed/failed/unknown). Works on its own copy.
void CWinSystemWaylandVulkan::RecordPresentRenderLateTContinuation(
    PresentRenderLateTDiagnosticFacts facts)
{
  auto& lateTCurrent = facts.lateTCurrent;
  bool& lateTTicketValidationEvaluated = facts.lateTTicketValidationEvaluated;
  bool& lateTTicketWasValid = facts.lateTTicketWasValid;
  bool& lateTPresentedSourceEvaluated = facts.lateTPresentedSourceEvaluated;
  auto& lateTPresentedSource = facts.lateTPresentedSource;
  bool& lateTPresentedSourceWasPresent = facts.lateTPresentedSourceWasPresent;
  bool& lateTPresentedSourceMatched = facts.lateTPresentedSourceMatched;
  const bool currentTReadyForLateContinuation = facts.currentTReadyForLateContinuation;
  const bool firstCandidatePresentation = facts.firstCandidatePresentation;
  auto* const runtime = facts.runtime;
  const auto& presentation = *facts.presentation;
  const auto& presentationTarget = *facts.presentationTarget;
  auto* const lateTRuntimeBeforePublish = facts.lateTRuntimeBeforePublish;
  const bool lateTContinuationInvoked = facts.lateTContinuationInvoked;
  const bool producerReconciliationAttempted = facts.producerReconciliationAttempted;
  const bool reconciledCurrentT = facts.reconciledCurrentT;
  if (!lateTCurrent)
    lateTCurrent = m_renderManager ? m_renderManager->GetVideoPresentationInfo()
                                   : KODI::VIDEO::VideoPresentationInfo{};
  const auto& current = *lateTCurrent;
  const auto ticket = current.workTicket;
  // Complete the observational predicate mask even when reconciliation returned false. These
  // read-only authority snapshots answer whether the already-existing continuation's other
  // guards would pass; they never invoke ProgressNativeFrameWork or alter the real branch.
  if (current.IsCurrent() && ticket && !lateTTicketValidationEvaluated && m_renderManager)
  {
    lateTTicketValidationEvaluated = true;
    lateTTicketWasValid = m_renderManager->ValidateVideoPresentationWorkTicket(*ticket);
  }
  if (current.IsCurrent() && runtime && !lateTPresentedSourceEvaluated)
  {
    lateTPresentedSourceEvaluated = true;
    lateTPresentedSource = runtime->PresentedVideoSourceIdentity();
    lateTPresentedSourceWasPresent = lateTPresentedSource.has_value();
    lateTPresentedSourceMatched = lateTPresentedSource &&
                                  *lateTPresentedSource == current.identity;
  }
  const auto source = current.IsCurrent() ? current.identity
                       : ticket       ? ticket->source
                                      : current.identity;
  if (source.IsPresentationAdmissible())
  {
    constexpr uint64_t allPredicates = (uint64_t{1} << 28) - 1;
    uint64_t passed{};
    const auto set = [&passed](unsigned bit, bool value) {
      if (value)
        passed |= uint64_t{1} << bit;
    };

    auto* controller = m_runtimeController.get();
    const bool controllerActive =
        controller && controller->CurrentState() ==
                          VulkanRuntimeGenerationState::State::ACTIVE;
    const bool controllerExecuting = controller && controller->IsActive();
    const bool noActivation = controller && !controller->ActivationPhase();
    const bool noStagedSuccessor = controller && !controller->StagedExecutionRuntime();
    const bool noSurfaceTransition = !m_pqSurfaceActivation.HasTransition();
    const bool noPendingFpa = controller && !controller->PendingFirstPresentationAuthority();
    const bool promotionConsumed = controller && controller->FirstPresentationPromotionConsumed();
    const auto targets = GetPresentationTargetAuthority().Snapshot();
    const bool activeTarget = targets.active.has_value();
    const bool activeTargetLifecycle = activeTarget &&
        targets.active->lifecycle == KODI::VIDEO::PresentationTargetLifecycle::ACTIVE;
    const bool noPreparingTarget = !targets.preparing;
    auto* const committed = activeTarget
        ? controller->FindCommittedRuntimeForPresentationTarget(
              targets.active->generation, targets.active->identity)
        : nullptr;
    const bool exactExecutionRuntime = committed && controller &&
        committed == controller->CurrentExecutionRuntime();
    const bool runtimeActive = runtime && runtime->IsActive();
    const bool videoOnly = runtime && runtime->IsVideoOnlyDiagnosticActive();
    const bool videoExpected = runtime && runtime->IsVideoFrameExpected();
    const bool targetGenerationMatches = runtime && activeTarget &&
        runtime->OutputPresentationTargetGeneration() == targets.active->generation.value;
    const bool targetIdentityMatches = runtime && activeTarget &&
        runtime->OutputPresentationTargetIdentity() == targets.active->identity;
    // `current` is the exact snapshot observed for this diagnostic, whether it was
    // captured by the continuation branch or fetched for observation alone.
    const bool currentValid = current.IsCurrent();
    const bool ticketPresent = ticket.has_value();
    const bool ticketValidationKnown = lateTTicketValidationEvaluated;
    const bool ticketValid = ticketValidationKnown && lateTTicketWasValid;
    const auto presentedSource = lateTPresentedSource;
    const bool presentedSourceMatches = lateTPresentedSourceMatched;
    set(0, currentTReadyForLateContinuation);
    set(1, !firstCandidatePresentation);
    set(2, runtime != nullptr);
    set(3, controllerActive);
    set(4, controllerExecuting);
    set(5, noActivation);
    set(6, noStagedSuccessor);
    set(7, noSurfaceTransition);
    set(8, noPendingFpa);
    set(9, promotionConsumed);
    set(10, activeTarget);
    set(11, activeTargetLifecycle);
    set(12, noPreparingTarget);
    set(13, exactExecutionRuntime);
    set(14, runtimeActive);
    set(15, videoOnly);
    set(16, videoExpected);
    set(17, targetGenerationMatches);
    set(18, targetIdentityMatches);
    set(19, currentValid);
    set(20, ticketPresent);
    set(21, ticketValid);
    set(22, lateTCurrent ? lateTPresentedSourceWasPresent : presentedSource.has_value());
    set(23, presentedSourceMatches);
    set(24, runtime && committed == runtime);
    set(25, m_renderManager != nullptr);
    set(26, presentation.active && presentationTarget && !presentation.preparing &&
                presentation.active->lifecycle ==
                    KODI::VIDEO::PresentationTargetLifecycle::ACTIVE &&
                presentationTarget->generation == presentation.active->generation &&
                presentationTarget->identity == presentation.active->identity);
    set(27, lateTRuntimeBeforePublish && lateTRuntimeBeforePublish == runtime);
    uint64_t unknown{};
    if (!ticketValidationKnown)
      unknown |= uint64_t{1} << 21;
    if (!lateTPresentedSourceEvaluated)
      unknown |= (uint64_t{1} << 22) | (uint64_t{1} << 23);
    const uint64_t failed = allPredicates & ~(passed | unknown);
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::VIDEO_DIAGNOSTIC,
        KODI::UTILS::FlightEvent::STATE,
        lateTContinuationInvoked ? 1 : 0,
        static_cast<uint16_t>(KODI::UTILS::FlightVideoProgressReason::
                                  PRESENT_RENDER_CONTINUATION),
        {source.epoch, source.sequence, source.timelineGeneration,
         ticket ? ticket->identity.authorityGeneration : 0,
         ticket ? ticket->identity.value : 0, passed, failed, unknown,
         runtime ? runtime->OwnerInstanceIdentity().value : 0,
         runtime ? runtime->Generation() : 0, producerReconciliationAttempted,
         static_cast<uint64_t>(reconciledCurrentT) |
             (static_cast<uint64_t>(lateTRuntimeBeforePublish != nullptr) << 1) |
             (static_cast<uint64_t>(lateTContinuationInvoked) << 2)});
  }
}

// PQ/first-candidate readiness and image-description state (reason 122).
void CWinSystemWaylandVulkan::RecordPresentRenderPqReadiness(
    VulkanRuntimeBundle* runtime,
    const std::optional<KODI::VIDEO::PresentationTargetInstance>& presentationTarget,
    PqFrameReadiness pqReadiness,
    bool firstCandidatePresentation)
{
  const auto descriptionOwner = runtime
                                    ? runtime->CandidateImageDescription()
                                    : decltype(runtime->CandidateImageDescription()){};
  const auto description = descriptionOwner
                              ? std::optional{descriptionOwner->GetSnapshot()}
                              : std::nullopt;
  const auto* const target = runtime && runtime->WaylandTarget() &&
                                     runtime->WaylandTarget()->Target().IsReady()
                                 ? &runtime->WaylandTarget()->Target().Identity()
                                 : nullptr;
  const auto policy = runtime ? runtime->OutputPolicy() : std::nullopt;
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE,
      static_cast<uint16_t>(pqReadiness), 122,
      {runtime ? runtime->OwnerInstanceIdentity().value : 0,
       runtime ? runtime->Generation() : 0,
       presentationTarget ? presentationTarget->generation.value : 0,
       target ? target->surface.generation : 0,
       target ? target->drawable.value : 0,
       target ? target->swapchainGeneration : 0,
       policy ? policy->authorityIdentity : 0, policy ? policy->generation : 0,
       description ? static_cast<uint64_t>(description->attachmentState) : 0,
       description ? description->identity.capabilityGeneration : 0,
       static_cast<uint64_t>(m_runtimeController &&
                             m_runtimeController->PendingFirstPresentationAuthority()),
       static_cast<uint64_t>(m_pqSurfaceActivation.Phase()) |
           (static_cast<uint64_t>(runtime && runtime->IsActive()) << 8U) |
           (static_cast<uint64_t>(m_runtimeRecipeUpdatePending) << 9U) |
           (static_cast<uint64_t>(firstCandidatePresentation) << 10U)});
}

// Steady-state scheduler eligibility probe and producer facts.
void CWinSystemWaylandVulkan::RecordPresentRenderSchedulerEligibility(
    const PresentRenderEligibilityDiagnosticFacts& facts)
{
  auto* const runtime = facts.runtime;
  const bool videoAdmissionIdle = facts.videoAdmissionIdle;
  const auto& probe = *facts.probe;
  const uint64_t presentationFeedbackId = facts.presentationFeedbackId;
  const uint64_t progressionCallsThisOpportunity = facts.progressionCallsThisOpportunity;
  const uint64_t producerObservationStatus = facts.producerObservationStatus;
  const bool producerFactsObserved = facts.producerFactsObserved;
  const auto& producerWorkIdentity = facts.producerWorkIdentity;
  const uint64_t producerFactFlags = facts.producerFactFlags;
  const uint64_t producerPendingTicketAuthority = facts.producerPendingTicketAuthority;
  const uint64_t producerPendingTicketValue = facts.producerPendingTicketValue;
  const auto appIteration = KODI::UTILS::CurrentFlightApplicationIteration();
  const auto runtimeOwner = runtime ? runtime->OwnerInstanceIdentity().value : 0;
  const auto runtimeGeneration = runtime ? runtime->Generation() : 0;
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::GUI_APPLICATION,
      videoAdmissionIdle ? KODI::UTILS::FlightEvent::ADMIT : KODI::UTILS::FlightEvent::REJECT,
      videoAdmissionIdle ? 1 : 0,
      static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::APPLICATION_SCHEDULER_ELIGIBILITY),
      {KODI::UTILS::NextFlightDiagnosticIdentity(), appIteration, runtimeOwner,
       runtimeGeneration, probe.EvaluatedMask(), probe.PassedMask(),
       probe.FirstFailedPredicate(), presentationFeedbackId, progressionCallsThisOpportunity,
       producerObservationStatus,
       producerFactsObserved ? producerWorkIdentity.workGeneration : 0,
       producerFactsObserved ? producerWorkIdentity.sourceSequence : 0});
  if (producerFactsObserved)
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::GUI_APPLICATION, KODI::UTILS::FlightEvent::STATE,
        producerObservationStatus,
        static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::APPLICATION_SCHEDULER_ELIGIBILITY),
        {appIteration, runtimeOwner, runtimeGeneration, producerWorkIdentity.sourceEpoch,
         producerWorkIdentity.sourceSequence, producerWorkIdentity.timelineGeneration,
         producerPendingTicketAuthority, producerPendingTicketValue,
         producerWorkIdentity.workGeneration, producerFactFlags,
         producerWorkIdentity.executionContextGeneration,
         producerWorkIdentity.targetGeneration});
}

// Post-presentation route and closeout records (reasons 320/297).
void CWinSystemWaylandVulkan::RecordPresentRenderCloseout(
    const PresentRenderCloseoutDiagnosticFacts& facts)
{
  auto* const runtime = facts.runtime;
  const auto& presentationTarget = *facts.presentationTarget;
  const bool rendered = facts.rendered;
  const bool videoLayer = facts.videoLayer;
  const auto disposition = facts.disposition;
  const uint64_t presentOpportunityIdentity = facts.presentOpportunityIdentity;
  const uint64_t presentOpportunityStartNs = facts.presentOpportunityStartNs;
  const auto& target = *facts.target;
  const uint64_t targetGeneration = facts.targetGeneration;
  const uint64_t presentationFeedbackId = facts.presentationFeedbackId;
  const uint64_t outputOwner = runtime ? runtime->OwnerInstanceIdentity().value : 0;
  const uint64_t outputRuntime = runtime ? runtime->Generation() : 0;
  const auto* const sdrOutput = runtime ? runtime->OutputGraph() : nullptr;
  const auto* const sdrCoordinator = runtime && runtime->PresentationGraph()
                                         ? &runtime->PresentationGraph()->Coordinator()
                                         : nullptr;
  const uint16_t route = !runtime ? 1 : !presentationTarget ? 2
                         : runtime->PqOutputContract() ? 3
                         : !sdrOutput ? 4
                         : !sdrOutput->Publication().Current().has_value() ? 5 : 6;
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE,
      route, 320,
      {presentOpportunityIdentity, KODI::UTILS::CurrentFlightApplicationIteration(),
       outputOwner, outputRuntime, static_cast<uint64_t>(runtime != nullptr),
       static_cast<uint64_t>(presentationTarget.has_value()),
       static_cast<uint64_t>(runtime && runtime->PqOutputContract().has_value()),
       static_cast<uint64_t>(sdrOutput != nullptr),
       static_cast<uint64_t>(sdrOutput && sdrOutput->Publication().Current().has_value()),
       static_cast<uint64_t>(sdrCoordinator != nullptr),
       static_cast<uint64_t>(sdrCoordinator && sdrCoordinator->IsPending()),
       static_cast<uint64_t>(HasFrameCallbackTraceRequest()) |
           (static_cast<uint64_t>(rendered) << 1U) |
           (static_cast<uint64_t>(videoLayer) << 2U)});
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE,
      static_cast<uint16_t>(disposition), 297,
      {presentOpportunityIdentity,
       presentOpportunityStartNs,
       KODI::UTILS::CurrentFlightApplicationIteration(),
       outputOwner,
       outputRuntime,
       target.surface.generation,
       target.drawable.value,
       targetGeneration,
       presentationFeedbackId,
       FrameCallbackTraceGeneration(),
       OutstandingNativePresentationFeedbackCount(),
       static_cast<uint64_t>(HasFrameCallbackTraceRequest()) |
           (static_cast<uint64_t>(rendered) << 1U) |
           (static_cast<uint64_t>(videoLayer) << 2U)});
}

// Output owner snapshot, stop dependencies, stop reason and blocked work.
void CWinSystemWaylandVulkan::RecordPresentRenderOwnerStop(
    const PresentRenderOwnerStopDiagnosticFacts& facts)
{
  auto* const runtime = facts.runtime;
  const auto& presentationTarget = *facts.presentationTarget;
  const uint64_t presentationFeedbackId = facts.presentationFeedbackId;
  const bool presentationFeedbackCancelledForCallbackRetry =
      facts.presentationFeedbackCancelledForCallbackRetry;
  const auto& postTargets = *facts.postTargets;
  const auto disposition = facts.disposition;
  const auto pqReadiness = facts.pqReadiness;
  const bool retryAfterFrameCallback = facts.retryAfterFrameCallback;
  const uint64_t presentOpportunityIdentity = facts.presentOpportunityIdentity;
  const uint64_t progressionCallsThisOpportunity = facts.progressionCallsThisOpportunity;
  uint64_t pendingFlags{};
  if (m_runtimeRecipeUpdatePending)
    pendingFlags |= uint64_t{1} << 0;
  if (m_runtimeController && m_runtimeController->StagedExecutionRuntime())
    pendingFlags |= uint64_t{1} << 1;
  if (runtime && runtime->PqPresentationGraph() && runtime->PqPresentationGraph()->IsPending())
    pendingFlags |= uint64_t{1} << 2;
  if (HasFrameCallbackTraceRequest())
    pendingFlags |= uint64_t{1} << 3;
  if (presentationFeedbackId != 0 && !presentationFeedbackCancelledForCallbackRetry)
    pendingFlags |= uint64_t{1} << 4;
  if (postTargets.retiring)
    pendingFlags |= uint64_t{1} << 5;
  if (m_runtimeController && m_runtimeController->PendingFirstPresentationAuthority())
    pendingFlags |= uint64_t{1} << 6;
  if (disposition == VulkanRuntimeBundle::VulkanNativePresentationDisposition::DEFER_SURFACE_COMMIT)
    pendingFlags |= uint64_t{1} << 7;
  uint16_t firstBlocker{};
  uint16_t nextEdge{};
  if (disposition == VulkanRuntimeBundle::VulkanNativePresentationDisposition::DEFER_SURFACE_COMMIT)
  {
    firstBlocker = 1; // exact surface-commit defer decision is recorded separately as reason 117
    nextEdge = HasFrameCallbackTraceRequest() ? 1 : 2;
  }
  else if (pqReadiness == PqFrameReadiness::WAITING)
  {
    firstBlocker = 2;
    nextEdge = 3;
  }
  else if (m_runtimeRecipeUpdatePending)
  {
    firstBlocker = 3;
    nextEdge = 4;
  }
  else if (pendingFlags & (uint64_t{1} << 5))
  {
    firstBlocker = 4;
    nextEdge = 5;
  }
  else if (retryAfterFrameCallback)
  {
    firstBlocker = 6; // exact callback completion schedules the next acquire opportunity
    nextEdge = 1;
  }
  else if (pendingFlags & (uint64_t{1} << 3))
  {
    firstBlocker = 5;
    nextEdge = 1;
  }
  const auto* const gui = runtime ? runtime->GuiGraph() : nullptr;
  const auto* const outputGraph = runtime ? runtime->OutputGraph() : nullptr;
  const auto* const presenter = runtime && runtime->PresentationGraph()
                                    ? &runtime->PresentationGraph()->Coordinator()
                                    : nullptr;
  const auto* const currentSdr = outputGraph && outputGraph->Publication().Current()
                                     ? &*outputGraph->Publication().Current() : nullptr;
  const auto& lastSdr = runtime ? runtime->LastPresentedOutputForDiagnostics()
                                : std::optional<KODI::RENDERING::VULKAN::VulkanOutputTargetHandle>{};
  const auto& currentHandle = currentSdr
                                  ? currentSdr->view.handle
                                  : KODI::RENDERING::VULKAN::VulkanOutputTargetHandle{};
  const auto& lastHandle = lastSdr
                               ? *lastSdr
                               : KODI::RENDERING::VULKAN::VulkanOutputTargetHandle{};
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE,
      static_cast<uint16_t>(currentSdr != nullptr),
      static_cast<uint16_t>(KODI::UTILS::FlightGenericSdrPresentReason::
                                PRESENT_RENDER_OUTPUT_OWNER_SNAPSHOT),
      {presentOpportunityIdentity, static_cast<uint64_t>(currentSdr != nullptr),
       currentHandle.poolGeneration, currentHandle.slot, currentHandle.slotGeneration,
       currentHandle.targetGeneration, currentHandle.imageGeneration,
       static_cast<uint64_t>(lastSdr.has_value()), lastHandle.poolGeneration,
       lastHandle.slot, lastHandle.slotGeneration, lastHandle.targetGeneration});
  const auto postOwnerTargets = GetPresentationTargetAuthority().Snapshot();
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE,
      1, static_cast<uint16_t>(KODI::UTILS::FlightGenericSdrPresentReason::
                                   PRESENT_RENDER_STOP_DEPENDENCIES),
      {presentOpportunityIdentity, FrameCallbackTraceGeneration(),
       static_cast<uint64_t>(HasFrameCallbackTraceRequest()),
       OutstandingNativePresentationFeedbackCount(),
       runtime && runtime->FrameCoordinator()
           ? static_cast<uint64_t>(runtime->FrameCoordinator()->State()) + 1 : 0,
       0, // retired split SDR executor state
       static_cast<uint64_t>(currentSdr != nullptr),
       static_cast<uint64_t>(m_runtimeRecipeUpdatePending),
       postOwnerTargets.active ? postOwnerTargets.active->generation.value : 0,
       postOwnerTargets.preparing ? postOwnerTargets.preparing->generation.value : 0,
       presenter ? static_cast<uint64_t>(presenter->IsPending()) : 0,
       static_cast<uint64_t>(disposition)});
  uint64_t stopFlags{};
  stopFlags |= static_cast<uint64_t>(HasFrameCallbackTraceRequest()) << 0U;
  stopFlags |= static_cast<uint64_t>(OutstandingNativePresentationFeedbackCount() != 0) << 1U;
  stopFlags |= static_cast<uint64_t>(disposition ==
      VulkanRuntimeBundle::VulkanNativePresentationDisposition::SUBMITTED) << 2U;
  stopFlags |= static_cast<uint64_t>(pqReadiness == PqFrameReadiness::WAITING) << 3U;
  stopFlags |= static_cast<uint64_t>(m_runtimeRecipeUpdatePending) << 4U;
  const uint16_t stopReason = disposition ==
          VulkanRuntimeBundle::VulkanNativePresentationDisposition::SUBMITTED ? 1
      : disposition == VulkanRuntimeBundle::VulkanNativePresentationDisposition::FAILED ? 2
      : pqReadiness == PqFrameReadiness::WAITING ? 3
      : !runtime ? 4
      : !presentationTarget ? 5
      : HasFrameCallbackTraceRequest() ? 6
      : 0;
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE,
      stopReason, static_cast<uint16_t>(KODI::UTILS::FlightGenericSdrPresentReason::
                                            PRESENT_RENDER_OWNER_STOP),
      {presentOpportunityIdentity, KODI::UTILS::CurrentFlightApplicationIteration(),
       progressionCallsThisOpportunity,
       static_cast<uint64_t>(disposition ==
           VulkanRuntimeBundle::VulkanNativePresentationDisposition::SUBMITTED),
       stopFlags, runtime ? runtime->OwnerInstanceIdentity().value : 0,
       runtime ? runtime->Generation() : 0,
       runtime && runtime->FrameCoordinator()
           ? static_cast<uint64_t>(runtime->FrameCoordinator()->State()) + 1 : 0,
       gui ? static_cast<uint64_t>(gui->Frame().State()) + 1 : 0,
       0 /* retired split composition state */,
       0, // retired split SDR executor state
       presenter ? static_cast<uint64_t>(presenter->IsPending()) : 0});
  if (pendingFlags != 0)
  {
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::GUI_OUTPUT_LIFECYCLE,
        KODI::UTILS::FlightEvent::DEFER, firstBlocker,
        static_cast<uint16_t>(KODI::UTILS::FlightGuiOutputReason::BLOCKED_WORK),
        {KODI::UTILS::NextFlightDiagnosticIdentity(),
         KODI::UTILS::CurrentFlightApplicationIteration(),
         runtime ? runtime->OwnerInstanceIdentity().value : 0,
         runtime ? runtime->Generation() : 0,
         postTargets.active ? postTargets.active->generation.value : 0,
         postTargets.preparing ? postTargets.preparing->generation.value : 0,
         pendingFlags, static_cast<uint64_t>(pqReadiness), static_cast<uint64_t>(disposition),
         FrameCallbackTraceGeneration(), presentationFeedbackId, nextEdge});
  }
}

// Records why PublishCurrentVideoFrame could not resolve the video frame. The reason feeds only
// the records and log levels below; each distinct rejection is logged once.
void CWinSystemWaylandVulkan::NoteVideoGeometryResolutionRejection(
    const KODI::VIDEO::VideoPresentationInfo& presentation,
    KODI::UTILS::FlightVideoFrameResolutionReason& videoFrameResolutionReason, const char* reason,
    VulkanRuntimeBundle& owner)
{
  using ResolutionReason = KODI::UTILS::FlightVideoFrameResolutionReason;
  if (std::strcmp(reason, "PRESENTATION_INVALID") == 0)
    videoFrameResolutionReason = ResolutionReason::PRESENTATION_INVALID;
  else if (std::strcmp(reason, "RETAINED_WORK_NOT_ELIGIBLE") == 0)
    videoFrameResolutionReason = ResolutionReason::RETAINED_WORK_NOT_ELIGIBLE;
  else if (std::strcmp(reason, "GEOMETRY_PUBLICATION_ABSENT") == 0)
    videoFrameResolutionReason = ResolutionReason::GEOMETRY_PUBLICATION_ABSENT;
  else if (std::strcmp(reason, "GEOMETRY_PUBLICATION_INVALID") == 0)
    videoFrameResolutionReason = ResolutionReason::GEOMETRY_PUBLICATION_INVALID;
  else if (std::strcmp(reason, "PUBLICATION_FRAME_IDENTITY_MISMATCH") == 0)
    videoFrameResolutionReason = ResolutionReason::PUBLICATION_FRAME_IDENTITY_MISMATCH;
  else if (std::strcmp(reason, "RENDERER_EXECUTION_GENERATION_ABSENT") == 0)
    videoFrameResolutionReason = ResolutionReason::RENDERER_EXECUTION_GENERATION_ABSENT;
  else if (std::strcmp(reason, "COMPOSITION_GRAPH_ABSENT") == 0)
    videoFrameResolutionReason = ResolutionReason::COMPOSITION_GRAPH_ABSENT;
  else if (std::strcmp(reason, "EXACT_COMPLETED_VIDEO_TARGET_ABSENT") == 0)
    videoFrameResolutionReason = ResolutionReason::EXACT_COMPLETED_VIDEO_TARGET_ABSENT;
  else if (std::strcmp(reason, "EXACT_COMPLETED_VIDEO_TARGET_INVALID") == 0)
    videoFrameResolutionReason = ResolutionReason::EXACT_COMPLETED_VIDEO_TARGET_INVALID;
  else if (std::strcmp(reason, "RUNTIME_TARGET_IDENTITY_INVALID") == 0)
    videoFrameResolutionReason = ResolutionReason::RUNTIME_TARGET_IDENTITY_INVALID;
  else if (std::strcmp(reason, "RUNTIME_TARGET_GENERATION_ABSENT") == 0)
    videoFrameResolutionReason = ResolutionReason::RUNTIME_TARGET_GENERATION_ABSENT;
  else if (std::strcmp(reason, "RENDER_MANAGER_WORK_TICKET_REVOKED") == 0)
    videoFrameResolutionReason = ResolutionReason::RENDER_MANAGER_WORK_TICKET_REVOKED;
  else if (std::strcmp(reason, "CANONICAL_GEOMETRY_OR_PLACEMENT_REJECTED") == 0)
    videoFrameResolutionReason = ResolutionReason::CANONICAL_GEOMETRY_OR_PLACEMENT_REJECTED;
  if (!KODI::UTILS::VideoDiagnosticControl::ShouldLogCategory(
          KODI::UTILS::VideoDiagnosticCategory::VIDEO, LOGDEBUG))
    return;
  const auto key = std::string(reason) + ":" +
                   std::to_string(presentation.identity.epoch) + ":" +
                   std::to_string(presentation.identity.sequence) + ":" +
                   std::to_string(presentation.identity.timelineGeneration) + ":" +
                   std::to_string(owner.OwnerInstanceIdentity().value) + ":" +
                   std::to_string(owner.Generation());
  if (key == m_lastVideoGeometryResolutionDiagnostic)
    return;
  const auto completedTarget = owner.VideoGraph()
                                   ? owner.VideoGraph()->ObserveExactPublication(
                                         presentation.identity, std::nullopt,
                                         presentation.rendererCapabilities
                                             .rendererExecutionGeneration)
                                   : std::nullopt;
  KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
      KODI::UTILS::VideoDiagnosticCategory::VIDEO, LOGINFO,
      "VIDEO-GEOMETRY-RESOLUTION result=REJECTED reason={} frame={}:{}:{} "
      "handle={} runtimeOwner={} runtimeGeneration={} rendererExecutionGeneration={} "
      "publicationPresent={} publicationValid={} publicationFrameMatches={} "
      "compositionGraph={} videoGraph={} completedTargetPresent={} "
      "completedTargetValid={} targetIdentityValid={} targetGeneration={} outputExtent={}:{}",
      reason, presentation.identity.epoch, presentation.identity.sequence,
      presentation.identity.timelineGeneration, presentation.handle.ToString(),
      owner.OwnerInstanceIdentity().value, owner.Generation(),
      presentation.rendererCapabilities.rendererExecutionGeneration,
      presentation.geometryPublication.has_value(),
      presentation.geometryPublication && presentation.geometryPublication->IsStructurallyValid(),
      presentation.geometryPublication &&
          presentation.geometryPublication->frame == presentation.identity,
      owner.CompositionGraph() != nullptr, owner.VideoGraph() != nullptr,
      completedTarget.has_value(),
      completedTarget && completedTarget->IsStructurallyValid() &&
          completedTarget->key.source == presentation.identity,
      owner.OutputPresentationTargetIdentity().IsValid(),
      owner.OutputPresentationTargetGeneration(),
      owner.CompositionGraph() ? owner.CompositionGraph()->Extent().width : 0,
      owner.CompositionGraph() ? owner.CompositionGraph()->Extent().height : 0);
  m_lastVideoGeometryResolutionDiagnostic = key;
}

// Video frame input resolution and state records (VIDEO_FRAME_INPUT_RESOLUTION/_STATE).
void CWinSystemWaylandVulkan::RecordPublishVideoFrameInput(const PublishVideoFrameInputFacts& facts)
{
  auto* const runtime = facts.runtime;
  const auto& presentation = *facts.presentation;
  const auto videoFrameResolutionReason = facts.videoFrameResolutionReason;
  const bool videoExpected = facts.videoExpected;
  const auto& currentFrame = *facts.currentFrame;
  const auto ticket = presentation.workTicket;
  const bool ticketValid = ticket &&
      m_renderManager->ValidateVideoPresentationWorkTicket(*ticket);
  std::optional<KODI::VIDEO::VideoFieldOutputOperationIdentity> selectedFieldOperation;
  bool selectedFieldOperationValid = true;
  if (presentation.selectedFieldSample)
  {
    selectedFieldOperation = KODI::VIDEO::MakeVideoFieldOutputOperationIdentity(
        presentation.fieldRequirement, presentation.identity,
        presentation.rendererCapabilities.rendererExecutionGeneration,
        runtime->Generation(), presentation.selectedFieldSample->identity.ordinal);
    selectedFieldOperationValid = selectedFieldOperation &&
                                  selectedFieldOperation->sample ==
                                      *presentation.selectedFieldSample;
  }
  const auto exactT = runtime->VideoGraph() && presentation.IsCurrent() && ticket &&
                              selectedFieldOperationValid
                          ? runtime->VideoGraph()->ObserveExactPublication(
                                presentation.identity, selectedFieldOperation,
                                presentation.rendererCapabilities.rendererExecutionGeneration)
                          : std::nullopt;
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::VIDEO_DIAGNOSTIC,
      KODI::UTILS::FlightEvent::STATE,
      static_cast<uint16_t>(videoFrameResolutionReason),
      static_cast<uint16_t>(KODI::UTILS::FlightVideoProgressReason::
                                VIDEO_FRAME_INPUT_RESOLUTION),
      {KODI::UTILS::CurrentFlightDiagnosticOpportunityIdentity(),
       runtime->OwnerInstanceIdentity().value, runtime->Generation(),
       presentation.identity.epoch, presentation.identity.sequence,
       presentation.identity.timelineGeneration,
       ticket ? ticket->identity.authorityGeneration : 0,
       ticket ? ticket->identity.value : 0,
       exactT && exactT->IsStructurallyValid() && exactT->key.workTicket == ticket
           ? exactT->key.targetGeneration
           : 0,
       exactT && exactT->IsStructurallyValid() && exactT->key.workTicket == ticket
           ? exactT->key.imageGeneration
           : 0,
       runtime->OutputPresentationTargetGeneration(),
       runtime->VideoGraph() ? runtime->VideoGraph()->ExecutionContext().contextGeneration : 0});
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::VIDEO_DIAGNOSTIC,
      KODI::UTILS::FlightEvent::STATE,
      static_cast<uint16_t>(videoFrameResolutionReason),
      static_cast<uint16_t>(KODI::UTILS::FlightVideoProgressReason::
                                VIDEO_FRAME_INPUT_STATE),
      {KODI::UTILS::CurrentFlightDiagnosticOpportunityIdentity(),
       static_cast<uint64_t>(videoExpected), static_cast<uint64_t>(presentation.IsCurrent()),
       static_cast<uint64_t>(ticketValid),
       static_cast<uint64_t>(exactT && exactT->IsStructurallyValid() &&
                             exactT->key.workTicket == ticket),
       static_cast<uint64_t>(currentFrame.has_value()),
       runtime->FrameCoordinator()
           ? static_cast<uint64_t>(runtime->FrameCoordinator()->State())
           : 0,
       static_cast<uint64_t>(runtime->CompositionGraph() != nullptr),
       static_cast<uint64_t>(runtime->VideoGraph() != nullptr),
       static_cast<uint64_t>(runtime->IsActive()),
       runtime->OutputPresentationTargetGeneration(), runtime->Generation()});
}

// Unresolved video geometry: logged once per distinct reason, at debug level for transient
// and pending cases and as a warning for structural rejections.
void CWinSystemWaylandVulkan::LogVideoGeometryRejection(
    VulkanRuntimeBundle* runtime, const KODI::VIDEO::VideoPresentationInfo& presentation,
    KODI::UTILS::FlightVideoFrameResolutionReason videoFrameResolutionReason)
{
  const int reason =
              !presentation.IsValid()                                                                 ? 0
              : !presentation.current &&
                        presentation.presentationEligibility !=
                            KODI::VIDEO::VideoPresentationEligibilityState::ELIGIBLE
                  ? 0
      : !presentation.geometryPublication                                                     ? 1
      : !runtime->CompositionGraph()                                                          ? 2
      : !presentation.geometryPublication->IsStructurallyValid()                              ? 3
      : presentation.geometryPublication->frame != presentation.identity                      ? 4
      : !runtime->OutputPresentationTargetIdentity().IsValid() ||
                runtime->OutputPresentationTargetGeneration() == 0
          ? 5
          : 6;
  if (reason != m_lastVideoGeometryRejectReason)
  {
    static constexpr const char* reasons[]{"PRESENTATION_NOT_CURRENT",  "PUBLICATION_ABSENT",
                                           "COMPOSITION_TARGET_ABSENT", "PUBLICATION_INVALID",
                                           "FRAME_IDENTITY_MISMATCH",   "EXECUTION_TARGET_ABSENT",
                                           "RESOLUTION_REJECTED",       "NO_RESOLVED_FRAME_YET"};
    using ResolutionReason = KODI::UTILS::FlightVideoFrameResolutionReason;
    const bool exactVideoTargetPending =
        videoFrameResolutionReason == ResolutionReason::EXACT_COMPLETED_VIDEO_TARGET_ABSENT;
    // A seek or flush revokes the selected frame's work, and its exact target is produced a
    // pass later: the next frame resolves. Structural rejections remain warnings.
    // RESOLVED with no current frame means nothing was resolved this pass (for example the
    // first pass of a new epoch), not that resolution refused the frame.
    const bool notYetResolved =
        reason == 6 && videoFrameResolutionReason == ResolutionReason::RESOLVED;
    const bool transientResolution =
        notYetResolved ||
        (reason == 6 &&
         (videoFrameResolutionReason == ResolutionReason::PRESENTATION_INVALID ||
          videoFrameResolutionReason == ResolutionReason::RETAINED_WORK_NOT_ELIGIBLE ||
          videoFrameResolutionReason == ResolutionReason::RENDER_MANAGER_WORK_TICKET_REVOKED));
    CLog::Log(reason <= 2 || reason == 5 || exactVideoTargetPending || transientResolution
                  ? LOGDEBUG
                  : LOGWARNING,
              "VIDEO-GEOMETRY-REJECT reason={} resolution={} frame={}:{}:{} semantic={} "
              "targetGeneration={}",
              exactVideoTargetPending ? "EXACT_COMPLETED_VIDEO_TARGET_ABSENT"
              : notYetResolved        ? reasons[7]
                                      : reasons[reason],
              static_cast<int>(videoFrameResolutionReason), presentation.identity.epoch,
              presentation.identity.sequence, presentation.identity.timelineGeneration,
              presentation.geometryPublication
                  ? presentation.geometryPublication->semantic.identity.value
                  : 0,
              runtime->OutputPresentationTargetGeneration());
    m_lastVideoGeometryRejectReason = reason;
  }
}

// G2-SW08a: retained-route ownership at an owner transition. Diagnostic only.
void CWinSystemWaylandVulkan::TraceRetainedVideoRoutes(
    const char* phase, bool bridgeAccepted, VulkanRuntimeBundle* runtime,
    const std::optional<VideoPictureIdentity>& previousRuntimeSource,
    const std::optional<VideoPictureIdentity>& selectedSource)
{
  if (!KODI::UTILS::CAUSAL::Enabled() || previousRuntimeSource == selectedSource ||
      std::this_thread::get_id() != m_runtimeOwnerThread || !runtime->IsActive() ||
      runtime != m_runtimeController->CurrentExecutionRuntime() || !runtime->PqOutputContract() ||
      !runtime->VideoGraph() || !runtime->FrameCoordinator() || !runtime->PqOutputGraph() ||
      !runtime->PqPresentationGraph())
    return;
  const auto retained = m_renderManager->GetRetainedVideoPresentationInfo();
  if (!retained || !retained->workTicket ||
      m_renderManager->ObserveUnsubmittedRetainedVideoPredecessor(retained->identity) !=
          retained->workTicket)
    return;
  const auto& ticket = *retained->workTicket;
  const auto* const producer = runtime->VideoGraph();
  if (ticket.runtimeOwnerIdentity != runtime->OwnerInstanceIdentity().value ||
      ticket.runtimeGeneration != runtime->Generation() ||
      ticket.executionContextGeneration != producer->ExecutionContext().contextGeneration ||
      ticket.presentationTargetGeneration != runtime->OutputPresentationTargetGeneration() ||
      ticket.presentationTargetIdentity != runtime->OutputPresentationTargetIdentity())
    return;
  const auto producerState = producer->ObserveProducerState();
  const auto publications = producer->ObserveCurrentAndExactPublication(
      ticket.source, std::nullopt, ticket.rendererExecutionGeneration);
  const auto* const coordinator = runtime->FrameCoordinator();
  const auto& pq = runtime->PqOutputGraph()->Publication();
  const auto* const graph = runtime->PqPresentationGraph();
  const auto& reserved = pq.ReservedIdentity();
  const auto& published = pq.Current();
  const auto* const ready = graph->ReadyOutput();
  const auto& permit = graph->ActivePermit();
  const auto& acquirePermit = graph->PendingOutputAcquirePermit();
  const auto* const copy = graph->PendingOutputCopy();
  const auto matchesOutput = [&ticket](const KODI::RENDERING::VULKAN::VulkanCompletedPqOutput* output) {
    return output && output->workTicket == std::optional{ticket} &&
           output->videoSourceIdentity == std::optional{ticket.source};
  };
  const auto matchesPermit = [&ticket](const auto& observed) {
    return observed && observed->workTicket == ticket;
  };
  const auto exactHeld = [&](const KODI::RENDERING::VULKAN::VulkanCompletedPqOutput* output) {
    return matchesOutput(output) && m_ownerPresentationRelease &&
           m_ownerPresentationRelease->manager == m_renderManager &&
           ObserveHeldVideoOutput(output) == std::optional{m_ownerPresentationRelease->output};
  };
  const bool exactT = publications.exact && publications.exact->IsStructurallyValid() &&
                      publications.exact->key.workTicket == std::optional{ticket} &&
                      publications.exact->key.executionContext == producer->ExecutionContext();
  KODI_VIDEO_DIAGNOSTIC_LOG(LOGDEBUG,
      "G2-SW08A RETAINED_ROUTES phase={} accepted={} source={}:{}:{} authority={} ticket={} "
      "owner={} runtime={} context={} target={} iteration={} "
      "bridgeExact={} producerObserved={} producerPendingExact={} candidateExact={} "
      "producerReadOwned={} publicationObserved={} exactT={} currentTTicket={} "
      "fusedDependencyExact={} pendingPqExact={} queuedGuiExact={} coordinatorInputExact={} "
      "fusedCount={} pqReservedExact={} pqPublishedExact={} pqPublishedTicket={} "
      "readyExact={} permitExact={} acquirePermitExact={} copyPermitExact={} "
      "heldExact={} pendingReleaseExact={} latchSourceMatch={} nativePending={}",
      phase, bridgeAccepted, ticket.source.epoch, ticket.source.sequence,
      ticket.source.timelineGeneration, ticket.identity.authorityGeneration, ticket.identity.value,
      ticket.runtimeOwnerIdentity, ticket.runtimeGeneration, ticket.executionContextGeneration,
      ticket.presentationTargetGeneration, KODI::UTILS::CurrentFlightApplicationIteration(),
      runtime->HasPresentedVideoFrameExact(ticket.source, ticket),
      producerState.facts.has_value(),
      producerState.facts && producerState.facts->pendingWorkTicket == std::optional{ticket},
      producerState.facts && producerState.facts->preparedCandidateTicket == std::optional{ticket},
      producerState.facts && producerState.facts->outstandingReadOwnership,
      publications.status == KODI::RENDERING::VULKAN::VulkanRuntimeVideoGraph::OperationClaimStatus::ACQUIRED, exactT,
      publications.current && publications.current->key.workTicket
          ? publications.current->key.workTicket->identity.value : 0,
      coordinator->ObservePendingFusedExecutionDependency(ticket).has_value(),
      coordinator->ObservePendingPqOutputForTicket(ticket).has_value(),
      coordinator->QueuedVideoGuiWorkTicket() == std::optional{ticket},
      coordinator->InputVideoWorkTicketForDiagnostics() == std::optional{ticket},
      coordinator->PendingFusedTransactionCount(),
      reserved && reserved->workTicketIdentity == ticket.identity && reserved->source == ticket.source &&
          reserved->runtimeOwnerIdentity == ticket.runtimeOwnerIdentity &&
          reserved->runtimeGeneration == ticket.runtimeGeneration &&
          reserved->executionContextGeneration == ticket.executionContextGeneration,
      matchesOutput(published ? &*published : nullptr),
      published && published->workTicket ? published->workTicket->identity.value : 0,
      matchesOutput(ready), matchesPermit(permit), matchesPermit(acquirePermit),
      copy && matchesPermit(copy->permit), exactHeld(ready) || exactHeld(published ? &*published : nullptr),
      m_ownerPendingOutputRelease && m_ownerPendingOutputRelease->ticket == ticket,
      m_latchWindowTarget && m_latchWindowTarget->source == ticket.source, graph->IsPending());
}

// Successor coexistence gate report, logged once per distinct gate state.
void CWinSystemWaylandVulkan::ReportSuccessorGate(const SuccessorGateFacts& gate, const char* result,
                                                  const char* reason, bool routesEvaluated,
                                                  bool routePqTransition, bool routePqPreparation,
                                                  bool routePqParticipant, bool routeSdrEnvironment,
                                                  bool routeNonVideo)
{
  using namespace KODI::VIDEO;
  using namespace KODI::WINDOWING;
  const auto& active = *gate.active;
  const auto& desired = *gate.desired;
  const auto& presentation = *gate.presentation;
  const auto& coordinatorPending = *gate.coordinatorPending;
  const auto& coordinatorPendingCorrelation = *gate.coordinatorPendingCorrelation;
  const bool coordinatorHasPreparedActivation = gate.coordinatorHasPreparedActivation;
  std::vector<uint64_t> key;
  key.reserve(64);
  const auto appendTarget = [&](const auto& target) {
    key.push_back(target.has_value());
    if (!target)
      return;
    key.push_back(target->generation.value);
    key.push_back(target->identity.surface.generation);
    key.push_back(target->identity.drawable.value);
    key.push_back(static_cast<uint64_t>(target->identity.output.surfaceEncoding));
    key.push_back(static_cast<uint64_t>(target->identity.output.primaries));
    key.push_back(static_cast<uint64_t>(target->identity.output.transfer));
    key.push_back(static_cast<uint64_t>(target->identity.output.range));
    key.push_back(static_cast<uint64_t>(target->identity.output.targetEncoding));
    key.push_back(static_cast<uint64_t>(target->identity.formatAlpha.componentModel));
    key.push_back(static_cast<uint64_t>(target->identity.formatAlpha.precision));
    key.push_back(static_cast<uint64_t>(target->identity.formatAlpha.alpha));
    key.push_back(static_cast<uint64_t>(target->lifecycle));
  };
  appendTarget(presentation.active);
  appendTarget(presentation.preparing);
  appendTarget(presentation.retiring);
  key.push_back(coordinatorPendingCorrelation
                    ? coordinatorPendingCorrelation->coordinatorLifetimeIdentity.value
                    : 0);
  key.push_back(coordinatorPendingCorrelation
                    ? coordinatorPendingCorrelation->transitionGeneration
                    : 0);
  key.push_back(coordinatorPending
                    ? static_cast<uint64_t>(coordinatorPending->state) + 1
                    : 0);
  key.push_back(coordinatorPending && coordinatorPending->destructiveActivation.has_value());
  key.push_back(coordinatorHasPreparedActivation);
  key.push_back(coordinatorPending
                    ? coordinatorPending->authorization.identity.epoch
                    : 0);
  key.push_back(coordinatorPending
                    ? coordinatorPending->authorization.identity.sequence
                    : 0);
  key.push_back(coordinatorPending
                    ? coordinatorPending->authorization.identity.timelineGeneration
                    : 0);
  key.push_back(coordinatorPending
                    ? coordinatorPending->authorization.targetUse.has_value()
                    : 0);
  if (coordinatorPending && coordinatorPending->authorization.targetUse)
  {
    key.push_back(coordinatorPending->authorization.targetUse->targetGeneration.value);
    key.push_back(coordinatorPending->authorization.targetUse->targetIdentity.surface.generation);
    key.push_back(coordinatorPending->authorization.targetUse->targetIdentity.drawable.value);
  }
  if (coordinatorPending)
  {
    const auto& contracts = coordinatorPending->contracts;
    key.push_back(static_cast<uint64_t>(coordinatorPending->authorization.owner));
    key.push_back(static_cast<uint64_t>(contracts.participants));
    key.push_back(contracts.videoRenderTargetRequired);
    key.push_back(static_cast<uint64_t>(contracts.surface.encoding));
    key.push_back(contracts.surface.channelDepth);
    key.push_back(static_cast<uint64_t>(contracts.surface.range));
    key.push_back(static_cast<uint64_t>(contracts.metadata.primaries));
    key.push_back(static_cast<uint64_t>(contracts.metadata.transfer));
    key.push_back(static_cast<uint64_t>(contracts.metadata.range));
    key.push_back(static_cast<uint64_t>(contracts.gui.encoding));
    key.push_back(static_cast<uint64_t>(contracts.target.encoding));
    key.push_back(contracts.target.executionContextGeneration);
    key.push_back(contracts.outputWidth);
    key.push_back(contracts.outputHeight);
  }
  key.push_back(active.OwnerInstanceIdentity().value);
  key.push_back(active.Generation());
  key.push_back(active.OutputPresentationTargetGeneration());
  key.push_back(active.OutputPresentationTargetIdentity().surface.generation);
  key.push_back(active.OutputPresentationTargetIdentity().drawable.value);
  key.push_back(active.IsActive());
  key.push_back(active.CanAcceptNewWork());
  // Coalesce on the blocked transition, not on each incoming frame recipe. The diagnostic
  // payload still records the first observed desired source and intent; changes in those
  // frame-local identities do not create a warning/log event storm while the same coordinator
  // correlation remains blocked for the same reason. Coordinator state, exact pending output
  // contract, physical targets, result and blocker remain part of the key, so real owner
  // progression emits a new state and the eventual ALLOWED result emits the resolution.
  static_cast<void>(routesEvaluated);
  static_cast<void>(routePqTransition);
  static_cast<void>(routePqPreparation);
  static_cast<void>(routePqParticipant);
  static_cast<void>(routeSdrEnvironment);
  static_cast<void>(routeNonVideo);
  for (const char* cursor = result; *cursor != '\0'; ++cursor)
    key.push_back(static_cast<uint64_t>(*cursor));
  for (const char* cursor = reason; *cursor != '\0'; ++cursor)
    key.push_back(static_cast<uint64_t>(*cursor));
  if (key == m_lastSuccessorGateDiagnostic)
    return;
  m_lastSuccessorGateDiagnostic = std::move(key);

  const auto activeGeneration =
      presentation.active ? presentation.active->generation.value : uint64_t{0};
  const auto pendingTargetGeneration =
      coordinatorPending && coordinatorPending->authorization.targetUse
          ? coordinatorPending->authorization.targetUse->targetGeneration.value
          : uint64_t{0};
  KODI_VIDEO_DIAGNOSTIC_LOG(
      LOGINFO,
      "VULKAN-RUNTIME-SUCCESSOR-GATE result={} reason={} owner={} runtime={} activeTarget={} "
      "pending={}:{}:{} pendingOwner={} pendingSource={}:{}:{} pendingTarget={} "
      "pendingContract={}/{}/{}/{}/{} pendingExtent={}/{} pendingVideoTarget={} "
      "desiredCorrelation={}:{} desiredSource={}:{}:{} intent={} rendererGen={}/{}/{} "
      "displayGen={} settingsGen={} target={}/{}:{} desiredPolicy={}/{} activation={}/{}",
      result, reason, active.OwnerInstanceIdentity().value, active.Generation(), activeGeneration,
      coordinatorPendingCorrelation
          ? coordinatorPendingCorrelation->coordinatorLifetimeIdentity.value
          : 0,
      coordinatorPendingCorrelation ? coordinatorPendingCorrelation->transitionGeneration : 0,
      coordinatorPending ? static_cast<int>(coordinatorPending->state) : -1,
      coordinatorPending ? static_cast<int>(coordinatorPending->authorization.owner) : -1,
      coordinatorPending ? coordinatorPending->authorization.identity.epoch : 0,
      coordinatorPending ? coordinatorPending->authorization.identity.sequence : 0,
      coordinatorPending ? coordinatorPending->authorization.identity.timelineGeneration : 0,
      pendingTargetGeneration,
      coordinatorPending ? static_cast<int>(coordinatorPending->contracts.participants) : -1,
      coordinatorPending ? static_cast<int>(coordinatorPending->contracts.surface.encoding) : -1,
      coordinatorPending ? static_cast<int>(coordinatorPending->contracts.metadata.transfer) : -1,
      coordinatorPending ? static_cast<int>(coordinatorPending->contracts.gui.encoding) : -1,
      coordinatorPending ? static_cast<int>(coordinatorPending->contracts.target.encoding) : -1,
      coordinatorPending ? static_cast<int>(coordinatorPending->contracts.target.width) : 0,
      coordinatorPending ? static_cast<int>(coordinatorPending->contracts.target.height) : 0,
      coordinatorPending && coordinatorPending->contracts.videoRenderTargetRequired,
      desired.outputTransitionCorrelation
          ? desired.outputTransitionCorrelation->coordinatorLifetimeIdentity.value
          : 0,
      desired.outputTransitionCorrelation
          ? desired.outputTransitionCorrelation->transitionGeneration
          : 0,
      desired.videoOutputPreparationIntent
          ? desired.videoOutputPreparationIntent->sourceIdentity.epoch
          : 0,
      desired.videoOutputPreparationIntent
          ? desired.videoOutputPreparationIntent->sourceIdentity.sequence
          : 0,
      desired.videoOutputPreparationIntent
          ? desired.videoOutputPreparationIntent->sourceIdentity.timelineGeneration
          : 0,
      desired.videoOutputPreparationIntent
          ? desired.videoOutputPreparationIntent->intentGeneration
          : 0,
      desired.videoOutputPreparationIntent
          ? desired.videoOutputPreparationIntent->rendererLifecycleGeneration
          : 0,
      desired.videoOutputPreparationIntent
          ? desired.videoOutputPreparationIntent->rendererExecutionGeneration
          : 0,
      desired.videoOutputPreparationIntent
          ? desired.videoOutputPreparationIntent->rendererPolicyGeneration
          : 0,
      desired.videoOutputPreparationIntent
          ? desired.videoOutputPreparationIntent->displayPolicyGeneration
          : 0,
      desired.videoOutputPreparationIntent
          ? desired.videoOutputPreparationIntent->settingsPolicyGeneration
          : 0,
      desired.videoOutputPreparationIntent
          ? desired.videoOutputPreparationIntent->presentationTargetGeneration.value
          : 0,
      desired.videoOutputPreparationIntent
          ? desired.videoOutputPreparationIntent->presentationTargetIdentity.surface.generation
          : 0,
      desired.videoOutputPreparationIntent
          ? desired.videoOutputPreparationIntent->presentationTargetIdentity.drawable.value
          : 0,
      static_cast<int>(desired.outputPolicy.encoding), desired.outputPolicy.generation,
      coordinatorPending && coordinatorPending->destructiveActivation.has_value(),
      coordinatorHasPreparedActivation);
}

} // namespace KODI::WINDOWING::WAYLAND
