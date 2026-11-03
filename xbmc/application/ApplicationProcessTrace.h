/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "utils/FlightRecorder.h"
#include "utils/log.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <string_view>
#include <thread>

namespace KODI::APPLICATION
{
// IDs are diagnostic call-site identities, not scheduler or ownership state.
enum class ProcessOperation : uint64_t
{
  WINDOW_MANAGER_THREAD_MESSAGES = 1,
  MESSENGER_WINDOW_MESSAGES = 2,
  SCRIPT_INVOCATION_PROCESS = 3,
  MESSENGER_MESSAGES = 4,
  SKIN_PENDING_RELOAD = 5,
  PROCESS_SLOW = 6,
  MESSENGER_APP_MESSAGE = 7,
  MESSENGER_WINDOW_MESSAGE = 8,
  PYTHON_INVOKER_STOP = 9,
  SCRIPT_INVOCATION_STOP = 10,
  SERVICE_ADDON_STOP = 11,
  SCRIPT_PROCESS_CONTEXT_HANDOFF = 12,
  FRAME_MOVE_GUARD_REACQUIRE = 13,
  SERVICE_ADDON_STOP_ALL = 14,
  SERVICE_ADDON_STOP_ONE = 15,
  COUNT = 16,
};

inline thread_local uint64_t g_applicationProcessSpanIdentity{};

class ApplicationProcessIdentityScope
{
public:
  explicit ApplicationProcessIdentityScope(uint64_t identity) noexcept
    : m_previous(g_applicationProcessSpanIdentity)
  {
    g_applicationProcessSpanIdentity = identity;
  }
  ~ApplicationProcessIdentityScope() { g_applicationProcessSpanIdentity = m_previous; }
  ApplicationProcessIdentityScope(const ApplicationProcessIdentityScope&) = delete;
  ApplicationProcessIdentityScope& operator=(const ApplicationProcessIdentityScope&) = delete;

private:
  uint64_t m_previous;
};

class ApplicationProcessTrace
{
public:
  ApplicationProcessTrace(ProcessOperation operation,
                          uint64_t relatedIdentity = 0,
                          uint64_t detail = 0,
                          std::string_view subject = {}) noexcept
    : m_operation(operation),
      m_parentIdentity(g_applicationProcessSpanIdentity),
      m_relatedIdentity(relatedIdentity),
      m_subject(subject),
      m_start(std::chrono::steady_clock::now()),
      m_span(KODI::UTILS::FlightGuiPathReason::APPLICATION_PROCESS_OPERATION,
             {static_cast<uint64_t>(operation), m_parentIdentity,
              std::hash<std::thread::id>{}(std::this_thread::get_id()), relatedIdentity, detail,
              std::hash<std::string_view>{}(subject), 0, 0, 0})
  {
  }

  ~ApplicationProcessTrace()
  {
    const auto elapsed = std::chrono::steady_clock::now() - m_start;
    const auto elapsedNs = std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count();
    constexpr int64_t debugThresholdNs = 50'000'000;
    constexpr int64_t warningThresholdNs = 1'000'000'000;
    if (elapsedNs < debugThresholdNs || !MayLog(m_operation))
      return;

    const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count();
    const auto threadIdentity = std::hash<std::thread::id>{}(std::this_thread::get_id());
    if (elapsedNs >= warningThresholdNs)
      CLog::Log(LOGWARNING,
                "Application owner operation {} took {} ms (trace={}, parent={}, related={}, "
                "thread={}, subject='{}')",
                Name(m_operation), elapsedMs, m_span.Identity(), m_parentIdentity,
                m_relatedIdentity, threadIdentity, m_subject);
    else
      CLog::Log(LOGDEBUG,
                "Application owner operation {} took {} ms (trace={}, parent={}, related={}, "
                "thread={}, subject='{}')",
                Name(m_operation), elapsedMs, m_span.Identity(), m_parentIdentity,
                m_relatedIdentity, threadIdentity, m_subject);
  }

  ApplicationProcessTrace(const ApplicationProcessTrace&) = delete;
  ApplicationProcessTrace& operator=(const ApplicationProcessTrace&) = delete;

  void SetResult(uint16_t result) noexcept { m_span.SetResult(result); }
  [[nodiscard]] uint64_t Identity() const noexcept { return m_span.Identity(); }

private:
  static const char* Name(ProcessOperation operation) noexcept
  {
    switch (operation)
    {
      case ProcessOperation::WINDOW_MANAGER_THREAD_MESSAGES:
        return "window-manager-messages";
      case ProcessOperation::MESSENGER_WINDOW_MESSAGES:
        return "messenger-window-messages";
      case ProcessOperation::SCRIPT_INVOCATION_PROCESS:
        return "script-invocation-process";
      case ProcessOperation::MESSENGER_MESSAGES:
        return "messenger-messages";
      case ProcessOperation::SKIN_PENDING_RELOAD:
        return "skin-pending-reload";
      case ProcessOperation::PROCESS_SLOW:
        return "process-slow";
      case ProcessOperation::MESSENGER_APP_MESSAGE:
        return "application-message";
      case ProcessOperation::MESSENGER_WINDOW_MESSAGE:
        return "window-message";
      case ProcessOperation::PYTHON_INVOKER_STOP:
        return "python-invoker-stop";
      case ProcessOperation::SCRIPT_INVOCATION_STOP:
        return "script-invocation-stop";
      case ProcessOperation::SERVICE_ADDON_STOP:
        return "service-addon-stop";
      case ProcessOperation::SCRIPT_PROCESS_CONTEXT_HANDOFF:
        return "script-process-context-handoff";
      case ProcessOperation::FRAME_MOVE_GUARD_REACQUIRE:
        return "frame-move-guard-reacquire";
      case ProcessOperation::SERVICE_ADDON_STOP_ALL:
        return "service-addon-stop-all";
      case ProcessOperation::SERVICE_ADDON_STOP_ONE:
        return "service-addon-stop-one";
      case ProcessOperation::COUNT:
        break;
    }
    return "unknown";
  }

  static bool MayLog(ProcessOperation operation) noexcept
  {
    static std::array<std::atomic<int64_t>, static_cast<std::size_t>(ProcessOperation::COUNT)>
        lastLogNs{};
    const auto index = static_cast<std::size_t>(operation);
    if (index >= lastLogNs.size())
      return true;
    const int64_t nowNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
                              std::chrono::steady_clock::now().time_since_epoch())
                              .count();
    int64_t previous = lastLogNs[index].load(std::memory_order_relaxed);
    while (nowNs - previous >= 1'000'000'000)
    {
      if (lastLogNs[index].compare_exchange_weak(previous, nowNs, std::memory_order_relaxed))
        return true;
    }
    return false;
  }

  ProcessOperation m_operation;
  uint64_t m_parentIdentity;
  uint64_t m_relatedIdentity;
  std::string_view m_subject;
  std::chrono::steady_clock::time_point m_start;
  KODI::UTILS::FlightDiagnosticSpan m_span;
};
} // namespace KODI::APPLICATION
