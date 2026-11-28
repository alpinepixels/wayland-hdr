/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "PresentationScheduler.h"

#include <cmath>
#include <cstddef>

namespace KODI::VIDEO
{
namespace
{
PresentationDecision Reject(const PresentationUnit& unit,
                            PresentationOwnershipRole role,
                            PresentationDecisionReason reason,
                            PresentationSchedulerState state = PresentationSchedulerState::READY)
{
  PresentationDecision decision;
  decision.state = state;
  decision.type = PresentationDecisionType::REJECT_STALE;
  decision.reason = reason;
  decision.stale = PresentationStaleOwnership{role, unit};
  return decision;
}

bool IsDue(const PresentationSchedulerSnapshot& snapshot, const PresentationUnit& unit)
{
  const double presentationTime = snapshot.timing.MediaTime() + snapshot.timing.DisplayLatency();
  if (snapshot.timing.Direction() == PresentationDirection::REVERSE)
    return unit.pts >= presentationTime;

  return unit.pts <= presentationTime;
}

bool IsQueueOrdered(const PresentationSchedulerSnapshot& snapshot)
{
  for (size_t index = 1; index < snapshot.queue.size(); ++index)
  {
    const double previousPts = snapshot.queue[index - 1].pts;
    const double currentPts = snapshot.queue[index].pts;
    if (snapshot.timing.Direction() == PresentationDirection::REVERSE ? previousPts < currentPts
                                                                       : previousPts > currentPts)
      return false;
  }
  return true;
}

bool IsPlaybackModeConsistent(const PresentationSchedulerSnapshot& snapshot)
{
  const PresentationPlaybackMode mode = snapshot.playback.mode;
  const PresentationDirection direction = snapshot.timing.Direction();
  const double speed = snapshot.timing.PlaybackSpeed();
  const bool paused = snapshot.timing.IsPaused();

  switch (mode)
  {
    case PresentationPlaybackMode::NORMAL_FORWARD:
      return !paused && direction == PresentationDirection::FORWARD && speed == 1.0;
    case PresentationPlaybackMode::TRICK_PLAY_FORWARD:
      return !paused && direction == PresentationDirection::FORWARD && speed != 1.0;
    case PresentationPlaybackMode::REVERSE:
      return !paused && direction == PresentationDirection::REVERSE && speed == -1.0;
    case PresentationPlaybackMode::TRICK_PLAY_REVERSE:
      return !paused && direction == PresentationDirection::REVERSE && speed != -1.0;
    case PresentationPlaybackMode::PAUSED_HOLD:
    case PresentationPlaybackMode::FRAME_ADVANCE:
      return paused;
    case PresentationPlaybackMode::RECOVERY:
    case PresentationPlaybackMode::FORCED_PRESENTATION:
      return true;
  }
  return false;
}

bool HasConsistentOneShotIntent(const PresentationSchedulerSnapshot& snapshot)
{
  if (snapshot.queue.empty())
    return true;

  for (size_t index = 1; index < snapshot.queue.size(); ++index)
  {
    if (snapshot.queue[index].oneShotIntent != PresentationOneShotIntent::NONE)
      return false;
  }

  const PresentationOneShotIntent first = snapshot.queue.front().oneShotIntent;
  if (snapshot.playback.mode == PresentationPlaybackMode::FRAME_ADVANCE)
    return first == PresentationOneShotIntent::FRAME_ADVANCE;
  if (snapshot.playback.mode == PresentationPlaybackMode::RECOVERY)
    return first == PresentationOneShotIntent::RECOVERY;
  return first == PresentationOneShotIntent::NONE;
}
} // namespace

PresentationDecision EvaluatePresentation(const PresentationSchedulerSnapshot& snapshot)
{
  PresentationDecision decision;
  decision.clockCorrection = snapshot.playback.clockCorrection;

  if (snapshot.lifecycle == PresentationLifecycleState::SHUTDOWN)
  {
    decision.state = PresentationSchedulerState::STOPPED;
    decision.type = PresentationDecisionType::BLOCKED_RESOURCE;
    decision.reason = PresentationDecisionReason::SHUTDOWN;
    return decision;
  }

  if (snapshot.lifecycle == PresentationLifecycleState::RECONFIGURING)
  {
    decision.state = PresentationSchedulerState::DRAINING;
    decision.type = PresentationDecisionType::BLOCKED_RESOURCE;
    decision.reason = PresentationDecisionReason::RECONFIGURE;
    return decision;
  }

  if (snapshot.lifecycle == PresentationLifecycleState::DRAINING)
  {
    decision.state = PresentationSchedulerState::DRAINING;
    decision.type = PresentationDecisionType::WAIT;
    decision.reason = PresentationDecisionReason::DRAINING;
    return decision;
  }

  const PresentationPlaybackMode mode = snapshot.playback.mode;
  const bool recovery = mode == PresentationPlaybackMode::RECOVERY;

  if (snapshot.timing.HasDiscontinuity() && !recovery)
  {
    decision.state = PresentationSchedulerState::RECOVERING;
    decision.type = PresentationDecisionType::WAIT;
    decision.reason = PresentationDecisionReason::DISCONTINUITY;
    return decision;
  }

  if (snapshot.queue.empty())
  {
    if (snapshot.resources.producerBlock ==
        PresentationResourceFacts::ProducerBlock::ADMISSION_CLOSED)
    {
      decision.state = PresentationSchedulerState::STOPPED;
      decision.type = PresentationDecisionType::BLOCKED_RESOURCE;
      decision.reason = PresentationDecisionReason::SHUTDOWN;
    }
    else if (snapshot.resources.RetirementPending())
    {
      decision.state = PresentationSchedulerState::STARVED;
      decision.type = PresentationDecisionType::BLOCKED_RESOURCE;
      decision.reason = PresentationDecisionReason::PHYSICAL_RETIREMENT_PENDING;
    }
    else if (!snapshot.resources.LogicalSlotAvailable())
    {
      decision.state = PresentationSchedulerState::STARVED;
      decision.type = PresentationDecisionType::BLOCKED_RESOURCE;
      decision.reason = PresentationDecisionReason::NO_LOGICAL_SLOT;
    }
    else if (snapshot.resources.producerBlock ==
             PresentationResourceFacts::ProducerBlock::BACKEND_CAPACITY)
    {
      decision.state = PresentationSchedulerState::STARVED;
      decision.type = PresentationDecisionType::BLOCKED_RESOURCE;
      decision.reason = PresentationDecisionReason::BACKEND_CAPACITY;
    }
    else
    {
      decision.state = PresentationSchedulerState::EMPTY;
      decision.type = PresentationDecisionType::REQUEST_BUFFER;
      decision.reason = PresentationDecisionReason::STARVATION;
    }
    return decision;
  }

  if (!IsQueueOrdered(snapshot))
  {
    // Refuse action until the caller supplies a valid ordered snapshot; this is
    // not a lifecycle stop and does not mutate or discard the malformed input.
    decision.state = PresentationSchedulerState::WAITING_FOR_TIME;
    decision.type = PresentationDecisionType::INVALID_INPUT;
    decision.reason = PresentationDecisionReason::INVALID_QUEUE_ORDER;
    return decision;
  }

  if (!IsPlaybackModeConsistent(snapshot) || !HasConsistentOneShotIntent(snapshot))
  {
    decision.state = PresentationSchedulerState::WAITING_FOR_TIME;
    decision.type = PresentationDecisionType::INVALID_INPUT;
    decision.reason = PresentationDecisionReason::INVALID_PLAYBACK_INTENT;
    return decision;
  }

  for (const PresentationUnit& unit : snapshot.queue)
  {
    if (!unit.IsActionable() || !unit.observedGenerationCurrent)
      return Reject(unit, PresentationOwnershipRole::QUEUED,
                      PresentationDecisionReason::SUPERSEDED);
    if (unit.identity.timelineGeneration != snapshot.timing.TimelineGeneration())
      return Reject(unit, PresentationOwnershipRole::QUEUED,
                      PresentationDecisionReason::STALE_TIMELINE);
  }

  const PresentationUnit& first = snapshot.queue.front();

  if (recovery && snapshot.playback.recoveryBoundaryPts.has_value() &&
      first.pts < *snapshot.playback.recoveryBoundaryPts)
  {
    return Reject(first, PresentationOwnershipRole::QUEUED,
                  PresentationDecisionReason::RECOVERY_BOUNDARY,
                  PresentationSchedulerState::RECOVERING);
  }

  if (mode == PresentationPlaybackMode::PAUSED_HOLD)
  {
    if (snapshot.current.has_value())
    {
      if (!snapshot.current->IsActionable() ||
          !snapshot.current->observedGenerationCurrent)
        return Reject(*snapshot.current, PresentationOwnershipRole::CURRENT,
                        PresentationDecisionReason::SUPERSEDED);
      if (snapshot.current->identity.timelineGeneration != snapshot.timing.TimelineGeneration())
        return Reject(*snapshot.current, PresentationOwnershipRole::CURRENT,
                        PresentationDecisionReason::STALE_TIMELINE);
    }

    decision.state = PresentationSchedulerState::PAUSED;
    decision.type = PresentationDecisionType::HOLD_CURRENT;
    decision.reason = PresentationDecisionReason::PAUSED;
    decision.selected = snapshot.current;
    return decision;
  }

  if (mode == PresentationPlaybackMode::FRAME_ADVANCE || recovery)
  {
    decision.state = recovery ? PresentationSchedulerState::RECOVERING
                              : PresentationSchedulerState::READY;
    decision.type = PresentationDecisionType::PRESENT;
    decision.reason = recovery ? PresentationDecisionReason::RECOVERY_BOUNDARY
                               : PresentationDecisionReason::FRAME_ADVANCE;
    decision.selected = first;
    if (recovery && decision.clockCorrection.type == ClockCorrectionType::NONE)
    {
      decision.clockCorrection.type = ClockCorrectionType::DISCONTINUITY;
      decision.clockCorrection.targetMediaTime = first.pts;
    }
    return decision;
  }

  const bool forcePresent = mode == PresentationPlaybackMode::FORCED_PRESENTATION ||
                            mode == PresentationPlaybackMode::REVERSE ||
                            mode == PresentationPlaybackMode::TRICK_PLAY_REVERSE;
  const bool firstDue = IsDue(snapshot, first) || forcePresent;
  if (!firstDue)
  {
    const double presentationTime = snapshot.timing.MediaTime() + snapshot.timing.DisplayLatency();
    // past is a renderer-retained PRESENT_PAST resource, not playback-history
    // timing evidence. Its lifetime must not change forward near-due eligibility.
    const double nearDueBoundary =
        first.pts - PresentationLatenessPolicy::NEAR_DUE_FRAME_WINDOW *
                        snapshot.timing.FrameDuration();
    if (snapshot.timing.Direction() == PresentationDirection::FORWARD &&
        presentationTime > nearDueBoundary)
    {
      decision.state = PresentationSchedulerState::READY;
      decision.type = PresentationDecisionType::PRESENT;
      decision.reason = PresentationDecisionReason::NEAR_DUE;
      decision.selected = first;
      return decision;
    }

    decision.state = PresentationSchedulerState::WAITING_FOR_TIME;
    decision.type = PresentationDecisionType::WAIT;
    decision.reason = snapshot.timing.Direction() == PresentationDirection::REVERSE
                          ? PresentationDecisionReason::REVERSE_PLAYBACK
                          : PresentationDecisionReason::EARLY;
    decision.selected = first;
    if (mode == PresentationPlaybackMode::NORMAL_FORWARD && !snapshot.timing.IsRecovering() &&
        std::isfinite(nearDueBoundary))
      decision.nextSelectionAfterPts = nearDueBoundary;
    return decision;
  }

  size_t selectedIndex = 0;
  const double presentationTime = snapshot.timing.MediaTime() + snapshot.timing.DisplayLatency();
  const double lateThreshold =
      snapshot.timing.LateFrameHistory() <= PresentationLatenessPolicy::LATE_HISTORY_CUTOFF
          ? PresentationLatenessPolicy::STABLE_HISTORY_SKIP_FACTOR *
                snapshot.timing.FrameDuration()
          : 0.0;
  while (snapshot.timing.Direction() == PresentationDirection::FORWARD &&
         selectedIndex + 1 < snapshot.queue.size() &&
         snapshot.queue[selectedIndex].pts != snapshot.queue[selectedIndex + 1].pts &&
         presentationTime >= snapshot.queue[selectedIndex + 1].pts + lateThreshold)
  {
    ++selectedIndex;
  }

  decision.state = PresentationSchedulerState::READY;
  decision.selected = snapshot.queue[selectedIndex];
  decision.reason = snapshot.timing.Direction() == PresentationDirection::REVERSE
                        ? PresentationDecisionReason::REVERSE_PLAYBACK
                        : PresentationDecisionReason::DUE;

  if (selectedIndex == 0)
  {
    decision.type = PresentationDecisionType::PRESENT;
    return decision;
  }

  decision.type = PresentationDecisionType::SKIP;
  decision.reason = PresentationDecisionReason::LATE;
  for (size_t index = 0; index < selectedIndex; ++index)
    decision.skipped.push_back(snapshot.queue[index].handle);
  return decision;
}
} // namespace KODI::VIDEO
