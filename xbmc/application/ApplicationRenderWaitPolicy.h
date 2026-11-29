/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "guilib/GUIProcessingObservation.h"
#include "windowing/WinSystem.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <optional>

namespace KODI::APPLICATION
{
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
};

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

//! An unarmed service has no obligation. An expired deadline remains due until serviced.
inline bool OwnerMaintenanceDue(std::optional<std::chrono::steady_clock::time_point> deadline,
                                std::chrono::steady_clock::time_point now) noexcept
{
  return deadline && now >= *deadline;
}

//! A due selection may be evaluated separately only within the existing
//! settled-fullscreen scope and before any competing owner obligation is due.
inline bool CanDispatchOwnerVideoSelection(
    const OwnerRenderPassOpportunity& pass,
    const OwnerPresentationDeadlines& deadlines,
    std::optional<std::chrono::steady_clock::time_point> applicationMaintenance,
    std::optional<std::chrono::steady_clock::time_point> guiMaintenance,
    std::chrono::steady_clock::time_point now,
    uint64_t observedGeneration,
    uint64_t currentGeneration,
    bool closed) noexcept
{
  return pass.idleAwaitingVideoSelection && !pass.frameCallbackPending &&
         !closed && observedGeneration == currentGeneration &&
         deadlines.videoSelection && now >= *deadlines.videoSelection &&
         !OwnerMaintenanceDue(deadlines.presentationRelease, now) &&
         !OwnerMaintenanceDue(applicationMaintenance, now) &&
         guiMaintenance && now < *guiMaintenance;
}

//! Independently service an exact held output only in a settled owner interval.
//! Competing work is left to the ordinary owner pass, including simultaneous
//! due selection until the unified dispatcher can reobserve its dependencies.
inline bool CanDispatchOwnerPresentationRelease(
    const OwnerRenderPassOpportunity& pass,
    const OwnerPresentationDeadlines& deadlines,
    std::optional<std::chrono::steady_clock::time_point> applicationMaintenance,
    std::optional<std::chrono::steady_clock::time_point> guiMaintenance,
    std::chrono::steady_clock::time_point now,
    uint64_t observedGeneration,
    uint64_t currentGeneration,
    bool closed) noexcept
{
  return pass.idleAwaitingRelease && pass.readiness.QualifiedReleaseHold() &&
         !pass.frameCallbackPending && !pass.readiness.sdrExecutionOutstanding &&
         !pass.readiness.videoAdmissionIdle && !pass.readiness.settledGui &&
         !closed && observedGeneration == currentGeneration &&
         OwnerMaintenanceDue(deadlines.presentationRelease, now) &&
         !OwnerMaintenanceDue(deadlines.videoSelection, now) &&
         !OwnerMaintenanceDue(applicationMaintenance, now) &&
         guiMaintenance && now < *guiMaintenance;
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
  if (observation.requiresCadence || observation.skippedOrNestedTraversal)
    return std::nullopt;

  // Settled fullscreen video retains a bounded maintenance interval
  // for skin dependencies without explicit scheduling observations.
  // Real deadlines and newly admitted GUI work remain authoritative.
  constexpr auto MAINTENANCE_INTERVAL = std::chrono::milliseconds(32);
  auto deadline = traversalStart + MAINTENANCE_INTERVAL;
  if (observation.earliestDeadline)
    deadline = std::min(deadline, *observation.earliestDeadline);
  return deadline;
}

inline bool CanDeferFullscreenGuiTraversal(
    const std::optional<KODI::GUILIB::GUIProcessingObservation::Clock::time_point>& deadline,
    KODI::GUILIB::GUIProcessingObservation::Clock::time_point now,
    bool eligible,
    uint64_t processedGuiWork,
    uint64_t currentGuiWork)
{
  return eligible && deadline && now < *deadline && processedGuiWork == currentGuiWork;
}

