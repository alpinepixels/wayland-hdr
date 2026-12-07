/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "utils/FlightRecorder.h"

#include <algorithm>
#include <array>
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

enum class DatabasePerformanceOperation : uint64_t
{
  LOGICAL_OPEN = 1,
  LOGICAL_CLOSE = 2,
  PHYSICAL_CONNECT = 3,
  CONNECTION_INITIALIZE = 4,
  PHYSICAL_DISCONNECT = 5,
  STATEMENT_PREPARE = 6,
  STATEMENT_EXECUTE = 7,
  STATEMENT_FINALIZE = 8,
  TRANSACTION_BEGIN = 9,
  TRANSACTION_COMMIT = 10,
  TRANSACTION_ROLLBACK = 11,
  SQLITE_BUSY_CALLBACK = 12,
  DATABASE_FAILURE = 13,
};

inline bool DatabasePerformanceEnabled()
{
  return FlightRecorderProfileIsEnabled(FlightRecorderProfile::DATABASE_PERFORMANCE);
}

inline bool MemoryPerformanceEnabled()
{
  return FlightRecorderProfileIsEnabled(FlightRecorderProfile::MEMORY_PERFORMANCE);
}

// FNV-1a over a bounded, already-safe caller token. Only the digest is recorded.
inline uint64_t PerformanceTokenFingerprint(std::string_view token) noexcept
{
  uint64_t hash = 14695981039346656037ULL;
  for (const unsigned char ch : token)
  {
    hash ^= ch;
    hash *= 1099511628211ULL;
  }
  return hash == 0 ? 1 : hash;
}

// Conservative SQL family fingerprint. Literal strings, numeric literals, named parameters and
// comments are replaced/removed while identifiers and operators remain in the digest. The input
// is never copied or emitted. Call only after DatabasePerformanceEnabled() succeeds.
inline uint64_t SqlQueryFamilyFingerprint(std::string_view sql) noexcept
{
  uint64_t hash = 14695981039346656037ULL;
  bool pendingSpace = false;
  auto emit = [&hash](unsigned char ch)
  {
    if (ch >= 'A' && ch <= 'Z')
      ch = static_cast<unsigned char>(ch - 'A' + 'a');
    hash ^= ch;
    hash *= 1099511628211ULL;
  };
  auto emitSpace = [&]
  {
    if (pendingSpace)
    {
      emit(' ');
      pendingSpace = false;
    }
  };

  for (std::size_t i = 0; i < sql.size();)
  {
    const auto ch = static_cast<unsigned char>(sql[i]);
    if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n' || ch == '\f' || ch == '\v')
    {
      pendingSpace = true;
      ++i;
      continue;
    }
    if (ch == '-' && i + 1 < sql.size() && sql[i + 1] == '-')
    {
      i += 2;
      while (i < sql.size() && sql[i] != '\n')
        ++i;
      pendingSpace = true;
      continue;
    }
    if (ch == '/' && i + 1 < sql.size() && sql[i + 1] == '*')
    {
      i += 2;
      while (i + 1 < sql.size() && !(sql[i] == '*' && sql[i + 1] == '/'))
        ++i;
      i = std::min(i + 2, sql.size());
      pendingSpace = true;
      continue;
    }
    emitSpace();
    if (ch == '\'')
    {
      emit('?');
      ++i;
      while (i < sql.size())
      {
        if (sql[i++] == '\'' && (i >= sql.size() || sql[i] != '\''))
          break;
        if (i < sql.size() && sql[i] == '\'')
          ++i;
      }
      continue;
    }
    if (ch == '?' || ch == ':' || ch == '@' || ch == '$')
    {
      emit('?');
      ++i;
      while (i < sql.size())
      {
        const unsigned char next = static_cast<unsigned char>(sql[i]);
        if (!((next >= 'A' && next <= 'Z') || (next >= 'a' && next <= 'z') ||
              (next >= '0' && next <= '9') || next == '_'))
          break;
        ++i;
      }
      continue;
    }
    if (ch >= '0' && ch <= '9')
    {
      emit('?');
      ++i;
      while (i < sql.size())
      {
        const unsigned char next = static_cast<unsigned char>(sql[i]);
        if (!((next >= '0' && next <= '9') || (next >= 'A' && next <= 'Z') ||
              (next >= 'a' && next <= 'z') || next == '.' || next == '_'))
          break;
        ++i;
      }
      continue;
    }
    emit(ch);
    ++i;
  }
  return hash == 0 ? 1 : hash;
}

