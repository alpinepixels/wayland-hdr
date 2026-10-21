/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/VideoPlayer/DVDClock.h"
#include "cores/VideoPlayer/Interface/TimingConstants.h"
#include "cores/VideoPlayer/Interface/TimingConstants.h"
#include "cores/VideoPlayer/VideoRenderers/PresentationTimingSnapshot.h"
#include "cores/VideoPlayer/VideoRenderers/PresentationScheduler.h"

#include <gtest/gtest.h>

#include <cmath>
#include <atomic>
#include <limits>
#include <type_traits>

using namespace KODI::VIDEO;

namespace
{
int64_t RationalFrameTicks(uint64_t frameIndex, int64_t denominator = 60000)
{
  constexpr int64_t numerator = static_cast<int64_t>(DVD_TIME_BASE) * 1001;
  return static_cast<int64_t>((frameIndex * numerator + denominator / 2) / denominator);
}

int64_t RationalHostTicks(uint64_t frameIndex,
                          int64_t hostFrequency,
                          long double fpsDenominator = 60000.0L)
{
  constexpr long double numerator = 1001.0L;
  return static_cast<int64_t>(std::llround(
      static_cast<long double>(frameIndex) * numerator * hostFrequency / fpsDenominator));
}
} // namespace

class CTestDVDClockPlaybackGenerationAccess
{
public:
  static uint64_t Generation(CDVDClock& clock)
  {
    std::unique_lock lock(clock.m_critSection);
    return clock.m_playbackStateGeneration;
  }

  static void RecordReferenceClockSpeedChange(CDVDClock& clock, bool changed)
  {
    clock.RecordReferenceClockSpeedChange(changed);
  }
};

namespace
{
PresentationTimingSample Sample()
{
  PresentationTimingSample sample;
  sample.mediaTime = 1234567.125;
  sample.absoluteTime = 7654321.875;
  sample.playbackSpeed = 1.001;
  sample.timelineGeneration = 7;
  sample.playbackStateGeneration = 11;
  sample.displayLatency = 17345.625;
  sample.vsyncAdjustment = -417.375;
  sample.frameDuration = 41708.375;
  sample.lateFrameCount = 3;
  sample.lateFrameHistory = 29;
  return sample;
}

PresentationTimingSnapshot Snapshot(const PresentationTimingSample& sample)
{
  auto construction = CreatePresentationTimingSnapshot(sample);
  return *construction.snapshot;
}
} // namespace

static_assert(!std::is_default_constructible_v<PresentationTimingSnapshot>);
static_assert(!std::is_default_constructible_v<PresentationSchedulerSnapshot>);

TEST(TestPresentationTimingSnapshot, ConstructionCopiesEveryValueDeterministically)
{
  const auto sample = Sample();
  const auto first = Snapshot(sample);
  const auto second = Snapshot(sample);

  EXPECT_DOUBLE_EQ(first.MediaTime(), second.MediaTime());
  EXPECT_DOUBLE_EQ(first.AbsoluteTime(), second.AbsoluteTime());
  EXPECT_DOUBLE_EQ(first.PlaybackSpeed(), second.PlaybackSpeed());
  EXPECT_EQ(first.Direction(), second.Direction());
  EXPECT_EQ(first.TimelineGeneration(), second.TimelineGeneration());
  EXPECT_EQ(first.PlaybackStateGeneration(), second.PlaybackStateGeneration());
  EXPECT_EQ(first.LateFrameCount(), second.LateFrameCount());
  EXPECT_EQ(first.LateFrameHistory(), second.LateFrameHistory());
}

TEST(TestPresentationTimingSnapshot, PauseAndResumeInvalidateObservedPlaybackState)
{
  auto paused = Sample();
  paused.paused = true;
  const auto snapshot = Snapshot(paused);
  EXPECT_TRUE(snapshot.IsPaused());
  EXPECT_EQ(ValidatePresentationTimingSnapshot(snapshot, paused),
            PresentationTimingValidity::CURRENT);

  auto resumed = paused;
  resumed.paused = false;
  resumed.playbackStateGeneration++;
  EXPECT_EQ(ValidatePresentationTimingSnapshot(snapshot, resumed),
            PresentationTimingValidity::STALE_PLAYBACK_STATE);
}