//! A deferred traversal is not itself a certificate for extended presentation
//! waiting. Distinguish stale processing authority from a denied wait extension.
enum class DeferredGuiWaitAction
{
  REPROCESS,
  CONSERVATIVE,
  EXTENDED,
};

inline DeferredGuiWaitAction ClassifyDeferredGuiWait(
    const std::optional<KODI::GUILIB::GUIProcessingObservation::Clock::time_point>& deadline,
    KODI::GUILIB::GUIProcessingObservation::Clock::time_point now,
    bool processingEligible,
    bool extendedWaitEligible,
    uint64_t processedGuiWork,
    uint64_t currentGuiWork)
{
  if (!CanDeferFullscreenGuiTraversal(deadline, now, processingEligible, processedGuiWork,
                                     currentGuiWork))
    return DeferredGuiWaitAction::REPROCESS;

  return extendedWaitEligible ? DeferredGuiWaitAction::EXTENDED
                              : DeferredGuiWaitAction::CONSERVATIVE;
}

//! A qualified, stable built-in Process Info dialog can share the already
//! certified video-selection wait. Other dialogs and recent ordinary GUI
//! activity keep the historical path. The caller must independently verify
//! the current GUI observation and absence of unrendered work.
inline bool EarlyVideoSelectionGuiEligible(bool guiActive,
                                          bool visibleModal,
                                          bool processInfoActive,
                                          bool stableProcessInfo)
{
  return processInfoActive ? stableProcessInfo : !guiActive && !visibleModal;
}

//! A continuation is a remainder of the original owner wait, never a new latency budget.
inline uint64_t RemainingOwnerContinuationNs(
    KODI::GUILIB::GUIProcessingObservation::Clock::time_point now,
    KODI::GUILIB::GUIProcessingObservation::Clock::time_point waitDeadline,
    const std::optional<KODI::GUILIB::GUIProcessingObservation::Clock::time_point>& maintenanceDeadline,
    bool eligible,
    uint64_t observedWake,
    uint64_t currentWake)
{
  if (!eligible || !maintenanceDeadline || observedWake != currentWake)
    return 0;
  const auto deadline = std::min(waitDeadline, *maintenanceDeadline);
  if (now >= deadline)
    return 0;
  return static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(deadline - now).count());
}

//! A notification-only continuation must not consume competing work or a notification
//! newer than the actual wait return. The original pass snapshot remains the authority
//! for all non-execution domains, including routine queue replenishment and closure.
inline bool CanProgressOwnerExecutionNotification(uint64_t passGeneration,
                                                  uint64_t waitGeneration,
                                                  uint64_t returnedGeneration,
                                                  uint64_t executionGeneration,
                                                  uint64_t otherGeneration,
                                                  bool notified,
                                                  bool closed) noexcept
{
  return notified && !closed && returnedGeneration > waitGeneration &&
         executionGeneration == returnedGeneration && otherGeneration <= passGeneration;
}

//! A fresh observation takes precedence over a deferred maintenance witness.
inline bool HasQuietGuiWaitObservation(
    const std::optional<KODI::GUILIB::GUIProcessingObservation>& observation,
    bool hasMaintenanceDeadline)
{
  return observation ? !observation->requiresCadence && !observation->skippedOrNestedTraversal
                     : hasMaintenanceDeadline;
}

//! A known deadline can shorten a wait, never extend it.
inline float BoundGuiWaitByDeadlineMs(
    float boundMs,
    const std::optional<KODI::GUILIB::GUIProcessingObservation::Clock::time_point>& deadline,
    KODI::GUILIB::GUIProcessingObservation::Clock::time_point now)
{
  if (!deadline)
    return boundMs;
  return std::min(boundMs, std::max(0.0f, std::chrono::duration<float, std::milli>(
                                             *deadline - now).count()));
}

