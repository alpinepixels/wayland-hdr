/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/DVDMessage.h"
#include "cores/VideoPlayer/DVDMessageQueue.h"

#include <gtest/gtest.h>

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