TEST(TestPresentationTimingSnapshot, ForwardReverseAndSpeedAreIndependentFacts)
{
  auto forward = Sample();
  const auto snapshot = Snapshot(forward);

  auto reverse = forward;
  reverse.direction = PresentationDirection::REVERSE;
  reverse.playbackSpeed = -2.0;
  reverse.playbackStateGeneration++;
  EXPECT_EQ(ValidatePresentationTimingSnapshot(snapshot, reverse),
            PresentationTimingValidity::STALE_PLAYBACK_STATE);
}

TEST(TestPresentationTimingSnapshot, TimelineAndStateGenerationInvalidateSnapshot)
{
  auto current = Sample();
  const auto snapshot = Snapshot(current);

  current.timelineGeneration++;
  EXPECT_EQ(ValidatePresentationTimingSnapshot(snapshot, current),
            PresentationTimingValidity::STALE_TIMELINE);

  current = Sample();
  current.playbackStateGeneration++;
  EXPECT_EQ(ValidatePresentationTimingSnapshot(snapshot, current),
            PresentationTimingValidity::STALE_PLAYBACK_STATE);
}

TEST(TestPresentationTimingSnapshot, LatencyVsyncAndFrameDurationRetainDoublePrecision)
{
  auto sample = Sample();
  sample.displayLatency = std::nextafter(sample.displayLatency, INFINITY);
  sample.vsyncAdjustment = std::nextafter(sample.vsyncAdjustment, -INFINITY);
  sample.frameDuration = std::nextafter(sample.frameDuration, INFINITY);
  const auto snapshot = Snapshot(sample);

  EXPECT_DOUBLE_EQ(snapshot.DisplayLatency(), sample.displayLatency);
  EXPECT_DOUBLE_EQ(snapshot.VsyncAdjustment(), sample.vsyncAdjustment);
  EXPECT_DOUBLE_EQ(snapshot.FrameDuration(), sample.frameDuration);
}

TEST(TestPresentationTimingSnapshot, RecoveryAndDiscontinuityRemainDistinctFacts)
{
  auto sample = Sample();
  sample.discontinuity = true;
  sample.recovering = true;
  const auto snapshot = Snapshot(sample);
  EXPECT_TRUE(snapshot.HasDiscontinuity());
  EXPECT_TRUE(snapshot.IsRecovering());

  auto current = sample;
  current.discontinuity = false;
  current.playbackStateGeneration++;
  EXPECT_EQ(ValidatePresentationTimingSnapshot(snapshot, current),
            PresentationTimingValidity::STALE_PLAYBACK_STATE);
  current = sample;
  current.discontinuity = true;
  current.recovering = false;
  current.playbackStateGeneration++;
  EXPECT_EQ(ValidatePresentationTimingSnapshot(snapshot, current),
            PresentationTimingValidity::STALE_PLAYBACK_STATE);
}

TEST(TestPresentationTimingSnapshot, ClockCorrectionIsDataOnly)
{
  const ClockCorrectionRequest request{ClockCorrectionType::ADJUST, -125.75};
  EXPECT_EQ(request.type, ClockCorrectionType::ADJUST);
  EXPECT_DOUBLE_EQ(request.targetMediaTime, -125.75);
}

TEST(TestPresentationTimingSnapshot, UnchangedCurrentFactsKeepSnapshotValid)
{
  const auto current = Sample();
  const auto snapshot = Snapshot(current);
  EXPECT_EQ(ValidatePresentationTimingSnapshot(snapshot, current),
            PresentationTimingValidity::CURRENT);
}

TEST(TestPresentationTimingSnapshot, RejectsZeroGenerations)
{
  auto sample = Sample();
  sample.timelineGeneration = 0;
  auto result = CreatePresentationTimingSnapshot(sample);
  EXPECT_EQ(result.validity, PresentationTimingSampleValidity::ZERO_TIMELINE_GENERATION);
  EXPECT_FALSE(result.snapshot.has_value());

  sample = Sample();
  sample.playbackStateGeneration = 0;
  result = CreatePresentationTimingSnapshot(sample);
  EXPECT_EQ(result.validity,
            PresentationTimingSampleValidity::ZERO_PLAYBACK_STATE_GENERATION);
  EXPECT_FALSE(result.snapshot.has_value());
}

