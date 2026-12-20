/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "GpuTelemetryStore.h"
#include "ResourceTelemetry.h"

#include <array>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>

#if defined(TARGET_LINUX)
#include "GpuTelemetryLinux.h"
#endif

namespace KODI::UTILS
{

enum class GpuTelemetryDemandSource : uint8_t
{
  SYSTEM,
  MORE,
  PLAYBACK,
};

/*! Small deterministic demand window shared by GUI information consumers. */
class GpuTelemetryDemandState
{
public:
  using Clock = std::chrono::steady_clock;

  explicit GpuTelemetryDemandState(Clock::duration lifetime = std::chrono::seconds(4))
    : m_lifetime(lifetime)
  {
  }

  void Touch(GpuTelemetryDemandSource source, Clock::time_point now);
  void Clear(GpuTelemetryDemandSource source) noexcept;
  [[nodiscard]] bool IsDemanded(Clock::time_point now) const noexcept;
  [[nodiscard]] std::optional<Clock::time_point> NextExpiry(Clock::time_point now) const noexcept;

private:
  std::array<std::optional<Clock::time_point>, 2> m_deadlines;
  bool m_playbackDemand{};
  Clock::duration m_lifetime;
};

/*! Single bounded sampler worker; producers only renew demand and read the snapshot store. */
class GpuTelemetrySamplingService
{
public:
  using Collector =
      std::function<std::optional<GpuTelemetrySnapshot>(const GpuTelemetryDeviceAuthority&)>;

  static constexpr auto SAMPLE_INTERVAL = std::chrono::seconds(1);

  static GpuTelemetrySamplingService& GetInstance();

  explicit GpuTelemetrySamplingService(GpuTelemetryStore& store = GpuTelemetryStore::GetInstance(),
                                       Collector collector = {});
  ~GpuTelemetrySamplingService();
  GpuTelemetrySamplingService(const GpuTelemetrySamplingService&) = delete;
  GpuTelemetrySamplingService& operator=(const GpuTelemetrySamplingService&) = delete;

  void TouchDemand(GpuTelemetryDemandSource source);
  [[nodiscard]] std::optional<uint64_t> StartPlaybackSession();
  void SetPlaybackActivity(ResourcePlaybackActivity activity) noexcept;
  void SetPlaybackBuffering(bool buffering) noexcept;
  void StopPlaybackSession() noexcept;
  [[nodiscard]] std::optional<ResourcePlaybackSession> GetPlaybackSession() const;
  void SetMonitoringEnabled(bool enabled) noexcept;
  [[nodiscard]] bool IsMonitoringEnabled() const noexcept;
  void PublishGuiFrameRate(double framesPerSecond,
                           std::chrono::steady_clock::duration representedDuration) noexcept;
  // A captured interval token binds feedback to the same active monitoring period.
  [[nodiscard]] uint64_t CaptureVideoPresentationObservation() const noexcept;
  void ObservePresentedVideo(uint64_t interval,
                             const VideoPictureIdentity& picture,
                             uint64_t presentedNs) noexcept;
  void PublishLegacyGpuTemperature(double celsius,
                                   std::chrono::steady_clock::time_point sampledAt) noexcept;
  void SetGpuTemperatureCommandConfigured(bool configured) noexcept;
  void Shutdown() noexcept;

private:
  void Run() noexcept;
  void ResetSessionStatisticsLocked(uint64_t sessionIdentity) noexcept;
  void ResetGpuStatisticsLocked() noexcept;
  void CloseActiveMonitoringIntervalLocked(ResourcePlaybackSession::Clock::time_point now) noexcept;
  void PublishResourceStatisticsLocked(ResourcePlaybackSession::Clock::time_point now) noexcept;
  [[nodiscard]] std::optional<GpuTelemetrySnapshot> CollectPlatform(
      const GpuTelemetryDeviceAuthority& authority);