inline void RecordDatabasePerformanceOperation(DatabasePerformanceOperation operation,
                                               uint64_t databaseFamily,
                                               uint64_t callerIdentity,
                                               uint64_t wallNs,
                                               uint64_t cpuNs,
                                               bool failed = false) noexcept
{
  static_cast<void>(AccumulateFlightPerformanceAggregate(
      FlightComponent::DATABASE_PERFORMANCE,
      static_cast<uint16_t>(FlightDatabasePerformanceReason::OPERATION_SUMMARY),
      databaseFamily, static_cast<uint64_t>(operation), callerIdentity,
      {1, wallNs, cpuNs, failed ? 1ULL : 0ULL, 0, 0, 0, 0}, wallNs));
}

inline void RecordDatabaseQueryPerformance(uint64_t databaseFamily,
                                           uint64_t callerIdentity,
                                           uint64_t queryFamily,
                                           uint64_t totalCpuNs,
                                           uint64_t totalWallNs,
                                           uint64_t prepareNs,
                                           uint64_t executeNs,
                                           uint64_t materializeNs,
                                           uint64_t finalizeNs,
                                           bool failed,
                                           uint64_t totalNs) noexcept
{
  static_cast<void>(AccumulateFlightPerformanceAggregate(
      FlightComponent::DATABASE_PERFORMANCE,
      static_cast<uint16_t>(FlightDatabasePerformanceReason::QUERY_SUMMARY), databaseFamily,
      callerIdentity, queryFamily,
      {1, totalWallNs, totalCpuNs, prepareNs, executeNs, materializeNs, finalizeNs,
       failed ? 1ULL : 0ULL},
      totalNs));
}

inline void RecordDatabaseQueryDetails(uint64_t databaseFamily,
                                       uint64_t callerIdentity,
                                       uint64_t queryFamily,
                                       uint64_t rows,
                                       uint64_t fields,
                                       uint64_t rowNavigationCalls,
                                       uint64_t resultReleaseCount,
                                       uint64_t releasedRows,
                                       uint64_t releasedFields,
                                       uint64_t maxCursor) noexcept
{
  static_cast<void>(AccumulateFlightPerformanceAggregate(
      FlightComponent::DATABASE_PERFORMANCE,
      static_cast<uint16_t>(FlightDatabasePerformanceReason::QUERY_DETAIL_SUMMARY),
      databaseFamily, callerIdentity, queryFamily,
      {1, rows, fields, rowNavigationCalls, resultReleaseCount, releasedRows, releasedFields,
       maxCursor}, 0));
}

inline void RecordDatabaseResultLifetime(uint64_t databaseFamily,
                                         uint64_t callerIdentity,
                                         uint64_t queryFamily,
                                         uint64_t releases,
                                         uint64_t releasedRows,
                                         uint64_t releasedColumns,
                                         uint64_t rowNavigationCalls,
                                         uint64_t cursorPosition) noexcept
{
  static_cast<void>(AccumulateFlightPerformanceAggregate(
      FlightComponent::DATABASE_PERFORMANCE,
      static_cast<uint16_t>(FlightDatabasePerformanceReason::RESULT_LIFETIME_SUMMARY),
      databaseFamily, callerIdentity, queryFamily,
      {releases, releasedRows, releasedColumns, rowNavigationCalls, cursorPosition, 0, 0, 0},
      0));
}

