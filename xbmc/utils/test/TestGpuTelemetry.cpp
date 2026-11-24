/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "utils/GpuTelemetryStore.h"
#include "utils/GpuTelemetryFormatting.h"
#include "utils/TelemetryStatistics.h"

#include <gtest/gtest.h>

namespace
{
using namespace KODI::UTILS;
using KODI::RENDERING::GraphicsBackendType;
using KODI::RENDERING::GraphicsExecutionContextIdentity;
using KODI::RENDERING::GraphicsPhysicalDeviceIdentity;

constexpr GraphicsExecutionContextIdentity Context{GraphicsBackendType::VULKAN,
                                                   GraphicsPhysicalDeviceIdentity{7}, 11};

GpuTelemetrySnapshot Snapshot(uint64_t authorityGeneration,
                              GraphicsExecutionContextIdentity context = Context)
{
  GpuTelemetrySnapshot snapshot;
  snapshot.executionContext = context;
  snapshot.deviceAuthorityGeneration = authorityGeneration;
  snapshot.sampledAt = GpuTelemetrySnapshot::Clock::now();
  snapshot.deviceGpuUtilisationPercent = GpuMeasurement<double>::Available(0.0);
  return snapshot;
}
} // namespace

TEST(TestGpuTelemetry, AvailableZeroIsDistinctFromUnsupported)
{
  const auto zero = GpuMeasurement<double>::Available(0.0);
  const auto unsupported = GpuMeasurement<double>::Unsupported();
  const auto unavailable = GpuMeasurement<double>::TemporarilyUnavailable();

  ASSERT_TRUE(zero.IsAvailable());
  EXPECT_EQ(*zero.value, 0.0);
  EXPECT_FALSE(unsupported.IsAvailable());
  EXPECT_EQ(unsupported.state, GpuMeasurementState::UNSUPPORTED);
  EXPECT_FALSE(unavailable.IsAvailable());
  EXPECT_EQ(unavailable.state, GpuMeasurementState::TEMPORARILY_UNAVAILABLE);
}

TEST(TestGpuTelemetry, RejectsUnknownAndSupersededAuthority)
{
  GpuTelemetryStore store;
  EXPECT_FALSE(store.Publish(Snapshot(1)));

  const auto first = store.PublishDeviceAuthority(Context, 101, 4);
  ASSERT_TRUE(first);
  ASSERT_TRUE(store.Publish(Snapshot(first->publicationGeneration)));
  ASSERT_NE(store.GetSnapshot(), nullptr);

  const auto replacement = store.PublishDeviceAuthority(Context, 101, 5);
  ASSERT_TRUE(replacement);
  EXPECT_NE(first->publicationGeneration, replacement->publicationGeneration);
  EXPECT_EQ(store.GetSnapshot(), nullptr);
  EXPECT_FALSE(store.Publish(Snapshot(first->publicationGeneration)));
  EXPECT_TRUE(store.Publish(Snapshot(replacement->publicationGeneration)));
}

TEST(TestGpuTelemetry, DeviceAuthorityInvalidationClearsSnapshot)
{
  GpuTelemetryStore store;
  const auto authority = store.PublishDeviceAuthority(Context, 101, 4);
  ASSERT_TRUE(authority);
  ASSERT_TRUE(store.Publish(Snapshot(authority->publicationGeneration)));

  EXPECT_FALSE(store.WithdrawDeviceAuthority(Context, 999, 4));
  ASSERT_TRUE(store.GetSnapshot());
  EXPECT_TRUE(store.WithdrawDeviceAuthority(Context, 101, 4));
  EXPECT_EQ(store.GetSnapshot(), nullptr);
  EXPECT_FALSE(store.Publish(Snapshot(authority->publicationGeneration)));
}

TEST(TestGpuTelemetry, RepeatedAuthorityDoesNotInvalidateSnapshot)
{
  GpuTelemetryStore store;
  const auto first = store.PublishDeviceAuthority(Context, 101, 4);
  ASSERT_TRUE(first);
  ASSERT_TRUE(store.Publish(Snapshot(first->publicationGeneration)));

  const auto repeated = store.PublishDeviceAuthority(Context, 101, 4);
  ASSERT_TRUE(repeated);
  EXPECT_EQ(repeated->publicationGeneration, first->publicationGeneration);
  EXPECT_NE(store.GetSnapshot(), nullptr);
}