TEST(TestPresentationTimingSnapshot, RejectsContradictoryDirectionAndSpeed)
{
  auto sample = Sample();
  sample.direction = PresentationDirection::REVERSE;
  auto result = CreatePresentationTimingSnapshot(sample);
  EXPECT_EQ(result.validity,
            PresentationTimingSampleValidity::INCONSISTENT_SPEED_DIRECTION);
  EXPECT_FALSE(result.snapshot.has_value());

  sample.playbackSpeed = -1.0;
  sample.direction = PresentationDirection::FORWARD;
  result = CreatePresentationTimingSnapshot(sample);
  EXPECT_EQ(result.validity,
            PresentationTimingSampleValidity::INCONSISTENT_SPEED_DIRECTION);
}

TEST(TestPresentationTimingSnapshot, RejectsNonfiniteValues)
{
  auto sample = Sample();
  sample.mediaTime = std::numeric_limits<double>::quiet_NaN();
  EXPECT_EQ(CreatePresentationTimingSnapshot(sample).validity,
            PresentationTimingSampleValidity::NONFINITE_MEDIA_TIME);

  sample = Sample();
  sample.absoluteTime = std::numeric_limits<double>::infinity();
  EXPECT_EQ(CreatePresentationTimingSnapshot(sample).validity,
            PresentationTimingSampleValidity::NONFINITE_ABSOLUTE_TIME);

  sample = Sample();
  sample.playbackSpeed = -std::numeric_limits<double>::infinity();
  EXPECT_EQ(CreatePresentationTimingSnapshot(sample).validity,
            PresentationTimingSampleValidity::NONFINITE_PLAYBACK_SPEED);

  sample = Sample();
  sample.displayLatency = std::numeric_limits<double>::quiet_NaN();
  EXPECT_EQ(CreatePresentationTimingSnapshot(sample).validity,
            PresentationTimingSampleValidity::NONFINITE_DISPLAY_LATENCY);

  sample = Sample();
  sample.vsyncAdjustment = std::numeric_limits<double>::infinity();
  EXPECT_EQ(CreatePresentationTimingSnapshot(sample).validity,
            PresentationTimingSampleValidity::NONFINITE_VSYNC_ADJUSTMENT);

  const auto snapshot = Snapshot(Sample());
  EXPECT_EQ(ValidatePresentationTimingSnapshot(snapshot, sample),
            PresentationTimingValidity::INVALID_CURRENT_SAMPLE);
}

TEST(TestPresentationTimingSnapshot, RejectsInvalidFrameDuration)
{
  auto sample = Sample();
  sample.frameDuration = 0.0;
  EXPECT_EQ(CreatePresentationTimingSnapshot(sample).validity,
            PresentationTimingSampleValidity::INVALID_FRAME_DURATION);
  sample.frameDuration = -1.0;
  EXPECT_EQ(CreatePresentationTimingSnapshot(sample).validity,
            PresentationTimingSampleValidity::INVALID_FRAME_DURATION);
  sample.frameDuration = std::numeric_limits<double>::infinity();
  EXPECT_EQ(CreatePresentationTimingSnapshot(sample).validity,
            PresentationTimingSampleValidity::INVALID_FRAME_DURATION);
}

TEST(TestPresentationTimingSnapshot, SpeedChangeRequiresPlaybackStateGenerationAdvance)
{
  const auto original = Sample();
  const auto snapshot = Snapshot(original);

  auto changed = original;
  changed.playbackSpeed = 2.0;
  changed.playbackStateGeneration++;
  EXPECT_EQ(ValidatePresentationTimingSnapshot(snapshot, changed),
            PresentationTimingValidity::STALE_PLAYBACK_STATE);
}

TEST(TestPresentationTimingSnapshot, SpeedMismatchWithoutGenerationAdvanceIsContractViolation)
{
  const auto original = Sample();
  const auto snapshot = Snapshot(original);

  auto broken = original;
  broken.playbackSpeed = 2.0;
  EXPECT_EQ(ValidatePresentationTimingSnapshot(snapshot, broken),
            PresentationTimingValidity::PLAYBACK_STATE_GENERATION_CONTRACT_VIOLATION);
}

