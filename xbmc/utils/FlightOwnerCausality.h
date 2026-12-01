/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "utils/FlightRecorder.h"

#include <chrono>
#include <cstdlib>
#include <ctime>
#include <string_view>

namespace KODI::UTILS::CAUSAL
{
// Additive schema-4 GUI_APPLICATION records. Times and durations are nanoseconds.
enum Reason : uint16_t
{
  ITERATION = 82, DISPATCH = 83, DEADLINES = 84, GPU_OBSERVER = 85,
  SELECTION_LOCK = 86, SUBTITLE_PREPARATION = 87, GLYPH_TEXTURE = 88, SUBTITLE_DRAW = 89,
  SELECTION_DEADLINE = 90, RELEASE_DEADLINE = 91, NATIVE_SUBMISSION = 92, OWNER_OPERATION = 93, FRAME_CPU = 94, AUTHORITY_LOCK = 95,
  SLOT_TRANSITION = 96, WAIT_DEADLINE = 97, SUBTITLE_INVALIDATION = 98,
  COMMAND_COMPLETION = 99, RETIREMENT_SERVICE = 100, RETIREMENT_RELEASE = 101,
  GPU_CONTINUATION = 102, SUBTITLE_PUBLICATION = 103, GPU_DEPENDENCY_CHAIN = 104
};

inline bool Enabled()
{
  static const bool requested = [] {
    const auto* value = std::getenv("KODI_FLIGHT_OWNER_CAUSALITY");
    return value && std::string_view(value) == "1";
  }();
  return requested && FlightRecorderProfileIsEnabled(FlightRecorderProfile::FULL);
}

inline uint64_t CpuNs()
{
#if defined(CLOCK_THREAD_CPUTIME_ID)
  timespec time{};
  if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &time) == 0)
    return uint64_t(time.tv_sec) * 1000000000 + time.tv_nsec;
#endif
  return 0;
}

inline void Record(Reason reason, FlightEvent event, uint16_t result,
                   const std::array<uint64_t, 12>& facts)
{
  RecordFlightEvent(FlightComponent::GUI_APPLICATION, event, result, reason, facts);
}

inline uint64_t Ns(std::chrono::steady_clock::time_point value)
{
  return std::chrono::duration_cast<std::chrono::nanoseconds>(value.time_since_epoch()).count();
}
} // namespace KODI::UTILS::CAUSAL
