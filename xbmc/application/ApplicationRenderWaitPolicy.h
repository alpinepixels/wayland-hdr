/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "application/ApplicationWakeSignal.h"
#include "cores/VideoPlayer/VideoPresentationInfo.h"
#include "guilib/GUIProcessingObservation.h"
#include "windowing/WinSystem.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <tuple>

namespace KODI::APPLICATION
{
//! A native startup GUI producer may coalesce only an already completed recording
//! of the same window, animation time and GUI work generation. This does not grant
//! presentation or renderer readiness authority; explicit work always wins.
using StartupGuiFrameWitness = std::tuple<int, unsigned int, uint64_t>;
inline constexpr bool CanCoalesceStartupGuiFrame(
    const std::optional<StartupGuiFrameWitness>& current,
    const std::optional<StartupGuiFrameWitness>& completed,
    bool pendingInvalidation,
    bool pendingPublication) noexcept
{
  return current.has_value() && current == completed && !pendingInvalidation &&
         !pendingPublication;
}

//! Reconcile the recording witness at the actual end of the compatibility pass.
//! An admission-time reconstruction request belongs to the acquired target;
//! it is satisfied only by an executed recording and a successful end. A
//! reconstruction request raised at finalization is a new outstanding obligation.
//! This witness never grants GPU completion or presentation authority.
inline constexpr std::optional<StartupGuiFrameWitness> ReconcileStartupGuiFrameWitness(
    const std::optional<StartupGuiFrameWitness>& current,
    const std::optional<StartupGuiFrameWitness>& completed,
    bool endRender,
    bool guiScheduled,
    bool guiExecuted,
    bool reconstructionAtAdmission,
    bool reconstructionAfterRender) noexcept
{
  if (!current || !endRender || reconstructionAfterRender ||
      ((guiScheduled || reconstructionAtAdmission) && !guiExecuted))
    return std::nullopt;
  return guiExecuted ? current : completed;
}

//! Facts remain available to the owner even while the compatibility wait policy
//! chooses a single pacing path. No field grants resource or presentation authority.
struct OwnerRenderPassOpportunity
{
  OwnerPresentationReadiness readiness;
  bool frameCallbackPending{false};
  bool idlePresentPass{false};
  bool idleAwaitingOutput{false};
  bool idleAwaitingAdmission{false};
  bool idleAwaitingRelease{false};
  uint64_t pendingFrameCallbackIdentity{0};
  bool idleAwaitingVideoAdmission{false};
  bool retainedGuiWait{false};
  bool settledGui{false};
  bool idleAwaitingVideoSelection{false};
  bool postPresentationCallback{false};
  bool idleAwaitingFeedback{false};
  bool ownerExecutionBlocked{false};
  bool ownerProducerIdle{false};
  bool ownerReobserve{false};
  bool compatibilityRetainedComposition{false};
  //! The pending output's earliest GPU dependency has an armed completion notification, so
  //! an output wait ends on that GPU_COMPLETION wake rather than on a poll.
  bool outputCompletionObserved{false};
  std::optional<std::chrono::steady_clock::time_point> ownerDeadline;
};

//! Read-only join of an existing qualified EGL submission and the physical/GUI
//! lifetimes used by that composition. This is not a new presentation owner.
struct GlRetainedCompositionWitness
{
  KODI::VIDEO::CurrentOutputAuthorizationCommand command;
  ::VideoPictureIdentity frame;
  RenderFrameHandle handle;
  uint64_t rendererGeneration{};
  KODI::VIDEO::VideoPresentationGeometryIdentity semanticGeometry;
  KODI::WINDOWING::PresentationSurfaceIdentity surface;
  KODI::WINDOWING::PresentationGeometry drawable;
  KODI::VIDEO::GuiCompositeResourceIdentity gui;
  uint64_t guiWork{};
  uint64_t outputLifetime{};
  uint64_t outputBinding{};
  uint64_t imageDescription{};
  KODI::VIDEO::OutputSurfaceEncoding encoding{};
  uint64_t submission{};
  std::optional<KODI::VIDEO::VideoPresentationWorkTicket> workTicket;
  std::optional<KODI::VIDEO::PresentationTargetRealizationBinding> targetBinding;
  // Pacing only; intentionally not part of composition identity or adoption.
  std::optional<std::chrono::steady_clock::time_point> compatibilitySelectionDeadline;
  std::optional<uint64_t> guiWorkExceptPlayerCacheLevel;

  [[nodiscard]] bool IsValid() const
  {
    return KODI::VIDEO::IsPresentationOutputCommandForPicture(command, frame, handle) &&
           rendererGeneration != 0 && semanticGeometry.IsValid() &&
           surface.IsValid() && drawable.IsValid() && drawable.drawableGeneration &&
           drawable.drawableGeneration->IsValid() && gui.IsValid() && outputLifetime != 0 &&
           outputBinding != 0 && targetBinding && targetBinding->IsStructurallyValid() &&
           targetBinding->targetIdentity.surface == surface &&
           targetBinding->targetIdentity.drawable == *drawable.drawableGeneration &&
           targetBinding->targetIdentity.output.surfaceEncoding == encoding;
  }
};

inline bool SameGlComposition(const GlRetainedCompositionWitness& a,
                              const GlRetainedCompositionWitness& b,
                              bool allowProcessedCacheLevel = false)
{
  const bool sameGuiWork = a.guiWork == b.guiWork ||
      (allowProcessedCacheLevel && b.guiWork > a.guiWork &&
       a.guiWorkExceptPlayerCacheLevel && b.guiWorkExceptPlayerCacheLevel &&
       a.guiWorkExceptPlayerCacheLevel == b.guiWorkExceptPlayerCacheLevel);
  return a.IsValid() && b.IsValid() && a.frame == b.frame && a.handle == b.handle &&
         a.rendererGeneration == b.rendererGeneration &&
         a.semanticGeometry == b.semanticGeometry && a.surface == b.surface &&
         a.drawable == b.drawable && a.gui == b.gui && sameGuiWork &&
         a.outputLifetime == b.outputLifetime && a.outputBinding == b.outputBinding &&
         a.imageDescription == b.imageDescription && a.encoding == b.encoding &&
         a.workTicket == b.workTicket && a.targetBinding == b.targetBinding &&
         a.command.authorization.targetUse == b.command.authorization.targetUse &&
         KODI::VIDEO::HasSameQualifiedOutputCommand(a.command, b.command);
}

inline bool CanAdoptGlRetainedComposition(const GlRetainedCompositionWitness& before,
                                          const GlRetainedCompositionWitness& after)
{
  // A successful, newly observed swap is mandatory. A historical submission
  // cannot certify a draw which failed or never reached the EGL swap boundary.
  return after.submission != 0 && after.submission > before.submission &&
         SameGlComposition(before, after);
}

inline bool CanReuseGlRetainedComposition(const GlRetainedCompositionWitness& submitted,
                                          const GlRetainedCompositionWitness& current,
                                          bool allowProcessedCacheLevel = false)
{
  return submitted.submission != 0 && submitted.submission == current.submission &&
         SameGlComposition(submitted, current, allowProcessedCacheLevel);
}

inline std::optional<std::chrono::steady_clock::duration> GlCompatibilityRefreshInterval(float hz)
{
  if (!std::isfinite(hz) || hz < 1.0f || hz > 1000.0f)
    return std::nullopt;
  // Until compatibility selection is replaced, preserve refresh-paced owner
  // servicing, not refresh-paced drawing. The wake port may interrupt earlier.
  return std::chrono::duration_cast<std::chrono::steady_clock::duration>(
      std::chrono::duration<double>(1.0 / static_cast<double>(hz)));
}

//! A qualified future selection may extend the refresh-paced compatibility
//! wait, but unnotified input/maintenance still needs service. Use the same
//! 15 ms service interval as the non-rendering owner; do not increase wakeups
//! merely because a low-refresh display has a longer established interval.
inline std::optional<std::chrono::steady_clock::time_point> GlCompatibilityOwnerDeadline(
    std::chrono::steady_clock::time_point now,
    float hz,
    std::optional<std::chrono::steady_clock::time_point> selection)
{
  const auto refresh = GlCompatibilityRefreshInterval(hz);
  if (!refresh)
    return std::nullopt;
  if (!selection)
    return now + *refresh;
  const auto serviceInterval = std::max(*refresh,
      std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::milliseconds(15)));
  return std::min(*selection, now + serviceInterval);
}

