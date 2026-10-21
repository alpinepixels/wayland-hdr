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

} // namespace KODI::WINDOWING::WAYLAND
