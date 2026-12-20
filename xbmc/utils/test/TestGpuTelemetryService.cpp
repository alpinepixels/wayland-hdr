/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "utils/GpuTelemetryService.h"

#include <condition_variable>
#include <mutex>
#include <thread>

#include <gtest/gtest.h>

namespace
{
using namespace KODI::UTILS;
using KODI::RENDERING::GraphicsBackendType;
using KODI::RENDERING::GraphicsExecutionContextIdentity;
using KODI::RENDERING::GraphicsPhysicalDeviceIdentity;

GpuTelemetrySnapshot Snapshot(const GpuTelemetryDeviceAuthority& authority)
{
  GpuTelemetrySnapshot result;
  result.executionContext = authority.executionContext;
  result.deviceAuthorityGeneration = authority.publicationGeneration;
  result.sampledAt = GpuTelemetrySnapshot::Clock::now();
  result.temperatureCelsius = GpuMeasurement<double>::Available(0.0);
  return result;
}

struct EventGate
{
  std::mutex mutex;
  std::condition_variable changed;
  bool entered{};
  bool release{};
  bool shutdownCalled{};
};
} // namespace

TEST(TestGpuTelemetryService, SystemAndMoreDemandRenewAndExpireIndependently)
{
  using Clock = GpuTelemetryDemandState::Clock;
  const auto start = Clock::time_point{} + std::chrono::seconds(10);
  GpuTelemetryDemandState demand{std::chrono::seconds(4)};
  EXPECT_FALSE(demand.IsDemanded(start));

  demand.Touch(GpuTelemetryDemandSource::SYSTEM, start);
  EXPECT_TRUE(demand.IsDemanded(start + std::chrono::seconds(3)));
  EXPECT_FALSE(demand.IsDemanded(start + std::chrono::seconds(4)));

  demand.Touch(GpuTelemetryDemandSource::MORE, start + std::chrono::seconds(3));
  demand.Touch(GpuTelemetryDemandSource::SYSTEM, start + std::chrono::seconds(5));
  EXPECT_TRUE(demand.IsDemanded(start + std::chrono::seconds(6)));
  EXPECT_FALSE(demand.IsDemanded(start + std::chrono::seconds(9)));
  EXPECT_EQ(demand.NextExpiry(start + std::chrono::seconds(5)), start + std::chrono::seconds(7));

  demand.Touch(GpuTelemetryDemandSource::PLAYBACK, start);
  EXPECT_TRUE(demand.IsDemanded(start + std::chrono::hours(1)));
  demand.Clear(GpuTelemetryDemandSource::PLAYBACK);
  EXPECT_TRUE(demand.IsDemanded(start + std::chrono::seconds(6)));
}

TEST(TestGpuTelemetryService, PlaybackSessionIdentitySurvivesPauseSeekAndBuffering)
{
  GpuTelemetryStore store;
  GpuTelemetrySamplingService service{store, [](const auto&) { return std::nullopt; }};

  const auto first = service.StartPlaybackSession();
  ASSERT_TRUE(first);
  EXPECT_EQ(service.StartPlaybackSession(), first);
  ASSERT_TRUE(service.GetPlaybackSession());
  EXPECT_TRUE(service.GetPlaybackSession()->IsAccumulating());

  service.SetPlaybackActivity(ResourcePlaybackActivity::PAUSED);
  EXPECT_EQ(service.GetPlaybackSession()->identity, *first);
  EXPECT_FALSE(service.GetPlaybackSession()->IsAccumulating());

  // Seek has no session transition; playback lifecycle callbacks continue using this identity.
  service.SetPlaybackActivity(ResourcePlaybackActivity::PLAYING);
  EXPECT_EQ(service.GetPlaybackSession()->identity, *first);
  service.SetPlaybackBuffering(true);
  EXPECT_EQ(service.GetPlaybackSession()->identity, *first);
  EXPECT_FALSE(service.GetPlaybackSession()->IsAccumulating());
  service.SetPlaybackBuffering(false);
  EXPECT_TRUE(service.GetPlaybackSession()->IsAccumulating());

  service.StopPlaybackSession();
  const auto stopped = service.GetPlaybackSession();
  ASSERT_TRUE(stopped);
  EXPECT_FALSE(stopped->IsActive());
  EXPECT_TRUE(stopped->stoppedAt);

  const auto next = service.StartPlaybackSession();
  ASSERT_TRUE(next);
  EXPECT_GT(*next, *first);
  service.StopPlaybackSession();
  service.Shutdown();
}