enum class OwnerRenderBoundary
{
  PRESENTATION_PASS,
  BEGIN_REFUSED,
  CALLBACK_GATE,
};

//! The sole compatibility pacing projection. Keep the full backend observation
//! in the result; a refused begin or closed callback gate cannot qualify retention.
inline constexpr OwnerRenderPassOpportunity DescribeOwnerRenderPass(
    OwnerPresentationReadiness readiness,
    bool retainedGui = false,
    OwnerRenderBoundary boundary = OwnerRenderBoundary::PRESENTATION_PASS) noexcept
{
  OwnerRenderPassOpportunity pass;
  pass.readiness = readiness;
  if (boundary == OwnerRenderBoundary::CALLBACK_GATE)
  {
    pass.frameCallbackPending = true;
    return pass;
  }

  if (readiness.postPresentationCallback)
  {
    if (boundary == OwnerRenderBoundary::PRESENTATION_PASS)
    {
      pass.frameCallbackPending = true;
      pass.postPresentationCallback = true;
    }
    return pass;
  }

  if (readiness.outputRetry)
    pass.idleAwaitingOutput = true;
  else if (readiness.steadyStateIdle)
  {
    if (readiness.releaseHeld)
      pass.idleAwaitingRelease = true;
    else if (readiness.sdrExecutionOutstanding)
      pass.idleAwaitingOutput = true;
    else if (readiness.videoAdmissionIdle)
      pass.idleAwaitingVideoAdmission = true;
    else if (readiness.settledGui)
      pass.settledGui = true;
    else if (readiness.earlyVideoSelection)
      pass.idleAwaitingVideoSelection = true;
    else if (readiness.feedbackRequested)
      pass.idleAwaitingFeedback = true;
    else
      pass.idleAwaitingOutput = true;
  }

  if (boundary == OwnerRenderBoundary::BEGIN_REFUSED)
  {
    const bool outputWait = pass.idleAwaitingOutput;
    pass = {};
    pass.readiness = readiness;
    pass.idleAwaitingAdmission = outputWait;
    pass.idleAwaitingOutput = outputWait;
  }
  else
    pass.retainedGuiWait = retainedGui &&
                           (pass.idleAwaitingFeedback || pass.idleAwaitingVideoSelection);

  pass.idlePresentPass = pass.idleAwaitingOutput || pass.idleAwaitingRelease ||
                         pass.idleAwaitingVideoAdmission || pass.settledGui ||
                         pass.idleAwaitingVideoSelection || pass.idleAwaitingFeedback;
  return pass;
}

//! Compatibility admission is explicit. A consumed lifecycle refusal cannot be
//! turned into a second query, even if a collector has outstanding work.
inline bool ShouldDispatchOwnerCompatibility(OwnerCompatibilityWork work,
                                              std::optional<bool> lifecyclePermission) noexcept
{
  return lifecyclePermission.has_value() ? *lifecyclePermission
                                         : work != OwnerCompatibilityWork::NONE;
}

//! A previously observed lifecycle permission is consumed exactly once. Do not
//! use optional::value_or here: its argument would query the gate eagerly.
template<class QueryGate>
inline bool ResolveOwnerRenderPermission(std::optional<bool> lifecyclePermission,
                                         QueryGate&& queryGate)
{
  return lifecyclePermission ? *lifecyclePermission : queryGate();
}

//! Absolute owner deadlines remain distinct from absent obligations and may only shorten
//! an existing wait. Reusing an observation must not restart its time budget.
inline std::chrono::steady_clock::time_point BoundOwnerWaitDeadline(
    std::chrono::steady_clock::time_point existing,
    std::optional<std::chrono::steady_clock::time_point> selection,
    std::optional<std::chrono::steady_clock::time_point> release,
    std::optional<std::chrono::steady_clock::time_point> applicationMaintenance = std::nullopt,
    std::optional<std::chrono::steady_clock::time_point> guiMaintenance = std::nullopt) noexcept
{
  for (const auto& deadline : {selection, release, applicationMaintenance, guiMaintenance})
  {
    if (deadline)
      existing = std::min(existing, *deadline);
  }
  return existing;
}

//! Independently armed maintenance services contribute their earliest deadline.
inline std::optional<std::chrono::steady_clock::time_point> EarliestOwnerDeadline(
    std::optional<std::chrono::steady_clock::time_point> first,
    std::optional<std::chrono::steady_clock::time_point> second) noexcept
{
  if (!first)
    return second;
  if (!second)
    return first;
  return std::min(*first, *second);
}

//! An unarmed service has no obligation. An expired deadline remains due until serviced.
inline bool OwnerMaintenanceDue(std::optional<std::chrono::steady_clock::time_point> deadline,
                                std::chrono::steady_clock::time_point now) noexcept
{
  return deadline && now >= *deadline;
}

//! Native VideoPlayer uses the classified owner services in the ordinary open-port scope.
//! Registry traversal belongs to compatibility players/backends and non-owner callers.
inline constexpr bool ShouldDriveOwnerMediaLoop(bool nativeOwnerExecution,
                                                 bool openNotificationScope) noexcept
{
  return !nativeOwnerExecution || !openNotificationScope;
}

//! A native owner admission can publish a renderer configuration request from the decoder.
inline constexpr CApplicationWakeSignal::ReasonMask NativeOwnerVideoAdmissionReasons() noexcept
{
  return CApplicationWakeSignal::ReasonBit(ApplicationWakeReason::VIDEO_ADMISSION);
}

//! Queue replenishment restores GUI admission state without retrying renderer configuration.
inline constexpr CApplicationWakeSignal::ReasonMask NativeOwnerVideoReplenishmentReasons() noexcept
{
  return CApplicationWakeSignal::ReasonBit(ApplicationWakeReason::VIDEO_QUEUE_REPLENISHMENT);
}

//! RenderManager maintenance is a separate owner obligation, not a compatibility render pass.
inline constexpr CApplicationWakeSignal::ReasonMask NativeOwnerMediaMaintenanceReasons() noexcept
{
  return CApplicationWakeSignal::ReasonBit(ApplicationWakeReason::RENDER_MANAGER_MAINTENANCE);
}

//! The native owner path is available only when the window system supports it and the active
//! player is the video player. RetroPlayer and other clients keep DriveRenderLoop servicing.
inline constexpr bool ShouldUseNativeOwnerMediaExecution(bool windowSystemCapability,
                                                          bool activeVideoPlayer) noexcept
{
  return windowSystemCapability && activeVideoPlayer;
}

