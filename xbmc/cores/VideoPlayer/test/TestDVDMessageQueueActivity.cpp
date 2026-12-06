/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/DVDMessage.h"
#include "cores/VideoPlayer/DVDMessageQueue.h"

#include <gtest/gtest.h>

#include <chrono>
#include <thread>

TEST(TestDVDMessageQueueActivity, AlreadySignaledReadinessIsNotLost)
{
  CDVDMessageQueue queue{"audio-readiness-test"};
  queue.Init();

  CEvent readiness;
  CEvent cancellation;

  readiness.Set();

  EXPECT_EQ(
      queue.WaitForActivity(1, readiness, cancellation),
      MsgQueueActivityResult::EXTERNAL_EVENT_1);

  queue.End();
}

TEST(TestDVDMessageQueueActivity, PriorityMessageOutranksReadiness)
{
  CDVDMessageQueue queue{"audio-readiness-test"};
  queue.Init();

  CEvent readiness;
  CEvent cancellation;

  readiness.Set();

  ASSERT_EQ(
      queue.Put(
          std::make_shared<CDVDMsg>(
              CDVDMsg::GENERAL_FLUSH),
          1),
      MSGQ_OK);

  EXPECT_EQ(
      queue.WaitForActivity(1, readiness, cancellation),
      MsgQueueActivityResult::MESSAGE);

  queue.End();
}

TEST(TestDVDMessageQueueActivity, ConditionalPutAcceptsInitializedQueue)
{
  CDVDMessageQueue queue{"audio-conditional-put-test"};
  queue.Init();

  EXPECT_EQ(queue.PutIfInitialized(std::make_shared<CDVDMsg>(CDVDMsg::GENERAL_FLUSH)), MSGQ_OK);
  std::shared_ptr<CDVDMsg> message;
  EXPECT_EQ(queue.Get(message, std::chrono::milliseconds::zero()), MSGQ_OK);
  ASSERT_NE(message, nullptr);
  EXPECT_TRUE(message->IsType(CDVDMsg::GENERAL_FLUSH));
}

TEST(TestDVDMessageQueueActivity, ConditionalPutDoesNotAdmitAfterEnd)
{
  CDVDMessageQueue queue{"audio-conditional-put-test"};
  queue.Init();
  queue.End();

  EXPECT_EQ(queue.PutIfInitialized(std::make_shared<CDVDMsg>(CDVDMsg::GENERAL_FLUSH)),
            MSGQ_NOT_INITIALIZED);
}

TEST(TestDVDMessageQueueActivity, LowPriorityDoesNotAuthorizeRetry)
{
  CDVDMessageQueue queue{"audio-readiness-test"};
  queue.Init();

  CEvent readiness;
  CEvent cancellation;

  ASSERT_EQ(
      queue.Put(
          std::make_shared<CDVDMsg>(
              CDVDMsg::GENERAL_FLUSH),
          0),
      MSGQ_OK);

  readiness.Set();

  EXPECT_EQ(
      queue.WaitForActivity(1, readiness, cancellation),
      MsgQueueActivityResult::EXTERNAL_EVENT_1);

  queue.End();
}

TEST(TestDVDMessageQueueActivity, AbortOutranksReadiness)
{
  CDVDMessageQueue queue{"audio-readiness-test"};
  queue.Init();

  CEvent readiness;
  CEvent cancellation;

  readiness.Set();
  queue.Abort();

  EXPECT_EQ(
      queue.WaitForActivity(1, readiness, cancellation),
      MsgQueueActivityResult::ABORT);

  queue.End();
}

TEST(TestDVDMessageQueueActivity, CancellationIsIndependentWake)
{
  CDVDMessageQueue queue{"audio-readiness-test"};
  queue.Init();

  CEvent readiness;
  CEvent cancellation;

  cancellation.Set();

  EXPECT_EQ(
      queue.WaitForActivity(1, readiness, cancellation),
      MsgQueueActivityResult::EXTERNAL_EVENT_2);

  queue.End();
}

