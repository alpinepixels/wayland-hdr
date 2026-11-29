/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "utils/Stopwatch.h"

#include <chrono>
#include <optional>

namespace KODI::GUILIB
{
// Positive observations from one processing traversal, not a complete scheduling
// qualification. Absence of an observation must never authorize extended sleep.
struct GUIProcessingObservation
{
  using Clock = std::chrono::steady_clock;
  std::optional<Clock::time_point> earliestDeadline;
  bool requiresCadence{false};
  bool skippedOrNestedTraversal{false};
};

// Collect from the controls actually processed, including materialised list items.
// A nested traversal has its own observations and invalidates the outer traversal
// as a scheduling witness. No control retains a pointer to a collector.
class GUIProcessingObservationScope
{
public:
  GUIProcessingObservationScope() : m_previous(m_current)
  {
    if (m_previous)
    {
      m_previous->m_observation.skippedOrNestedTraversal = true;
      m_observation.skippedOrNestedTraversal = true;
    }
    m_current = this;
  }

  ~GUIProcessingObservationScope() { m_current = m_previous; }
  GUIProcessingObservationScope(const GUIProcessingObservationScope&) = delete;
  GUIProcessingObservationScope& operator=(const GUIProcessingObservationScope&) = delete;

  GUIProcessingObservation GetObservation() const { return m_observation; }

  static void ObserveDeadline(GUIProcessingObservation::Clock::time_point deadline)
  {
    if (m_current)
    {
      auto& earliest = m_current->m_observation.earliestDeadline;
      if (!earliest || deadline < *earliest)
        earliest = deadline;
    }
  }

  static void ObserveTimer(const CStopWatch& timer, std::chrono::milliseconds delay)
  {
    if (m_current)
    {
      if (const auto deadline = timer.GetRunningDeadline(delay))
        ObserveDeadline(*deadline);
    }
  }

  // A dirty transition discovered by the active traversal is already being
  // serviced. It must not manufacture a second owner notification.
  static bool IsCollecting() noexcept { return m_current != nullptr; }

  static void ObserveCadence()
  {
    if (m_current)
      m_current->m_observation.requiresCadence = true;
  }

  static void ObserveSkippedTraversal()
  {
    if (m_current)
      m_current->m_observation.skippedOrNestedTraversal = true;
  }

private:
  inline static thread_local GUIProcessingObservationScope* m_current{nullptr};
  GUIProcessingObservationScope* const m_previous;
  GUIProcessingObservation m_observation;
};
} // namespace KODI::GUILIB
