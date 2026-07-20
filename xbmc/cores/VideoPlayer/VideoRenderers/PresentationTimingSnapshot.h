/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstdint>
#include <optional>

namespace KODI::VIDEO
{
enum class PresentationDirection
{
  FORWARD,
  REVERSE,
};

enum class ClockCorrectionType
{
  NONE,
  DISCONTINUITY,
  ADJUST,
};

struct ClockCorrectionRequest
{
  ClockCorrectionType type{ClockCorrectionType::NONE};
  double targetMediaTime{0.0};
};

// Values sampled by the future clock adapter. The adapter owns synchronization
// but neither owns nor increments either generation.
struct PresentationTimingSample
{
  double mediaTime{0.0};
  double absoluteTime{0.0};
  double playbackSpeed{1.0};
  PresentationDirection direction{PresentationDirection::FORWARD};
  bool paused{false};
  uint64_t timelineGeneration{0};
  uint64_t playbackStateGeneration{0};
  double displayLatency{0.0};
  double vsyncAdjustment{0.0};
  double frameDuration{0.0};
  int lateFrameCount{0};
  int lateFrameHistory{0};
  bool discontinuity{false};
  bool recovering{false};
};

struct PresentationTimingSnapshotConstruction;

// Immutable after construction: the scheduler can observe values but cannot
// reread or mutate CDVDClock. All timing quantities retain double precision and
// the units supplied by the sampling boundary (currently DVD_TIME_BASE units).
class PresentationTimingSnapshot
{
public:
  PresentationTimingSnapshot() = delete;

  double MediaTime() const { return m_mediaTime; }
  double AbsoluteTime() const { return m_absoluteTime; }
  double PlaybackSpeed() const { return m_playbackSpeed; }
  PresentationDirection Direction() const { return m_direction; }
  bool IsPaused() const { return m_paused; }
  uint64_t TimelineGeneration() const { return m_timelineGeneration; }
  uint64_t PlaybackStateGeneration() const { return m_playbackStateGeneration; }
  double DisplayLatency() const { return m_displayLatency; }
  double VsyncAdjustment() const { return m_vsyncAdjustment; }
  double FrameDuration() const { return m_frameDuration; }
  int LateFrameCount() const { return m_lateFrameCount; }
  int LateFrameHistory() const { return m_lateFrameHistory; }
  bool HasDiscontinuity() const { return m_discontinuity; }
  bool IsRecovering() const { return m_recovering; }

private:
  explicit PresentationTimingSnapshot(const PresentationTimingSample& sample);

  friend struct PresentationTimingSnapshotConstruction;
  friend PresentationTimingSnapshotConstruction CreatePresentationTimingSnapshot(
      const PresentationTimingSample& sample);

  double m_mediaTime{0.0};
  double m_absoluteTime{0.0};
  double m_playbackSpeed{1.0};
  PresentationDirection m_direction{PresentationDirection::FORWARD};
  bool m_paused{false};
  uint64_t m_timelineGeneration{0};
  uint64_t m_playbackStateGeneration{0};
  double m_displayLatency{0.0};
  double m_vsyncAdjustment{0.0};
  double m_frameDuration{0.0};
  int m_lateFrameCount{0};
  int m_lateFrameHistory{0};
  bool m_discontinuity{false};
  bool m_recovering{false};
};

enum class PresentationTimingSampleValidity
{
  VALID,
  ZERO_TIMELINE_GENERATION,
  ZERO_PLAYBACK_STATE_GENERATION,
  NONFINITE_MEDIA_TIME,
  NONFINITE_ABSOLUTE_TIME,
  NONFINITE_PLAYBACK_SPEED,
  NONFINITE_DISPLAY_LATENCY,
  NONFINITE_VSYNC_ADJUSTMENT,
  INVALID_FRAME_DURATION,
  INCONSISTENT_SPEED_DIRECTION,
};

struct PresentationTimingSnapshotConstruction
{
  PresentationTimingSampleValidity validity{PresentationTimingSampleValidity::VALID};
  std::optional<PresentationTimingSnapshot> snapshot;
};

PresentationTimingSampleValidity ValidatePresentationTimingSample(
    const PresentationTimingSample& sample);
PresentationTimingSnapshotConstruction CreatePresentationTimingSnapshot(
    const PresentationTimingSample& sample);

enum class PresentationTimingValidity
{
  CURRENT,
  INVALID_CURRENT_SAMPLE,
  STALE_TIMELINE,
  STALE_PLAYBACK_STATE,
  PLAYBACK_STATE_GENERATION_CONTRACT_VIOLATION,
};

// P3-03 must sample current authoritative facts again immediately before
// applying a decision. A mismatch rejects the snapshot; it never repairs state.
PresentationTimingValidity ValidatePresentationTimingSnapshot(
    const PresentationTimingSnapshot& snapshot,
    const PresentationTimingSample& current);
} // namespace KODI::VIDEO
