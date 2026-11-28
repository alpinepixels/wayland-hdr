/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include <chrono>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>

#include "utils/FlightRecorder.h"

enum class ApplicationWakeReason : std::uint16_t
{
  UNSPECIFIED = 0,
  APP_INPUT = 1,
  GUI_STATE = 2,
  MESSAGE = 3,
  WAYLAND_INPUT = 4,
  FRAME_CALLBACK = 5,
  CALLBACK_INVALIDATED = 6,
  OUTPUT_ENVIRONMENT = 7,
  CLOSE = 8,
  PRESENTATION_FEEDBACK = 9,
  VIDEO_ADMISSION = 10,
  VIDEO_QUEUE_REPLENISHMENT = 11,
};

/**
 * Cross-thread work notification, not rendering or presentation permission.
 *
 * The application owner must first establish that all of its immediate work is
 * quiescent before using a wait. Taking a snapshot *before* that check and
 * testing the sequence under the same mutex as Notify prevents a missed wake.
 * The signal itself defines no pacing policy; callers choose whether and how
 * long to wait after checking their own authoritative work gates.
 */
class CApplicationWakeSignal
{
public:
  using Generation = std::uint64_t;

  struct WaitResult
  {
    bool notified{};
    bool closedAtReturn{};
    Generation generationAtReturn{};
  };

  // Process-local diagnostic identity only. It does not confer ownership and is not persisted
  // as a cross-process identity; generation and source remain the correlation authority.
  [[nodiscard]] std::uint64_t DiagnosticInstanceIdentity() const noexcept
  {
    return m_diagnosticInstanceIdentity;
  }

  Generation Snapshot(Generation* guiWork = nullptr) const
  {
    std::lock_guard lock(m_mutex);
    if (guiWork)
      *guiWork = m_guiWorkGeneration;
    return m_generation;
  }

  // A pure presentation wake does not invalidate a bounded GUI maintenance interval.
  // Unknown reasons are conservatively treated as GUI work. This does not change waiting.
  Generation SnapshotGuiWork() const
  {
    std::lock_guard lock(m_mutex);
    return m_guiWorkGeneration;
  }

  void Notify(ApplicationWakeReason reason = ApplicationWakeReason::UNSPECIFIED,
              std::uint64_t relatedIdentity = 0)
  {
    Generation before;
    Generation after;
    {
      std::lock_guard lock(m_mutex);
      if (m_closed)
        return;
      before = m_generation;
      ++m_generation;
      after = m_generation;
      if (reason != ApplicationWakeReason::VIDEO_QUEUE_REPLENISHMENT)
        m_lastImmediateGeneration = after;
      if (reason != ApplicationWakeReason::FRAME_CALLBACK &&
          reason != ApplicationWakeReason::PRESENTATION_FEEDBACK &&
          reason != ApplicationWakeReason::VIDEO_ADMISSION &&
          reason != ApplicationWakeReason::VIDEO_QUEUE_REPLENISHMENT)
        m_guiWorkGeneration = after;
    }
    const auto issuedNs = KODI::UTILS::FlightRecorderIsEnabled()
                              ? KODI::UTILS::FlightRecorderMonotonicNowNs()
                              : 0;
    m_changed.notify_all();
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::GUI_APPLICATION, KODI::UTILS::FlightEvent::STATE,
        static_cast<uint16_t>(reason),
        static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::OWNER_WAKE_NOTIFICATION),
        {before, after, relatedIdentity, issuedNs, DiagnosticInstanceIdentity()});
  }

  // A closed application port must never strand a future waiter.
  void Close()
  {
    Generation before;
    Generation after;
    {
      std::lock_guard lock(m_mutex);
      if (m_closed)
        return;
      m_closed = true;
      before = m_generation;
      ++m_generation;
      after = m_generation;
      m_guiWorkGeneration = after;
      m_lastImmediateGeneration = after;
    }
    const auto issuedNs = KODI::UTILS::FlightRecorderIsEnabled()
                              ? KODI::UTILS::FlightRecorderMonotonicNowNs()
                              : 0;
    m_changed.notify_all();
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::GUI_APPLICATION, KODI::UTILS::FlightEvent::STATE,
        static_cast<uint16_t>(ApplicationWakeReason::CLOSE),
        static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::OWNER_WAKE_NOTIFICATION),
        {before, after, 0, issuedNs, DiagnosticInstanceIdentity()});
  }

  bool IsClosed() const
  {
    std::lock_guard lock(m_mutex);
    return m_closed;
  }

  void WaitForChange(Generation observed)
  {
    std::unique_lock lock(m_mutex);
    m_changed.wait(lock, [&] { return m_generation != observed; });
  }

  // A bounded wait primitive; its caller owns the deadline and wake policy.
  template<typename Rep, typename Period>
  bool WaitForChangeFor(Generation observed, std::chrono::duration<Rep, Period> limit)
  {
    return WaitForChangeForDetailed(observed, limit).notified;
  }

  // Returns the same predicate result as WaitForChangeFor and snapshots closure while still
  // holding the predicate mutex, so instrumentation can distinguish timeout from close without
  // a second lock or a race with a later Close().
  template<typename Rep, typename Period>
  WaitResult WaitForChangeForDetailed(Generation observed,
                                      std::chrono::duration<Rep, Period> limit)
  {
    std::unique_lock lock(m_mutex);
    const bool notified = m_changed.wait_for(lock, limit, [&] { return m_generation != observed; });
    return {notified, m_closed, m_generation};
  }

  // Only the owner of a qualified presentation-release obligation may use
  // this narrower predicate. The absolute bound cannot be renewed by a
  // replenishment, a spurious wake or contention while acquiring the mutex.
  WaitResult WaitForPresentationReleaseUntil(Generation observed,
                                             std::chrono::steady_clock::time_point deadline)
  {
    std::unique_lock lock(m_mutex);
    const bool notified = m_changed.wait_until(lock, deadline, [&] {
      return m_closed || m_lastImmediateGeneration > observed;
    });
    return {notified, m_closed, m_generation};
  }

private:
  inline static std::atomic<std::uint64_t> s_nextDiagnosticInstanceIdentity{1};
  const std::uint64_t m_diagnosticInstanceIdentity{
      s_nextDiagnosticInstanceIdentity.fetch_add(1, std::memory_order_relaxed)};
  mutable std::mutex m_mutex;
  std::condition_variable m_changed;
  Generation m_generation{0};
  Generation m_guiWorkGeneration{0};
  // Watermark, not a consumed event or another owner. A later replenishment
  // cannot hide an earlier immediate notification from the same snapshot.
  Generation m_lastImmediateGeneration{0};
  bool m_closed{false};
};