TEST(TestGpuTelemetry, PhysicalDeviceReplacementPreservesExactIdentity)
{
  GpuTelemetryStore store;
  const auto first = store.PublishDeviceAuthority(Context, 101, 4);
  ASSERT_TRUE(first);

  const GraphicsExecutionContextIdentity secondContext{
      GraphicsBackendType::VULKAN, GraphicsPhysicalDeviceIdentity{8}, 11};
  const auto second = store.PublishDeviceAuthority(secondContext, 102, 4);
  ASSERT_TRUE(second);
  EXPECT_EQ(second->executionContext.physicalDevice, GraphicsPhysicalDeviceIdentity{8});
  EXPECT_EQ(second->ownerIdentity, 102U);
  EXPECT_NE(second->publicationGeneration, first->publicationGeneration);
}

TEST(TestGpuTelemetry, OpenGLUsesTheSameAuthorityContractAsVulkan)
{
  GpuTelemetryStore store;
  const GraphicsExecutionContextIdentity openglContext{
      GraphicsBackendType::OPENGL, GraphicsPhysicalDeviceIdentity{17}, 29};
  const auto authority = store.PublishDeviceAuthority(openglContext, 301, 42);

  ASSERT_TRUE(authority);
  EXPECT_TRUE(authority->IsValid());
  EXPECT_EQ(authority->executionContext.backendType, GraphicsBackendType::OPENGL);
  EXPECT_EQ(authority->executionContext.physicalDevice, GraphicsPhysicalDeviceIdentity{17});
  EXPECT_TRUE(store.Publish(Snapshot(authority->publicationGeneration, openglContext)));
  EXPECT_TRUE(store.WithdrawDeviceAuthority(openglContext, 301, 42));
  EXPECT_EQ(store.GetSnapshot(), nullptr);
}

TEST(TestGpuTelemetry, RejectsUnqualifiedDeviceObservation)
{
  GpuTelemetryStore store;
  EXPECT_FALSE(store.PublishDeviceAuthority({}, 301, 42));
  EXPECT_FALSE(store.GetDeviceAuthority());
  EXPECT_EQ(store.GetSnapshot(), nullptr);
}

TEST(TestGpuTelemetry, ExecutionContextReplacementAndLateWithdrawalAreQualified)
{
  GpuTelemetryStore store;
  const auto first = store.PublishDeviceAuthority(Context, 101, 4);
  ASSERT_TRUE(first);
  const GraphicsExecutionContextIdentity secondContext{GraphicsBackendType::VULKAN,
                                                        Context.physicalDevice, 12};
  const auto second = store.PublishDeviceAuthority(secondContext, 102, 5);
  ASSERT_TRUE(second);

  EXPECT_FALSE(store.WithdrawDeviceAuthority(Context, 101, 4));
  EXPECT_EQ(store.GetDeviceAuthority(), second);
}

TEST(TestGpuTelemetry, SnapshotExpiryUsesMonotonicTimestamp)
{
  auto snapshot = Snapshot(4);
  const auto now = snapshot.sampledAt;
  EXPECT_FALSE(snapshot.IsStale(now, std::chrono::seconds(2)));
  EXPECT_TRUE(snapshot.IsStale(now + std::chrono::seconds(3), std::chrono::seconds(2)));
  EXPECT_TRUE(snapshot.IsStale(now - std::chrono::seconds(1), std::chrono::seconds(2)));
}

