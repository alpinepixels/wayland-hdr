/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "utils/FlightRecorder.h"

#include <algorithm>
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
  GPU_CONTINUATION = 102, SUBTITLE_PUBLICATION = 103, GPU_DEPENDENCY_CHAIN = 104,
  GUI_MAINTENANCE = 105, FRAME_MOVE_SUBOPERATION = 106, CONDITION_VISIBILITY_FALLBACK = 107,
  ADDON_MANAGER = 108, CONDITION_EXPRESSION = 109, LOGGING_OPERATION = 110,
  JSONRPC_OPERATION = 111, INPUT_SUBOPERATION = 112, PLAYBACK_PERSISTENCE = 113,
  DATABASE_OPERATION = 114
};

inline bool Enabled()
{
  static const bool requested = [] {
    const auto* value = std::getenv("KODI_FLIGHT_OWNER_CAUSALITY");
    return value && std::string_view(value) == "1";
  }();
  return requested && FlightRecorderProfileIsEnabled(FlightRecorderProfile::FULL);
}

// Application-latency producers are intentionally separate from Enabled(): renderer,
// presentation and other GUI-causality producers continue to require FULL.
inline bool ApplicationLatencyEnabled()
{
  static const bool requested = [] {
    const auto* value = std::getenv("KODI_FLIGHT_OWNER_CAUSALITY");
    return value && std::string_view(value) == "1";
  }();
  return requested &&
         (FlightRecorderProfileIsEnabled(FlightRecorderProfile::APPLICATION_LATENCY) || Enabled());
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
  if (FlightRecorderProfileIsEnabled(FlightRecorderProfile::APPLICATION_LATENCY) &&
      !FlightRecorderProfileAllows(FlightRecorderProfile::APPLICATION_LATENCY,
                                  FlightComponent::GUI_APPLICATION, event,
                                  static_cast<uint16_t>(reason)))
    return;
  RecordFlightEvent(FlightComponent::GUI_APPLICATION, event, result, reason, facts);
}

inline void RecordPlaybackPersistence(uint64_t identity,
                                      uint16_t phase,
                                      FlightEvent event,
                                      uint16_t result,
                                      uint64_t operationStartNs,
                                      uint64_t operationStartCpuNs)
{
  if (!ApplicationLatencyEnabled())
    return;
  Record(PLAYBACK_PERSISTENCE, event, result,
         {identity, phase, FlightRecorderMonotonicNowNs(), CpuNs(), operationStartNs,
          operationStartCpuNs});
}

// Sparse completed database operation records; no SQL text, filename or credential payload.
enum class DatabaseOperation : uint64_t
{
  VIDEO_OPEN = 1,
  SQLITE_BUSY_HANDLER_WAIT = 2,
  SQLITE_TRANSACTION_BEGIN = 3,
  SQLITE_TRANSACTION_COMMIT = 4,
  SQLITE_TRANSACTION_ROLLBACK = 5,
  VIDEO_CACHE_INVALIDATION = 6,
  VIDEO_DATE_ADDED = 7,
};

class DatabaseOperationSpan
{
public:
  explicit DatabaseOperationSpan(DatabaseOperation operation, uint64_t detail = 0)
    : m_operation(operation), m_detail(detail), m_enabled(ApplicationLatencyEnabled()),
      m_start(m_enabled ? FlightRecorderMonotonicNowNs() : 0), m_cpu(m_enabled ? CpuNs() : 0)
  {
  }

  ~DatabaseOperationSpan()
  {
    if (!m_enabled)
      return;
    const auto end = FlightRecorderMonotonicNowNs();
    if (end - m_start < 1000000 && m_operation != DatabaseOperation::SQLITE_BUSY_HANDLER_WAIT)
      return;
    const auto cpu = CpuNs();
    Record(DATABASE_OPERATION, FlightEvent::STATE, 0,
           {static_cast<uint64_t>(m_operation), m_start, end,
            cpu >= m_cpu ? cpu - m_cpu : 0, m_detail});
  }

private:
  const DatabaseOperation m_operation;
  const uint64_t m_detail;
  const bool m_enabled;
  const uint64_t m_start;
  const uint64_t m_cpu;
};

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

// Correlated slow fallback payload. The span identity is reused in fact[0] of the span and
// fact[1] of every bounded expression chunk; the digest is not used as authority.
inline void RecordConditionExpression(uint64_t spanIdentity,
                                      int context,
                                      std::string_view expression)
{
  constexpr std::size_t maxBytes = 256;
  constexpr std::size_t chunkBytes = 48;
  const auto captured = expression.substr(0, maxBytes);
  for (std::size_t offset = 0; offset < captured.size(); offset += chunkBytes)
  {
    const auto count = std::min(chunkBytes, captured.size() - offset);
    std::array<uint64_t, 12> facts{KODI::UTILS::CurrentFlightApplicationIteration(), spanIdentity,
                                   static_cast<uint64_t>(context), expression.size(), offset};
    for (std::size_t i = 0; i < count; ++i)
      facts[5 + i / 8] |= static_cast<uint64_t>(
          static_cast<unsigned char>(captured[offset + i])) << (8 * (i % 8));
    facts[11] = expression.size() > maxBytes ? 1 : 0;
    Record(CONDITION_EXPRESSION, FlightEvent::STATE, 1, facts);
  }
}

inline uint64_t Ns(std::chrono::steady_clock::time_point value)
{
  return std::chrono::duration_cast<std::chrono::nanoseconds>(value.time_since_epoch()).count();
}
} // namespace KODI::UTILS::CAUSAL
