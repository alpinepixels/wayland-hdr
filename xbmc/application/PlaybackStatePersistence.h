/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "ServiceBroker.h"
#include "jobs/JobManager.h"
#include "utils/FlightOwnerCausality.h"
#include "utils/log.h"

#include <array>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

// Four bounded FIFO lanes own the accepted writes independently of the job manager. A scheduled
// job owns only permission to drain a lane, not the writes themselves. Manager rejection or
// cancellation of a not-yet-started job therefore cannot discard accepted persistence work.
class CPlaybackStatePersistence
{
public:
  ~CPlaybackStatePersistence() { Drain(); }

  // A producer holds this lease from before reading profile settings until its immutable
  // write has been admitted. Closing admission never blocks a late player callback.
  struct ReleaseAdmission
  {
    void operator()(CPlaybackStatePersistence* owner) const { owner->ReleaseProducer(); }
  };
  using Admission = std::unique_ptr<CPlaybackStatePersistence, ReleaseAdmission>;

  struct EndTransition
  {
    bool reopen{true};
    void operator()(CPlaybackStatePersistence* owner) const { owner->FinishTransition(reopen); }
  };
  using ProfileTransition = std::unique_ptr<CPlaybackStatePersistence, EndTransition>;

  [[nodiscard]] Admission TryAdmit()
  {
    std::unique_lock lock(m_admissionMutex);
    if (!m_admissionOpen)
      return Admission{};
    ++m_producers;
    return Admission{this};
  }

  // Must be called without profile, stack or GUI locks held. The transition owns the closed
  // gate until settings/database initialization has finished, not just until the drain returns.
  [[nodiscard]] ProfileTransition CloseAdmissionAndDrain()
  {
    {
      std::unique_lock lock(m_admissionMutex);
      if (m_transitionActive)
        return ProfileTransition{};
      m_transitionActive = true;
      m_admissionOpen = false;
      m_admissionChanged.wait(lock, [this] { return m_producers == 0; });
    }
    ProfileTransition transition{this};
    Drain();
    return transition;
  }

  // All stack aliases share one lane, including paths rewritten by disc selection.
  static std::string LaneKey(const std::string& trackingPath, bool stack)
  {
    return stack ? "stack://" : trackingPath;
  }

  void Submit(const std::string& trackingPath, std::function<bool()> work,
              bool synchronous = false)
  {
    Lane& lane{m_lanes[std::hash<std::string>{}(trackingPath) % m_lanes.size()]};
    std::unique_lock submissionLock(lane.submissionMutex);
    const bool trace{KODI::UTILS::CAUSAL::ApplicationLatencyEnabled()};
    const uint64_t identity{trace ? KODI::UTILS::NextFlightDiagnosticIdentity() : 0};
    if (trace)
      KODI::UTILS::CAUSAL::RecordPlaybackPersistence(
          identity, 1, KODI::UTILS::FlightEvent::ADMIT, 1, 0, 0);
    auto execute = [work = std::move(work), trace, identity]() {
      const uint64_t startedNs{trace ? KODI::UTILS::FlightRecorderMonotonicNowNs() : 0};
      const uint64_t startedCpuNs{trace ? KODI::UTILS::CAUSAL::CpuNs() : 0};
      if (trace)
        KODI::UTILS::CAUSAL::RecordPlaybackPersistence(
            identity, 2, KODI::UTILS::FlightEvent::SPAN_BEGIN, 0, startedNs, startedCpuNs);
      bool persisted{false};
      try
      {
        persisted = work();
      }
      catch (...)
      {
        CLog::Log(LOGERROR, "Playback-state persistence work threw an exception");
      }
      if (trace)
      {
        KODI::UTILS::CAUSAL::RecordPlaybackPersistence(
            identity, 2, KODI::UTILS::FlightEvent::SPAN_END, persisted, startedNs,
            startedCpuNs);
        KODI::UTILS::CAUSAL::RecordPlaybackPersistence(
            identity, 3, KODI::UTILS::FlightEvent::COMPLETE, persisted, startedNs,
            startedCpuNs);
      }
    };

    const auto state{lane.state};
    std::unique_lock lock(state->mutex);
    const bool saturated{state->outstanding >= MAX_OUTSTANDING_PER_LANE};
    if (saturated)
    {
      // Retain the existing bounded same-lane backpressure contract.
      lock.unlock();
      DrainLane(state);
      lock.lock();
    }
    state->pending.emplace_back(std::move(execute));
    ++state->outstanding;
    if (synchronous)
    {
      // The caller must observe completion, but may not bypass earlier accepted writes.
      lock.unlock();
      DrainLane(state);
      return;
    }
    if (state->owner != 0)
      return;

    if (saturated)
    {
      lock.unlock();
      DrainLane(state);
      return;
    }

    const uint64_t owner{Claim(*state)};
    lock.unlock();

    // Never call the manager with the state mutex held: it can destroy the job under its own lock.
    // Rejection destroys the drain job and releases only the exact claim. Run retained writes
    // after AddJob has returned, outside the manager lock, in FIFO order.
    const auto manager{CServiceBroker::GetJobManager()};
    auto job = std::make_unique<DrainJob>(state, owner);
    if (!manager)
    {
      job.reset();
      DrainLane(state);
    }
    else if (manager->AddJob(job.release(), nullptr, CJob::PRIORITY_NORMAL) == 0)
      DrainLane(state);
  }

