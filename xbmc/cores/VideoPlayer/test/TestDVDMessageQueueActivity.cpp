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
