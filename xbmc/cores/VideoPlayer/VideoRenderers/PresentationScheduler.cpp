/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "PresentationScheduler.h"

#include <cstddef>

namespace KODI::VIDEO
{
namespace
{
PresentationDecision Reject(const PresentationUnit& unit,
                            PresentationDecisionReason reason,
                            PresentationSchedulerState state = PresentationSchedulerState::READY)
{
  PresentationDecision decision;
  decision.state = state;
  decision.type = PresentationDecisionType::REJECT_STALE;
  decision.reason = reason;
  decision.selected = unit;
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
} // namespace

PresentationDecision EvaluatePresentation(const PresentationSchedulerSnapshot& snapshot)
{
  PresentationDecision decision;
  decision.clockCorrection = snapshot.intent.clockCorrection;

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

  if (snapshot.timing.HasDiscontinuity() && !snapshot.intent.recovery)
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
    else if (snapshot.resources.PhysicalRetirementPending())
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

  for (const PresentationUnit& unit : snapshot.queue)
  {
    if (!unit.IsActionable() || !unit.observedGenerationCurrent)
      return Reject(unit, PresentationDecisionReason::SUPERSEDED);
    if (unit.identity.timelineGeneration != snapshot.timing.TimelineGeneration())
      return Reject(unit, PresentationDecisionReason::STALE_TIMELINE);
  }

  const PresentationUnit& first = snapshot.queue.front();

  if (snapshot.intent.recovery && snapshot.intent.recoveryBoundaryPts.has_value() &&
      first.pts < *snapshot.intent.recoveryBoundaryPts)
  {
    return Reject(first, PresentationDecisionReason::RECOVERY_BOUNDARY,
                  PresentationSchedulerState::RECOVERING);
  }

  if (snapshot.intent.paused && !snapshot.intent.frameAdvance && !snapshot.intent.recovery)
  {
    if (snapshot.current.has_value())
    {
      if (!snapshot.current->IsActionable() ||
          !snapshot.current->observedGenerationCurrent)
        return Reject(*snapshot.current, PresentationDecisionReason::SUPERSEDED);
      if (snapshot.current->identity.timelineGeneration != snapshot.timing.TimelineGeneration())
        return Reject(*snapshot.current, PresentationDecisionReason::STALE_TIMELINE);
    }

    decision.state = PresentationSchedulerState::PAUSED;
    decision.type = PresentationDecisionType::HOLD_CURRENT;
    decision.reason = PresentationDecisionReason::PAUSED;
    decision.selected = snapshot.current;
    return decision;
  }

  if (snapshot.intent.frameAdvance || snapshot.intent.recovery)
  {
    decision.state = snapshot.intent.recovery ? PresentationSchedulerState::RECOVERING
                                              : PresentationSchedulerState::READY;
    decision.type = PresentationDecisionType::PRESENT;
    decision.reason = snapshot.intent.recovery
                          ? PresentationDecisionReason::RECOVERY_BOUNDARY
                          : PresentationDecisionReason::FRAME_ADVANCE;
    decision.selected = first;
    if (snapshot.intent.recovery &&
        decision.clockCorrection.type == ClockCorrectionType::NONE)
    {
      decision.clockCorrection.type = ClockCorrectionType::DISCONTINUITY;
      decision.clockCorrection.targetMediaTime = first.pts;
    }
    return decision;
  }

  const bool firstDue = IsDue(snapshot, first) || snapshot.intent.forcePresent;
  if (!firstDue)
  {
    const double presentationTime = snapshot.timing.MediaTime() + snapshot.timing.DisplayLatency();
    if (!snapshot.past.has_value() &&
        snapshot.timing.Direction() == PresentationDirection::FORWARD &&
        presentationTime > first.pts - snapshot.timing.FrameDuration())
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
    return decision;
  }

  size_t selectedIndex = 0;
  const double presentationTime = snapshot.timing.MediaTime() + snapshot.timing.DisplayLatency();
  const double lateThreshold =
      snapshot.timing.LateFrameHistory() <= 6 ? 0.98 * snapshot.timing.FrameDuration() : 0.0;
  while (selectedIndex + 1 < snapshot.queue.size() &&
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
