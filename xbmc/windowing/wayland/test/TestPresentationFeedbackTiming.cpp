/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "windowing/wayland/PresentationFeedbackTiming.h"

#include <gtest/gtest.h>

using namespace KODI::WINDOWING::WAYLAND;

TEST(TestPresentationFeedbackTiming, FirstSampleEstablishesOneVblank)
{
  EXPECT_EQ(EvaluatePresentationMsc(0, 0).state, PresentationMscState::FIRST);
  EXPECT_EQ(EvaluatePresentationMsc(900, 0).vblanks, 1U);
}

TEST(TestPresentationFeedbackTiming, ForwardSequencePreservesExactMissedRefreshCount)
{
  const auto update = EvaluatePresentationMsc(103, 100);
  EXPECT_EQ(update.state, PresentationMscState::ADVANCED);
  EXPECT_EQ(update.vblanks, 3U);
}

TEST(TestPresentationFeedbackTiming, DuplicateSequenceDoesNotAdvanceReferenceClock)
{
  const auto update = EvaluatePresentationMsc(42, 42);
  EXPECT_EQ(update.state, PresentationMscState::DUPLICATE);
  EXPECT_EQ(update.vblanks, 0U);
}

TEST(TestPresentationFeedbackTiming, RegressionCannotBecomeUnsignedVblankOverflow)
{
  const auto update = EvaluatePresentationMsc(2, 900);
  EXPECT_EQ(update.state, PresentationMscState::REGRESSED);
  EXPECT_EQ(update.vblanks, 0U);
}

TEST(TestPresentationFeedbackTiming, MapsTimestampUsingSampledClockOffset)
{
  const timespec presentation{.tv_sec = 10, .tv_nsec = 500};
  const timespec sampled{.tv_sec = 10, .tv_nsec = 900};
  const auto mapped = MapPresentationTimestampToHostCounter(presentation, sampled, 20'000, 20'004);
  ASSERT_TRUE(mapped);
  EXPECT_EQ(*mapped, 19'602);
}

TEST(TestPresentationFeedbackTiming, RejectsMalformedOrUnrepresentableTimes)
{
  EXPECT_FALSE(MapPresentationTimestampToHostCounter(
      timespec{.tv_sec = 1, .tv_nsec = 1'000'000'000}, timespec{.tv_sec = 1, .tv_nsec = 0}, 0, 2));
  EXPECT_FALSE(MapPresentationTimestampToHostCounter(timespec{.tv_sec = 1, .tv_nsec = 0},
                                                     timespec{.tv_sec = 1, .tv_nsec = 0}, 2, 1));
}
