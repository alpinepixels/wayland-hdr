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
#include <ctime>
#include <memory>
#include <optional>

class CGUIListItem;

namespace KODI::UTILS
{
struct ResourceTelemetrySnapshot;
}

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
  // An early service opportunity, never an independent wake deadline.
  std::optional<Clock::time_point> opportunisticRefreshStart;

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
      bool observeCompleteInformationDependencies = false,
      bool permitCompleteInformationDependencies = true)
    : m_previous(m_current),
      m_nextAnimationDeadline(nextAnimationDeadline),
      m_informationCandidate(observeCompleteInformationDependencies)
  {
    // Candidate collection and permission to retire maintenance are independent.
    // An attribution-only scope still collects every dependency witness, but
    // cannot certify the traversal for extended sleep.
    m_observation.informationDependenciesComplete =
        observeCompleteInformationDependencies && permitCompleteInformationDependencies;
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

  class PublishedStaticRowScope
  {
  public:
    explicit PublishedStaticRowScope(const CGUIListItem* row,
                                     const CGUIListItem* directoryRow = nullptr)
      : m_previous(m_row), m_previousDirectory(m_directoryRow)
    {
      m_row = row;
      m_directoryRow = directoryRow;
    }
    ~PublishedStaticRowScope()
    {
      m_row = m_previous;
      m_directoryRow = m_previousDirectory;
    }
    PublishedStaticRowScope(const PublishedStaticRowScope&) = delete;
    PublishedStaticRowScope& operator=(const PublishedStaticRowScope&) = delete;
  private:
    const CGUIListItem* const m_previous;
    const CGUIListItem* const m_previousDirectory;
    inline static thread_local const CGUIListItem* m_row{nullptr};
    inline static thread_local const CGUIListItem* m_directoryRow{nullptr};
    friend class GUIProcessingObservationScope;
  };

  static bool ObservesPublishedStaticRow(const CGUIListItem* row) noexcept
  {
    return IsInformationCandidate() && row && PublishedStaticRowScope::m_row == row;
  }

  static bool ObservesPublishedDirectoryRow(const CGUIListItem* row) noexcept
  {
    return IsInformationCandidate() && row && PublishedStaticRowScope::m_directoryRow == row;
  }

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

  // The latest deadline is mandatory. The earlier bound is consulted only
  // when the ordinary owner is already dispatching GUI work.
  static void ObserveOpportunisticRefresh(GUIProcessingObservation::Clock::time_point earliest,
                                          GUIProcessingObservation::Clock::time_point latest)
  {
    ObserveDeadline(latest);
    if (m_current && !m_read && earliest < latest)
    {
      auto& start = m_current->m_observation.opportunisticRefreshStart;
      if (!start || earliest < *start)
        start = earliest;
    }
  }

  static void ObserveNextWallClockSecond()
  {
    const auto steady = GUIProcessingObservation::Clock::now();
    const auto wall = std::chrono::system_clock::now();
    const auto next = std::chrono::floor<std::chrono::seconds>(wall) + std::chrono::seconds(1);
    ObserveDeadline(steady + std::chrono::duration_cast<GUIProcessingObservation::Clock::duration>(
                                 next - wall));
  }

  static void ObserveNextWallClockMinute()
  {
    const auto steady = GUIProcessingObservation::Clock::now();
    const auto wall = std::chrono::system_clock::now();
    const auto next = std::chrono::floor<std::chrono::minutes>(wall) + std::chrono::minutes(1);
    ObserveDeadline(steady + std::chrono::duration_cast<GUIProcessingObservation::Clock::duration>(
                                 next - wall));
  }

  static void ObserveNextLocalMidnight()
  {
    const auto steady = GUIProcessingObservation::Clock::now();
    const auto wall = std::chrono::system_clock::now();
    const std::time_t wallTime = std::chrono::system_clock::to_time_t(wall);
    std::tm local{};
#if defined(TARGET_WINDOWS)
    localtime_s(&local, &wallTime);
#else
    localtime_r(&wallTime, &local);
#endif
    local.tm_mday += 1;
    local.tm_hour = 0;
    local.tm_min = 0;
    local.tm_sec = 0;
    const auto next = std::chrono::system_clock::from_time_t(std::mktime(&local));
    ObserveDeadline(steady + std::chrono::duration_cast<GUIProcessingObservation::Clock::duration>(
                                 next - wall));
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

  // Resource rows consume one immutable, atomically observed publication per
  // traversal, including an absent snapshot. A nested or later traversal takes
  // its own observation, even if the application frame time has not advanced.
  template<typename Acquire>
  static std::shared_ptr<const KODI::UTILS::ResourceTelemetrySnapshot>
  ResourceSnapshotForTraversal(Acquire acquire)
  {
    if (!IsInformationCandidate())
      return {};
    auto& snapshot = m_current->m_resourceSnapshot;
    if (!snapshot.has_value())
      snapshot = acquire();
    return *snapshot;
  }

  static bool HasResourceSnapshotObservation() noexcept
  {
    return IsInformationCandidate() && m_current->m_resourceSnapshot.has_value();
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
  std::optional<std::shared_ptr<const KODI::UTILS::ResourceTelemetrySnapshot>> m_resourceSnapshot;
};
} // namespace KODI::GUILIB
