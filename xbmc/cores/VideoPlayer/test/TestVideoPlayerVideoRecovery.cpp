/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/VideoPlayerVideo.h"
#include "cores/VideoPlayer/VideoOutputWaitPolicy.h"

#include <gtest/gtest.h>

namespace
{
struct OutputStages
{
  bool configured{false};
  bool policyResolved{false};
  bool reserved{false};
  bool submitted{false};
};

OutputStages ApplyRecoveryOrdering(bool forceNextPicture,
                                   double recoveryBoundaryPts,
                                   double picturePts)
{
  OutputStages stages;
  if (IsStaleRecoveryPicture(forceNextPicture, recoveryBoundaryPts, picturePts))
    return stages;

  stages.configured = true;
  stages.policyResolved = true;
  stages.reserved = true;
  stages.submitted = true;
  return stages;
}
} // namespace

TEST(TestVideoPlayerVideoRecovery, StaleForceNextStopsBeforeConfigurationAndSubmission)
{
  const auto stages = ApplyRecoveryOrdering(true, 100.0, 99.0);

  EXPECT_FALSE(stages.configured);
  EXPECT_FALSE(stages.policyResolved);
  EXPECT_FALSE(stages.reserved);
  EXPECT_FALSE(stages.submitted);
}

TEST(TestVideoPlayerVideoRecovery, BoundaryFrameMayConfigureAndSubmit)
{
  const auto stages = ApplyRecoveryOrdering(true, 100.0, 100.0);

  EXPECT_TRUE(stages.configured);
  EXPECT_TRUE(stages.policyResolved);
  EXPECT_TRUE(stages.reserved);
  EXPECT_TRUE(stages.submitted);
}

TEST(TestVideoPlayerVideoRecovery, LaterRecoveryFrameMayConfigureAndSubmit)
{
  const auto stages = ApplyRecoveryOrdering(true, 100.0, 101.0);

  EXPECT_TRUE(stages.configured);
  EXPECT_TRUE(stages.submitted);
}

TEST(TestVideoPlayerVideoRecovery, NormalOutputOrderingIsUnchanged)
{
  const auto stages = ApplyRecoveryOrdering(false, 100.0, 99.0);

  EXPECT_TRUE(stages.configured);
  EXPECT_TRUE(stages.policyResolved);
  EXPECT_TRUE(stages.reserved);
  EXPECT_TRUE(stages.submitted);
}

TEST(TestVideoPlayerVideoRecovery, AvailableBufferPermitsPictureSubmission)
{
  EXPECT_FALSE(
      ShouldRetryVideoOutput(CRenderManager::BufferWaitResult::AVAILABLE));
}

TEST(TestVideoPlayerVideoRecovery, PausedSatisfiedPictureIsRetainedForResume)
{
  EXPECT_TRUE(ShouldRetryVideoOutput(
      CRenderManager::BufferWaitResult::ALREADY_SATISFIED));
}

TEST(TestVideoPlayerVideoRecovery, NonAvailableBufferResultsRetainPicture)
{
  EXPECT_TRUE(
      ShouldRetryVideoOutput(CRenderManager::BufferWaitResult::TIMEOUT));
  EXPECT_TRUE(
      ShouldRetryVideoOutput(CRenderManager::BufferWaitResult::INTERRUPTED));
  EXPECT_TRUE(
      ShouldRetryVideoOutput(CRenderManager::BufferWaitResult::STOPPED));
  EXPECT_TRUE(ShouldRetryVideoOutput(
      CRenderManager::BufferWaitResult::ADMISSION_CLOSED));
}

TEST(TestVideoPlayerVideoRecovery, StartupReopenWithoutBoundaryContinuesConvergence)
{
  EXPECT_FALSE(ShouldWaitForDecoderRecoveryBoundary(false, true));
}

TEST(TestVideoPlayerVideoRecovery, ReopenWithOwnedBoundaryContinuesConvergence)
{
  EXPECT_FALSE(ShouldWaitForDecoderRecoveryBoundary(true, false));
}