TEST(TestDVDMessageQueueActivity, PriorityMessageOutranksCancellation)
{
  CDVDMessageQueue queue{"audio-readiness-test"};
  queue.Init();

  CEvent readiness;
  CEvent cancellation;

  cancellation.Set();

  ASSERT_EQ(
      queue.Put(
          std::make_shared<CDVDMsg>(
              CDVDMsg::GENERAL_FLUSH),
          1),
      MSGQ_OK);

  EXPECT_EQ(
      queue.WaitForActivity(1, readiness, cancellation),
      MsgQueueActivityResult::MESSAGE);

  queue.End();
}

TEST(TestDVDMessageQueueActivity, SynchronizeBarrierTracksAudioThenVideoArrival)
{
  CDVDMsgGeneralSynchronize barrier(
      std::chrono::seconds(1), SYNCSOURCE_AUDIO | SYNCSOURCE_VIDEO, 17, 901,
      CDVDMsgGeneralSynchronize::TriggerKind::PLAYBACK_FLUSH);
  CDVDMsgGeneralSynchronize::WaitSnapshot audioSnapshot;
  CDVDMsgGeneralSynchronize::WaitSnapshot videoSnapshot;
  bool audioResult = false;

  std::thread audio([&] {
    audioResult = barrier.Wait(std::chrono::milliseconds(500), SYNCSOURCE_AUDIO,
                               &audioSnapshot);
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(5));
  const bool videoResult = barrier.Wait(std::chrono::milliseconds(500), SYNCSOURCE_VIDEO,
                                        &videoSnapshot);
  audio.join();

  EXPECT_TRUE(audioResult);
  EXPECT_TRUE(videoResult);
  EXPECT_EQ(audioSnapshot.outcome,
            CDVDMsgGeneralSynchronize::WaitOutcome::ALL_PARTICIPANTS_ARRIVED);
  EXPECT_EQ(videoSnapshot.outcome,
            CDVDMsgGeneralSynchronize::WaitOutcome::ALL_PARTICIPANTS_ARRIVED);
  EXPECT_EQ(audioSnapshot.reachedAtEntry, SYNCSOURCE_AUDIO);
  EXPECT_EQ(videoSnapshot.reachedAtEntry, SYNCSOURCE_AUDIO | SYNCSOURCE_VIDEO);
  EXPECT_EQ(audioSnapshot.reachedAtExit, SYNCSOURCE_AUDIO | SYNCSOURCE_VIDEO);
  EXPECT_EQ(videoSnapshot.requiredParticipants, SYNCSOURCE_AUDIO | SYNCSOURCE_VIDEO);
  EXPECT_EQ(audioSnapshot.timelineGeneration, 17);
  EXPECT_EQ(videoSnapshot.triggerIdentity, 901);
  EXPECT_EQ(videoSnapshot.triggerKind,
            CDVDMsgGeneralSynchronize::TriggerKind::PLAYBACK_FLUSH);
  EXPECT_EQ(audioSnapshot.barrierIdentity, videoSnapshot.barrierIdentity);
  if (audioSnapshot.barrierIdentity != 0)
  {
    EXPECT_NE(audioSnapshot.waitIdentity, 0);
    EXPECT_NE(videoSnapshot.waitIdentity, 0);
    EXPECT_NE(audioSnapshot.waitIdentity, videoSnapshot.waitIdentity);
  }
}

TEST(TestDVDMessageQueueActivity, SynchronizeBarrierAlsoTracksVideoThenAudioArrival)
{
  CDVDMsgGeneralSynchronize barrier(std::chrono::seconds(1),
                                    SYNCSOURCE_AUDIO | SYNCSOURCE_VIDEO, 18, 904,
                                    CDVDMsgGeneralSynchronize::TriggerKind::PLAYBACK_FLUSH);
  CDVDMsgGeneralSynchronize::WaitSnapshot video;
  CDVDMsgGeneralSynchronize::WaitSnapshot audio;
  bool videoResult = false;

  std::thread videoThread([&] {
    videoResult = barrier.Wait(std::chrono::milliseconds(500), SYNCSOURCE_VIDEO, &video);
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(5));
  const bool audioResult = barrier.Wait(std::chrono::milliseconds(500), SYNCSOURCE_AUDIO, &audio);
  videoThread.join();

  EXPECT_TRUE(videoResult);
  EXPECT_TRUE(audioResult);
  EXPECT_EQ(video.outcome, CDVDMsgGeneralSynchronize::WaitOutcome::ALL_PARTICIPANTS_ARRIVED);
  EXPECT_EQ(audio.outcome, CDVDMsgGeneralSynchronize::WaitOutcome::ALL_PARTICIPANTS_ARRIVED);
  EXPECT_EQ(video.reachedAtEntry, SYNCSOURCE_VIDEO);
  EXPECT_EQ(audio.reachedAtEntry, SYNCSOURCE_AUDIO | SYNCSOURCE_VIDEO);
  EXPECT_EQ(video.barrierIdentity, audio.barrierIdentity);
  EXPECT_EQ(video.triggerIdentity, audio.triggerIdentity);
}

TEST(TestDVDMessageQueueActivity, SynchronizeBarrierLocalTimeoutCanBeRequeuedAndCompleted)
{
  CDVDMsgGeneralSynchronize barrier(
      std::chrono::seconds(1), SYNCSOURCE_AUDIO | SYNCSOURCE_VIDEO, 23, 902,
      CDVDMsgGeneralSynchronize::TriggerKind::PLAYBACK_FLUSH);
  CDVDMsgGeneralSynchronize::WaitSnapshot timedOut;
  EXPECT_FALSE(barrier.Wait(std::chrono::milliseconds(1), SYNCSOURCE_AUDIO, &timedOut));
  EXPECT_EQ(timedOut.outcome, CDVDMsgGeneralSynchronize::WaitOutcome::LOCAL_TIMEOUT);
  EXPECT_EQ(timedOut.reachedAtExit, SYNCSOURCE_AUDIO);
  barrier.RecordWaitDisposition(
      timedOut, CDVDMsgGeneralSynchronize::WaitDisposition::MESSAGE_REQUEUED);

  CDVDMsgGeneralSynchronize::WaitSnapshot video;
  EXPECT_TRUE(barrier.Wait(std::chrono::milliseconds(100), SYNCSOURCE_VIDEO, &video));
  CDVDMsgGeneralSynchronize::WaitSnapshot retriedAudio;
  EXPECT_TRUE(barrier.Wait(std::chrono::milliseconds(100), SYNCSOURCE_AUDIO, &retriedAudio));
  EXPECT_EQ(video.outcome, CDVDMsgGeneralSynchronize::WaitOutcome::ALL_PARTICIPANTS_ARRIVED);
  EXPECT_EQ(retriedAudio.barrierIdentity, timedOut.barrierIdentity);
  if (timedOut.barrierIdentity != 0)
  {
    EXPECT_NE(retriedAudio.waitIdentity, timedOut.waitIdentity);
  }
  EXPECT_EQ(retriedAudio.triggerIdentity, timedOut.triggerIdentity);
  EXPECT_EQ(retriedAudio.timelineGeneration, timedOut.timelineGeneration);
}

TEST(TestDVDMessageQueueActivity, SynchronizeBarrierGlobalTimeoutNamesMissingVideo)
{
  CDVDMsgGeneralSynchronize barrier(
      std::chrono::milliseconds(5), SYNCSOURCE_AUDIO | SYNCSOURCE_VIDEO, 31, 903,
      CDVDMsgGeneralSynchronize::TriggerKind::DEMUXER_SYNCHRONIZE);
  CDVDMsgGeneralSynchronize::WaitSnapshot snapshot;

  EXPECT_TRUE(barrier.Wait(std::chrono::milliseconds(100), SYNCSOURCE_AUDIO, &snapshot));
  EXPECT_EQ(snapshot.outcome, CDVDMsgGeneralSynchronize::WaitOutcome::GLOBAL_TIMEOUT);
  EXPECT_EQ(snapshot.reachedAtExit, SYNCSOURCE_AUDIO);
  EXPECT_EQ(snapshot.requiredParticipants & ~snapshot.reachedAtExit, SYNCSOURCE_VIDEO);
  EXPECT_EQ(snapshot.timelineGeneration, 31);
  EXPECT_EQ(snapshot.triggerIdentity, 903);
}

TEST(TestDVDMessageQueueActivity, SynchronizeBarriersKeepTimelineAndTriggerIdentitiesSeparate)
{
  CDVDMsgGeneralSynchronize oldTimeline(std::chrono::milliseconds(10), SYNCSOURCE_AUDIO, 40, 905,
                                        CDVDMsgGeneralSynchronize::TriggerKind::PLAYBACK_FLUSH);
  CDVDMsgGeneralSynchronize newTimeline(std::chrono::milliseconds(10), SYNCSOURCE_AUDIO, 41, 906,
                                        CDVDMsgGeneralSynchronize::TriggerKind::PLAYBACK_FLUSH);
  CDVDMsgGeneralSynchronize::WaitSnapshot oldSnapshot;
  CDVDMsgGeneralSynchronize::WaitSnapshot newSnapshot;

  EXPECT_TRUE(oldTimeline.Wait(std::chrono::milliseconds(1), SYNCSOURCE_AUDIO, &oldSnapshot));
  EXPECT_TRUE(newTimeline.Wait(std::chrono::milliseconds(1), SYNCSOURCE_AUDIO, &newSnapshot));
  EXPECT_EQ(oldSnapshot.timelineGeneration, 40);
  EXPECT_EQ(newSnapshot.timelineGeneration, 41);
  EXPECT_EQ(oldSnapshot.triggerIdentity, 905);
  EXPECT_EQ(newSnapshot.triggerIdentity, 906);
  if (oldSnapshot.barrierIdentity != 0)
  {
    EXPECT_NE(oldSnapshot.barrierIdentity, newSnapshot.barrierIdentity);
  }
}

TEST(TestDVDMessageQueueActivity, TakingAMessageSignalsCapacityObserver)
{
  CDVDMessageQueue queue{"capacity-observer-test"};
  queue.Init();

  CEvent capacity;
  queue.SetCapacityObserver(&capacity);
  ASSERT_TRUE(capacity.Wait(std::chrono::milliseconds::zero())); // registration reports state

  queue.Put(std::make_shared<CDVDMsg>(CDVDMsg::GENERAL_RESYNC));
  EXPECT_FALSE(capacity.Wait(std::chrono::milliseconds::zero())); // Put never signals capacity

  std::shared_ptr<CDVDMsg> message;
  ASSERT_EQ(queue.Get(message, std::chrono::milliseconds::zero()), MSGQ_OK);
  EXPECT_TRUE(capacity.Wait(std::chrono::milliseconds::zero()));

  queue.SetCapacityObserver(nullptr);
  queue.End();
  EXPECT_FALSE(capacity.Wait(std::chrono::milliseconds::zero())); // unregistered owner untouched
}

TEST(TestDVDMessageQueueActivity, FlushAndAbortSignalCapacityObserver)
{
  CDVDMessageQueue queue{"capacity-observer-test"};
  queue.Init();
  CEvent capacity;
  queue.SetCapacityObserver(&capacity);
  capacity.Wait(std::chrono::milliseconds::zero());

  queue.Flush();
  EXPECT_TRUE(capacity.Wait(std::chrono::milliseconds::zero()));
  queue.Abort();
  EXPECT_TRUE(capacity.Wait(std::chrono::milliseconds::zero()));

  queue.SetCapacityObserver(nullptr);
  queue.End();
}

TEST(TestDVDMessageQueueActivity, TimedActivityReportsDeadline)
{
  CDVDMessageQueue queue{"timed-activity-test"};
  queue.Init();
  CEvent capacity;
  CEvent control;

  EXPECT_FALSE(queue
                   .WaitForActivityUntil(0, capacity, control,
                                         std::chrono::steady_clock::now() +
                                             std::chrono::milliseconds(5))
                   .has_value());

  control.Set();
  EXPECT_EQ(queue.WaitForActivityUntil(0, capacity, control,
                                       std::chrono::steady_clock::now() + std::chrono::hours(1)),
            std::optional{MsgQueueActivityResult::EXTERNAL_EVENT_2});
  queue.End();
}
