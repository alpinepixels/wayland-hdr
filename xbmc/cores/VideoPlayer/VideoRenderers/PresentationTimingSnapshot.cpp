/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "PresentationTimingSnapshot.h"

#include <cmath>

namespace KODI::VIDEO
{
PresentationTimingSnapshot::PresentationTimingSnapshot(const PresentationTimingSample& sample)
  : m_mediaTime(sample.mediaTime),
    m_absoluteTime(sample.absoluteTime),
    m_playbackSpeed(sample.playbackSpeed),
    m_direction(sample.direction),
    m_paused(sample.paused),
    m_timelineGeneration(sample.timelineGeneration),
    m_playbackStateGeneration(sample.playbackStateGeneration),
    m_displayLatency(sample.displayLatency),
    m_vsyncAdjustment(sample.vsyncAdjustment),
    m_frameDuration(sample.frameDuration),
    m_lateFrameCount(sample.lateFrameCount),
    m_lateFrameHistory(sample.lateFrameHistory),
    m_discontinuity(sample.discontinuity),
    m_recovering(sample.recovering)
{
}

PresentationTimingSampleValidity ValidatePresentationTimingSample(
    const PresentationTimingSample& sample)
{
  if (sample.timelineGeneration == 0)
    return PresentationTimingSampleValidity::ZERO_TIMELINE_GENERATION;
  if (sample.playbackStateGeneration == 0)
    return PresentationTimingSampleValidity::ZERO_PLAYBACK_STATE_GENERATION;
  if (!std::isfinite(sample.mediaTime))
    return PresentationTimingSampleValidity::NONFINITE_MEDIA_TIME;
  if (!std::isfinite(sample.absoluteTime))
    return PresentationTimingSampleValidity::NONFINITE_ABSOLUTE_TIME;
  if (!std::isfinite(sample.playbackSpeed))
    return PresentationTimingSampleValidity::NONFINITE_PLAYBACK_SPEED;
  if (!std::isfinite(sample.displayLatency))
    return PresentationTimingSampleValidity::NONFINITE_DISPLAY_LATENCY;
  if (!std::isfinite(sample.vsyncAdjustment))
    return PresentationTimingSampleValidity::NONFINITE_VSYNC_ADJUSTMENT;
  if (!std::isfinite(sample.frameDuration) || sample.frameDuration <= 0.0)
    return PresentationTimingSampleValidity::INVALID_FRAME_DURATION;

  // Kodi pause may report zero speed or retain the effective pre-pause clock
  // speed. Running playback must be nonzero. Direction always describes the
  // sign of a nonzero speed; values are rejected rather than normalized.
  if ((!sample.paused && sample.playbackSpeed == 0.0) ||
      (sample.playbackSpeed < 0.0 && sample.direction != PresentationDirection::REVERSE) ||
      (sample.playbackSpeed > 0.0 && sample.direction != PresentationDirection::FORWARD) ||
      (sample.playbackSpeed == 0.0 && sample.direction != PresentationDirection::FORWARD))
  {
    return PresentationTimingSampleValidity::INCONSISTENT_SPEED_DIRECTION;
  }

  return PresentationTimingSampleValidity::VALID;
}

PresentationTimingSnapshotConstruction CreatePresentationTimingSnapshot(
    const PresentationTimingSample& sample)
{
  PresentationTimingSnapshotConstruction result;
  result.validity = ValidatePresentationTimingSample(sample);
  if (result.validity == PresentationTimingSampleValidity::VALID)
    result.snapshot = PresentationTimingSnapshot(sample);
  return result;
}

PresentationTimingValidity ValidatePresentationTimingSnapshot(
    const PresentationTimingSnapshot& snapshot,
    const PresentationTimingSample& current)
{
  if (ValidatePresentationTimingSample(current) != PresentationTimingSampleValidity::VALID)
    return PresentationTimingValidity::INVALID_CURRENT_SAMPLE;
  if (snapshot.TimelineGeneration() != current.timelineGeneration)
    return PresentationTimingValidity::STALE_TIMELINE;
  if (snapshot.PlaybackStateGeneration() != current.playbackStateGeneration)
    return PresentationTimingValidity::STALE_PLAYBACK_STATE;
  if (snapshot.PlaybackSpeed() != current.playbackSpeed ||
      snapshot.Direction() != current.direction || snapshot.IsPaused() != current.paused ||
      snapshot.HasDiscontinuity() != current.discontinuity ||
      snapshot.IsRecovering() != current.recovering)
  {
    return PresentationTimingValidity::PLAYBACK_STATE_GENERATION_CONTRACT_VIOLATION;
  }
  return PresentationTimingValidity::CURRENT;
}
} // namespace KODI::VIDEO