  GpuTelemetryStore& m_store;
  Collector m_collector;
#if defined(TARGET_LINUX)
  std::unique_ptr<LinuxGpuTelemetryProvider> m_platformProvider;
#endif
  mutable std::mutex m_mutex;
  std::condition_variable m_condition;
  GpuTelemetryDemandState m_demand;
  std::optional<ResourcePlaybackSession> m_playbackSession;
  uint64_t m_nextPlaybackSessionIdentity{};
  uint64_t m_playbackActivityGeneration{};
  uint64_t m_monitoringGeneration{};
  uint64_t m_statisticsSessionIdentity{};
  bool m_monitoringEnabled{true};
  std::optional<ResourcePlaybackSession::Clock::time_point> m_activeMonitoringSince;
  ResourcePlaybackSession::Clock::duration m_accumulatedMonitoringDuration{};
  ResourcePlaybackSession::Clock::duration m_samplingExecutionDuration{};
  bool m_hasSamplingObservation{};
  uint64_t m_samplingSampleCount{};
  long double m_averageSamplingDurationMilliseconds{};
  ResourcePlaybackSession::Clock::duration m_maxSamplingExecutionDuration{};
  struct FrameRateObservation
  {
    double value{};
    ResourcePlaybackSession::Clock::time_point sampledAt{};
    ResourcePlaybackSession::Clock::duration representedDuration{};
    uint64_t generation{};
  };
  std::optional<FrameRateObservation> m_frameRateObservation;
  uint64_t m_frameRateGeneration{};
  uint64_t m_lastFrameRateGeneration{};
  uint64_t m_lastCpuUsageGeneration{};
  std::optional<double> m_legacyGpuTemperatureCelsius;
  ResourcePlaybackSession::Clock::time_point m_legacyGpuTemperatureAt{};
  uint64_t m_legacyGpuTemperatureGeneration{};
  uint64_t m_lastLegacyTemperatureGeneration{};
  ResourcePlaybackSession::Clock::time_point m_nextCpuTemperatureSampleAt{};
  std::optional<KODI::RENDERING::GraphicsPhysicalDeviceIdentity> m_statisticsPhysicalDevice;
  std::optional<GpuTelemetryDeviceAuthority> m_statisticsGpuAuthority;
  std::optional<ResourcePlaybackSession::Clock::time_point> m_lastKodiGraphicsSampleAt;
  std::optional<ResourcePlaybackSession::Clock::time_point> m_lastKodiVideoSampleAt;
  std::optional<bool> m_gpuTemperatureCommandConfigured;
  ResourceGpuTemperatureSource m_gpuTemperatureStatisticsSource{
      ResourceGpuTemperatureSource::UNAVAILABLE};
  std::optional<GpuUtilisationSemantics> m_gpuUtilisationSemantics;
  std::optional<uint64_t> m_gpuUtilisationCoverageIdentity;

  uint64_t m_videoObservationInterval{};
  PresentedVideoRate m_presentedVideoRate;
  TelemetryStatisticsAccumulator<double> m_guiFrameRateStatistics;
  TelemetryStatisticsAccumulator<double> m_memoryUtilisationStatistics;
  TelemetryStatisticsAccumulator<double> m_cpuUtilisationStatistics;
  TelemetryStatisticsAccumulator<double> m_cpuTemperatureStatistics;
  TelemetryStatisticsAccumulator<double> m_gpuUtilisationStatistics;
  TelemetryStatisticsAccumulator<double> m_gpuMemoryUtilisationStatistics;
  TelemetryStatisticsAccumulator<double> m_gpuTemperatureStatistics;
  TelemetryStatisticsAccumulator<double> m_gpuPowerStatistics;
  TelemetryStatisticsAccumulator<double> m_kodiGraphicsStatistics;
  TelemetryStatisticsAccumulator<double> m_kodiVideoStatistics;
  TelemetryStatisticsAccumulator<uint64_t> m_graphicsClockStatistics;
  TelemetryStatisticsAccumulator<uint64_t> m_memoryClockStatistics;
  std::thread m_worker;
  bool m_shutdown{};
};

} // namespace KODI::UTILS