TEST(TestPresentationTimingSnapshot, AcceptsKodiPausedSpeedSemantics)
{
  auto retainedSpeed = Sample();
  retainedSpeed.paused = true;
  EXPECT_EQ(CreatePresentationTimingSnapshot(retainedSpeed).validity,
            PresentationTimingSampleValidity::VALID);

  auto zeroSpeed = retainedSpeed;
  zeroSpeed.playbackSpeed = 0.0;
  zeroSpeed.direction = PresentationDirection::FORWARD;
  EXPECT_EQ(CreatePresentationTimingSnapshot(zeroSpeed).validity,
            PresentationTimingSampleValidity::VALID);
}

TEST(TestPresentationTimingSnapshot, InjectedRunningClockTracksRational5994Cadence)
{
  constexpr int64_t hostOrigin = 10'000'000'000LL;
  std::atomic<int64_t> hostTicks{hostOrigin};
  CDVDClock clock([&hostTicks] { return hostTicks.load(); });
  clock.Discontinuity(0.0);
  clock.SetTimelineGeneration(23);

  const int64_t hostFrequency = static_cast<int64_t>(clock.GetFrequency());
  ASSERT_GT(hostFrequency, 0);
  double previousMediaTime = -1.0;
  for (uint64_t frameIndex = 0; frameIndex <= 1200; ++frameIndex)
  {
    // Derive each counter value from the absolute frame index. This avoids accumulating
    // per-frame integer rounding in either the media PTS or host-counter domain.
    hostTicks.store(hostOrigin + RationalHostTicks(frameIndex, hostFrequency));
    const auto timing = clock.GetTimingSnapshot(false);
    const auto expectedPts = RationalFrameTicks(frameIndex);

    EXPECT_FALSE(timing.paused);
    EXPECT_DOUBLE_EQ(timing.playbackSpeed, 1.0);
    EXPECT_EQ(timing.timelineGeneration, 23U);
    EXPECT_NEAR(timing.mediaTime, static_cast<double>(expectedPts), 1.0)
        << "frameIndex=" << frameIndex << " exactRationalPts=" << expectedPts;
    EXPECT_GE(timing.mediaTime, previousMediaTime);
    previousMediaTime = timing.mediaTime;
  }
}

TEST(TestPresentationTimingSnapshot, InjectedRunningClockTracksRational23976Cadence)
{
  constexpr int64_t hostOrigin = 30'000'000'000LL;
  std::atomic<int64_t> hostTicks{hostOrigin};
  CDVDClock clock([&hostTicks] { return hostTicks.load(); });
  clock.Discontinuity(0.0);
  clock.SetTimelineGeneration(24);

  const int64_t hostFrequency = static_cast<int64_t>(clock.GetFrequency());
  ASSERT_GT(hostFrequency, 0);
  double previousMediaTime = -1.0;
  for (uint64_t frameIndex = 0; frameIndex <= 1200; ++frameIndex)
  {
    hostTicks.store(hostOrigin + RationalHostTicks(frameIndex, hostFrequency, 24000.0L));
    const auto timing = clock.GetTimingSnapshot(false);
    const auto expectedPts = RationalFrameTicks(frameIndex, 24000);

    EXPECT_EQ(timing.timelineGeneration, 24U);
    EXPECT_NEAR(timing.mediaTime, static_cast<double>(expectedPts), 1.0)
        << "frameIndex=" << frameIndex << " exactRationalPts=" << expectedPts;
    EXPECT_GE(timing.mediaTime, previousMediaTime);
    previousMediaTime = timing.mediaTime;
  }
}

