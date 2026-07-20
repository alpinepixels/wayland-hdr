/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/VideoPlayer/VideoRenderers/PresentationTimingSnapshot.h"
#include "cores/VideoPlayer/VideoRenderers/PresentationScheduler.h"

#include <gtest/gtest.h>

#include <cmath>
#include <limits>
#include <type_traits>

using namespace KODI::VIDEO;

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
