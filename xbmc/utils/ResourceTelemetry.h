/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "GpuTelemetry.h"
#include "TelemetryStatistics.h"

#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>

namespace KODI::UTILS
{

enum class ResourcePlaybackActivity : uint8_t
{
  STOPPED,
  PLAYING,
  PAUSED,
  BUFFERING,
};

enum class ResourceGpuTemperatureSource : uint8_t
{
  UNAVAILABLE,
  NATIVE,
  LEGACY,
};

struct ResourcePlaybackSession
{
  using Clock = std::chrono::steady_clock;
  uint64_t identity{};
  Clock::time_point startedAt{};
  std::optional<Clock::time_point> stoppedAt;
  ResourcePlaybackActivity activity{ResourcePlaybackActivity::STOPPED};

  [[nodiscard]] bool IsActive() const noexcept { return !stoppedAt.has_value(); }
  [[nodiscard]] bool IsAccumulating() const noexcept
  {
    return IsActive() && activity == ResourcePlaybackActivity::PLAYING;
  }
};

struct ResourceTelemetrySnapshot
{
  using Clock = std::chrono::steady_clock;
  uint64_t publicationGeneration{};
  Clock::time_point sampledAt{};
  std::optional<ResourcePlaybackSession> playbackSession;
  std::chrono::steady_clock::duration monitoringDuration{};
  std::chrono::steady_clock::duration samplingExecutionDuration{};
  bool hasSamplingObservation{};
  bool monitoringEnabled{true};
  std::optional<GpuTelemetryDeviceAuthority> gpuAuthority;
  GpuUtilisationSemantics gpuUtilisationSemantics{GpuUtilisationSemantics::DEVICE_WIDE};
  std::optional<uint64_t> gpuUtilisationCoverageIdentity;
  ResourceGpuTemperatureSource gpuTemperatureSource{ResourceGpuTemperatureSource::UNAVAILABLE};

  TelemetryStatisticsSnapshot<double> guiFramesPerSecond;
  TelemetryStatisticsSnapshot<double> systemMemoryUtilisationPercent;
  TelemetryStatisticsSnapshot<double> cpuUtilisationPercent;
  TelemetryStatisticsSnapshot<double> cpuTemperatureCelsius;
  TelemetryStatisticsSnapshot<double> gpuUtilisationPercent;
  TelemetryStatisticsSnapshot<double> gpuMemoryUtilisationPercent;
  TelemetryStatisticsSnapshot<double> gpuTemperatureCelsius;
  TelemetryStatisticsSnapshot<double> gpuPowerWatts;
  TelemetryStatisticsSnapshot<double> kodiGraphicsUtilisationPercent;
  TelemetryStatisticsSnapshot<double> kodiVideoUtilisationPercent;
  TelemetryStatisticsSnapshot<uint64_t> graphicsClockHertz;
  TelemetryStatisticsSnapshot<uint64_t> memoryClockHertz;
};

/*! Thread-safe immutable handoff for playback resource statistics. */
class ResourceTelemetryStore
{
public:
  [[nodiscard]] static ResourceTelemetryStore& GetInstance();
  // True when a publication supersedes an observed GUI snapshot. The caller
  // dispatches the existing GUI work notification after the store lock is released.
  bool Publish(ResourceTelemetrySnapshot snapshot);
  // Qualify the exact snapshot read (including absence). A stale observation
  // must not acknowledge a newer publication.
  [[nodiscard]] bool ObserveGuiSnapshot(
      const std::shared_ptr<const ResourceTelemetrySnapshot>& snapshot) const;
  // Acquire the snapshot and establish its observation under one lock. A
  // publication after this acquisition owns the existing GUI work wake.
  [[nodiscard]] std::shared_ptr<const ResourceTelemetrySnapshot> AcquireGuiSnapshot() const;
  [[nodiscard]] std::shared_ptr<const ResourceTelemetrySnapshot> GetSnapshot() const;

private:
  mutable std::mutex m_mutex;
  std::shared_ptr<const ResourceTelemetrySnapshot> m_snapshot;
  uint64_t m_publicationGeneration{};
  mutable bool m_guiSnapshotObserved{};
};

} // namespace KODI::UTILS