enum class OwnerNativeWork
{
  NONE,
  EXECUTION,
  RENDERER_RETIREMENT,
  PRESENTATION_FEEDBACK,
  WSI_FENCE_READINESS,
  VIDEO_PREPARATION,
  VIDEO_SELECTION,
  PRESENTATION_RELEASE,
};

//! Choose from current backend obligations, not a preceding render classification.
//! A held output keeps priority over selection until its release is reconciled.
//! Only the ordinary owner boundary may probe an unheld ready output; the
//! deadline boundary must not speculate. Neither boundary consumes a stale observation.
inline OwnerNativeWork SelectCurrentOwnerPresentationWork(
    const OwnerPresentationDeadlines& deadlines,
    std::optional<std::chrono::steady_clock::time_point> applicationMaintenance,
    std::chrono::steady_clock::time_point now,
    bool allowReadyRelease,
    bool unchangedWork,
    bool independentPresentationAllowed = true) noexcept
{
  if (!unchangedWork || OwnerMaintenanceDue(applicationMaintenance, now))
    return OwnerNativeWork::NONE;
  // A held release still owns the presentation frontier. Outside fullscreen,
  // its issue belongs to the compatibility compositor, not the media scheduler.
  if (deadlines.presentationRelease)
    return independentPresentationAllowed &&
                   OwnerMaintenanceDue(deadlines.presentationRelease, now)
               ? OwnerNativeWork::PRESENTATION_RELEASE
               : OwnerNativeWork::NONE;
  if (OwnerMaintenanceDue(deadlines.videoSelection, now))
    return OwnerNativeWork::VIDEO_SELECTION;
  return independentPresentationAllowed && allowReadyRelease
             ? OwnerNativeWork::PRESENTATION_RELEASE
             : OwnerNativeWork::NONE;
}

//! A ready native output gets its existing issue opportunity before fresh composition.
//! Reobserve owner obligations after a refusal: a presenter can arm an absolute release
//! without submitting anything. Never let fresh work consume that new frontier.
enum class OwnerReadyReleaseProgress
{
  NONE,
  PRESENTATION,
  COMPOSITION,
};

template<typename Present, typename MayCompose, typename Compose>
OwnerReadyReleaseProgress DispatchReadyOwnerPresentationFirst(Present&& present,
                                                              MayCompose&& mayCompose,
                                                              Compose&& compose)
{
  if (present())
    return OwnerReadyReleaseProgress::PRESENTATION;
  if (mayCompose() && compose())
    return OwnerReadyReleaseProgress::COMPOSITION;
  return OwnerReadyReleaseProgress::NONE;
}

//! After an accepted producer has settled, give its exact selected publication one
//! bounded opportunity before notifying capacity waiters. Refusal or an ineligible
//! scope must never suppress the capacity wake. No new execution authority is granted.
template<typename Publish, typename Notify>
bool DispatchOwnerProducerPublicationBeforeWake(bool eligible, Publish&& publish, Notify&& notify)
{
  const bool published = eligible && publish();
  notify();
  return published;
}

//! A missing current runtime publication is not a missing activation. Only the
//! exact, already-qualified PQ handoff may repair that publication; all other
//! independent callers still require an existing published frame.
inline constexpr bool CanRestoreOwnerSelectedPublication(bool hasPublishedFrame,
                                                         bool exactSteadyPqHandoff) noexcept
{
  return hasPublishedFrame || exactSteadyPqHandoff;
}

//! Continuing an already published, exact unsubmitted retained source is not
//! admission of a new composition. Busy output capacity blocks new selection,
//! not continuation. A ready CURRENT wins unless exact retained work has
//! qualified the free capacity or owns the continuing output transaction.
inline constexpr bool CanSelectRetainedVideoSourceForOutput(
    bool currentOutputReady,
    bool retainedAlreadyPublished,
    bool newSelectionCapacity,
    bool exactLivePublishedRetained,
    bool exactRetainedPriority = false) noexcept
{
  return (!currentOutputReady || exactRetainedPriority) &&
         (retainedAlreadyPublished ? exactLivePublishedRetained : newSelectionCapacity);
}

//! Cold preparation estimation must not block an already-due exact native PQ
//! release. Future holds and ordinary SDR still require a real learned sample.
inline constexpr bool CanAdmitOwnerPendingReleaseTiming(bool preparationLearned,
                                                        bool duePqSupported,
                                                        bool releaseDue) noexcept
{
  return preparationLearned || (duePqSupported && releaseDue);
}

//! Publication from a successful due selection is a local continuation hint,
//! not another presentation permit. Only the quiet, qualified application scope
//! calls this policy; the backend must still admit the exact new composition.
inline bool CanContinueOwnerSelectedComposition(
    bool selectedPublication,
    bool guiConsidered,
    bool unchangedWork,
    const OwnerPresentationDeadlines& deadlines,
    std::optional<std::chrono::steady_clock::time_point> applicationMaintenance,
    std::chrono::steady_clock::time_point now) noexcept
{
  return selectedPublication && guiConsidered && unchangedWork &&
         !deadlines.presentationRelease && !deadlines.videoSelection &&
         !OwnerMaintenanceDue(applicationMaintenance, now);
}

//! Bound the native wait by the actionable presentation frontier. While an
//! exact release is held, selection (including an earlier future selection
//! deadline) cannot dispatch. Keep that witness for reobservation after release.
//! Due work has already been offered to dispatch; never spin on an expired bound.
inline std::chrono::steady_clock::time_point BoundNativeOwnerPresentationWait(
    std::chrono::steady_clock::time_point existing,
    const OwnerPresentationDeadlines& deadlines,
    std::chrono::steady_clock::time_point now) noexcept
{
  const auto& next = deadlines.presentationRelease ? deadlines.presentationRelease
                                                   : deadlines.videoSelection;
  return next && *next > now ? std::min(existing, *next) : existing;
}

//! Project a fresh backend-certified future obligation onto the existing wait
//! boundary, without inventing a render pass or extending its deadline.
inline std::optional<OwnerRenderPassOpportunity> DescribeOwnerDeadlineWait(
    const OwnerPresentationDeadlines& deadlines,
    std::chrono::steady_clock::time_point now,
    bool unchangedWork) noexcept
{
  if (!unchangedWork)
    return std::nullopt;
  // A held release owns the dispatch frontier. An expired selection behind it
  // cannot turn the still-current release into an immediate retry loop.
  OwnerPresentationReadiness readiness;
  readiness.steadyStateIdle = true;
  if (deadlines.presentationRelease)
  {
    if (*deadlines.presentationRelease <= now)
      return std::nullopt;
    readiness.releaseHeld = true;
  }
  else if (deadlines.videoSelection && *deadlines.videoSelection > now)
    readiness.earlyVideoSelection = true;
  else
    return std::nullopt;
  auto pass = DescribeOwnerRenderPass(readiness);
  pass.ownerDeadline = readiness.releaseHeld ? deadlines.presentationRelease : deadlines.videoSelection;
  return pass;
}

