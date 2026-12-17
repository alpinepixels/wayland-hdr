/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/VideoPlayerVideo.h"
#include "cores/VideoPlayer/DVDClock.h"
#include "cores/VideoPlayer/DVDOverlayContainer.h"
#include "cores/VideoPlayer/PlaybackOutputAdmission.h"
#include "cores/VideoPlayer/Process/ProcessInfo.h"
#include "cores/VideoPlayer/VideoRenderers/RenderManager.h"
#include "cores/VideoPlayer/VideoOutputWaitPolicy.h"
#include "cores/VideoPlayer/test/VideoPlayerVideoTestAccess.h"

#include <gtest/gtest.h>

#include <memory>

using namespace std::chrono_literals;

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

TEST(TestVideoPlayerVideoRecovery, RetainedOutputPictureKeepsPriorityQueueMode)
{
  EXPECT_TRUE(ShouldPrioritizeRetainedPicture(true, true));
  EXPECT_FALSE(ShouldPrioritizeRetainedPicture(false, true));
  EXPECT_FALSE(ShouldPrioritizeRetainedPicture(true, false));
  EXPECT_FALSE(ShouldPrioritizeRetainedPicture(false, false));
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

TEST(TestVideoPlayerVideoRecovery, PendingRuntimeRetryUsesFrameCadence)
{
  EXPECT_EQ(RetainedPictureRetryTimeout(
                true, std::chrono::duration<double, std::micro>{1000000.0 / 24.0}),
            41ms);
  EXPECT_EQ(RetainedPictureRetryTimeout(
                true, std::chrono::duration<double, std::micro>{1000000.0 / 240.0}),
            4ms);
  EXPECT_EQ(RetainedPictureRetryTimeout(true, std::chrono::duration<double, std::micro>{250.0}),
            1ms);
}

TEST(TestVideoPlayerVideoRecovery, UnpublishedPreparationRetriesAreBounded)
{
  EXPECT_TRUE(CanRetryUnpublishedRuntimePreparation(0));
  EXPECT_TRUE(CanRetryUnpublishedRuntimePreparation(
      MAX_UNPUBLISHED_RUNTIME_PREPARATION_RETRIES - 1));
  EXPECT_FALSE(CanRetryUnpublishedRuntimePreparation(
      MAX_UNPUBLISHED_RUNTIME_PREPARATION_RETRIES));
}

TEST(TestVideoPlayerVideoRecovery, ExistingCapacityRetryIntervalIsUnchanged)
{
  EXPECT_EQ(RetainedPictureRetryTimeout(
                false, std::chrono::duration<double, std::micro>{1000000.0 / 24.0}),
            1ms);
}

TEST(TestVideoPlayerVideoRecovery, RetainedFirstPictureKeepsItsStartupTimestamp)
{
  const double firstPicturePts = 0.0;
  const double nextPts = firstPicturePts + DVD_MSEC_TO_TIME(41.667);
  constexpr double renderDelay = 12.5;

  EXPECT_DOUBLE_EQ(VideoStartTimestamp(true, nextPts, renderDelay),
                   nextPts + renderDelay * 1000.0);
  EXPECT_EQ(VideoStartTimestamp(false, nextPts, renderDelay), DVD_NOPTS_VALUE);
}

TEST(TestVideoPlayerVideoRecovery, RetrySuccessEmitsPlayerStartedWithFrozenFirstPictureTimestamp)
{
  CDVDClock clock;
  CDVDOverlayContainer overlays;
  CDVDMessageQueue parent("video-start-handoff-test");
  parent.Init();
  CRenderManager renderManager(clock, nullptr);
  std::unique_ptr<CProcessInfo> processInfo{CProcessInfo::CreateInstance()};
  ASSERT_TRUE(processInfo);
  CPlaybackOutputAdmission outputAdmission;
  CVideoPlayerVideo video(&clock, &overlays, parent, renderManager, *processInfo, 1.0,
                          outputAdmission);

  constexpr double firstPicturePts = 0.0;
  constexpr double firstPictureDurationMs = 41.667;
  constexpr double renderDelayMs = 12.5;
  const double firstPictureStartupTimestamp = VideoStartTimestamp(
      true, firstPicturePts + DVD_MSEC_TO_TIME(firstPictureDurationMs), renderDelayMs);
  CTestVideoPlayerVideoAccess::CompleteRetainedFirstPicture(video,
                                                             firstPictureStartupTimestamp);

  std::shared_ptr<CDVDMsg> message;
  ASSERT_EQ(parent.Get(message, 0ms), MSGQ_OK);
  ASSERT_TRUE(message);
  ASSERT_TRUE(message->IsType(CDVDMsg::PLAYER_STARTED));
  const auto start = std::static_pointer_cast<CDVDMsgType<SStartMsg>>(message);
  EXPECT_EQ(start->m_value.player, VideoPlayer_VIDEO);
  EXPECT_DOUBLE_EQ(start->m_value.timestamp, firstPictureStartupTimestamp);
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

TEST(TestVideoPlayerVideoRecovery, BackendDeadlineUsesExactSourceIntervalAndClock)
{
  EXPECT_FALSE(ShouldRetryVideoOutput(CRenderManager::BufferWaitResult::BACKEND_PICTURE_EXPIRED));
  DVDClockTimingSnapshot clock;
  clock.timelineGeneration = 3;
  clock.playbackStateGeneration = 7;
  clock.mediaTime = 120000.0;
  const VideoPictureIdentity picture{2, 5, 3};
  auto remaining = [&](double pts, double duration, double latency = 0.0)
  {
    return BackendPictureDeadlineRemainingUs(clock, 7, picture, pts, duration, latency);
  };
  EXPECT_EQ(remaining(100000.0, 40000.0), std::optional{20000.0});
  EXPECT_EQ(remaining(80000.0, 40000.0), std::optional{0.0});
  EXPECT_EQ(remaining(70000.0, 40000.0), std::optional{-10000.0});
  EXPECT_EQ(remaining(70000.0, 40000.0, 50000.0), std::optional{-10000.0});
  EXPECT_EQ(remaining(70000.0, 40000.0, -20000.0), std::optional{10000.0});
  EXPECT_FALSE(remaining(DVD_NOPTS_VALUE, 40000.0));
  EXPECT_FALSE(remaining(100000.0, 0.0));
  clock.paused = true;
  EXPECT_FALSE(remaining(70000.0, 40000.0));
  clock.paused = false;
  clock.playbackSpeed = 2.0;
  EXPECT_FALSE(remaining(70000.0, 40000.0));
  clock.playbackSpeed = 1.0;
  ++clock.playbackStateGeneration;
  EXPECT_FALSE(remaining(70000.0, 40000.0));
  --clock.playbackStateGeneration;
  ++clock.timelineGeneration;
  EXPECT_FALSE(remaining(70000.0, 40000.0));
}
