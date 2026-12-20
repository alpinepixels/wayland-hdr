/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GpuTelemetryService.h"

#include "ServiceBroker.h"
#include "application/AppInboundProtocol.h"
#include "application/ApplicationComponents.h"
#include "settings/AdvancedSettings.h"
#include "settings/SettingsComponent.h"
#include "utils/CPUInfo.h"
#include "utils/GpuInfo.h"
#include "utils/MemUtils.h"
#include "utils/ResourceTelemetry.h"
#include "utils/Temperature.h"
#include "utils/log.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <limits>

#if defined(TARGET_LINUX)
#include "GpuTelemetryLinux.h"

#include <pthread.h>
#endif

namespace KODI::UTILS
{

void GpuTelemetryDemandState::Touch(GpuTelemetryDemandSource source, Clock::time_point now)
{
  if (source == GpuTelemetryDemandSource::PLAYBACK)
  {
    m_playbackDemand = true;
    return;
  }

  const auto index = static_cast<size_t>(source);
  if (index < m_deadlines.size())
    m_deadlines[index] = now + m_lifetime;
}

void GpuTelemetryDemandState::Clear(GpuTelemetryDemandSource source) noexcept
{
  if (source == GpuTelemetryDemandSource::PLAYBACK)
  {
    m_playbackDemand = false;
    return;
  }

  const auto index = static_cast<size_t>(source);
  if (index < m_deadlines.size())
    m_deadlines[index].reset();
}

bool GpuTelemetryDemandState::IsDemanded(Clock::time_point now) const noexcept
{
  if (m_playbackDemand)
    return true;
  return std::any_of(m_deadlines.begin(), m_deadlines.end(),
                     [now](const auto& deadline) { return deadline && *deadline > now; });
}

std::optional<GpuTelemetryDemandState::Clock::time_point> GpuTelemetryDemandState::NextExpiry(
    Clock::time_point now) const noexcept
{
  std::optional<Clock::time_point> result;
  for (const auto& deadline : m_deadlines)
  {
    if (deadline && *deadline > now && (!result || *deadline < *result))
      result = deadline;
  }
  return result;
}

GpuTelemetrySamplingService& GpuTelemetrySamplingService::GetInstance()
{
  static GpuTelemetrySamplingService service;
  return service;
}

GpuTelemetrySamplingService::GpuTelemetrySamplingService(GpuTelemetryStore& store,
                                                         Collector collector)
  : m_store(store),
    m_collector(std::move(collector))
{
  // Internal qualification switch; absent or unrecognized values leave monitoring enabled.
  if (const char* setting = std::getenv("KODI_RESOURCE_TELEMETRY");
      setting && setting[0] == '0' && setting[1] == '\0')
    m_monitoringEnabled = false;
  if (!m_collector)
    m_collector = [this](const auto& authority) { return CollectPlatform(authority); };
}

GpuTelemetrySamplingService::~GpuTelemetrySamplingService()
{
  Shutdown();
}

void GpuTelemetrySamplingService::TouchDemand(GpuTelemetryDemandSource source)
{
  std::lock_guard lock{m_mutex};
  if (m_shutdown)
    return;

  const auto now = GpuTelemetryDemandState::Clock::now();
  const bool wasDemanded = m_demand.IsDemanded(now);
  m_demand.Touch(source, now);
  if (!m_monitoringEnabled)
    return;
  if (!m_worker.joinable())
  {
    try
    {
      m_worker = std::thread([this] { Run(); });
    }
    catch (...)
    {
      return;
    }
  }
  else if (!wasDemanded)
  {
    m_condition.notify_one();
  }
}

std::optional<uint64_t> GpuTelemetrySamplingService::StartPlaybackSession()
{
  std::lock_guard lock{m_mutex};
  if (m_shutdown)
    return std::nullopt;
  if (m_playbackSession && m_playbackSession->IsActive())
    return m_playbackSession->identity;
  if (m_nextPlaybackSessionIdentity == std::numeric_limits<uint64_t>::max())
    return std::nullopt;

  const auto now = ResourcePlaybackSession::Clock::now();
  ++m_nextPlaybackSessionIdentity;
  m_playbackSession = ResourcePlaybackSession{m_nextPlaybackSessionIdentity, now, std::nullopt,
                                              ResourcePlaybackActivity::PLAYING};
  ResetSessionStatisticsLocked(m_playbackSession->identity);
  if (m_monitoringEnabled)
    m_activeMonitoringSince = now;
  const bool wasDemanded = m_demand.IsDemanded(now);
  m_demand.Touch(GpuTelemetryDemandSource::PLAYBACK, now);
  if (m_monitoringEnabled && !m_worker.joinable())
  {
    try
    {
      m_worker = std::thread([this] { Run(); });
    }
    catch (...)
    {
      m_demand.Clear(GpuTelemetryDemandSource::PLAYBACK);
      return std::nullopt;
    }
  }
  else if (m_monitoringEnabled && !wasDemanded)
  {
    m_condition.notify_one();
  }
  PublishResourceStatisticsLocked(now);
  return m_playbackSession->identity;
}

void GpuTelemetrySamplingService::SetPlaybackActivity(ResourcePlaybackActivity activity) noexcept
{
  if (activity == ResourcePlaybackActivity::STOPPED)
  {
    StopPlaybackSession();
    return;
  }

  std::lock_guard lock{m_mutex};
  if (m_shutdown || !m_playbackSession || !m_playbackSession->IsActive())
    return;

  const auto now = ResourcePlaybackSession::Clock::now();
  const bool wasAccumulating = m_monitoringEnabled && m_playbackSession->IsAccumulating();
  m_playbackSession->activity = activity;
  ++m_playbackActivityGeneration;
  if (wasAccumulating && activity != ResourcePlaybackActivity::PLAYING)
    CloseActiveMonitoringIntervalLocked(now);
  else if (!wasAccumulating && m_monitoringEnabled && activity == ResourcePlaybackActivity::PLAYING)
    m_activeMonitoringSince = now;
  const bool wasDemanded = m_demand.IsDemanded(now);
  if (activity == ResourcePlaybackActivity::PLAYING)
    m_demand.Touch(GpuTelemetryDemandSource::PLAYBACK, now);
  else
    m_demand.Clear(GpuTelemetryDemandSource::PLAYBACK);

  if (m_monitoringEnabled && wasDemanded != m_demand.IsDemanded(now))
    m_condition.notify_one();
  PublishResourceStatisticsLocked(now);
}

void GpuTelemetrySamplingService::SetPlaybackBuffering(bool buffering) noexcept
{
  std::lock_guard lock{m_mutex};
  if (m_shutdown || !m_playbackSession || !m_playbackSession->IsActive())
    return;

  const auto previous = m_playbackSession->activity;
  const auto now = ResourcePlaybackSession::Clock::now();
  if (buffering && previous == ResourcePlaybackActivity::PLAYING)
    m_playbackSession->activity = ResourcePlaybackActivity::BUFFERING;
  else if (!buffering && previous == ResourcePlaybackActivity::BUFFERING)
    m_playbackSession->activity = ResourcePlaybackActivity::PLAYING;

  if (previous != m_playbackSession->activity)
  {
    ++m_playbackActivityGeneration;
    if (previous == ResourcePlaybackActivity::PLAYING)
      CloseActiveMonitoringIntervalLocked(now);
    else if (m_monitoringEnabled &&
             m_playbackSession->activity == ResourcePlaybackActivity::PLAYING)
      m_activeMonitoringSince = now;
  }

  if (m_playbackSession->activity == ResourcePlaybackActivity::PLAYING)
    m_demand.Touch(GpuTelemetryDemandSource::PLAYBACK, now);
  else if (m_playbackSession->activity == ResourcePlaybackActivity::BUFFERING)
    m_demand.Clear(GpuTelemetryDemandSource::PLAYBACK);

  if (m_monitoringEnabled)
    m_condition.notify_one();
  PublishResourceStatisticsLocked(now);
}

void GpuTelemetrySamplingService::StopPlaybackSession() noexcept
{
  std::lock_guard lock{m_mutex};
  if (!m_playbackSession || !m_playbackSession->IsActive())
    return;
  const auto now = ResourcePlaybackSession::Clock::now();
  if (m_monitoringEnabled && m_playbackSession->IsAccumulating())
    CloseActiveMonitoringIntervalLocked(now);
  m_playbackSession->activity = ResourcePlaybackActivity::STOPPED;
  m_playbackSession->stoppedAt = now;
  ++m_playbackActivityGeneration;
  m_demand.Clear(GpuTelemetryDemandSource::PLAYBACK);
  m_condition.notify_one();
  PublishResourceStatisticsLocked(now);
}

std::optional<ResourcePlaybackSession> GpuTelemetrySamplingService::GetPlaybackSession() const
{
  std::lock_guard lock{m_mutex};
  return m_playbackSession;
}

void GpuTelemetrySamplingService::SetMonitoringEnabled(bool enabled) noexcept
{
  std::lock_guard lock{m_mutex};
  if (m_shutdown || m_monitoringEnabled == enabled)
    return;
  m_monitoringEnabled = enabled;
  ++m_monitoringGeneration;
  const auto now = ResourcePlaybackSession::Clock::now();
  if (!enabled)
  {
    if (m_playbackSession && m_playbackSession->IsAccumulating())
      CloseActiveMonitoringIntervalLocked(now);
    m_condition.notify_all();
    PublishResourceStatisticsLocked(now);
    return;
  }

  if (m_playbackSession && m_playbackSession->IsAccumulating())
    m_activeMonitoringSince = now;

  if (m_demand.IsDemanded(GpuTelemetryDemandState::Clock::now()))
  {
    if (!m_worker.joinable())
    {
      try
      {
        m_worker = std::thread([this] { Run(); });
      }
      catch (...)
      {
        return;
      }
    }
    m_condition.notify_one();
  }
  PublishResourceStatisticsLocked(now);
}

bool GpuTelemetrySamplingService::IsMonitoringEnabled() const noexcept
{
  std::lock_guard lock{m_mutex};
  return m_monitoringEnabled && !m_shutdown;
}

void GpuTelemetrySamplingService::Shutdown() noexcept
{
  {
    std::lock_guard lock{m_mutex};
    if (m_shutdown)
      return;
    m_shutdown = true;
  }
  m_condition.notify_all();
  if (m_worker.joinable() && m_worker.get_id() != std::this_thread::get_id())
  {
    m_worker.join();
    std::lock_guard lock{m_mutex};
    CLog::Log(LOGDEBUG,
              "Resource telemetry worker stopped samples={} meanSamplingDurationMs={:.3f} "
              "maxSamplingDurationMs={:.3f}",
              m_samplingSampleCount, static_cast<double>(m_averageSamplingDurationMilliseconds),
              std::chrono::duration<double, std::milli>(m_maxSamplingExecutionDuration).count());
  }
}

void GpuTelemetrySamplingService::PublishGuiFrameRate(
    double framesPerSecond, std::chrono::steady_clock::duration representedDuration) noexcept
{
  if (!std::isfinite(framesPerSecond) || framesPerSecond < 0.0 || framesPerSecond > 1000.0 ||
      representedDuration <= std::chrono::steady_clock::duration::zero())
    return;
  std::lock_guard lock{m_mutex};
  m_frameRateObservation =
      FrameRateObservation{framesPerSecond, ResourcePlaybackSession::Clock::now(),
                           representedDuration, ++m_frameRateGeneration};
}

uint64_t GpuTelemetrySamplingService::CaptureVideoPresentationObservation() const noexcept
{
  std::lock_guard lock{m_mutex};
  return !m_shutdown && m_monitoringEnabled && m_playbackSession &&
                 m_playbackSession->IsAccumulating()
             ? m_videoObservationInterval
             : 0;
}

void GpuTelemetrySamplingService::ObservePresentedVideo(uint64_t interval,
                                                        const VideoPictureIdentity& picture,
                                                        uint64_t presentedNs) noexcept
{
  std::lock_guard lock{m_mutex};
  if (interval == 0 || interval != m_videoObservationInterval || m_shutdown ||
      !m_monitoringEnabled || !m_playbackSession || !m_playbackSession->IsAccumulating())
    return;
  m_presentedVideoRate.Observe(picture, presentedNs, ResourcePlaybackSession::Clock::now());
}

void GpuTelemetrySamplingService::PublishLegacyGpuTemperature(
    double celsius, std::chrono::steady_clock::time_point sampledAt) noexcept
{
  if (!std::isfinite(celsius) || celsius < -100.0 || celsius > 250.0 ||
      sampledAt == ResourcePlaybackSession::Clock::time_point{})
    return;
  std::lock_guard lock{m_mutex};
  m_legacyGpuTemperatureCelsius = celsius;
  m_legacyGpuTemperatureAt = sampledAt;
  if (m_legacyGpuTemperatureGeneration != std::numeric_limits<uint64_t>::max())
    ++m_legacyGpuTemperatureGeneration;
}

void GpuTelemetrySamplingService::SetGpuTemperatureCommandConfigured(bool configured) noexcept
{
  std::lock_guard lock{m_mutex};
  if (m_gpuTemperatureCommandConfigured && *m_gpuTemperatureCommandConfigured == configured)
    return;
  m_gpuTemperatureCommandConfigured = configured;
  m_gpuTemperatureStatistics.Reset();
  m_gpuTemperatureStatisticsSource =
      configured ? ResourceGpuTemperatureSource::LEGACY : ResourceGpuTemperatureSource::UNAVAILABLE;
}

void GpuTelemetrySamplingService::ResetGpuStatisticsLocked() noexcept
{
  m_gpuUtilisationStatistics.Reset();
  m_gpuUtilisationSemantics.reset();
  m_gpuUtilisationCoverageIdentity.reset();
  m_gpuMemoryUtilisationStatistics.Reset();
  m_gpuTemperatureStatistics.Reset();
  m_gpuPowerStatistics.Reset();
  m_kodiGraphicsStatistics.Reset();
  m_kodiVideoStatistics.Reset();
  m_graphicsClockStatistics.Reset();
  m_memoryClockStatistics.Reset();
  m_statisticsPhysicalDevice.reset();
  m_statisticsGpuAuthority.reset();
  m_lastKodiGraphicsSampleAt.reset();
  m_lastKodiVideoSampleAt.reset();
  m_gpuTemperatureStatisticsSource = ResourceGpuTemperatureSource::UNAVAILABLE;
}

void GpuTelemetrySamplingService::ResetSessionStatisticsLocked(uint64_t sessionIdentity) noexcept
{
  m_statisticsSessionIdentity = sessionIdentity;
  m_guiFrameRateStatistics.Reset();
  m_presentedVideoRate.Reset();
  ++m_videoObservationInterval;
  m_memoryUtilisationStatistics.Reset();
  m_cpuUtilisationStatistics.Reset();
  m_cpuTemperatureStatistics.Reset();
  ResetGpuStatisticsLocked();
  m_accumulatedMonitoringDuration = ResourcePlaybackSession::Clock::duration::zero();
  m_activeMonitoringSince.reset();
  m_nextCpuTemperatureSampleAt = {};
  if (m_frameRateObservation)
    m_lastFrameRateGeneration = m_frameRateObservation->generation;
}

void GpuTelemetrySamplingService::CloseActiveMonitoringIntervalLocked(
    ResourcePlaybackSession::Clock::time_point now) noexcept
{
  if (!m_activeMonitoringSince)
    return;
  const auto elapsed =
      std::max(now - *m_activeMonitoringSince, ResourcePlaybackSession::Clock::duration::zero());
  const auto remaining =
      ResourcePlaybackSession::Clock::duration::max() - m_accumulatedMonitoringDuration;
  m_accumulatedMonitoringDuration += elapsed > remaining ? remaining : elapsed;
  m_activeMonitoringSince.reset();
  ++m_videoObservationInterval;
  m_presentedVideoRate.Suspend();
}

void GpuTelemetrySamplingService::PublishResourceStatisticsLocked(
    ResourcePlaybackSession::Clock::time_point now) noexcept
{
  ResourceTelemetrySnapshot snapshot;
  snapshot.sampledAt = now;
  snapshot.playbackSession = m_playbackSession;
  snapshot.monitoringEnabled = m_monitoringEnabled;
  snapshot.samplingExecutionDuration = m_samplingExecutionDuration;
  snapshot.hasSamplingObservation = m_hasSamplingObservation;
  snapshot.monitoringDuration = m_accumulatedMonitoringDuration;
  if (m_activeMonitoringSince && now >= *m_activeMonitoringSince)
    snapshot.monitoringDuration += now - *m_activeMonitoringSince;
  snapshot.gpuAuthority = m_statisticsGpuAuthority;
  snapshot.gpuUtilisationSemantics =
      m_gpuUtilisationSemantics.value_or(GpuUtilisationSemantics::DEVICE_WIDE);
  snapshot.gpuUtilisationCoverageIdentity = m_gpuUtilisationCoverageIdentity;
  snapshot.gpuTemperatureSource = m_gpuTemperatureStatisticsSource;
  const auto currentAge = std::chrono::seconds(3);
  snapshot.guiFramesPerSecond = m_guiFrameRateStatistics.Snapshot(now, currentAge);
  snapshot.presentedVideoFramesPerSecond = m_presentedVideoRate.Snapshot(now);
  snapshot.systemMemoryUtilisationPercent = m_memoryUtilisationStatistics.Snapshot(now, currentAge);
  snapshot.cpuUtilisationPercent = m_cpuUtilisationStatistics.Snapshot(now, currentAge);
  snapshot.cpuTemperatureCelsius =
      m_cpuTemperatureStatistics.Snapshot(now, std::chrono::seconds(120));
  snapshot.gpuUtilisationPercent = m_gpuUtilisationStatistics.Snapshot(now, currentAge);
  snapshot.gpuMemoryUtilisationPercent = m_gpuMemoryUtilisationStatistics.Snapshot(now, currentAge);
  snapshot.gpuTemperatureCelsius = m_gpuTemperatureStatistics.Snapshot(
      now, m_gpuTemperatureStatisticsSource == ResourceGpuTemperatureSource::LEGACY
               ? std::chrono::seconds(65)
               : std::chrono::seconds(6));
  snapshot.gpuPowerWatts = m_gpuPowerStatistics.Snapshot(now, currentAge);
  snapshot.kodiGraphicsUtilisationPercent = m_kodiGraphicsStatistics.Snapshot(now, currentAge);
  snapshot.kodiVideoUtilisationPercent = m_kodiVideoStatistics.Snapshot(now, currentAge);
  snapshot.graphicsClockHertz = m_graphicsClockStatistics.Snapshot(now, currentAge);
  snapshot.memoryClockHertz = m_memoryClockStatistics.Snapshot(now, currentAge);
  if (ResourceTelemetryStore::GetInstance().Publish(std::move(snapshot)))
  {
    if (auto port = CServiceBroker::GetAppPort())
      port->NotifyWorkAvailable(ApplicationWakeReason::GUI_STATE);
  }
}

void GpuTelemetrySamplingService::Run() noexcept
{
#if defined(TARGET_LINUX)
  static_cast<void>(pthread_setname_np(pthread_self(), "KodiTelemetry"));
#endif
  using Clock = GpuTelemetryDemandState::Clock;
  auto nextSample = Clock::time_point{};
  std::optional<uint64_t> lastProviderSessionIdentity;
  bool haveProviderSessionIdentity = false;
#if defined(TARGET_LINUX)
  LinuxDrmClientAccounting accounting;
#endif

  std::unique_lock lock{m_mutex};
  while (!m_shutdown)
  {
    const auto now = Clock::now();
    if (!m_monitoringEnabled || !m_demand.IsDemanded(now))
    {
      nextSample = {};
#if defined(TARGET_LINUX)
      accounting.Reset();
      lock.unlock();
      if (m_platformProvider)
        m_platformProvider->Reset();
      lock.lock();
#endif
      m_condition.wait(
          lock, [this]
          { return m_shutdown || (m_monitoringEnabled && m_demand.IsDemanded(Clock::now())); });
      continue;
    }

    if (nextSample == Clock::time_point{} || now >= nextSample)
    {
      const auto authority = m_store.GetDeviceAuthority();
      const uint64_t monitoringGeneration = m_monitoringGeneration;
      const uint64_t activityGeneration = m_playbackActivityGeneration;
      const auto session = m_playbackSession;
      const auto providerSessionIdentity =
          session ? std::optional<uint64_t>{session->identity} : std::nullopt;
      const bool resetProcessSamples =
          haveProviderSessionIdentity && providerSessionIdentity != lastProviderSessionIdentity;
      lastProviderSessionIdentity = providerSessionIdentity;
      haveProviderSessionIdentity = true;
      const bool accumulate = m_playbackSession && m_playbackSession->IsAccumulating();
      const auto frameRate = m_frameRateObservation;
      const bool sampleCpuTemperature = now >= m_nextCpuTemperatureSampleAt;
      if (sampleCpuTemperature)
        m_nextCpuTemperatureSampleAt = now + std::chrono::seconds(60);
      const auto legacyGpuTemperature = m_legacyGpuTemperatureCelsius;
      const auto legacyGpuTemperatureAt = m_legacyGpuTemperatureAt;
      const auto legacyGpuTemperatureGeneration = m_legacyGpuTemperatureGeneration;
      const auto legacyTemperatureConfigured = m_gpuTemperatureCommandConfigured.value_or(false);
      const auto collectionStarted = Clock::now();
      lock.unlock();

      const auto sampledAt = Clock::now();
      std::optional<CCPUInfo::UsageObservation> cpuUsage;
      std::optional<double> memoryUsage;
      std::optional<double> cpuTemperature;
      try
      {
        if (auto cpu = CServiceBroker::GetCPUInfo(); cpu && cpu->SupportsCPUUsage())
          cpuUsage = cpu->GetUsedPercentageObservation();
      }
      catch (...)
      {
      }
      try
      {
        KODI::MEMORY::MemoryStatus status{};
        KODI::MEMORY::GetMemoryStatus(&status);
        if (status.totalPhys != 0 && status.availPhys <= status.totalPhys)
          memoryUsage = static_cast<double>(
              (static_cast<long double>(status.totalPhys - status.availPhys) * 100.0L) /
              static_cast<long double>(status.totalPhys));
      }
      catch (...)
      {
      }
      if (sampleCpuTemperature)
      {
        try
        {
          if (auto cpu = CServiceBroker::GetCPUInfo())
          {
            CTemperature temperature;
            if (cpu->GetTemperatureForTelemetry(temperature) && temperature.IsValid())
            {
              const double value = temperature.ToCelsius();
              if (std::isfinite(value) && value >= -100.0 && value <= 250.0)
                cpuTemperature = value;
            }
          }
        }
        catch (...)
        {
        }
      }

      std::optional<GpuTelemetrySnapshot> gpuSnapshot;
#if defined(TARGET_LINUX)
      if (resetProcessSamples && m_platformProvider)
        m_platformProvider->ResetProcessBaseline();
#endif
      if (!authority)
      {
#if defined(TARGET_LINUX)
        accounting.Reset();
        if (m_platformProvider)
          m_platformProvider->Reset();
#endif
      }
      else
      {
        try
        {
          if (auto snapshot = m_collector(*authority))
          {
#if defined(TARGET_LINUX)
            auto device =
                LinuxDrmDeviceResolver{}.Resolve(authority->executionContext.physicalDevice);
            if (device &&
                (device->driver == "amdgpu" || device->driver == "i915" || device->driver == "xe"))
            {
              const auto clients = ReadProcessDrmClients(*device);
              const auto activity = accounting.Sample(*authority, device->driver, clients,
                                                      device->driver == "amdgpu"
                                                          ? ClassifyAmdVideoEngine(device->deviceId)
                                                          : AmdVideoEngineSemantics::UNKNOWN,
                                                      snapshot->sampledAt);
              snapshot->kodiGraphicsUtilisationPercent = activity.graphicsUtilisationPercent;
              snapshot->kodiVideoEngineUtilisationPercent = activity.videoUtilisationPercent;
            }
            else
            {
              accounting.Reset();
            }
#endif
            CLog::Log(LOGDEBUG,
                "G2-GPU-SAMPLE authority={} name={} device={} graphics={} video={} clock={} vram={} power={}",
                authority->publicationGeneration, static_cast<int>(snapshot->deviceName.state),
                static_cast<int>(snapshot->deviceGpuUtilisationPercent.state),
                static_cast<int>(snapshot->kodiGraphicsUtilisationPercent.state),
                static_cast<int>(snapshot->kodiVideoEngineUtilisationPercent.state),
                static_cast<int>(snapshot->graphicsClockHertz.state),
                static_cast<int>(snapshot->vramUsedBytes.state),
                static_cast<int>(snapshot->powerWatts.state));
            gpuSnapshot = std::move(*snapshot);
          }
#if defined(TARGET_LINUX)
          else
          {
            accounting.Reset();
          }
#endif
        }
        catch (...)
        {
#if defined(TARGET_LINUX)
          accounting.Reset();
#endif
        }
      }

      lock.lock();
      const auto publishAt = Clock::now();
      m_samplingExecutionDuration = publishAt - collectionStarted;
      m_hasSamplingObservation = true;
      const auto durationMilliseconds =
          std::chrono::duration<long double, std::milli>(m_samplingExecutionDuration).count();
      if (m_samplingSampleCount != std::numeric_limits<uint64_t>::max())
      {
        ++m_samplingSampleCount;
        m_averageSamplingDurationMilliseconds +=
            (durationMilliseconds - m_averageSamplingDurationMilliseconds) /
            static_cast<long double>(m_samplingSampleCount);
      }
      m_maxSamplingExecutionDuration =
          std::max(m_maxSamplingExecutionDuration, m_samplingExecutionDuration);
      if (m_shutdown || !m_monitoringEnabled || monitoringGeneration != m_monitoringGeneration)
        continue;

      const bool sessionUnchanged =
          activityGeneration == m_playbackActivityGeneration &&
          m_playbackSession.has_value() == session.has_value() &&
          (!session || (m_playbackSession && m_playbackSession->identity == session->identity));
      const bool accumulateNow = accumulate && sessionUnchanged;
      auto putGauge = [accumulateNow](auto& accumulator, const auto& value, auto when)
      {
        if (!value)
        {
          accumulator.InvalidateCurrent();
          return;
        }
        if (accumulateNow)
          static_cast<void>(accumulator.AddSample(*value, when));
        else
          static_cast<void>(accumulator.SetCurrentOnly(*value, when));
      };
      auto putInterval =
          [accumulateNow](auto& accumulator, auto& lastSampleAt, const auto& value, auto when)
      {
        if (!value)
        {
          accumulator.InvalidateCurrent();
          lastSampleAt.reset();
          return;
        }
        if (accumulateNow && lastSampleAt && when > *lastSampleAt)
          static_cast<void>(accumulator.AddTimeWeighted(*value, when, when - *lastSampleAt));
        else
          static_cast<void>(accumulator.SetCurrentOnly(*value, when));
        lastSampleAt = when;
      };

      if (cpuUsage && cpuUsage->generation != 0 &&
          cpuUsage->generation != m_lastCpuUsageGeneration &&
          cpuUsage->sampledAt != Clock::time_point{})
      {
        const double value = static_cast<double>(cpuUsage->percentage);
        if (value >= 0.0 && value <= 100.0)
        {
          if (accumulateNow && cpuUsage->representedDuration > Clock::duration::zero())
            static_cast<void>(m_cpuUtilisationStatistics.AddTimeWeighted(
                value, cpuUsage->sampledAt, cpuUsage->representedDuration));
          else
            static_cast<void>(
                m_cpuUtilisationStatistics.SetCurrentOnly(value, cpuUsage->sampledAt));
        }
        m_lastCpuUsageGeneration = cpuUsage->generation;
      }
      if (memoryUsage)
      {
        if (accumulateNow)
          static_cast<void>(m_memoryUtilisationStatistics.AddSample(*memoryUsage, sampledAt));
        else
          static_cast<void>(m_memoryUtilisationStatistics.SetCurrentOnly(*memoryUsage, sampledAt));
      }
      else
        m_memoryUtilisationStatistics.InvalidateCurrent();

      if (cpuTemperature)
      {
        if (accumulateNow)
          static_cast<void>(m_cpuTemperatureStatistics.AddSample(*cpuTemperature, sampledAt));
        else
          static_cast<void>(m_cpuTemperatureStatistics.SetCurrentOnly(*cpuTemperature, sampledAt));
      }
      else if (sampleCpuTemperature)
        m_cpuTemperatureStatistics.InvalidateCurrent();

      if (frameRate && frameRate->generation != m_lastFrameRateGeneration)
      {
        if (accumulateNow)
          static_cast<void>(m_guiFrameRateStatistics.AddTimeWeighted(
              frameRate->value, frameRate->sampledAt, frameRate->representedDuration));
        else
          static_cast<void>(
              m_guiFrameRateStatistics.SetCurrentOnly(frameRate->value, frameRate->sampledAt));
        m_lastFrameRateGeneration = frameRate->generation;
      }

      if (authority && gpuSnapshot)
      {
        const bool gpuPublished = m_store.Publish(std::move(*gpuSnapshot));
        CLog::Log(LOGDEBUG, "G2-GPU-PUBLISH authority={} accepted={}",
                  authority->publicationGeneration, gpuPublished);
        const auto physical = authority->executionContext.physicalDevice;
        if (gpuPublished &&
            (!m_statisticsPhysicalDevice || *m_statisticsPhysicalDevice != physical))
          ResetGpuStatisticsLocked();
        if (gpuPublished)
        {
          m_statisticsPhysicalDevice = physical;
          m_statisticsGpuAuthority = authority;
        }
        const auto current =
            gpuPublished ? m_store.GetCurrentSnapshot(publishAt, std::chrono::seconds(3)) : nullptr;
        if (current &&
            current->IsCurrentFor(authority->executionContext, authority->publicationGeneration))
        {
          if (!m_gpuUtilisationSemantics ||
              *m_gpuUtilisationSemantics != current->utilisationSemantics ||
              m_gpuUtilisationCoverageIdentity != current->utilisationCoverageIdentity)
          {
            m_gpuUtilisationStatistics.Reset();
            m_gpuUtilisationSemantics = current->utilisationSemantics;
            m_gpuUtilisationCoverageIdentity = current->utilisationCoverageIdentity;
          }
          putGauge(m_gpuUtilisationStatistics,
                   current->deviceGpuUtilisationPercent.IsAvailable()
                       ? std::optional<double>{*current->deviceGpuUtilisationPercent.value}
                       : std::nullopt,
                   current->sampledAt);
          putGauge(m_gpuMemoryUtilisationStatistics,
                   current->vramUtilisationPercent.IsAvailable()
                       ? std::optional<double>{*current->vramUtilisationPercent.value}
                       : std::nullopt,
                   current->sampledAt);
          putGauge(m_gpuPowerStatistics,
                   current->powerWatts.IsAvailable() ? current->powerWatts.value : std::nullopt,
                   current->sampledAt);
          putInterval(m_kodiGraphicsStatistics, m_lastKodiGraphicsSampleAt,
                      current->kodiGraphicsUtilisationPercent.IsAvailable()
                          ? current->kodiGraphicsUtilisationPercent.value
                          : std::nullopt,
                      current->sampledAt);
          putInterval(m_kodiVideoStatistics, m_lastKodiVideoSampleAt,
                      current->kodiVideoEngineUtilisationPercent.IsAvailable()
                          ? current->kodiVideoEngineUtilisationPercent.value
                          : std::nullopt,
                      current->sampledAt);
          putGauge(m_graphicsClockStatistics,
                   current->graphicsClockHertz.IsAvailable() ? current->graphicsClockHertz.value
                                                             : std::nullopt,
                   current->sampledAt);
          putGauge(m_memoryClockStatistics,
                   current->memoryClockHertz.IsAvailable() ? current->memoryClockHertz.value
                                                           : std::nullopt,
                   current->sampledAt);

          const bool legacySelected =
              legacyTemperatureConfigured && legacyGpuTemperature &&
              legacyGpuTemperatureAt != Clock::time_point{} &&
              publishAt >= legacyGpuTemperatureAt &&
              publishAt - legacyGpuTemperatureAt <= std::chrono::seconds(120);
          const auto temperatureSource = legacyTemperatureConfigured
                                             ? ResourceGpuTemperatureSource::LEGACY
                                             : (current->temperatureCelsius.IsAvailable()
                                                    ? ResourceGpuTemperatureSource::NATIVE
                                                    : ResourceGpuTemperatureSource::UNAVAILABLE);
          if (temperatureSource != m_gpuTemperatureStatisticsSource)
          {
            m_gpuTemperatureStatistics.Reset();
            m_gpuTemperatureStatisticsSource = temperatureSource;
          }
          if (temperatureSource == ResourceGpuTemperatureSource::LEGACY)
          {
            if (legacySelected &&
                legacyGpuTemperatureGeneration != m_lastLegacyTemperatureGeneration)
            {
              putGauge(m_gpuTemperatureStatistics, legacyGpuTemperature, legacyGpuTemperatureAt);
              m_lastLegacyTemperatureGeneration = legacyGpuTemperatureGeneration;
            }
            else if (!legacySelected)
              m_gpuTemperatureStatistics.InvalidateCurrent();
          }
          else
            putGauge(m_gpuTemperatureStatistics,
                     current->temperatureCelsius.IsAvailable() ? current->temperatureCelsius.value
                                                               : std::nullopt,
                     current->sampledAt);
        }
        else
        {
          m_lastKodiGraphicsSampleAt.reset();
          m_lastKodiVideoSampleAt.reset();
          const auto activeAuthority = m_store.GetDeviceAuthority();
          if (activeAuthority)
          {
            if (!m_statisticsPhysicalDevice ||
                *m_statisticsPhysicalDevice != activeAuthority->executionContext.physicalDevice)
              ResetGpuStatisticsLocked();
            m_statisticsPhysicalDevice = activeAuthority->executionContext.physicalDevice;
          }
          m_statisticsGpuAuthority = activeAuthority;
          m_gpuUtilisationStatistics.InvalidateCurrent();
          m_gpuMemoryUtilisationStatistics.InvalidateCurrent();
          m_gpuTemperatureStatistics.InvalidateCurrent();
          m_gpuPowerStatistics.InvalidateCurrent();
          m_kodiGraphicsStatistics.InvalidateCurrent();
          m_kodiVideoStatistics.InvalidateCurrent();
          m_graphicsClockStatistics.InvalidateCurrent();
          m_memoryClockStatistics.InvalidateCurrent();
        }
      }
      else
      {
        m_statisticsGpuAuthority.reset();
        m_lastKodiGraphicsSampleAt.reset();
        m_lastKodiVideoSampleAt.reset();
        m_gpuUtilisationStatistics.InvalidateCurrent();
        m_gpuMemoryUtilisationStatistics.InvalidateCurrent();
        m_gpuTemperatureStatistics.InvalidateCurrent();
        m_gpuPowerStatistics.InvalidateCurrent();
        m_kodiGraphicsStatistics.InvalidateCurrent();
        m_kodiVideoStatistics.InvalidateCurrent();
        m_graphicsClockStatistics.InvalidateCurrent();
        m_memoryClockStatistics.InvalidateCurrent();
      }
      if (m_playbackSession && m_playbackSession->IsAccumulating() &&
          m_presentedVideoRate.Sample(publishAt))
      {
        const auto rate = m_presentedVideoRate.Snapshot(publishAt);
        if (rate.current && rate.average)
          CLog::Log(LOGDEBUG,
                    "RESOURCE-VIDEO-FPS session={} now={:.2f} avg={:.2f} samples={}",
                    m_playbackSession->identity, rate.current->value,
                    static_cast<double>(*rate.average), rate.validSampleCount);
      }
      PublishResourceStatisticsLocked(publishAt);
      lock.unlock();
      if (gpuSnapshot)
      {
        const auto physicalIdentity = authority->executionContext.physicalDevice.value;
        CLog::Log(LOGDEBUG, "Resource telemetry sample published physicalIdentity={}",
                  physicalIdentity);
      }
      lock.lock();
      nextSample = Clock::now() + SAMPLE_INTERVAL;
      continue;
    }

    auto wakeAt = nextSample;
    if (const auto expiry = m_demand.NextExpiry(now); expiry && *expiry < wakeAt)
      wakeAt = *expiry;
    m_condition.wait_until(lock, wakeAt);
  }
#if defined(TARGET_LINUX)
  lock.unlock();
  m_platformProvider.reset();
#endif
}

std::optional<GpuTelemetrySnapshot> GpuTelemetrySamplingService::CollectPlatform(
    const GpuTelemetryDeviceAuthority& authority)
{
#if defined(TARGET_LINUX)
  if (!m_platformProvider)
    m_platformProvider = std::make_unique<LinuxGpuTelemetryProvider>();
  return m_platformProvider->Collect(authority);
#else
  static_cast<void>(authority);
  return std::nullopt;
#endif
}

} // namespace KODI::UTILS