//! An exact submitted current frame with an empty scheduler waits on producer
//! notification, not another compatibility draw or unresolved admission retry.
inline std::optional<OwnerRenderPassOpportunity> DescribeOwnerVideoWait(
    const OwnerVideoWaitObservation& observation,
    std::chrono::steady_clock::time_point now,
    bool unchangedWork) noexcept
{
  if (!unchangedWork || observation.compatibilityWork != OwnerCompatibilityWork::NONE)
    return std::nullopt;
  if (observation.deadlines.presentationRelease || observation.deadlines.videoSelection)
    return DescribeOwnerDeadlineWait(observation.deadlines, now, true);
  if (!observation.producerIdle)
    return std::nullopt;
  OwnerPresentationReadiness readiness;
  readiness.steadyStateIdle = true;
  readiness.videoAdmissionIdle = true;
  auto pass = DescribeOwnerRenderPass(readiness);
  pass.ownerProducerIdle = true;
  return pass;
}

//! A ProcessRenderLoop() pass (a modal dialog's own loop, such as the video OSD) has no owner
//! dispatch of its own, so its compatibility pass reports an exact settled paused hold as the
//! generic "steady state, awaiting output" (or, on SDR, as awaiting the presentation feedback it
//! reserved but never issued) and would poll for something that never comes. It may take the
//! owner's producer-idle wait instead only when, at this pass:
//! - the pass ran Process() and its GUI observation is current, with no unscheduled cadence
//!   (a scheduled animation still bounds the wait through its own deadline),
//! - the paused video and GUI scope is quiet (no unrendered, invalidated or unpublished GUI),
//! - the compatibility pass reported only that classification, and
//! - the backend classifier positively reports producer idle with no outstanding deadline,
//!   which for a paused clock means PAUSED_HOLD of the exact current picture whose submitted
//!   output already composes the current GUI content, with no native presentation feedback
//!   outstanding (so a reserved feedback ID is not a request to wait for).
//! Anything else keeps the compatibility pass's own wait.
inline std::optional<OwnerRenderPassOpportunity> DescribeNestedPausedHoldWait(
    const OwnerRenderPassOpportunity& compatibilityPass,
    const OwnerVideoWaitObservation& backend,
    const std::optional<KODI::GUILIB::GUIProcessingObservation>& gui,
    bool processedPass,
    bool quietPausedVideoScope,
    bool unchangedWork) noexcept
{
  if (!processedPass || !quietPausedVideoScope || !unchangedWork || !gui ||
      gui->skippedOrNestedTraversal || gui->requiresUnscheduledCadence ||
      (gui->requiresCadence && !gui->animationDeadline))
    return std::nullopt;
  const auto& readiness = compatibilityPass.readiness;
  if (compatibilityPass.frameCallbackPending ||
      !(compatibilityPass.idleAwaitingOutput || compatibilityPass.idleAwaitingFeedback) ||
      !readiness.steadyStateIdle || readiness.outputRetry || readiness.releaseHeld ||
      readiness.sdrExecutionOutstanding || readiness.videoAdmissionIdle || readiness.settledGui ||
      readiness.earlyVideoSelection || readiness.postPresentationCallback)
    return std::nullopt;
  if (backend.deadlines.videoSelection || backend.deadlines.presentationRelease)
    return std::nullopt;
  auto pass = DescribeOwnerVideoWait(backend, {}, unchangedWork);
  if (!pass || !pass->ownerProducerIdle)
    return std::nullopt;
  return pass;
}

//! A retry is independent only when the backend has identified its actual owner.
//! In particular, a default/unknown observation cannot suppress compatibility.
inline std::optional<OwnerRenderPassOpportunity> DescribeOwnerVideoRetry(
    const OwnerVideoWaitObservation& observation, bool unchangedWork) noexcept
{
  if (!unchangedWork || observation.compatibilityWork != OwnerCompatibilityWork::NONE ||
      observation.retry == OwnerVideoRetry::NONE)
    return std::nullopt;
  OwnerRenderPassOpportunity pass;
  pass.idlePresentPass = true;
  pass.idleAwaitingVideoSelection = observation.retry == OwnerVideoRetry::SELECTION;
  pass.idleAwaitingRelease = observation.retry == OwnerVideoRetry::RELEASE;
  pass.idleAwaitingFeedback = observation.retry == OwnerVideoRetry::FEEDBACK;
  return pass;
}

//! A completed compatibility pass may retain an obsolete output-wait projection.
//! Only a fresh, independently qualified feedback wait can replace that projection.
inline bool CanReobserveFeedbackAfterOutputFallback(
    const OwnerRenderPassOpportunity& pass,
    const OwnerPresentationDeadlines& current,
    bool quietGui,
    bool exactExecution) noexcept
{
  return quietGui && !exactExecution && pass.idlePresentPass && pass.idleAwaitingOutput &&
         pass.readiness.steadyStateIdle && !pass.readiness.outputRetry &&
         !pass.readiness.ordinaryGuiFeedbackPending && !pass.ownerExecutionBlocked &&
         !pass.frameCallbackPending && !pass.postPresentationCallback &&
         !pass.pendingFrameCallbackIdentity && !pass.ownerReobserve &&
         !pass.idleAwaitingAdmission && !pass.idleAwaitingVideoAdmission &&
         !pass.idleAwaitingRelease && !pass.idleAwaitingVideoSelection &&
         !pass.idleAwaitingFeedback && !pass.ownerProducerIdle && !pass.settledGui &&
         !pass.ownerDeadline && !current.videoSelection && !current.presentationRelease;
}

inline std::optional<OwnerRenderPassOpportunity> DescribeReconciledOutputFeedbackWait(
    const OwnerRenderPassOpportunity& pass,
    const OwnerVideoWaitObservation& observed,
    const OwnerPresentationDeadlines& current,
    bool quietGui,
    bool exactExecution,
    bool unchangedWork) noexcept
{
  if (!unchangedWork || !CanReobserveFeedbackAfterOutputFallback(pass, current, quietGui,
                                                                 exactExecution) ||
      observed.compatibilityWork != OwnerCompatibilityWork::NONE || observed.producerIdle ||
      observed.retry != OwnerVideoRetry::FEEDBACK || observed.deadlines.videoSelection ||
      observed.deadlines.presentationRelease)
    return std::nullopt;
  return DescribeOwnerVideoRetry(observed, true);
}

//! Reobserve only the provisional output wait after rendering has accepted work.
//! The backend supplies an exact release witness; the original pass wake generation
//! remains authoritative. Do not call the observer for a competing wait or GUI work.
template<class ObserveRelease, class StillCurrent>
inline std::optional<OwnerRenderPassOpportunity> ReobserveOwnerOutputReleaseAfterRender(
    const OwnerRenderPassOpportunity& pass,
    const OwnerPresentationDeadlines& current,
    bool quietGui,
    std::chrono::steady_clock::time_point now,
    ObserveRelease&& observeRelease,
    StillCurrent&& stillCurrent)
{
  if (!CanReobserveFeedbackAfterOutputFallback(pass, current, quietGui, false))
    return std::nullopt;
  const auto release = observeRelease();
  if (!release || !stillCurrent())
    return std::nullopt;
  OwnerPresentationDeadlines deadlines;
  deadlines.presentationRelease = release;
  return DescribeOwnerDeadlineWait(deadlines, now, true);
}

//! A current native callback is an existing scheduling obligation, not a request to
//! query PrepareRenderFrame again. A due independent operation retains priority.
inline std::optional<OwnerRenderPassOpportunity> DescribeOwnerCallbackWait(
    uint64_t callbackIdentity,
    const OwnerPresentationDeadlines& deadlines,
    std::chrono::steady_clock::time_point now,
    bool unchangedWork) noexcept
{
  if (!callbackIdentity || !unchangedWork || OwnerMaintenanceDue(deadlines.videoSelection, now) ||
      OwnerMaintenanceDue(deadlines.presentationRelease, now))
    return std::nullopt;
  OwnerPresentationReadiness readiness;
  readiness.postPresentationCallback = true;
  auto pass = DescribeOwnerRenderPass(readiness);
  pass.pendingFrameCallbackIdentity = callbackIdentity;
  return pass;
}