  void Drain()
  {
    for (Lane& lane : m_lanes)
    {
      std::unique_lock submissionLock(lane.submissionMutex);
      DrainLane(lane.state);
    }
  }

private:
  void ReleaseProducer()
  {
    std::unique_lock lock(m_admissionMutex);
    if (--m_producers == 0)
      m_admissionChanged.notify_all();
  }

  void FinishTransition(bool reopen)
  {
    std::unique_lock lock(m_admissionMutex);
    m_admissionOpen = reopen;
    m_transitionActive = false;
  }

  std::mutex m_admissionMutex;
  std::condition_variable m_admissionChanged;
  size_t m_producers{0};
  bool m_admissionOpen{true};
  bool m_transitionActive{false};

  struct State
  {
    std::mutex mutex;
    std::condition_variable changed;
    std::deque<std::function<void()>> pending;
    size_t outstanding{0};
    uint64_t nextOwner{0};
    uint64_t owner{0};
  };

  struct Lane
  {
    std::mutex submissionMutex;
    std::shared_ptr<State> state{std::make_shared<State>()};
  };

  // Call with state.mutex held. Zero denotes an unowned lane.
  static uint64_t Claim(State& state)
  {
    if (++state.nextOwner == 0)
      ++state.nextOwner;
    state.owner = state.nextOwner;
    return state.owner;
  }

  static void Release(State& state, uint64_t owner)
  {
    std::unique_lock lock(state.mutex);
    if (state.owner == owner)
    {
      state.owner = 0;
      state.changed.notify_all();
    }
  }

  static void ExecuteLane(State& state, uint64_t owner)
  {
    std::unique_lock lock(state.mutex);
    if (state.owner != owner)
      return;
    while (!state.pending.empty())
    {
      auto work{std::move(state.pending.front())};
      state.pending.pop_front();
      lock.unlock();
      work();
      work = {}; // Release captured resources outside the lane state mutex.
      lock.lock();
      --state.outstanding;
    }
    // Atomically release the claim with observing the empty queue. A new submission can claim a
    // successor before this job is destroyed; the destructor may not revoke that successor.
    state.owner = 0;
    state.changed.notify_all();
  }

  class DrainJob final : public CJob
  {
  public:
    DrainJob(std::shared_ptr<State> state, uint64_t owner)
      : m_state(std::move(state)), m_owner(owner)
    {
    }

    ~DrainJob() override { Release(*m_state, m_owner); }
    const char* GetType() const override { return "PlaybackStatePersistence"; }
    bool DoWork() override
    {
      ExecuteLane(*m_state, m_owner);
      return true;
    }

  private:
    std::shared_ptr<State> m_state;
    const uint64_t m_owner;
  };

  // Call with the lane's submission mutex held. A rejected or cancelled queued drain job releases
  // its claim without executing SQL. The draining caller then takes ownership of retained writes.
  static void DrainLane(const std::shared_ptr<State>& state)
  {
    std::unique_lock lock(state->mutex);
    state->changed.wait(lock, [&] { return state->owner == 0; });
    if (state->pending.empty())
      return;
    const uint64_t owner{Claim(*state)};
    lock.unlock();
    ExecuteLane(*state, owner);
  }

  static constexpr size_t MAX_OUTSTANDING_PER_LANE{8};
  std::array<Lane, 4> m_lanes;
};