TEST(TestGpuTelemetry, CurrentSnapshotRequiresFreshCurrentAuthorityAndKeepsZeroTemperature)
{
  GpuTelemetryStore store;
  const auto authority = store.PublishDeviceAuthority(Context, 101, 4);
  ASSERT_TRUE(authority);

  auto snapshot = Snapshot(authority->publicationGeneration);
  snapshot.temperatureCelsius = GpuMeasurement<double>::Available(0.0);
  snapshot.powerWatts = GpuMeasurement<double>::Available(0.0);
  ASSERT_TRUE(store.Publish(snapshot));

  const auto current = store.GetCurrentSnapshot(snapshot.sampledAt, std::chrono::seconds(3));
  ASSERT_TRUE(current);
  ASSERT_TRUE(current->temperatureCelsius.IsAvailable());
  EXPECT_DOUBLE_EQ(*current->temperatureCelsius.value, 0.0);
  EXPECT_TRUE(current->powerWatts.IsAvailable());
  EXPECT_FALSE(current->graphicsClockHertz.IsAvailable());

  EXPECT_FALSE(store.GetCurrentSnapshot(snapshot.sampledAt + std::chrono::seconds(4),
                                        std::chrono::seconds(3)));

  const auto replacement = store.PublishDeviceAuthority(Context, 101, 5);
  ASSERT_TRUE(replacement);
  EXPECT_FALSE(store.GetCurrentSnapshot(GpuTelemetrySnapshot::Clock::now(),
                                        std::chrono::seconds(3)));

  auto withoutTemperature = Snapshot(replacement->publicationGeneration);
  withoutTemperature.temperatureCelsius = GpuMeasurement<double>::TemporarilyUnavailable();
  ASSERT_TRUE(store.Publish(withoutTemperature));
  const auto partial = store.GetCurrentSnapshot(withoutTemperature.sampledAt,
                                                std::chrono::seconds(3));
  ASSERT_TRUE(partial);
  EXPECT_FALSE(partial->temperatureCelsius.IsAvailable());
  EXPECT_TRUE(partial->deviceGpuUtilisationPercent.IsAvailable());
}

TEST(TestGpuTelemetry, FormatsAvailableMeasurementsWithStableUnitsAndZero)
{
  EXPECT_EQ(KODI::UTILS::FormatGpuPercent(0.0), "0%");
  EXPECT_EQ(KODI::UTILS::FormatGpuPercent(15.36), "15%");
  EXPECT_EQ(KODI::UTILS::FormatGpuMemoryMiB(0), "0.0 MiB");
  EXPECT_EQ(KODI::UTILS::FormatGpuMemoryMiB(1048576), "1.0 MiB");
  EXPECT_EQ(KODI::UTILS::FormatGpuPowerWatts(44.91), "44.9 W");
  EXPECT_EQ(KODI::UTILS::FormatGpuClockMHz(2500000000ULL), "2500 MHz");
}

TEST(TestTelemetryStatistics, FirstSampleZeroAndIndependentCurrentExpiry)
{
  using Accumulator = TelemetryStatisticsAccumulator<double>;
  const auto start = Accumulator::TimePoint{} + std::chrono::seconds(10);
  Accumulator accumulator;

  ASSERT_TRUE(accumulator.AddSample(0.0, start));
  auto fresh = accumulator.Snapshot(start + std::chrono::milliseconds(500),
                                    std::chrono::seconds(1));
  ASSERT_TRUE(fresh.current);
  EXPECT_DOUBLE_EQ(fresh.current->value, 0.0);
  EXPECT_DOUBLE_EQ(*fresh.average, 0.0L);
  EXPECT_EQ(fresh.validSampleCount, 1U);
  EXPECT_EQ(fresh.minimum->sampledAt, start);
  EXPECT_EQ(fresh.maximum->sampledAt, start);

  auto expired = accumulator.Snapshot(start + std::chrono::seconds(2),
                                      std::chrono::seconds(1));
  EXPECT_FALSE(expired.current);
  EXPECT_TRUE(expired.HasHistory());
  EXPECT_EQ(expired.validSampleCount, 1U);
}

TEST(TestTelemetryStatistics, ArithmeticMeanTracksMinMaxAndRejectsDuplicateOrOlderSamples)
{
  using Accumulator = TelemetryStatisticsAccumulator<double>;
  const auto start = Accumulator::TimePoint{} + std::chrono::seconds(20);
  Accumulator accumulator;

  ASSERT_TRUE(accumulator.AddSample(10.0, start));
  EXPECT_FALSE(accumulator.AddSample(1000.0, start));
  EXPECT_FALSE(accumulator.AddSample(-1000.0, start - std::chrono::milliseconds(1)));
  ASSERT_TRUE(accumulator.AddSample(30.0, start + std::chrono::seconds(3)));
  ASSERT_TRUE(accumulator.AddSample(20.0, start + std::chrono::seconds(4)));

  const auto stats = accumulator.Snapshot(start + std::chrono::seconds(4),
                                          std::chrono::seconds(2));
  ASSERT_TRUE(stats.current);
  EXPECT_DOUBLE_EQ(stats.current->value, 20.0);
  EXPECT_DOUBLE_EQ(*stats.average, 20.0L);
  EXPECT_DOUBLE_EQ(stats.minimum->value, 10.0);
  EXPECT_EQ(stats.minimum->sampledAt, start);
  EXPECT_DOUBLE_EQ(stats.maximum->value, 30.0);
  EXPECT_EQ(stats.maximum->sampledAt, start + std::chrono::seconds(3));
  EXPECT_EQ(stats.validSampleCount, 3U);
  EXPECT_EQ(stats.observedDuration, Accumulator::Duration::zero());
}

