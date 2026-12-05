/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "jobs/Job.h"
#include "jobs/JobQueue.h"
#include "utils/FlightOwnerCausality.h"

#include <array>
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>

// Keeps playback-state persistence off the interactive player callback queue. A fixed set of
// FIFO lanes bounds worker and queued work while preserving order for the same tracking path.
class CPlaybackStatePersistence
{
public:
  void Submit(const std::string& trackingPath, std::function<bool()> work)
  {
    Lane& lane{m_lanes[std::hash<std::string>{}(trackingPath) % m_lanes.size()]};
    std::unique_lock submissionLock(lane.submissionMutex);
    const bool trace{KODI::UTILS::CAUSAL::ApplicationLatencyEnabled()};
    const uint64_t identity{trace ? KODI::UTILS::NextFlightDiagnosticIdentity() : 0};
    if (trace)
      KODI::UTILS::CAUSAL::RecordPlaybackPersistence(
          identity, 1, KODI::UTILS::FlightEvent::ADMIT, 1, 0, 0);
    auto execute = [work = std::make_shared<std::function<bool()>>(std::move(work)), trace,
                    identity]() {
      const uint64_t startedNs{trace ? KODI::UTILS::FlightRecorderMonotonicNowNs() : 0};
      const uint64_t startedCpuNs{trace ? KODI::UTILS::CAUSAL::CpuNs() : 0};
      if (trace)
        KODI::UTILS::CAUSAL::RecordPlaybackPersistence(
            identity, 2, KODI::UTILS::FlightEvent::SPAN_BEGIN, 0, startedNs, startedCpuNs);
      const bool persisted{(*work)()};
      if (trace)
      {
        KODI::UTILS::CAUSAL::RecordPlaybackPersistence(
            identity, 2, KODI::UTILS::FlightEvent::SPAN_END, persisted, startedNs,
            startedCpuNs);
        KODI::UTILS::CAUSAL::RecordPlaybackPersistence(
            identity, 3, KODI::UTILS::FlightEvent::COMPLETE, persisted, startedNs,
            startedCpuNs);
      }
      return persisted;
    };

    // Backpressure is confined to this persistence lane. It prevents an unbounded queue and
    // preserves same-path ordering if a caller arrives while the lane is at capacity.
    if (lane.outstanding.load(std::memory_order_acquire) >= MAX_OUTSTANDING_PER_LANE)
    {
      lane.jobs.WaitForCompletion();
      execute();
      return;
    }

    lane.outstanding.fetch_add(1, std::memory_order_acq_rel);
    const bool queued{lane.jobs.AddJob(new CLambdaJob([&lane, execute] {
      struct Completion
      {
        std::atomic_size_t& outstanding;
        ~Completion() { outstanding.fetch_sub(1, std::memory_order_acq_rel); }
      } completion{lane.outstanding};
      execute();
    }))};

    // A stopped job manager rejects the job. Preserve the old synchronous persistence contract
    // instead of silently losing final playback state.
    if (!queued)
    {
      lane.outstanding.fetch_sub(1, std::memory_order_acq_rel);
      execute();
    }
  }

  void Drain()
  {
    for (Lane& lane : m_lanes)
      lane.jobs.WaitForCompletion();
  }

private:
  struct Lane
  {
    Lane() : jobs(false, 1, CJob::PRIORITY_NORMAL) {}

    std::mutex submissionMutex;
    std::atomic_size_t outstanding{0};
    CJobQueue jobs;
  };

  static constexpr size_t MAX_OUTSTANDING_PER_LANE{8};
  std::array<Lane, 4> m_lanes;
};