TEST(TestGpuTelemetryService, PlaybackDemandCanBeDisabledAndReenabledForOverheadComparison)
{
  GpuTelemetryStore store;
  const GraphicsExecutionContextIdentity context{GraphicsBackendType::VULKAN,
                                                 GraphicsPhysicalDeviceIdentity{77}, 1};
  ASSERT_TRUE(store.PublishDeviceAuthority(context, 2, 3));

  std::mutex mutex;
  std::condition_variable changed;
  unsigned int sampleCount{};
  GpuTelemetrySamplingService service{store, [&](const auto& authority)
                                      {
                                        {
                                          std::lock_guard lock{mutex};
                                          ++sampleCount;
                                        }
                                        changed.notify_all();
                                        return std::optional{Snapshot(authority)};
                                      }};
  ASSERT_TRUE(service.StartPlaybackSession());
  {
    std::unique_lock lock{mutex};
    ASSERT_TRUE(changed.wait_for(lock, std::chrono::seconds(3), [&] { return sampleCount >= 1; }));
  }
  service.SetMonitoringEnabled(false);
  unsigned int disabledCount{};
  {
    std::lock_guard lock{mutex};
    disabledCount = sampleCount;
  }
  {
    std::unique_lock lock{mutex};
    EXPECT_FALSE(changed.wait_for(lock, std::chrono::milliseconds(1200),
                                  [&] { return sampleCount > disabledCount; }));
    EXPECT_EQ(sampleCount, disabledCount);
  }

  service.SetMonitoringEnabled(true);
  {
    std::unique_lock lock{mutex};
    ASSERT_TRUE(changed.wait_for(lock, std::chrono::seconds(3),
                                 [&] { return sampleCount > disabledCount; }));
  }
  service.StopPlaybackSession();
  service.Shutdown();
}

TEST(TestGpuTelemetryService, DemandStartsWorkerAndPublishesCachedSnapshot)
{
  GpuTelemetryStore store;
  const GraphicsExecutionContextIdentity context{GraphicsBackendType::VULKAN,
                                                 GraphicsPhysicalDeviceIdentity{7}, 11};
  const auto authority = store.PublishDeviceAuthority(context, 13, 17);
  ASSERT_TRUE(authority);

  std::mutex mutex;
  std::condition_variable changed;
  bool sampled{};
  GpuTelemetrySamplingService service{store, [&](const auto& observed)
                                      {
                                        {
                                          std::lock_guard lock{mutex};
                                          sampled = true;
                                        }
                                        changed.notify_one();
                                        return std::optional{Snapshot(observed)};
                                      }};
  service.TouchDemand(GpuTelemetryDemandSource::SYSTEM);

  {
    std::unique_lock lock{mutex};
    ASSERT_TRUE(changed.wait_for(lock, std::chrono::seconds(3), [&] { return sampled; }));
  }
  service.TouchDemand(GpuTelemetryDemandSource::MORE);
  const auto publicationDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while (!store.GetSnapshot() && std::chrono::steady_clock::now() < publicationDeadline)
  {
    std::unique_lock lock{mutex};
    changed.wait_for(lock, std::chrono::milliseconds(10));
  }
  ASSERT_TRUE(store.GetSnapshot());
  service.Shutdown();
  const auto snapshot = store.GetSnapshot();
  ASSERT_TRUE(snapshot);
  EXPECT_TRUE(snapshot->IsCurrentFor(context, authority->publicationGeneration));
  ASSERT_TRUE(snapshot->temperatureCelsius.IsAvailable());
  EXPECT_DOUBLE_EQ(*snapshot->temperatureCelsius.value, 0.0);
  EXPECT_FALSE(snapshot->deviceGpuUtilisationPercent.IsAvailable());
}

TEST(TestGpuTelemetryService, PlaybackMonitoringPublishesSystemMemoryWithoutGpuAuthority)
{
  GpuTelemetryStore store;
  unsigned int gpuCollections{};
  GpuTelemetrySamplingService service{store, [&](const auto&)
                                      {
                                        ++gpuCollections;
                                        return std::optional<GpuTelemetrySnapshot>{};
                                      }};
  ASSERT_TRUE(service.StartPlaybackSession());

  const auto initial = ResourceTelemetryStore::GetInstance().GetSnapshot();
  ASSERT_TRUE(initial);
  const auto initialGeneration = initial->publicationGeneration;
  // The sampler's fixed cadence is one second. Waiting here observes the
  // asynchronous production worker; collection is never performed by the test thread.
  std::this_thread::sleep_for(std::chrono::milliseconds(1200));

  const auto sampled = ResourceTelemetryStore::GetInstance().GetSnapshot();
  ASSERT_TRUE(sampled);
  EXPECT_GT(sampled->publicationGeneration, initialGeneration);
  EXPECT_TRUE(sampled->playbackSession);
  EXPECT_TRUE(sampled->hasSamplingObservation);
  EXPECT_GE(sampled->samplingExecutionDuration, std::chrono::steady_clock::duration::zero());
  EXPECT_FALSE(sampled->gpuAuthority);
  EXPECT_TRUE(sampled->systemMemoryUtilisationPercent.current);
  EXPECT_EQ(gpuCollections, 0);
  service.StopPlaybackSession();
  service.Shutdown();
}