TEST(TestTelemetryStatistics, IntervalRatesUseTimeWeightedAverageAndAccumulateCoverage)
{
  using Accumulator = TelemetryStatisticsAccumulator<double>;
  const auto start = Accumulator::TimePoint{} + std::chrono::seconds(30);
  Accumulator accumulator;

  ASSERT_TRUE(accumulator.AddTimeWeighted(10.0, start + std::chrono::seconds(1),
                                          std::chrono::seconds(1)));
  ASSERT_TRUE(accumulator.AddTimeWeighted(30.0, start + std::chrono::seconds(4),
                                          std::chrono::seconds(3)));
  const auto stats = accumulator.Snapshot(start + std::chrono::seconds(4),
                                          std::chrono::seconds(2));

  ASSERT_TRUE(stats.average);
  EXPECT_DOUBLE_EQ(*stats.average, 25.0L);
  EXPECT_EQ(stats.observedDuration, std::chrono::seconds(4));
  EXPECT_EQ(stats.validSampleCount, 2U);
  EXPECT_FALSE(accumulator.AddTimeWeighted(99.0, start + std::chrono::seconds(5),
                                           Accumulator::Duration::zero()));
}

TEST(TestTelemetryStatistics, InvalidSamplesPreserveHistoryAndNeverCreateArtificialZero)
{
  using Accumulator = TelemetryStatisticsAccumulator<double>;
  const auto start = Accumulator::TimePoint{} + std::chrono::seconds(40);
  Accumulator accumulator;

  EXPECT_FALSE(accumulator.AddSample(std::numeric_limits<double>::quiet_NaN(), start));
  EXPECT_FALSE(accumulator.AddSample(std::numeric_limits<double>::infinity(), start));
  EXPECT_FALSE(accumulator.Snapshot(start, std::chrono::seconds(1)).HasHistory());

  ASSERT_TRUE(accumulator.AddSample(42.0, start));
  accumulator.InvalidateCurrent();
  const auto invalidated = accumulator.Snapshot(start, std::chrono::seconds(1));
  EXPECT_FALSE(invalidated.current);
  EXPECT_TRUE(invalidated.HasHistory());
  EXPECT_DOUBLE_EQ(*invalidated.average, 42.0L);
  EXPECT_DOUBLE_EQ(invalidated.minimum->value, 42.0);
  EXPECT_DOUBLE_EQ(invalidated.maximum->value, 42.0);
}

TEST(TestTelemetryStatistics, ResetAndLongRunningAccumulationRemainBoundedAndStable)
{
  using Accumulator = TelemetryStatisticsAccumulator<double>;
  const auto start = Accumulator::TimePoint{} + std::chrono::seconds(50);
  Accumulator accumulator;
  constexpr uint64_t Samples = 20000;
  for (uint64_t index = 0; index < Samples; ++index)
  {
    const double value = (index & 1U) ? 1.0 : 3.0;
    ASSERT_TRUE(accumulator.AddSample(value, start + std::chrono::nanoseconds(index + 1)));
  }
  const auto stats = accumulator.Snapshot(start + std::chrono::seconds(1),
                                          std::chrono::seconds(1));
  ASSERT_TRUE(stats.average);
  EXPECT_DOUBLE_EQ(*stats.average, 2.0L);
  EXPECT_EQ(stats.validSampleCount, Samples);

  accumulator.Reset();
  EXPECT_FALSE(accumulator.Snapshot(start + std::chrono::seconds(1),
                                    std::chrono::seconds(1)).HasHistory());
  EXPECT_TRUE(accumulator.AddSample(7.0, start + std::chrono::seconds(2)));
}