//! A superseded positive observation or exact native progression (selected publication,
//! accepted composition, submitted-step advancement) requires a fresh owner pass,
//! not a second rendering collector. Never discard
//! an observed lifecycle/callback permission (including a refusal), and never
//! apply this to an unqualified GUI or playback scope.
inline std::optional<OwnerRenderPassOpportunity> DescribeOwnerReobserve(
    bool qualifiedScope,
    std::optional<bool> lifecyclePermission,
    bool unchangedWork,
    bool backendObligationObserved,
    bool nativeProgressed) noexcept
{
  if (!qualifiedScope || lifecyclePermission.has_value() ||
      (!nativeProgressed && (unchangedWork || !backendObligationObserved)))
    return std::nullopt;
  OwnerRenderPassOpportunity pass;
  pass.idlePresentPass = true;
  pass.ownerReobserve = true;
  return pass;
}

//! Diagnostic identity of the base deadline policy (stable numeric recorder values).
//! The outer wait can still shorten or extend this base through its existing policy.
enum class NativeOwnerWaitCause : uint16_t
{
  UNKNOWN = 0,
  REOBSERVE = 1,
  EXACT_DEADLINE = 2,
  SUPERSEDED_DEADLINE = 3,
  ADMISSION_DEADLINE_CAP = 4,
  OUTPUT_FALLBACK = 5,
  PRODUCER_IDLE = 6,
  DUE_PRESENTATION = 7,
  ADMISSION_IDLE = 8,
  RETRY_ADMISSION = 9,
  RETRY_RELEASE = 10,
  RETRY_SELECTION = 11,
  CALLBACK = 12,
  FEEDBACK = 13,
  SETTLED_GUI = 14,
  EXACT_EXECUTION = 15,
  NO_OBLIGATION = 16,
  OUTPUT_COMPLETION = 17,
};

//! Base deadline of a wait that ends on its own exact notification (frame callback,
//! presentation feedback, armed GPU completion), not on a timer. It is never a wait bound by
//! itself: every native owner wait is still bounded by its independent real deadlines
//! (selection, release, application maintenance, GUI and display adaptation).
inline constexpr std::chrono::steady_clock::time_point OWNER_EVENT_WAIT =
    std::chrono::steady_clock::time_point::max();

//! Initial release observation follows one bounded steady-state publication reconciliation.
//! Neither reconciliation nor observation may mint a release or consume a wake generation.
template<class Reconcile, class Observe>
inline uint64_t ObserveInitialOwnerReleaseWaitIdentity(bool exactReleaseScope,
                                                       Reconcile&& reconcile,
                                                       Observe&& observe)
{
  if (!exactReleaseScope)
    return 0;
  reconcile();
  return observe();
}

//! A continuation may reuse the original absolute release wait only while the
//! same backend witness and independent obligations remain current.
inline bool CanContinueOwnerReleaseAdmissionWait(
    const OwnerRenderPassOpportunity& pass,
    const OwnerPresentationDeadlines& current,
    std::chrono::steady_clock::time_point now,
    std::chrono::steady_clock::time_point until,
    uint64_t originalIdentity,
    uint64_t currentIdentity,
    bool quietGui,
    bool competingWork) noexcept
{
  return quietGui && !competingWork && originalIdentity != 0 &&
         originalIdentity == currentIdentity && pass.idlePresentPass &&
         pass.idleAwaitingRelease && !pass.ownerExecutionBlocked && !pass.ownerReobserve &&
         !pass.frameCallbackPending && !pass.postPresentationCallback &&
         !pass.pendingFrameCallbackIdentity && !pass.idleAwaitingOutput &&
         !pass.idleAwaitingAdmission && !pass.idleAwaitingVideoAdmission &&
         !pass.idleAwaitingVideoSelection && !pass.idleAwaitingFeedback &&
         !current.videoSelection && current.presentationRelease &&
         current.presentationRelease == pass.ownerDeadline &&
         until == *current.presentationRelease && now < until;
}

//! A decoder admission can share a selection wait only while the identical
//! already committed witness and original absolute bound remain authoritative.
inline bool CanContinueOwnerSelectionAdmissionWait(
    const OwnerRenderPassOpportunity& pass,
    const std::optional<OwnerVideoSelectionWaitIdentity>& original,
    const std::optional<OwnerVideoSelectionWaitIdentity>& current,
    std::chrono::steady_clock::time_point now,
    std::chrono::steady_clock::time_point until,
    bool quietGui,
    bool competingWork) noexcept
{
  return quietGui && !competingWork && original && current == original &&
         original->runtimeOwner && original->observationGeneration &&
         pass.idlePresentPass && pass.idleAwaitingVideoSelection &&
         !pass.ownerExecutionBlocked && !pass.ownerReobserve &&
         !pass.frameCallbackPending && !pass.postPresentationCallback &&
         !pass.pendingFrameCallbackIdentity && !pass.idleAwaitingOutput &&
         !pass.idleAwaitingAdmission && !pass.idleAwaitingVideoAdmission &&
         !pass.idleAwaitingRelease && !pass.idleAwaitingFeedback &&
         pass.ownerDeadline == original->deadline && now < until &&
         until <= original->deadline;
}

//! Service one exact admission using the ordinary owner consumers. Revalidate
//! after each authority boundary; a failure retains all independently actionable
//! reasons and returns to ordinary dispatch. Cursors are the actual consumers',
//! not a replacement global wait snapshot.
template<typename Revalidate, typename Retire, typename Configure, typename Prepare>
inline std::optional<CApplicationWakeSignal::NativeMediaWaitHints>
ServiceOwnerReleaseVideoAdmission(
    const CApplicationWakeSignal& work,
    CApplicationWakeSignal::Generation observed,
    CApplicationWakeSignal::Generation returned,
    CApplicationWakeSignal::NativeMediaWaitHints hints,
    CApplicationWakeSignal::Generation& configuration,
    const CApplicationWakeSignal::Generation& retirement,
    const CApplicationWakeSignal::Generation& preparation,
    Revalidate&& revalidate,
    Retire&& retire,
    Configure&& configure,
    Prepare&& prepare,
    const char*& result)
{
  const auto admission = work.ObserveNativeMediaVideoAdmissionContinuation(observed, returned, hints);
  if (!admission || *admission <= configuration || !revalidate())
  {
    result = "release_before_service";
    return std::nullopt;
  }
  retire();
  // The sole-wake probe already accounted for any earlier serviced retirement
  // hint. Check that no newer notification races this exact dispatch. The wait
  // itself continues to use the original pass generation, not admission - 1.
  if (!revalidate() || !work.DispatchExactReasonSince(
          ApplicationWakeReason::VIDEO_ADMISSION, configuration, configure,
          CApplicationWakeSignal::ExactDispatchBoundary{*admission, *admission - 1}))
  {
    result = "admission_dispatch";
    return std::nullopt;
  }
  if (!revalidate())
  {
    result = "release_after_configuration";
    return std::nullopt;
  }
  const bool published = prepare();
  hints.ReconcileVideoAdmission(configuration, retirement, preparation);
  if (published || hints.admission != *admission || !revalidate() ||
      work.ObserveNativeMediaVideoAdmissionContinuation(observed, returned, hints) != admission)
  {
    result = "release_after_service";
    return std::nullopt;
  }
  result = "qualified";
  return hints;
}