TEST(TestPresentationTimingSnapshot, InjectedRunningClockPreservesPauseResumeAndTimeline)
{
  constexpr int64_t hostOrigin = 20'000'000'000LL;
  std::atomic<int64_t> hostTicks{hostOrigin};
  CDVDClock clock([&hostTicks] { return hostTicks.load(); });
  clock.Discontinuity(0.0);
  clock.SetTimelineGeneration(4);
  const int64_t hostFrequency = static_cast<int64_t>(clock.GetFrequency());

  hostTicks.store(hostOrigin + RationalHostTicks(12, hostFrequency));
  const auto beforePause = clock.GetTimingSnapshot(false);
  ASSERT_FALSE(beforePause.paused);
  ASSERT_DOUBLE_EQ(beforePause.playbackSpeed, 1.0);

  clock.SetSpeed(DVD_PLAYSPEED_PAUSE);
  const auto paused = clock.GetTimingSnapshot(false);
  ASSERT_TRUE(paused.paused);
  hostTicks.store(hostOrigin + RationalHostTicks(40, hostFrequency));
  EXPECT_DOUBLE_EQ(clock.GetTimingSnapshot(false).mediaTime, paused.mediaTime);

  clock.SetSpeed(DVD_PLAYSPEED_NORMAL);
  const auto resumed = clock.GetTimingSnapshot(false);
  EXPECT_FALSE(resumed.paused);
  EXPECT_DOUBLE_EQ(resumed.playbackSpeed, 1.0);
  EXPECT_NEAR(resumed.mediaTime, paused.mediaTime, 1.0);
  clock.SetTimelineGeneration(5);
  hostTicks.store(hostOrigin + RationalHostTicks(41, hostFrequency));
  const auto afterResume = clock.GetTimingSnapshot(false);
  EXPECT_FALSE(afterResume.paused);
  EXPECT_EQ(afterResume.timelineGeneration, 5U);
  EXPECT_GT(afterResume.mediaTime, resumed.mediaTime);
}

TEST(TestDVDClockPlaybackGeneration, IdempotentSpeedRequestsDoNotAdvance)
{
  CDVDClock clock;
  clock.GetTimingSnapshot();
  const uint64_t initial = CTestDVDClockPlaybackGenerationAccess::Generation(clock);

  clock.SetSpeed(DVD_PLAYSPEED_NORMAL);
  EXPECT_EQ(CTestDVDClockPlaybackGenerationAccess::Generation(clock), initial);

  clock.SetSpeed(DVD_PLAYSPEED_NORMAL * 2);
  EXPECT_EQ(CTestDVDClockPlaybackGenerationAccess::Generation(clock), initial + 1);
  clock.SetSpeed(DVD_PLAYSPEED_NORMAL * 2);
  EXPECT_EQ(CTestDVDClockPlaybackGenerationAccess::Generation(clock), initial + 1);
}

TEST(TestDVDClockPlaybackGeneration, PauseAndPostPauseSpeedAdvanceOncePerChange)
{
  CDVDClock clock;
  clock.GetTimingSnapshot();
  const uint64_t initial = CTestDVDClockPlaybackGenerationAccess::Generation(clock);

  clock.Pause(true);
  EXPECT_EQ(CTestDVDClockPlaybackGenerationAccess::Generation(clock), initial + 1);
  clock.Pause(true);
  EXPECT_EQ(CTestDVDClockPlaybackGenerationAccess::Generation(clock), initial + 1);

  clock.SetSpeed(DVD_PLAYSPEED_NORMAL * 2);
  EXPECT_EQ(CTestDVDClockPlaybackGenerationAccess::Generation(clock), initial + 2);
  clock.SetSpeed(DVD_PLAYSPEED_NORMAL * 2);
  EXPECT_EQ(CTestDVDClockPlaybackGenerationAccess::Generation(clock), initial + 2);

  clock.Pause(false);
  EXPECT_EQ(CTestDVDClockPlaybackGenerationAccess::Generation(clock), initial + 3);
  clock.Pause(false);
  EXPECT_EQ(CTestDVDClockPlaybackGenerationAccess::Generation(clock), initial + 3);
}

TEST(TestDVDClockPlaybackGeneration, SpeedAndVsyncAdjustmentsAdvanceOnlyWhenChanged)
{
  CDVDClock clock;
  clock.GetTimingSnapshot();
  const uint64_t initial = CTestDVDClockPlaybackGenerationAccess::Generation(clock);

  clock.SetSpeedAdjust(0.01);
  EXPECT_EQ(CTestDVDClockPlaybackGenerationAccess::Generation(clock), initial + 1);
  clock.SetSpeedAdjust(0.01);
  EXPECT_EQ(CTestDVDClockPlaybackGenerationAccess::Generation(clock), initial + 1);
  clock.SetSpeedAdjust(0.0);
  EXPECT_EQ(CTestDVDClockPlaybackGenerationAccess::Generation(clock), initial + 2);

  clock.SetVsyncAdjust(125.0);
  EXPECT_EQ(CTestDVDClockPlaybackGenerationAccess::Generation(clock), initial + 3);
  clock.SetVsyncAdjust(125.0);
  EXPECT_EQ(CTestDVDClockPlaybackGenerationAccess::Generation(clock), initial + 3);
}

