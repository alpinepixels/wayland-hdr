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

namespace
{
constexpr int64_t REFRESH_NS = 8'333'333;
constexpr int64_t MAX_AGE_NS = 250'000'000;
constexpr int64_t VBLANK_NS = 1'000'000'000;
} // namespace

TEST(TestPresentationFeedbackTiming, VblankAnchorRejectsUnusableSamples)
{
  EXPECT_FALSE(ComputeVblankAnchoredDisplayLatencyNs({0, REFRESH_NS}, VBLANK_NS, 0, MAX_AGE_NS));
  EXPECT_FALSE(ComputeVblankAnchoredDisplayLatencyNs({VBLANK_NS, 0}, VBLANK_NS, 0, MAX_AGE_NS));
  EXPECT_FALSE(ComputeVblankAnchoredDisplayLatencyNs({VBLANK_NS, REFRESH_NS},
                                                     VBLANK_NS + MAX_AGE_NS + 1, 0, MAX_AGE_NS));
}

TEST(TestPresentationFeedbackTiming, VblankAnchorTargetsTheMiddleOfTheExpectedRefresh)
{
  // 10 ms of measured latency from 1 ms after a vblank lands nearest the vblank one refresh
  // later; the target is the middle of that refresh.
  const int64_t now = VBLANK_NS + 1'000'000;
  const auto latency =
      ComputeVblankAnchoredDisplayLatencyNs({VBLANK_NS, REFRESH_NS}, now, 10'000'000, MAX_AGE_NS);
  ASSERT_TRUE(latency);
  EXPECT_EQ(now + *latency, VBLANK_NS + REFRESH_NS + REFRESH_NS / 2);
}

TEST(TestPresentationFeedbackTiming, VblankAnchorIsIndependentOfPassTimeWithinARefresh)
{
  // Passes anywhere in the window that maps to one vblank must select against the same instant.
  const int64_t latencyNs = 10'000'000;
  std::optional<int64_t> firstTarget;
  for (int64_t step = 0; step < 8; ++step)
  {
    // Passes 0.5 ms to 7.5 ms into the window [V + 3R/2 - L, V + 5R/2 - L), which maps to
    // vblank V + 2R.
    const int64_t now =
        VBLANK_NS + 3 * REFRESH_NS / 2 - latencyNs + 500'000 + step * 1'000'000;
    const auto latency =
        ComputeVblankAnchoredDisplayLatencyNs({VBLANK_NS, REFRESH_NS}, now, latencyNs, MAX_AGE_NS);
    ASSERT_TRUE(latency);
    if (!firstTarget)
      firstTarget = now + *latency;
    EXPECT_EQ(now + *latency, *firstTarget);
  }
  EXPECT_EQ(*firstTarget, VBLANK_NS + 2 * REFRESH_NS + REFRESH_NS / 2);
}

TEST(TestPresentationFeedbackTiming, VblankAnchorAdvancesOneRefreshPerRefresh)
{
  const int64_t now = VBLANK_NS + 2'000'000;
  const auto first =
      ComputeVblankAnchoredDisplayLatencyNs({VBLANK_NS, REFRESH_NS}, now, 0, MAX_AGE_NS);
  const auto next = ComputeVblankAnchoredDisplayLatencyNs({VBLANK_NS, REFRESH_NS},
                                                          now + REFRESH_NS, 0, MAX_AGE_NS);
  ASSERT_TRUE(first && next);
  EXPECT_EQ((now + REFRESH_NS + *next) - (now + *first), REFRESH_NS);
}

TEST(TestPresentationFeedbackTiming, VblankAnchorRoundsToNearestVblankBeforeTheSample)
{
  // A sample slightly in the future of now (clock sampling skew) still anchors to the grid,
  // including the negative-offset rounding branch.
  const int64_t near = VBLANK_NS - 3'000'000;
  const auto nearLatency =
      ComputeVblankAnchoredDisplayLatencyNs({VBLANK_NS, REFRESH_NS}, near, 0, MAX_AGE_NS);
  ASSERT_TRUE(nearLatency);
  EXPECT_EQ(near + *nearLatency, VBLANK_NS + REFRESH_NS / 2);

  const int64_t earlier = VBLANK_NS - 6'000'000;
  const auto earlierLatency =
      ComputeVblankAnchoredDisplayLatencyNs({VBLANK_NS, REFRESH_NS}, earlier, 0, MAX_AGE_NS);
  ASSERT_TRUE(earlierLatency);
  EXPECT_EQ(earlier + *earlierLatency, VBLANK_NS - REFRESH_NS + REFRESH_NS / 2);
}