//! Bound of a producer-idle owner wait: the existing unnotified-input bound. Every real
//! obligation (input, messages, GUI work, player state, a new admitted frame) wakes it sooner.
inline constexpr std::chrono::milliseconds OWNER_PRODUCER_IDLE_BOUND{15};

//! Native owner waits use the current absolute obligation. An expired or replaced
//! independently admitted deadline returns to dispatch, never to legacy pacing.
inline std::optional<std::chrono::steady_clock::time_point> NativeOwnerWaitDeadline(
    const OwnerRenderPassOpportunity& pass,
    const OwnerPresentationDeadlines& current,
    std::chrono::steady_clock::time_point now,
    bool exactExecution,
    NativeOwnerWaitCause* cause = nullptr) noexcept
{
  using Cause = NativeOwnerWaitCause;
  const auto describe = [cause](Cause value, std::optional<std::chrono::steady_clock::time_point> due)
  {
    if (cause)
      *cause = value;
    return due;
  };
  if (pass.ownerReobserve)
    return describe(Cause::REOBSERVE, now);
  const auto exact = DescribeOwnerDeadlineWait(current, now, true);
  if (pass.ownerDeadline)
    return exact && exact->ownerDeadline == pass.ownerDeadline &&
                   exact->idleAwaitingRelease == pass.idleAwaitingRelease &&
                   exact->idleAwaitingVideoSelection == pass.idleAwaitingVideoSelection
               ? describe(Cause::EXACT_DEADLINE, exact->ownerDeadline)
               : describe(Cause::SUPERSEDED_DEADLINE, now);
  if (exact && (pass.idleAwaitingRelease || pass.idleAwaitingVideoSelection))
    return describe(Cause::EXACT_DEADLINE, exact->ownerDeadline);
  if (exact && pass.idleAwaitingVideoAdmission && pass.readiness.videoAdmissionIdle)
    return describe(Cause::ADMISSION_DEADLINE_CAP,
                    std::min(*exact->ownerDeadline, now + std::chrono::milliseconds(15)));
  // The output's GPU dependency notifies its completion; only without one is the output
  // wait a short compatibility poll.
  if (pass.idleAwaitingOutput && !exactExecution && pass.outputCompletionObserved &&
      !pass.idleAwaitingAdmission)
    return describe(Cause::OUTPUT_COMPLETION, OWNER_EVENT_WAIT);
  if (pass.idleAwaitingOutput && !exactExecution)
    return describe(Cause::OUTPUT_FALLBACK, now + std::chrono::milliseconds(2));
  if (pass.ownerProducerIdle)
  {
    if (OwnerMaintenanceDue(current.videoSelection, now) ||
        OwnerMaintenanceDue(current.presentationRelease, now))
      return describe(Cause::DUE_PRESENTATION, now);
    // Reuse the existing unnotified-input bound, never the unresolved 1 ms
    // admission retry. The outer owner wait still bounds all real deadlines.
    return describe(Cause::PRODUCER_IDLE, now + OWNER_PRODUCER_IDLE_BOUND);
  }
  // A compatibility pass can also positively certify an empty running producer.
  // The native owner consumes the same certificate instead of polling admission.
  // Do not mask an unresolved independent deadline with this classification.
  if (pass.idleAwaitingVideoAdmission && pass.readiness.videoAdmissionIdle &&
      !current.videoSelection && !current.presentationRelease)
    return describe(Cause::ADMISSION_IDLE, now + std::chrono::milliseconds(15));
  if (pass.idleAwaitingVideoAdmission || pass.idleAwaitingRelease ||
      pass.idleAwaitingVideoSelection)
    return describe(pass.idleAwaitingVideoAdmission ? Cause::RETRY_ADMISSION :
                    pass.idleAwaitingRelease ? Cause::RETRY_RELEASE : Cause::RETRY_SELECTION,
                    now + std::chrono::milliseconds(1));
  // A frame callback, presentation feedback and an armed exact execution each notify the
  // owner when they arrive: wait for that event. A settled GUI has no such event.
  if (pass.frameCallbackPending)
    return describe(Cause::CALLBACK, OWNER_EVENT_WAIT);
  if (pass.idleAwaitingFeedback)
    return describe(Cause::FEEDBACK, OWNER_EVENT_WAIT);
  if (pass.settledGui)
    return describe(Cause::SETTLED_GUI, now + std::chrono::milliseconds(15));
  if (pass.idleAwaitingOutput && exactExecution)
    return describe(Cause::EXACT_EXECUTION, OWNER_EVENT_WAIT);
  return describe(Cause::NO_OBLIGATION, std::nullopt);
}

//! A clean control traversal and a current physically settled GUI publication are
//! separate obligations. Neither a producer attempt nor a retained-content hint is enough.
inline std::optional<OwnerRenderPassOpportunity> DescribeOwnerSettledGuiWait(
    bool backendSettled, bool currentGuiObservation, bool unchangedWork) noexcept
{
  if (!backendSettled || !currentGuiObservation || !unchangedWork)
    return std::nullopt;
  OwnerPresentationReadiness readiness;
  readiness.steadyStateIdle = true;
  readiness.settledGui = true;
  return DescribeOwnerRenderPass(readiness);
}

//! Consume only the observed generation before dispatch, never a snapshot taken
//! after servicing. A notification published during service must remain pending.
//! An empty witness forces initial service (including queues predating the port).
inline bool AdmitOwnerQueueService(std::optional<uint64_t>& serviced,
                                   uint64_t observed,
                                   bool force = false) noexcept
{
  if (!force && serviced && *serviced == observed)
    return false;
  serviced = observed;
  return true;
}

//! Retain the legacy cadence for unnotified non-rendering input sources, but never
//! defer application maintenance past its own deadline. Notifications may end this wait.
inline std::chrono::steady_clock::time_point NonRenderingOwnerDeadline(
    std::chrono::steady_clock::time_point passStart,
    std::optional<std::chrono::steady_clock::time_point> applicationMaintenance) noexcept
{
  return BoundOwnerWaitDeadline(passStart + std::chrono::milliseconds(15), std::nullopt,
                                std::nullopt, applicationMaintenance);
}

inline uint64_t RemainingOwnerDeadlineNs(
    std::optional<std::chrono::steady_clock::time_point> deadline,
    std::chrono::steady_clock::time_point now) noexcept
{
  if (!deadline || *deadline <= now)
    return 0;
  return static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(*deadline - now).count());
}

//! A bounded maintenance deadline, not a certificate that all skin dependencies
//! are known. The caller must recheck current GUI and playback eligibility.
inline std::optional<KODI::GUILIB::GUIProcessingObservation::Clock::time_point>
FullscreenGuiMaintenanceDeadline(
    const KODI::GUILIB::GUIProcessingObservation& observation,
    KODI::GUILIB::GUIProcessingObservation::Clock::time_point traversalStart)
{
  if (observation.skippedOrNestedTraversal ||
      (observation.requiresCadence && !observation.HasOnlyScheduledCadence()))
    return std::nullopt;

  // Only unknown information/visibility dependencies retain the historical
  // bounded refresh obligation. A complete traversal waits for actual work
  // or its exact observed deadline, which need not exist for static content.
  auto deadline = observation.earliestDeadline;
  const auto bound = [&](auto candidate)
  {
    if (!deadline || candidate < *deadline)
      deadline = candidate;
  };
  if (!observation.informationDependenciesComplete)
    bound(traversalStart + std::chrono::milliseconds(32));
  if (observation.HasOnlyScheduledCadence())
    bound(*observation.animationDeadline);
  return deadline;
}