TEST(TestVideoPlayerVideoRecovery, MidPlaybackReopenWithoutBoundaryWaits)
{
  EXPECT_TRUE(ShouldWaitForDecoderRecoveryBoundary(false, false));
}

TEST(TestVideoPlayerVideoRecovery, SynchronousInvalidatingFlushWaitsForBoundary)
{
  EXPECT_TRUE(ShouldBeginBoundaryWaitAfterFlush(true, VideoFlushPolicy::INVALIDATE));
}

TEST(TestVideoPlayerVideoRecovery, PreservingFlushDoesNotWaitForBoundary)
{
  EXPECT_FALSE(ShouldBeginBoundaryWaitAfterFlush(true, VideoFlushPolicy::PRESERVE));
}

TEST(TestVideoPlayerVideoRecovery, InvalidatingFlushUsesSynchronousBoundarySemantics)
{
  EXPECT_TRUE(ShouldBeginBoundaryWaitAfterFlush(true, VideoFlushPolicy::INVALIDATE));
  EXPECT_FALSE(ShouldBeginBoundaryWaitAfterFlush(true, VideoFlushPolicy::PRESERVE));
}

TEST(TestVideoPlayerVideoRecovery, AsynchronousInvalidatingFlushDoesNotWaitForBoundary)
{
  EXPECT_FALSE(ShouldBeginBoundaryWaitAfterFlush(false, VideoFlushPolicy::INVALIDATE));
}

TEST(TestVideoPlayerVideoRecovery, WaitingForBoundaryDiscardsUntilConvergence)
{
  CDecoderRecoveryState recovery;
  recovery.BeginWaitingForBoundary();
  recovery.DiscardDependentPacket();

  EXPECT_TRUE(recovery.IsWaitingForBoundary());
  EXPECT_EQ(recovery.DiscardedPacketCount(), 1U);

  recovery.BeginConvergence();
  EXPECT_FALSE(recovery.IsWaitingForBoundary());
}

TEST(TestVideoPlayerVideoRecovery, StableNormalPauseDoesNotPollDecoderOutput)
{
  EXPECT_FALSE(ShouldPollDecoderOutput(
      DVD_PLAYSPEED_PAUSE, true, false, true, false));
}

TEST(TestVideoPlayerVideoRecovery, PausedRecoveryPollsDecoderOutput)
{
  EXPECT_TRUE(ShouldPollDecoderOutput(
      DVD_PLAYSPEED_PAUSE, true, false, true, true));
}

TEST(TestVideoPlayerVideoRecovery, RecoveryCompletionStopsPausedPolling)
{
  EXPECT_TRUE(ShouldPollDecoderOutput(
      DVD_PLAYSPEED_PAUSE, true, false, true, true));
  EXPECT_FALSE(ShouldPollDecoderOutput(
      DVD_PLAYSPEED_PAUSE, true, false, true, false));
}

TEST(TestVideoPlayerVideoRecovery, PlayingPollingSemanticsRemainUnchanged)
{
  EXPECT_TRUE(ShouldPollDecoderOutput(
      DVD_PLAYSPEED_NORMAL, false, false, true, false));
  EXPECT_TRUE(ShouldPollDecoderOutput(
      DVD_PLAYSPEED_PAUSE, false, false, false, false));
  EXPECT_FALSE(ShouldPollDecoderOutput(
      DVD_PLAYSPEED_PAUSE, false, false, true, false));
}

TEST(TestVideoPlayerVideoRecovery, StartupOrOutOfSyncPollingRemainsEnabled)
{
  EXPECT_TRUE(ShouldPollDecoderOutput(
      DVD_PLAYSPEED_PAUSE, false, false, false, false));
}

TEST(TestVideoPlayerVideoRecovery, FrameAdvanceWhilePausedRemainsGated)
{
  EXPECT_FALSE(ShouldPollDecoderOutput(
      DVD_PLAYSPEED_PAUSE, true, true, true, false));
}
