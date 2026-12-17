/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "DVDClock.h"
#include "Interface/TimingConstants.h"
#include "VideoRenderers/RenderManager.h"

#include <algorithm>
#include <cmath>
#include <optional>

constexpr bool ShouldRetryVideoOutput(
    CRenderManager::BufferWaitResult result) noexcept
{
  // Expiry is a terminal decoded-picture outcome handled before this retry decision.
  // Only AVAILABLE permits the caller to proceed to overlays and submission.
  return result != CRenderManager::BufferWaitResult::AVAILABLE &&
         result != CRenderManager::BufferWaitResult::BACKEND_PICTURE_EXPIRED;
}

constexpr bool ShouldPrioritizeRetainedPicture(bool hasRetainedPicture,
                                               bool outputRetryPending) noexcept
{
  return hasRetainedPicture && outputRetryPending;
}

// An output-only deadline, not permission to skip decoder reference pictures.
// Use a complete source interval and never expire earlier because of a positive
// display-latency prediction. A negative latency delays the deadline.
inline std::optional<double> BackendPictureDeadlineRemainingUs(
    const DVDClockTimingSnapshot& clock,
    uint64_t expectedPlaybackGeneration,
    const VideoPictureIdentity& picture,
    double pts,
    double duration,
    double displayLatency)
{
  if (clock.paused || clock.playbackSpeed != 1.0 ||
      clock.playbackStateGeneration != expectedPlaybackGeneration ||
      !picture.IsPresentationAdmissible() || clock.timelineGeneration != picture.timelineGeneration ||
      pts == DVD_NOPTS_VALUE || clock.mediaTime == DVD_NOPTS_VALUE ||
      !std::isfinite(pts) || !std::isfinite(duration) || duration <= 0.0 ||
      !std::isfinite(clock.mediaTime) || !std::isfinite(displayLatency))
    return std::nullopt;

  const double remaining = pts + duration - clock.mediaTime - std::min(0.0, displayLatency);
  return std::isfinite(remaining) ? std::optional<double>{remaining} : std::nullopt;
}