//! A retained observation must still belong to the same eligible traversal.
inline bool CanReuseFullscreenGuiObservation(
    const std::optional<KODI::GUILIB::GUIProcessingObservation>& observation,
    const std::optional<KODI::GUILIB::GUIProcessingObservation::Clock::time_point>& deadline,
    KODI::GUILIB::GUIProcessingObservation::Clock::time_point now,
    bool eligible,
    std::optional<uint64_t> processedGuiWork,
    uint64_t currentGuiWork)
{
  if (!eligible || !processedGuiWork || *processedGuiWork != currentGuiWork || !observation ||
      observation->skippedOrNestedTraversal ||
      (observation->requiresCadence && !observation->HasOnlyScheduledCadence()) ||
      (observation->earliestDeadline && *observation->earliestDeadline <= now) ||
      (observation->animationDeadline && *observation->animationDeadline <= now))
    return false;
  if (deadline)
    return now < *deadline;
  return observation->informationDependenciesComplete && !observation->earliestDeadline &&
         !observation->animationDeadline && !observation->requiresCadence;
}

//! Consult an early service opportunity only on an already executing GUI dispatch.
//! Retained-observation validity and every wait deadline remain unchanged.
inline bool CanDeferFullscreenGuiTraversal(
    const std::optional<KODI::GUILIB::GUIProcessingObservation>& observation,
    const std::optional<KODI::GUILIB::GUIProcessingObservation::Clock::time_point>& deadline,
    KODI::GUILIB::GUIProcessingObservation::Clock::time_point now,
    bool eligible,
    std::optional<uint64_t> processedGuiWork,
    uint64_t currentGuiWork)
{
  return CanReuseFullscreenGuiObservation(observation, deadline, now, eligible,
                                          processedGuiWork, currentGuiWork) &&
         (!observation->opportunisticRefreshStart || now < *observation->opportunisticRefreshStart);
}

//! Relax a fallback only from a current positive quiet observation. A maintenance
//! boundary by itself does not describe the cadence of the retained controls.
inline bool HasCurrentQuietGuiWaitObservation(
    const std::optional<KODI::GUILIB::GUIProcessingObservation>& observation,
    std::optional<KODI::GUILIB::GUIProcessingObservation::Clock::time_point> deferredDeadline,
    KODI::GUILIB::GUIProcessingObservation::Clock::time_point now,
    bool currentWork)
{
  return currentWork && observation && !observation->requiresCadence &&
         !observation->skippedOrNestedTraversal &&
         (!deferredDeadline || *deferredDeadline > now) &&
         (!observation->earliestDeadline || *observation->earliestDeadline > now) &&
         (!observation->animationDeadline || *observation->animationDeadline > now);
}

//! Native media wait admission is independent of whether every GUI information
//! dependency is notification-complete. An incomplete traversal may share an
//! already armed maintenance boundary, never an unbounded wait. The caller
//! must bound every native wait (including feedback continuation) by that
//! same absolute deadline and retain unrelated wake reasons.
inline bool CanShareNativeMediaWaitWithGuiObservation(
    const std::optional<KODI::GUILIB::GUIProcessingObservation>& observation,
    std::optional<KODI::GUILIB::GUIProcessingObservation::Clock::time_point> maintenanceDeadline,
    KODI::GUILIB::GUIProcessingObservation::Clock::time_point now,
    bool currentWork)
{
  return HasCurrentQuietGuiWaitObservation(observation, maintenanceDeadline, now, currentWork) &&
         (observation->informationDependenciesComplete || maintenanceDeadline.has_value());
}

//! Only defer the already classified queue-tail reason during an existing bounded
//! presentation wait. No deadline is created or extended by this decision.
inline bool CanDeferQueueTailAtPresentationWait(
    const OwnerRenderPassOpportunity& pass,
    const OwnerPresentationDeadlines& current,
    std::chrono::steady_clock::time_point now,
    std::chrono::steady_clock::time_point until,
    bool exactExecution,
    bool quietGui,
    bool backendQualified) noexcept
{
  return quietGui && backendQualified && !exactExecution && !pass.ownerReobserve &&
         !pass.idleAwaitingOutput && !pass.idleAwaitingAdmission &&
         !pass.idleAwaitingVideoAdmission && !pass.idleAwaitingVideoSelection &&
         !pass.idleAwaitingRelease && !pass.ownerProducerIdle && !pass.settledGui &&
         !pass.ownerDeadline && (pass.frameCallbackPending || pass.idleAwaitingFeedback) &&
         (!pass.frameCallbackPending || pass.pendingFrameCallbackIdentity != 0) &&
         !OwnerMaintenanceDue(current.videoSelection, now) &&
         !OwnerMaintenanceDue(current.presentationRelease, now) &&
         until > now &&
         (until <= now + std::chrono::milliseconds(15) || current.videoSelection ||
          current.presentationRelease) &&
         (!current.videoSelection || until <= *current.videoSelection) &&
         (!current.presentationRelease || until <= *current.presentationRelease);
}

//! Tail append cannot advance a certified scheduler head. Unlike feedback waits,
//! an exact selection wait uses its already committed absolute deadline.
//! Never extend that deadline; the 1ms retry remains bounded independently.
inline bool CanDeferQueueTailAtSelectionWait(
    const OwnerRenderPassOpportunity& pass,
    const OwnerPresentationDeadlines& current,
    std::chrono::steady_clock::time_point now,
    std::chrono::steady_clock::time_point until,
    bool exactExecution,
    bool quietGui) noexcept
{
  if (!quietGui || exactExecution || pass.ownerReobserve || pass.idleAwaitingOutput ||
      pass.idleAwaitingAdmission || pass.idleAwaitingVideoAdmission || pass.idleAwaitingRelease ||
      pass.ownerProducerIdle || pass.settledGui || pass.frameCallbackPending ||
      pass.idleAwaitingFeedback || !pass.idleAwaitingVideoSelection ||
      current.presentationRelease || OwnerMaintenanceDue(current.videoSelection, now) || until <= now)
    return false;
  // Compatibility closeout supplies selection readiness, not necessarily a
  // copied ownerDeadline. Use the same current, supersession-aware deadline
  // authority that admitted the sleep instead of requiring a second witness.
  NativeOwnerWaitCause cause{};
  const auto deadline = NativeOwnerWaitDeadline(pass, current, now, exactExecution, &cause);
  return deadline && until <= *deadline &&
         (cause == NativeOwnerWaitCause::EXACT_DEADLINE ||
          cause == NativeOwnerWaitCause::RETRY_SELECTION);
}

