/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include <cstdint>
#include <ctime>
#include <limits>
#include <optional>

namespace KODI::WINDOWING::WAYLAND
{

enum class PresentationMscState
{
  FIRST,
  ADVANCED,
  DUPLICATE,
  REGRESSED,
};

struct PresentationMscUpdate
{
  PresentationMscState state;
  uint64_t vblanks;
};

// MSC is a monotonically increasing presentation sequence for a sync output.
// Zero is also the protocol's unsupported/unknown value, so the first sample
// establishes a baseline and contributes one observed presentation.
constexpr PresentationMscUpdate EvaluatePresentationMsc(uint64_t current, uint64_t previous)
{
  if (previous == 0)
    return {PresentationMscState::FIRST, 1};
  if (current == previous)
    return {PresentationMscState::DUPLICATE, 0};
  if (current < previous)
    return {PresentationMscState::REGRESSED, 0};
  return {PresentationMscState::ADVANCED, current - previous};
}

// Map a timestamp in the compositor's declared clock domain to Kodi's host
// counter domain using a bracketed simultaneous sample. Wayland timestamps
// and host counters must not be compared by their absolute values.
inline std::optional<int64_t> MapPresentationTimestampToHostCounter(
    const timespec& presentationTime,
    const timespec& sampledPresentationClock,
    int64_t hostBeforeSample,
    int64_t hostAfterSample)
{
  const auto toNanoseconds = [](const timespec& value) -> std::optional<int64_t>
  {
    constexpr int64_t nsPerSecond = 1'000'000'000;
    if (value.tv_sec < 0 || value.tv_nsec < 0 || value.tv_nsec >= nsPerSecond ||
        static_cast<uint64_t>(value.tv_sec) >
            static_cast<uint64_t>((std::numeric_limits<int64_t>::max() - value.tv_nsec) /
                                  nsPerSecond))
    {
      return std::nullopt;
    }
    return static_cast<int64_t>(value.tv_sec) * nsPerSecond + value.tv_nsec;
  };

  if (hostAfterSample < hostBeforeSample)
    return std::nullopt;

  const auto presentationNs = toNanoseconds(presentationTime);
  const auto sampledNs = toNanoseconds(sampledPresentationClock);
  if (!presentationNs || !sampledNs)
    return std::nullopt;

  const int64_t hostMidpoint = hostBeforeSample + (hostAfterSample - hostBeforeSample) / 2;
  const int64_t delta = *presentationNs - *sampledNs;
  if ((delta > 0 && hostMidpoint > std::numeric_limits<int64_t>::max() - delta) ||
      (delta < 0 && hostMidpoint < std::numeric_limits<int64_t>::min() - delta))
  {
    return std::nullopt;
  }
  return hostMidpoint + delta;
}

// One presented vblank reported by presentation feedback, in the compositor's declared clock.
struct PresentedVblankSample
{
  int64_t presentedNs{0};
  int64_t refreshNs{0};
};

// Display latency, in nanoseconds from nowNs, to the middle of the refresh in which a submission
// made now is expected to be shown.
//
// A render owner that runs several passes per refresh must not let the instant of a pass decide
// which frame is shown: the frame is shown at a vblank, not when the pass ran. The expected vblank
// is the one on the presented grid nearest to now plus the measured submission-to-display
// latency, so every pass within the same refresh yields the same target. Targeting the middle of
// that refresh keeps content whose timestamps fall exactly on vblanks half a refresh away from the
// selection boundary, instead of on it.
//
// Returns nullopt when the sample cannot anchor: no refresh interval, no presented time, or a
// sample older than maximumSampleAgeNs (presentation stopped, so the grid is no longer observed).
inline std::optional<int64_t> ComputeVblankAnchoredDisplayLatencyNs(
    const PresentedVblankSample& sample,
    int64_t nowNs,
    int64_t measuredLatencyNs,
    int64_t maximumSampleAgeNs)
{
  if (sample.refreshNs <= 0 || sample.presentedNs <= 0 || maximumSampleAgeNs <= 0)
    return std::nullopt;
  if (nowNs - sample.presentedNs > maximumSampleAgeNs)
    return std::nullopt;

  const int64_t latencyNs = measuredLatencyNs > 0 ? measuredLatencyNs : 0;
  const int64_t offset = nowNs + latencyNs - sample.presentedNs;
  // Nearest vblank: floor((offset + refresh / 2) / refresh), correct for negative offsets.
  const int64_t shifted = offset + sample.refreshNs / 2;
  int64_t vblanks = shifted / sample.refreshNs;
  if (shifted % sample.refreshNs != 0 && shifted < 0)
    --vblanks;
  const int64_t targetNs =
      sample.presentedNs + vblanks * sample.refreshNs + sample.refreshNs / 2;
  return targetNs - nowNs;
}

} // namespace KODI::WINDOWING::WAYLAND
