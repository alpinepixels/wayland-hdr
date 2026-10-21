/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>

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

  Generation Snapshot() const
  {
    std::lock_guard lock(m_mutex);
    return m_generation;
  }

  void Notify()
  {
    {
      std::lock_guard lock(m_mutex);
      if (m_closed)
        return;
      ++m_generation;
    }
    m_changed.notify_all();
  }

  // A closed application port must never strand a future waiter.
  void Close()
  {
    {
      std::lock_guard lock(m_mutex);
      if (m_closed)
        return;
      m_closed = true;
      ++m_generation;
    }
    m_changed.notify_all();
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
    std::unique_lock lock(m_mutex);
    return m_changed.wait_for(lock, limit, [&] { return m_generation != observed; });
  }

private:
  mutable std::mutex m_mutex;
  std::condition_variable m_changed;
  Generation m_generation{0};
  bool m_closed{false};
};