//! An early-selection wake is also bounded by currently observed GUI work.
//! Unknown providers retain a 33 ms maintenance ceiling; active
//! or incomplete observations retain the historical bound unless traversal
//! was deliberately deferred under a separately revalidated maintenance deadline.
inline float EarlyVideoSelectionWaitBoundMs(
    float historicalBoundMs,
    uint64_t selectionDelayNs,
    bool eligible,
    const std::optional<KODI::GUILIB::GUIProcessingObservation>& observation,
    KODI::GUILIB::GUIProcessingObservation::Clock::time_point now,
    std::optional<KODI::GUILIB::GUIProcessingObservation::Clock::time_point>
        maintenanceDeadline = std::nullopt)
{
  float remainingMs = static_cast<float>(selectionDelayNs) / 1'000'000.0f;
  const bool quietGui = HasQuietGuiWaitObservation(observation, maintenanceDeadline.has_value());
  if (!eligible || !quietGui)
    remainingMs = std::min(historicalBoundMs, remainingMs);
  else
    remainingMs = std::min(remainingMs, 33.0f);
  // Even a cadence-limited wait must not overrun a known GUI deadline.
  // A positive deadline may shorten a conservative wait, never extend it.
  if (observation)
    return observation->skippedOrNestedTraversal
               ? remainingMs
               : BoundGuiWaitByDeadlineMs(remainingMs, observation->earliestDeadline, now);
  return BoundGuiWaitByDeadlineMs(remainingMs, maintenanceDeadline, now);
}

//! A just-committed native callback can replace the otherwise immediate
//! closed-gate probe. Limit this first wait to one refresh (at most 20 ms),
//! not the longer maintenance bound used after an actual gate evaluation.
//! Unknown/active GUI work must keep the immediate owner pass; an explicitly
//! revalidated deferred traversal can use only its remaining maintenance time.
inline float PostPresentationCallbackWaitBoundMs(
    float refreshHz,
    bool eligible,
    const std::optional<KODI::GUILIB::GUIProcessingObservation>& observation,
    KODI::GUILIB::GUIProcessingObservation::Clock::time_point now,
    std::optional<KODI::GUILIB::GUIProcessingObservation::Clock::time_point>
        maintenanceDeadline = std::nullopt)
{
  const bool quietGui = HasQuietGuiWaitObservation(observation, maintenanceDeadline.has_value());
  if (!eligible || !quietGui || !std::isfinite(refreshHz) || refreshHz <= 0.0f)
    return 0.0f;

  const float bound = std::min(1000.0f / refreshHz, 20.0f);
  return BoundGuiWaitByDeadlineMs(
      bound, observation ? observation->earliestDeadline : maintenanceDeadline, now);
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
//! Only a currently certified clean GUI pass may relax the historical activity hold.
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

  // Recent rendering can signal intermittent animation. Recheck within one
  // refresh, without imposing a one-millisecond poll on already settled work.
  if (!std::isfinite(refreshHz) || refreshHz <= 0.0f)
    return ordinaryBoundMs;

  return std::max(ordinaryBoundMs, std::min(1000.0f / refreshHz, MAINTENANCE_BOUND_MS));
}
//! The collector reports positive obligations only. Keep bounded polling for
//! skin conditions and other unqualified producers; absence of an observed
//! deadline does not certify deadline completeness.
inline float SettledGuiDeadlineWaitBoundMs(
    float historicalBoundMs,
    bool eligible,
    bool pendingWork,
    const std::optional<KODI::GUILIB::GUIProcessingObservation>& observation,
    KODI::GUILIB::GUIProcessingObservation::Clock::time_point now)
{
  if (!eligible || pendingWork || !observation || observation->requiresCadence ||
      observation->skippedOrNestedTraversal)
    return historicalBoundMs;

  constexpr float pollBoundMs = 500.0f;
  if (!observation->earliestDeadline)
    return pollBoundMs;

  const float remainingMs = std::chrono::duration<float, std::milli>(
                                *observation->earliestDeadline - now).count();
  return std::clamp(remainingMs, 0.0f, pollBoundMs);
}
} // namespace KODI::APPLICATION