TEST(TestDVDClockPlaybackGeneration, ResetAdvanceAndDiscontinuityTrackEffectiveChanges)
{
  CDVDClock clock;
  clock.GetTimingSnapshot();
  const uint64_t initial = CTestDVDClockPlaybackGenerationAccess::Generation(clock);

  clock.Reset();
  EXPECT_EQ(CTestDVDClockPlaybackGenerationAccess::Generation(clock), initial + 1);
  clock.Reset();
  EXPECT_EQ(CTestDVDClockPlaybackGenerationAccess::Generation(clock), initial + 1);
  clock.GetTimingSnapshot();

  clock.Pause(true);
  const uint64_t paused = CTestDVDClockPlaybackGenerationAccess::Generation(clock);
  clock.Advance(0.0);
  EXPECT_EQ(CTestDVDClockPlaybackGenerationAccess::Generation(clock), paused);
  clock.Advance(1000.0);
  EXPECT_EQ(CTestDVDClockPlaybackGenerationAccess::Generation(clock), paused + 1);

  clock.Pause(false);
  const uint64_t resumed = CTestDVDClockPlaybackGenerationAccess::Generation(clock);
  clock.Discontinuity(100.0, 200.0);
  EXPECT_EQ(CTestDVDClockPlaybackGenerationAccess::Generation(clock), resumed + 1);
  clock.Discontinuity(100.0, 200.0);
  EXPECT_EQ(CTestDVDClockPlaybackGenerationAccess::Generation(clock), resumed + 1);
}

TEST(TestDVDClockPlaybackGeneration, TimelineGenerationRemainsIndependentAuthority)
{
  CDVDClock clock;
  clock.GetTimingSnapshot();
  const uint64_t initial = CTestDVDClockPlaybackGenerationAccess::Generation(clock);

  clock.SetTimelineGeneration(7);
  clock.SetTimelineGeneration(7);
  EXPECT_EQ(clock.GetTimelineGeneration(), 7U);
  EXPECT_EQ(CTestDVDClockPlaybackGenerationAccess::Generation(clock), initial);
}

TEST(TestDVDClockPlaybackGeneration, ReferenceClockReportsAuthoritativeEffectiveChanges)
{
  CDVDClock clock;
  clock.GetTimingSnapshot();
  const uint64_t initial = CTestDVDClockPlaybackGenerationAccess::Generation(clock);

  CTestDVDClockPlaybackGenerationAccess::RecordReferenceClockSpeedChange(clock, false);
  EXPECT_EQ(CTestDVDClockPlaybackGenerationAccess::Generation(clock), initial);
  CTestDVDClockPlaybackGenerationAccess::RecordReferenceClockSpeedChange(clock, true);
  EXPECT_EQ(CTestDVDClockPlaybackGenerationAccess::Generation(clock), initial + 1);
}

TEST(TestDVDClockPlaybackGeneration, EffectiveReferenceRateChangeInvalidatesOldSnapshot)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  const DVDClockTimingSnapshot oldClock = clock.GetTimingSnapshot();
  PresentationTimingSample oldSample;
  oldSample.mediaTime = oldClock.mediaTime;
  oldSample.absoluteTime = oldClock.absoluteTime;
  oldSample.playbackSpeed = oldClock.playbackSpeed;
  oldSample.timelineGeneration = oldClock.timelineGeneration;
  oldSample.playbackStateGeneration = oldClock.playbackStateGeneration;
  oldSample.frameDuration = 40000.0;
  const PresentationTimingSnapshot oldSnapshot = Snapshot(oldSample);

  CTestDVDClockPlaybackGenerationAccess::RecordReferenceClockSpeedChange(clock, true);
  const DVDClockTimingSnapshot currentClock = clock.GetTimingSnapshot();
  auto currentSample = oldSample;
  currentSample.mediaTime = currentClock.mediaTime;
  currentSample.absoluteTime = currentClock.absoluteTime;
  currentSample.playbackSpeed = currentClock.playbackSpeed;
  currentSample.playbackStateGeneration = currentClock.playbackStateGeneration;
  EXPECT_EQ(ValidatePresentationTimingSnapshot(oldSnapshot, currentSample),
            PresentationTimingValidity::STALE_PLAYBACK_STATE);
}