inline void RecordSqliteStatementCounters(uint64_t databaseFamily,
                                          uint64_t callerIdentity,
                                          uint64_t queryFamily,
                                          uint64_t vmSteps,
                                          uint64_t fullScanSteps,
                                          uint64_t sortOperations,
                                          uint64_t automaticIndexOperations,
                                          uint64_t reprepareCount,
                                          uint64_t statementMemoryBytes) noexcept
{
  static_cast<void>(AccumulateFlightPerformanceAggregate(
      FlightComponent::DATABASE_PERFORMANCE,
      static_cast<uint16_t>(FlightDatabasePerformanceReason::SQLITE_COUNTER_SUMMARY),
      databaseFamily, callerIdentity, queryFamily,
      {1, vmSteps, fullScanSteps, sortOperations, automaticIndexOperations, reprepareCount,
       statementMemoryBytes, 0}, statementMemoryBytes));
}

class DatabasePerformanceSpan
{
public:
  DatabasePerformanceSpan(DatabasePerformanceOperation operation,
                          std::string_view databaseFamily,
                          uint64_t callerIdentity = 0) noexcept
    : m_active(DatabasePerformanceEnabled()), m_operation(operation),
      m_databaseFamily(m_active ? PerformanceTokenFingerprint(databaseFamily) : 0),
      m_callerIdentity(callerIdentity),
      m_start(m_active ? FlightRecorderMonotonicNowNs() : 0),
      m_cpuStart(m_active ? CpuNs() : 0)
  {
  }

  void SetFailed() noexcept { m_failed = true; }

  ~DatabasePerformanceSpan()
  {
    if (!m_active)
      return;
    const uint64_t end = FlightRecorderMonotonicNowNs();
    const uint64_t cpuEnd = CpuNs();
    RecordDatabasePerformanceOperation(
        m_operation, m_databaseFamily, m_callerIdentity, end >= m_start ? end - m_start : 0,
        cpuEnd >= m_cpuStart ? cpuEnd - m_cpuStart : 0, m_failed);
  }

private:
  bool m_active{};
  DatabasePerformanceOperation m_operation;
  uint64_t m_databaseFamily{};
  uint64_t m_callerIdentity{};
  uint64_t m_start{};
  uint64_t m_cpuStart{};
  bool m_failed{};
};

inline void RecordMemoryPerformance(FlightMemoryPerformanceReason reason,
                                   uint64_t key0,
                                   uint64_t key1,
                                   uint64_t key2,
                                   const std::array<uint64_t, 8>& values,
                                   uint64_t maximum = 0) noexcept
{
  if (!MemoryPerformanceEnabled())
    return;
  static_cast<void>(AccumulateFlightPerformanceAggregate(
      FlightComponent::MEMORY_PERFORMANCE, static_cast<uint16_t>(reason), key0, key1, key2,
      values, maximum));
}

// Timed memory-profile work uses an inclusive span for the exact named operation. Nested
// CFileItem/GUIListItem spans are deliberately separate; reports must not sum their durations.
class MemoryPerformanceSpan
{
public:
  MemoryPerformanceSpan(FlightMemoryPerformanceReason reason,
                        uint64_t key0,
                        uint64_t key1 = 0,
                        uint64_t key2 = 0) noexcept
    : m_active(MemoryPerformanceEnabled()), m_reason(reason), m_key0(key0), m_key1(key1),
      m_key2(key2), m_start(m_active ? FlightRecorderMonotonicNowNs() : 0),
      m_cpuStart(m_active ? CpuNs() : 0)
  {
  }

  bool Enabled() const noexcept { return m_active; }

  void SetAmount(uint64_t amount) noexcept { m_amount = amount; }

  ~MemoryPerformanceSpan()
  {
    if (!m_active)
      return;
    const uint64_t end = FlightRecorderMonotonicNowNs();
    const uint64_t cpuEnd = CpuNs();
    const uint64_t wallNs = end >= m_start ? end - m_start : 0;
    RecordMemoryPerformance(m_reason, m_key0, m_key1, m_key2,
                            {1, wallNs, cpuEnd >= m_cpuStart ? cpuEnd - m_cpuStart : 0,
                             m_amount, 0, 0, 0, 0},
                            m_amount);
  }

private:
  bool m_active{};
  FlightMemoryPerformanceReason m_reason;
  uint64_t m_key0{};
  uint64_t m_key1{};
  uint64_t m_key2{};
  uint64_t m_start{};
  uint64_t m_cpuStart{};
  uint64_t m_amount{};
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