TEST(TestGpuTelemetryService, UtilisationHistoryResetsWhenSemanticsOrCoverageChange)
{
  GpuTelemetryStore store;
  const GraphicsExecutionContextIdentity context{GraphicsBackendType::VULKAN,
                                                 GraphicsPhysicalDeviceIdentity{91}, 2};
  ASSERT_TRUE(store.PublishDeviceAuthority(context, 4, 8));
  std::mutex mutex;
  std::condition_variable changed;
  unsigned int samples{};
  GpuTelemetrySamplingService service{
      store, [&](const auto& authority)
      {
        GpuTelemetrySnapshot result = Snapshot(authority);
        {
          std::lock_guard lock{mutex};
          ++samples;
          result.utilisationSemantics = samples == 1 ? GpuUtilisationSemantics::DEVICE_WIDE
                                                     : GpuUtilisationSemantics::BUSIEST_ENGINE;
          result.utilisationCoverageIdentity =
              samples == 1 ? std::nullopt : std::optional<uint64_t>{42};
          result.deviceGpuUtilisationPercent =
              GpuMeasurement<double>::Available(samples == 1 ? 20.0 : 80.0);
        }
        changed.notify_one();
        return std::optional{result};
      }};
  ASSERT_TRUE(service.StartPlaybackSession());
  {
    std::unique_lock lock{mutex};
    ASSERT_TRUE(changed.wait_for(lock, std::chrono::seconds(4), [&] { return samples >= 2; }));
  }
  std::shared_ptr<const ResourceTelemetrySnapshot> statistics;
  const auto publicationDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (std::chrono::steady_clock::now() < publicationDeadline)
  {
    statistics = ResourceTelemetryStore::GetInstance().GetSnapshot();
    if (statistics &&
        statistics->gpuUtilisationSemantics == GpuUtilisationSemantics::BUSIEST_ENGINE &&
        statistics->gpuUtilisationPercent.validSampleCount == 1)
      break;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  ASSERT_TRUE(statistics);
  EXPECT_EQ(statistics->gpuUtilisationSemantics, GpuUtilisationSemantics::BUSIEST_ENGINE);
  EXPECT_EQ(statistics->gpuUtilisationCoverageIdentity, 42U);
  EXPECT_EQ(statistics->gpuUtilisationPercent.validSampleCount, 1U);
  ASSERT_TRUE(statistics->gpuUtilisationPercent.average);
  EXPECT_DOUBLE_EQ(static_cast<double>(*statistics->gpuUtilisationPercent.average), 80.0);
  service.StopPlaybackSession();
  service.Shutdown();
}

TEST(TestGpuTelemetryService, TemporaryUnavailableBusiestEngineRetainsHistoryUntilCoverageChanges)
{
  GpuTelemetryStore store;
  const GraphicsExecutionContextIdentity context{GraphicsBackendType::VULKAN,
                                                 GraphicsPhysicalDeviceIdentity{92}, 3};
  ASSERT_TRUE(store.PublishDeviceAuthority(context, 5, 9));
  std::mutex mutex;
  std::condition_variable changed;
  unsigned int samples{};
  GpuTelemetrySamplingService service{
      store, [&](const auto& authority)
      {
        GpuTelemetrySnapshot result = Snapshot(authority);
        unsigned int sample;
        {
          std::lock_guard lock{mutex};
          sample = ++samples;
        }
        result.utilisationSemantics = GpuUtilisationSemantics::BUSIEST_ENGINE;
        result.utilisationCoverageIdentity = sample < 3 ? 101U : 202U;
        if (sample == 1)
          result.deviceGpuUtilisationPercent = GpuMeasurement<double>::Available(25.0);
        else if (sample == 2)
          result.deviceGpuUtilisationPercent = GpuMeasurement<double>::TemporarilyUnavailable();
        else
          result.deviceGpuUtilisationPercent = GpuMeasurement<double>::Available(75.0);
        changed.notify_one();
        return std::optional{result};
      }};
  ASSERT_TRUE(service.StartPlaybackSession());

  auto waitForSamples = [&](unsigned int target)
  {
    std::unique_lock lock{mutex};
    return changed.wait_for(lock, std::chrono::seconds(5), [&] { return samples >= target; });
  };
  ASSERT_TRUE(waitForSamples(1));
  std::shared_ptr<const ResourceTelemetrySnapshot> statistics;
  auto waitForPublished = [&](const auto& predicate)
  {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < deadline)
    {
      statistics = ResourceTelemetryStore::GetInstance().GetSnapshot();
      if (statistics && predicate(*statistics))
        return true;
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
  };
  ASSERT_TRUE(waitForPublished([](const auto& snapshot)
                               { return snapshot.gpuUtilisationPercent.current.has_value(); }));
  ASSERT_TRUE(waitForSamples(2));
  ASSERT_TRUE(waitForPublished(
      [](const auto& snapshot)
      {
        return !snapshot.gpuUtilisationPercent.current &&
               snapshot.gpuUtilisationPercent.validSampleCount == 1 &&
               snapshot.gpuUtilisationCoverageIdentity == 101U;
      }));
  ASSERT_TRUE(statistics->gpuUtilisationPercent.average);
  EXPECT_DOUBLE_EQ(static_cast<double>(*statistics->gpuUtilisationPercent.average), 25.0);

  ASSERT_TRUE(waitForSamples(3));
  ASSERT_TRUE(waitForPublished(
      [](const auto& snapshot)
      {
        return snapshot.gpuUtilisationCoverageIdentity == 202U &&
               snapshot.gpuUtilisationPercent.validSampleCount == 1;
      }));
  ASSERT_TRUE(statistics->gpuUtilisationPercent.average);
  EXPECT_DOUBLE_EQ(static_cast<double>(*statistics->gpuUtilisationPercent.average), 75.0);
  service.StopPlaybackSession();
  service.Shutdown();
}

TEST(TestGpuTelemetryService, AuthorityWithdrawalDuringCollectionRejectsPublicationAndShutdownJoins)
{
  GpuTelemetryStore store;
  const GraphicsExecutionContextIdentity context{GraphicsBackendType::OPENGL,
                                                 GraphicsPhysicalDeviceIdentity{9}, 22};
  const auto authority = store.PublishDeviceAuthority(context, 23, 24);
  ASSERT_TRUE(authority);

  EventGate gate;
  GpuTelemetrySamplingService service{store, [&](const auto& observed)
                                      {
                                        std::unique_lock lock{gate.mutex};
                                        gate.entered = true;
                                        gate.changed.notify_all();
                                        gate.changed.wait(lock, [&] { return gate.release; });
                                        return std::optional{Snapshot(observed)};
                                      }};
  service.TouchDemand(GpuTelemetryDemandSource::MORE);
  {
    std::unique_lock lock{gate.mutex};
    ASSERT_TRUE(gate.changed.wait_for(lock, std::chrono::seconds(3), [&] { return gate.entered; }));
  }

  EXPECT_TRUE(store.WithdrawDeviceAuthority(context, 23, 24));
  std::thread shutdown(
      [&]
      {
        {
          std::lock_guard lock{gate.mutex};
          gate.shutdownCalled = true;
        }
        gate.changed.notify_all();
        service.Shutdown();
      });
  {
    std::unique_lock lock{gate.mutex};
    ASSERT_TRUE(
        gate.changed.wait_for(lock, std::chrono::seconds(3), [&] { return gate.shutdownCalled; }));
    gate.release = true;
  }
  gate.changed.notify_all();
  shutdown.join();
  EXPECT_EQ(store.GetDeviceAuthority(), std::nullopt);
  EXPECT_EQ(store.GetSnapshot(), nullptr);
}

TEST(TestGpuTelemetryService, GuiSnapshotObservationIsExactAndOneShot)
{
  ResourceTelemetryStore store;
  EXPECT_TRUE(store.ObserveGuiSnapshot(nullptr));
  EXPECT_TRUE(store.Publish({}));
  EXPECT_FALSE(store.Publish({}));
  EXPECT_FALSE(store.ObserveGuiSnapshot(nullptr));
  const auto current = store.GetSnapshot();
  ASSERT_TRUE(current);
  EXPECT_TRUE(store.ObserveGuiSnapshot(current));
  EXPECT_TRUE(store.ObserveGuiSnapshot(current));
  EXPECT_TRUE(store.Publish({}));
  EXPECT_FALSE(store.ObserveGuiSnapshot(current));
  EXPECT_FALSE(store.Publish({}));
  EXPECT_TRUE(store.ObserveGuiSnapshot(store.GetSnapshot()));
  EXPECT_TRUE(store.Publish({}));
}

TEST(TestGpuTelemetryService, CurrentStatisticDeadlineTracksExactValidityTransition)
{
  using Clock = ResourceTelemetrySnapshot::Clock;
  using namespace std::chrono_literals;
  TelemetryStatisticsSnapshot<double> stat;
  const auto at = Clock::time_point{} + 10s;
  EXPECT_FALSE(TelemetryCurrentTransitionDeadline(stat, at, 3s));
  stat.current = TelemetryObservedValue<double>{1.0, at};
  EXPECT_EQ(TelemetryCurrentTransitionDeadline(stat, at - 1s, 3s), at);
  EXPECT_EQ(TelemetryCurrentTransitionDeadline(stat, at, 3s),
            at + 3s + Clock::duration{1});
  EXPECT_EQ(TelemetryCurrentTransitionDeadline(stat, at + 3s, 3s),
            at + 3s + Clock::duration{1});
  EXPECT_FALSE(TelemetryCurrentTransitionDeadline(stat, at + 3s + Clock::duration{1}, 3s));
}

TEST(TestGpuTelemetryService, PresentedVideoRateCountsPictureChangesAndStalls)
{
  using namespace std::chrono_literals;
  using KODI::UTILS::PresentedVideoRate;
  PresentedVideoRate rate;
  const auto start = PresentedVideoRate::Clock::time_point{} + 10s;
  EXPECT_FALSE(rate.Snapshot(start).HasHistory());
  rate.Observe({1, 1, 1}, 100, start);
  for (uint64_t i = 1; i <= 24; ++i)
  {
    const auto at = start + i * 40ms;
    rate.Observe({1, i + 1, 1}, 100 + 2 * i, at);
    rate.Observe({1, i + 1, 1}, 101 + 2 * i, at);
  }
  // An older callback and a missing timestamp cannot add pictures.
  rate.Observe({1, 99, 1}, 100, start + 1s);
  rate.Observe({1, 100, 1}, 0, start + 1s);
  rate.Sample(start + 1s);
  ASSERT_TRUE(rate.Snapshot(start + 1s).current);
  EXPECT_DOUBLE_EQ(rate.Snapshot(start + 1s).current->value, 24.0);
  rate.Sample(start + 2s);
  const auto stalled = rate.Snapshot(start + 2s);
  ASSERT_TRUE(stalled.current);
  EXPECT_DOUBLE_EQ(stalled.current->value, 0.0);
  EXPECT_DOUBLE_EQ(*stalled.average, 12.0);
  rate.Suspend();
  rate.Sample(start + 20s);
  EXPECT_FALSE(rate.Snapshot(start + 20s).current);
  EXPECT_EQ(rate.Snapshot(start + 20s).validSampleCount, 2u);
  rate.Observe({1, 80, 2}, 300, start + 20s);
  rate.Observe({1, 81, 2}, 301, start + 20s + 40ms);
  rate.Sample(start + 21s);
  EXPECT_DOUBLE_EQ(rate.Snapshot(start + 21s).current->value, 1.0);
  rate.Reset();
  EXPECT_FALSE(rate.Snapshot(start + 21s).HasHistory());
}

TEST(TestGpuTelemetryService, PresentedVideoObservationTokenExpiresAcrossActivityAndSession)
{
  GpuTelemetryStore store;
  GpuTelemetrySamplingService service{store, [](const auto&) { return std::nullopt; }};
  EXPECT_EQ(service.CaptureVideoPresentationObservation(), 0u);
  ASSERT_TRUE(service.StartPlaybackSession());
  const auto first = service.CaptureVideoPresentationObservation();
  EXPECT_NE(first, 0u);
  service.SetPlaybackActivity(ResourcePlaybackActivity::PAUSED);
  EXPECT_EQ(service.CaptureVideoPresentationObservation(), 0u);
  service.SetPlaybackActivity(ResourcePlaybackActivity::PLAYING);
  const auto resumed = service.CaptureVideoPresentationObservation();
  EXPECT_NE(resumed, first);
  service.SetMonitoringEnabled(false);
  EXPECT_EQ(service.CaptureVideoPresentationObservation(), 0u);
  service.SetMonitoringEnabled(true);
  EXPECT_NE(service.CaptureVideoPresentationObservation(), resumed);
  const auto beforeStop = service.CaptureVideoPresentationObservation();
  service.StopPlaybackSession();
  ASSERT_TRUE(service.StartPlaybackSession());
  EXPECT_NE(service.CaptureVideoPresentationObservation(), beforeStop);
  service.StopPlaybackSession();
}
