/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "utils/FlightRecorder.h"

#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <ctime>
#include <string_view>

namespace KODI::UTILS::CAUSAL
{
// Additive schema-4 GUI_APPLICATION records. Times and durations are nanoseconds.
// OWNER_OPERATION SPAN_BEGIN facts: application iteration, OwnerNativeWork code, host start,
// current-thread CPU start, operation identity, observed reason mask, consumer watermark before,
// global wake generation before, video-selection deadline, presentation-release deadline.
// SPAN_END facts: iteration, operation code, host end, CPU end, operation identity, consumer
// watermark after, global wake generation after. The event result is the existing operation's
// bool result; it does not imply native or GPU completion.
// OWNER_OPERATION STATE facts: operation identity, iteration, operation code, exact wake reason,
// notification generation, producer-supplied related identity and dependency trace, consumer
// watermark before/after, global wake generation before/after. STATE is emitted only for a reason
// whose generation advanced within this dispatch. The related identity/trace never grants work.
enum Reason : uint16_t
{
  ITERATION = 82, DISPATCH = 83, DEADLINES = 84, GPU_OBSERVER = 85,
  SELECTION_LOCK = 86, SUBTITLE_PREPARATION = 87, GLYPH_TEXTURE = 88, SUBTITLE_DRAW = 89,
  SELECTION_DEADLINE = 90, RELEASE_DEADLINE = 91, NATIVE_SUBMISSION = 92, OWNER_OPERATION = 93, FRAME_CPU = 94, AUTHORITY_LOCK = 95,
  SLOT_TRANSITION = 96, WAIT_DEADLINE = 97, SUBTITLE_INVALIDATION = 98,
  COMMAND_COMPLETION = 99, RETIREMENT_SERVICE = 100, RETIREMENT_RELEASE = 101,
  GPU_CONTINUATION = 102, SUBTITLE_PUBLICATION = 103, GPU_DEPENDENCY_CHAIN = 104, GUI_MAINTENANCE = 105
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

// Emit the full normalized skin expression in bounded, explicitly indexed chunks.
// This is attribution, not a dependency certificate or evidence of GUI progress.
inline void RecordGuiInformationExpression(int context, std::string_view expression)
{
  const auto identity = NextFlightDiagnosticIdentity();
  constexpr std::size_t chunkBytes = 56;
  for (std::size_t offset = 0; offset < expression.size(); offset += chunkBytes)
  {
    std::array<uint64_t, 12> facts{CurrentFlightApplicationIteration(), identity,
                                   static_cast<uint64_t>(context), static_cast<uint64_t>(expression.size()),
                                   static_cast<uint64_t>(offset)};
    for (std::size_t i = 0; i < chunkBytes && offset + i < expression.size(); ++i)
      facts[5 + i / 8] |= static_cast<uint64_t>(
          static_cast<unsigned char>(expression[offset + i])) << (8 * (i % 8));
    Record(GUI_MAINTENANCE, FlightEvent::STATE, 1, facts);
  }
}

inline uint64_t Ns(std::chrono::steady_clock::time_point value)
{
  return std::chrono::duration_cast<std::chrono::nanoseconds>(value.time_since_epoch()).count();
}
} // namespace KODI::UTILS::CAUSAL
