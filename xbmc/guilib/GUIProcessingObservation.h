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
  std::optional<Clock::time_point> animationDeadline;
  bool requiresUnscheduledCadence{false};
  // Default observations are partial. Only an explicitly qualified traversal
  // can retire the conservative information/visibility refresh deadline.
  bool informationDependenciesComplete{false};

  // Only explicitly timed animation observations can relax traversal cadence.
  // A generic cadence producer or an incomplete observation remains conservative.
  bool HasOnlyScheduledCadence() const noexcept
  {
    return requiresCadence && animationDeadline && !requiresUnscheduledCadence &&
           !skippedOrNestedTraversal;
  }
};

// The dependency witness belongs to one evaluated boolean value. Nested reads
// replay their witnesses into the parent, including short-circuit operands.
struct GUIInformationDependency
{
  bool complete{false};
  std::optional<GUIProcessingObservation::Clock::time_point> deadline;
};

// Collect from the controls actually processed, including materialised list items.
// A nested traversal has its own observations and invalidates the outer traversal
// as a scheduling witness. No control retains a pointer to a collector.
class GUIProcessingObservationScope
{
public:
  explicit GUIProcessingObservationScope(
      std::optional<GUIProcessingObservation::Clock::time_point> nextAnimationDeadline = std::nullopt,
      bool observeCompleteInformationDependencies = false)
    : m_previous(m_current),
      m_nextAnimationDeadline(nextAnimationDeadline),
      m_informationCandidate(observeCompleteInformationDependencies)
  {
    m_observation.informationDependenciesComplete = observeCompleteInformationDependencies;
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

  class InformationReadScope
  {
  public:
    explicit InformationReadScope(bool complete) : m_previous(m_read)
    {
      m_dependency.complete = complete;
      m_read = &m_dependency;
    }
    ~InformationReadScope() { m_read = m_previous; }
    InformationReadScope(const InformationReadScope&) = delete;
    InformationReadScope& operator=(const InformationReadScope&) = delete;
    GUIInformationDependency GetDependency() const { return m_dependency; }

  private:
    GUIInformationDependency* const m_previous;
    GUIInformationDependency m_dependency;
  };

  static void ReplayInformationDependency(const GUIInformationDependency& dependency)
  {
    if (!dependency.complete)
      ObserveUnnotifiedInformation();
    if (dependency.deadline)
      ObserveDeadline(*dependency.deadline);
  }

  static void ObserveDeadline(GUIProcessingObservation::Clock::time_point deadline)
  {
    // Information dependencies are local until their evaluated result is
    // replayed. A Boolean expression may prove its result with another operand.
    if (m_read)
    {
      if (!m_read->deadline || deadline < *m_read->deadline)
        m_read->deadline = deadline;
      return;
    }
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

  // Unknown providers, skin expressions and opaque dialog processing retain a
  // bounded refresh obligation. This is not animation/display cadence.
  static void ObserveUnnotifiedInformation() noexcept
  {
    if (m_read)
    {
      m_read->complete = false;
      return;
    }
    if (m_current)
      m_current->m_observation.informationDependenciesComplete = false;
  }

  // Diagnostics may attribute every blocker of a candidate, not just the first.
  static bool IsInformationCandidate() noexcept
  {
    return m_current && m_current->m_informationCandidate;
  }

  static void ObserveCadence()
  {
    if (m_current)
    {
      m_current->m_observation.requiresCadence = true;
      m_current->m_observation.requiresUnscheduledCadence = true;
    }
  }

  // A scheduled animation is still active GUI work. It can bound control
  // traversal without granting any additional publication or presentation authority.
  static void ObserveAnimation()
  {
    if (!m_current)
      return;
    if (!m_current->m_nextAnimationDeadline)
    {
      ObserveCadence();
      return;
    }
    m_current->m_observation.requiresCadence = true;
    m_current->m_observation.animationDeadline = m_current->m_nextAnimationDeadline;
    ObserveDeadline(*m_current->m_nextAnimationDeadline);
  }

  static void ObserveSkippedTraversal()
  {
    if (m_current)
      m_current->m_observation.skippedOrNestedTraversal = true;
  }

private:
  inline static thread_local GUIProcessingObservationScope* m_current{nullptr};
  inline static thread_local GUIInformationDependency* m_read{nullptr};
  GUIProcessingObservationScope* const m_previous;
  const std::optional<GUIProcessingObservation::Clock::time_point> m_nextAnimationDeadline;
  const bool m_informationCandidate;
  GUIProcessingObservation m_observation;
};
} // namespace KODI::GUILIB