//! A compatibility pass can reserve a feedback identity without issuing a request.
//! Reobserve only this provisional quiet wait when a tail hint arrived during the
//! pass. Actual feedback, lifecycle, release and scheduler authority remain with
//! the backend; this predicate alone cannot admit a selection wait.
inline bool CanReobserveSelectionAfterFeedbackFallback(
    const OwnerRenderPassOpportunity& pass,
    const OwnerPresentationDeadlines& current,
    bool quietGui,
    bool exactExecution,
    bool pendingQueueTail) noexcept
{
  return quietGui && !exactExecution && pendingQueueTail && pass.idlePresentPass &&
         pass.idleAwaitingFeedback && pass.readiness.steadyStateIdle &&
         pass.readiness.feedbackRequested && !pass.readiness.ordinaryGuiFeedbackPending &&
         !pass.frameCallbackPending && !pass.postPresentationCallback &&
         !pass.pendingFrameCallbackIdentity && !pass.ownerReobserve &&
         !pass.idleAwaitingOutput && !pass.idleAwaitingAdmission &&
         !pass.idleAwaitingVideoAdmission && !pass.idleAwaitingRelease &&
         !pass.idleAwaitingVideoSelection && !pass.ownerProducerIdle && !pass.settledGui &&
         !pass.ownerDeadline && !current.videoSelection && !current.presentationRelease;
}

//! Only an exact, still-current future selection may replace the provisional
//! feedback wait. The actual backend observation must positively classify it.
inline std::optional<OwnerRenderPassOpportunity> DescribeFeedbackFallbackSelectionWait(
    const OwnerVideoWaitObservation& observed,
    const OwnerPresentationDeadlines& current,
    std::chrono::steady_clock::time_point now) noexcept
{
  if (observed.compatibilityWork != OwnerCompatibilityWork::NONE ||
      observed.retry != OwnerVideoRetry::NONE || observed.producerIdle ||
      !observed.deadlines.videoSelection || observed.deadlines.presentationRelease ||
      current.presentationRelease || current.videoSelection != observed.deadlines.videoSelection ||
      *current.videoSelection <= now)
    return std::nullopt;
  return DescribeOwnerDeadlineWait(current, now, true);
}

//! After an accepted fresh scheduler evaluation, service its real obligations,
//! then reobserve. An independent feedback continuation may allow ONE extra
//! exact stale-target recovery. It is not a missing-witness evaluation grant.
//! A final observation is always observation-only, even on another mismatch.
template<typename Drain, typename CanRecover, typename Observe>
inline std::optional<OwnerVideoWaitObservation> CompleteFeedbackSelectionEvaluation(
    Drain&& drain, CanRecover&& canRecover, Observe&& observe)
{
  if (!drain())
    return std::nullopt;
  bool recovered = false;
  auto refreshed = observe(canRecover() ? &recovered : nullptr, true);
  if (!recovered)
    return refreshed;
  if (!drain())
    return std::nullopt;
  return observe(nullptr, false);
}

//! Complete the existing steady publication obligation before observing the
//! post-admission selection frontier. One attempt; never grant a fresh selection
//! evaluation or replace the original witness/deadline on a failed observation.
template<typename Revalidate, typename Reconcile, typename Observe, typename Deadlines, typename Now>
inline bool RequalifyOwnerSelectionAfterAdmission(
    const std::optional<std::chrono::steady_clock::time_point>& expectedDeadline,
    Revalidate&& revalidate,
    Reconcile&& reconcile,
    Observe&& observe,
    Deadlines&& deadlines,
    Now&& now)
{
  if (!revalidate())
    return false;
  reconcile();
  if (!revalidate())
    return false;
  const auto observed = observe();
  const auto current = deadlines();
  return DescribeFeedbackFallbackSelectionWait(observed, current, now()) &&
         current.videoSelection == expectedDeadline && revalidate();
}

//! A provisional retry may be replaced only by the exact newly committed
//! scheduler deadline. No selection is executed by this observation.
inline bool CanPromoteQualifiedSelectionRetry(
    NativeOwnerWaitCause cause,
    bool queueTailQualified,
    const OwnerPresentationDeadlines& before,
    const OwnerVideoWaitObservation& refreshed,
    const OwnerPresentationDeadlines& current,
    std::chrono::steady_clock::time_point now) noexcept
{
  return cause == NativeOwnerWaitCause::RETRY_SELECTION && queueTailQualified &&
         !before.videoSelection && !before.presentationRelease &&
         refreshed.compatibilityWork == OwnerCompatibilityWork::NONE &&
         refreshed.retry == OwnerVideoRetry::NONE && !refreshed.producerIdle &&
         refreshed.deadlines.videoSelection && !refreshed.deadlines.presentationRelease &&
         current.videoSelection == refreshed.deadlines.videoSelection &&
         !current.presentationRelease && *current.videoSelection > now;
}

//! A routine percentage change retains its GUI generation, but may share a
//! positively qualified selection wait. The existing information refresh bound
//! is an eligibility ceiling, not an additional timer or a wait extension.
inline bool CanDeferPlayerCacheLevelAtSelectionWait(
    NativeOwnerWaitCause cause,
    bool qualifiedQuietSelection,
    const OwnerPresentationDeadlines& current,
    std::chrono::steady_clock::time_point now,
    std::chrono::steady_clock::time_point until) noexcept
{
  return cause == NativeOwnerWaitCause::EXACT_DEADLINE && qualifiedQuietSelection &&
         current.videoSelection && !current.presentationRelease && until > now &&
         until <= *current.videoSelection && until <= now + std::chrono::milliseconds(32);
}

struct NativeSelectionWaitDeferrals
{
  bool queueTail{};
  bool playerCacheLevel{};
};

//! Keep reason-specific deferral decisions at the same wait boundary.
inline NativeSelectionWaitDeferrals DescribeNativeSelectionWaitDeferrals(
    NativeOwnerWaitCause cause,
    bool selectionWaitPolicy,
    bool qualifiedQueueTail,
    bool quietCacheGui,
    const OwnerPresentationDeadlines& current,
    std::chrono::steady_clock::time_point now,
    std::chrono::steady_clock::time_point until) noexcept
{
  const bool queueTail = selectionWaitPolicy && qualifiedQueueTail;
  // Routine cache percentages are GUI information, not queue admission.
  // Keep the GUI generation outstanding and every other wake reason live.
  return {queueTail, CanDeferPlayerCacheLevelAtSelectionWait(
                         cause, selectionWaitPolicy && quietCacheGui, current, now, until)};
}

//! Scheduling bound only; does not grant rendering or presentation authority.
inline float RetainedGuiFeedbackWaitBoundMs(float ordinaryBoundMs,
                                            float refreshHz,
                                            float maximumBoundMs,
                                            std::optional<uint64_t> selectionStepDelayNs)
{
  if (!selectionStepDelayNs || *selectionStepDelayNs == 0 || !std::isfinite(refreshHz) ||
      refreshHz <= 0.0f)
    return ordinaryBoundMs;

  return std::min({1000.0f / refreshHz, maximumBoundMs,
                   static_cast<float>(*selectionStepDelayNs) / 1'000'000.0f});
}
//! Only a currently certified clean GUI pass may relax the conservative bound.
inline float SettledGuiWaitBoundMs(float ordinaryBoundMs,
                                   bool cleanWindow,
                                   bool guiActive,
                                   float refreshHz)
{
  if (!cleanWindow)
    return ordinaryBoundMs;

  constexpr float MAINTENANCE_BOUND_MS = 1000.0f / 60.0f;
  if (!guiActive)
    return MAINTENANCE_BOUND_MS;

  // Active or unknown GUI work is checked within a refresh when settled.
  if (!std::isfinite(refreshHz) || refreshHz <= 0.0f)
    return ordinaryBoundMs;

  return std::max(ordinaryBoundMs, std::min(1000.0f / refreshHz, MAINTENANCE_BOUND_MS));
}
} // namespace KODI::APPLICATION
