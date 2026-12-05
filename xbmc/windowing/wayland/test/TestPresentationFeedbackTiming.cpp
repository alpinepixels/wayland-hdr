/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "windowing/wayland/PresentationFeedbackTiming.h"

#include <gtest/gtest.h>

using namespace KODI::WINDOWING::WAYLAND;

TEST(TestPresentationFeedbackTiming, LatchTargetIsFirstVblankStillReachable)
{
  constexpr int64_t refresh = 8'333'333;
  const PresentedVblankSample sample{1'000'000'000, refresh};
  constexpr int64_t lead = 5'000'000;
  constexpr int64_t margin = 2'000'000;
  // 1 ms after a vblank: the next vblank's latch is 2.33 ms away, more than the margin.
  EXPECT_EQ(ComputeLatchTargetedVblankNs(sample, 1'001'000'000, lead, margin, 250'000'000),
            1'000'000'000 + refresh);
  // 6.4 ms after a vblank (just after the compositor's latch): the vblank after next.
  EXPECT_EQ(ComputeLatchTargetedVblankNs(sample, 1'006'400'000, lead, margin, 250'000'000),
            1'000'000'000 + 2 * refresh);
  // Exactly reachable counts as reachable.
  EXPECT_EQ(ComputeLatchTargetedVblankNs(sample, 1'000'000'000 + refresh - lead - margin, lead,
                                         margin, 250'000'000),
            1'000'000'000 + refresh);
  EXPECT_FALSE(ComputeLatchTargetedVblankNs(sample, 1'300'000'000, lead, margin, 250'000'000));
  EXPECT_FALSE(ComputeLatchTargetedVblankNs({0, refresh}, 1'000'000'000, lead, margin, 250'000'000));
}

TEST(TestPresentationFeedbackTiming, LatchEstimatorLearnsFromMissedVblanks)
{
  constexpr int64_t refresh = 8'333'333;
  CPresentationLatchEstimator estimator;
  EXPECT_FALSE(estimator.RequiredLeadNs(refresh));

  // A compositor latching 4.5 ms before each vblank. Submissions with at least 4.5 ms of lead are
  // shown on the next vblank; later ones are shown one vblank later.
  int64_t vblank = 1'000'000'000;
  for (int i = 0; i < 400; ++i)
  {
    vblank += 5 * refresh;
    const int64_t leadToVblank = 1'000'000 + (i * 397'000) % 7'000'000; // 1 ms .. 8 ms
    const int64_t submitted = vblank - leadToVblank;
    const int64_t presented = leadToVblank >= 4'500'000 ? vblank : vblank + refresh;
    EXPECT_TRUE(estimator.Observe(submitted, presented, refresh));
  }
  const auto lead = estimator.RequiredLeadNs(refresh);
  ASSERT_TRUE(lead);
  EXPECT_GT(*lead, 4'500'000);
  EXPECT_LT(*lead, 4'500'000 + CPresentationLatchEstimator::GUARD_NS + 1);
}

TEST(TestPresentationFeedbackTiming, LatchEstimatorIgnoresQueuedPresentationsAndOneOutlier)
{
  constexpr int64_t refresh = 8'333'333;
  CPresentationLatchEstimator estimator;
  // Waited behind earlier work: not a latch observation.
  EXPECT_FALSE(estimator.Observe(1'000'000'000, 1'000'000'000 + 3 * refresh, refresh));
  EXPECT_FALSE(estimator.RequiredLeadNs(refresh));

  // Typical misses up to 4 ms, plus one 8 ms compositor stall.
  int64_t vblank = 2'000'000'000;
  for (int64_t miss : {3'000'000, 4'000'000, 2'000'000, 8'000'000, 3'500'000})
  {
    vblank += 5 * refresh;
    ASSERT_TRUE(estimator.Observe(vblank - refresh - miss, vblank, refresh));
  }
  EXPECT_EQ(estimator.RequiredLeadNs(refresh), 4'000'000 + CPresentationLatchEstimator::GUARD_NS);

  estimator.Reset();
  EXPECT_FALSE(estimator.RequiredLeadNs(refresh));
  EXPECT_EQ(estimator.Observations(), 0u);
}

TEST(TestPresentationFeedbackTiming, SingleTransitionMissCannotEstablishLatchLead)
{
  constexpr int64_t refresh = 41'708'333;
  constexpr int64_t vblank = 2'000'000'000;
  CPresentationLatchEstimator estimator;
  ASSERT_TRUE(estimator.Observe(vblank - 5'000'000, vblank, refresh));
  ASSERT_TRUE(estimator.Observe(vblank + 1000, vblank + 2 * refresh, refresh));
  // A single ambiguous almost-two-refresh sample must not replace the default lead.
  EXPECT_FALSE(estimator.RequiredLeadNs(refresh));
  const int64_t latest = vblank + 2 * refresh;
  EXPECT_EQ(ComputeLatchTargetedVblankNs({latest, refresh}, latest + 3'000'000,
                                         estimator.RequiredLeadNs(refresh).value_or(5'000'000),
                                         2'000'000, 250'000'000),
            latest + refresh);
  // Two ordinary, independent misses may establish the conservative lower bound.
  ASSERT_TRUE(estimator.Observe(vblank + 5 * refresh - 4'000'000,
                                vblank + 6 * refresh, refresh));
  ASSERT_TRUE(estimator.Observe(vblank + 8 * refresh - 4'000'000,
                                vblank + 9 * refresh, refresh));
  EXPECT_EQ(estimator.RequiredLeadNs(refresh), 4'000'000 + CPresentationLatchEstimator::GUARD_NS);
}

TEST(TestPresentationFeedbackTiming, ContradictoryMissesCannotOverrideQualifiedCatches)
{
  constexpr int64_t refresh = 41'708'333;
  constexpr int64_t vblank = 2'000'000'000;
  CPresentationLatchEstimator estimator;
  ASSERT_TRUE(estimator.Observe(vblank - 5'000'000, vblank, refresh));
  ASSERT_TRUE(estimator.Observe(vblank + refresh - 5'000'000, vblank + refresh, refresh));
  for (int i = 0; i < 3; ++i)
  {
    const int64_t presented = vblank + (4 + 3 * i) * refresh;
    ASSERT_TRUE(estimator.Observe(presented - refresh - 40'000'000, presented, refresh));
  }
  EXPECT_FALSE(estimator.RequiredLeadNs(refresh));
  for (int i = 0; i < 2; ++i)
  {
    const int64_t presented = vblank + (14 + 3 * i) * refresh;
    ASSERT_TRUE(estimator.Observe(presented - refresh - 4'000'000, presented, refresh));
  }
  EXPECT_EQ(estimator.RequiredLeadNs(refresh), 4'000'000 + CPresentationLatchEstimator::GUARD_NS);
}

TEST(TestPresentationFeedbackTiming, PendingEarlierFeedbackCannotQualifyAMiss)
{
  constexpr int64_t refresh = 41'708'333;
  constexpr int64_t vblank = 2'000'000'000;
  CPresentationLatchEstimator estimator;
  for (int i = 0; i < 3; ++i)
  {
    const int64_t presented = vblank + 3 * i * refresh;
    EXPECT_FALSE(estimator.Observe(presented - refresh - 40'000'000, presented, refresh, false));
  }
  EXPECT_EQ(estimator.MissedSamples(), 0U);
  EXPECT_FALSE(estimator.RequiredLeadNs(refresh));
  EXPECT_TRUE(estimator.Observe(vblank + 10 * refresh - 5'000'000,
                                vblank + 10 * refresh, refresh, false));
  EXPECT_EQ(estimator.HitSamples(), 1U);
}

TEST(TestPresentationFeedbackTiming, LatchEstimatorClampsToTheRefresh)
{
  constexpr int64_t refresh = 8'333'333;
  CPresentationLatchEstimator estimator;
  for (int i = 0; i < 3; ++i)
    ASSERT_TRUE(estimator.Observe(1'000'000'000 + i * 10 * refresh,
                                  1'000'000'000 + i * 10 * refresh + 2 * refresh, refresh));
  EXPECT_EQ(estimator.RequiredLeadNs(refresh), refresh - CPresentationLatchEstimator::GUARD_NS);
}

TEST(TestPresentationFeedbackTiming, RefreshPhaseIsTimeSinceLatestGridVblank)
{
  const PresentedVblankSample sample{1'000'000'000, 8'333'333};
  EXPECT_EQ(ComputeRefreshPhaseNs(sample, 1'000'000'000, 250'000'000), 0);
  EXPECT_EQ(ComputeRefreshPhaseNs(sample, 1'000'000'000 + 2'000'000, 250'000'000), 2'000'000);
  EXPECT_EQ(ComputeRefreshPhaseNs(sample, 1'000'000'000 + 3 * 8'333'333 + 500, 250'000'000), 500);
  // A clock read just before the sampled vblank wraps into the previous refresh.
  EXPECT_EQ(ComputeRefreshPhaseNs(sample, 1'000'000'000 - 1'000, 250'000'000), 8'333'333 - 1'000);
}

TEST(TestPresentationFeedbackTiming, RefreshPhaseRejectsStaleOrMalformedSamples)
{
  EXPECT_FALSE(ComputeRefreshPhaseNs({1'000'000'000, 8'333'333}, 1'300'000'000, 250'000'000));
  EXPECT_FALSE(ComputeRefreshPhaseNs({1'000'000'000, 0}, 1'000'000'000, 250'000'000));
  EXPECT_FALSE(ComputeRefreshPhaseNs({0, 8'333'333}, 1'000'000'000, 250'000'000));
  EXPECT_FALSE(ComputeRefreshPhaseNs({1'000'000'000, 8'333'333}, 1'000'000'000, 0));
}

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

TEST(TestPresentationFeedbackTiming, LatchEstimatorBoundsLeadFromCatches)
{
  constexpr int64_t refresh = 8'333'333;
  constexpr int64_t vblank = 2'000'000'000;
  CPresentationLatchEstimator estimator;
  // Caught 6.0 ms and 4.8 ms before the vblank it was shown on.
  ASSERT_TRUE(estimator.Observe(vblank - 6'000'000, vblank, refresh));
  EXPECT_FALSE(estimator.UpperBoundLeadNs());
  ASSERT_TRUE(estimator.Observe(vblank + refresh - 4'800'000, vblank + refresh, refresh));
  ASSERT_TRUE(estimator.UpperBoundLeadNs());
  EXPECT_EQ(*estimator.UpperBoundLeadNs(), 6'000'000);
  // One mistimed catch at 1 ms cannot set the bound alone: the second smallest is used.
  ASSERT_TRUE(estimator.Observe(vblank + 2 * refresh - 1'000'000, vblank + 2 * refresh, refresh));
  EXPECT_EQ(*estimator.UpperBoundLeadNs(), 4'800'000);
  // A miss does not change the bound.
  ASSERT_TRUE(estimator.Observe(vblank + 2 * refresh - 2'000'000, vblank + 3 * refresh, refresh));
  EXPECT_EQ(*estimator.UpperBoundLeadNs(), 4'800'000);
  EXPECT_EQ(estimator.HitSamples(), 3U);
  estimator.Reset();
  EXPECT_FALSE(estimator.UpperBoundLeadNs());
}

TEST(TestPresentationFeedbackTiming, LatchTargetStepIsWhenTheTargetNextAdvances)
{
  constexpr int64_t refresh = 8'333'333;
  const PresentedVblankSample sample{1'000'000'000, refresh};
  constexpr int64_t lead = 5'000'000;
  constexpr int64_t margin = 2'000'000;
  constexpr int64_t age = 250'000'000;
  const int64_t now = 1'001'000'000;
  const auto target = ComputeLatchTargetedVblankNs(sample, now, lead, margin, age);
  const auto step = ComputeNextLatchTargetStepNs(sample, now, lead, margin, age);
  ASSERT_TRUE(target && step);
  EXPECT_GT(*step, now);
  // The target holds until just before the step and advances by one refresh at it.
  EXPECT_EQ(ComputeLatchTargetedVblankNs(sample, *step - 1, lead, margin, age), *target);
  EXPECT_EQ(ComputeLatchTargetedVblankNs(sample, *step, lead, margin, age), *target + refresh);
  // From the step, the next step is one refresh later.
  EXPECT_EQ(ComputeNextLatchTargetStepNs(sample, *step, lead, margin, age), *step + refresh);
  EXPECT_FALSE(ComputeNextLatchTargetStepNs(sample, 1'000'000'000 + age + 1, lead, margin, age));
}

TEST(TestPresentationFeedbackTiming, EarlyVideoSelectionSkipsOnlyDefinitelyEarlyGridSteps)
{
  constexpr int64_t refresh = 6'944'444;
  const PresentedVblankSample sample{1'000'000'000, refresh};
  constexpr int64_t now = 1'001'000'000;
  constexpr int64_t lead = 1'500'000;
  constexpr int64_t margin = 1'000'000;
  constexpr int64_t age = 250'000'000;
  const auto target = ComputeLatchTargetedVblankNs(sample, now, lead, margin, age);
  const auto step = ComputeNextLatchTargetStepNs(sample, now, lead, margin, age);
  ASSERT_TRUE(target && step);
  const auto delay = ComputeEarlyVideoSelectionDelayNs(
      sample, now, *target, lead, margin, age, 20'000.0, refresh / 1000.0);
  ASSERT_TRUE(delay);
  EXPECT_EQ(*delay, static_cast<uint64_t>(*step - now + 2 * refresh));
  EXPECT_EQ(ComputeLatchTargetedVblankNs(sample, now + *delay, lead, margin, age),
            *target + 3 * refresh);
  EXPECT_EQ(ComputeEarlyVideoSelectionDelayNs(
      sample, now, *target, lead, margin, age, 5'000.0, refresh / 1000.0),
      static_cast<uint64_t>(*step - now));
  EXPECT_EQ(ComputeEarlyVideoSelectionDelayNs(
      sample, now, *target, lead, margin, age, 4'000.0, refresh / 1000.0),
      static_cast<uint64_t>(*step - now));
}

TEST(TestPresentationFeedbackTiming, EarlyVideoSelectionRejectsStaleAnchorAndBoundsLongWait)
{
  constexpr int64_t refresh = 6'944'444;
  const PresentedVblankSample sample{1'000'000'000, refresh};
  constexpr int64_t now = 1'001'000'000;
  constexpr int64_t lead = 1'500'000;
  constexpr int64_t margin = 1'000'000;
  constexpr int64_t age = 250'000'000;
  const auto target = ComputeLatchTargetedVblankNs(sample, now, lead, margin, age);
  ASSERT_TRUE(target);
  EXPECT_EQ(ComputeEarlyVideoSelectionDelayNs(
      sample, now, *target, lead, margin, age, 100'000.0, refresh / 1000.0), 33'000'000U);
  EXPECT_FALSE(ComputeEarlyVideoSelectionDelayNs(
      sample, now, *target - refresh, lead, margin, age, 20'000.0, refresh / 1000.0));
  EXPECT_FALSE(ComputeEarlyVideoSelectionDelayNs(
      sample, now, *target, lead, margin, age, 20'000.0, 16'667.0));
  EXPECT_FALSE(ComputeEarlyVideoSelectionDelayNs(
      sample, now, *target, lead, margin, age, -1.0, refresh / 1000.0));
  EXPECT_FALSE(ComputeEarlyVideoSelectionDelayNs(
      sample, now + age, *target, lead, margin, age, 20'000.0, refresh / 1000.0));
  // The selected grid target has not changed, but feedback freshness expires first.
  EXPECT_EQ(ComputeEarlyVideoSelectionDelayNs(
      sample, now, *target, lead, margin, 12'000'000, 100'000.0, refresh / 1000.0),
      11'000'000U);
}

TEST(TestPresentationFeedbackTiming, EarlyVideoSelectionKeepsExactSubRefreshDeadline)
{
  constexpr int64_t refresh = 6'944'444;
  const PresentedVblankSample sample{1'000'000'000, refresh};
  constexpr int64_t now = 1'004'000'000;
  constexpr int64_t lead = 1'500'000;
  constexpr int64_t margin = 1'000'000;
  constexpr int64_t age = 250'000'000;
  const auto target = ComputeLatchTargetedVblankNs(sample, now, lead, margin, age);
  const auto step = ComputeNextLatchTargetStepNs(sample, now, lead, margin, age);
  ASSERT_TRUE(target && step);
  EarlyVideoSelectionDelayFailure reason{};
  const auto delay = ComputeEarlyVideoSelectionDelayNs(
      sample, now, *target, lead, margin, age, 5'000.0, refresh / 1000.0, &reason);
  ASSERT_TRUE(delay);
  EXPECT_EQ(*delay, static_cast<uint64_t>(*step - now));
  EXPECT_LT(*delay, static_cast<uint64_t>(refresh));
  EXPECT_EQ(reason, EarlyVideoSelectionDelayFailure::NONE);
  EXPECT_EQ(ComputeEarlyVideoSelectionDelayNs(
      sample, now, *target, lead, margin, age, 4'000.0, refresh / 1000.0, &reason),
      static_cast<uint64_t>(*step - now));
  EXPECT_EQ(reason, EarlyVideoSelectionDelayFailure::NONE);
  EXPECT_FALSE(ComputeEarlyVideoSelectionDelayNs(
      sample, now, *target - refresh, lead, margin, age, 20'000.0, refresh / 1000.0, &reason));
  EXPECT_EQ(reason, EarlyVideoSelectionDelayFailure::TARGET_CHANGED_OR_STALE);
  // Even a useful sub-refresh deadline cannot outlive its timing anchor.
  EXPECT_EQ(ComputeEarlyVideoSelectionDelayNs(
      sample, now, *target, lead, margin, 4'100'000, 20'000.0, refresh / 1000.0, &reason),
      100'000U);
  EXPECT_FALSE(ComputeEarlyVideoSelectionDelayNs(
      sample, now, *target, lead, margin, 4'000'000, 20'000.0, refresh / 1000.0, &reason));
  EXPECT_EQ(reason, EarlyVideoSelectionDelayFailure::FRESHNESS_EXPIRED);
}

TEST(TestPresentationFeedbackTiming, EarlyVideoSelectionAcceptsBoundedFutureVblankAnchor)
{
  constexpr int64_t refresh = 6'944'444;
  const PresentedVblankSample sample{1'000'000'000, refresh};
  constexpr int64_t now = 999'650'000;
  constexpr int64_t lead = 1'500'000;
  constexpr int64_t margin = 1'000'000;
  constexpr int64_t age = 250'000'000;
  const auto target = ComputeLatchTargetedVblankNs(sample, now, lead, margin, age);
  const auto step = ComputeNextLatchTargetStepNs(sample, now, lead, margin, age);
  ASSERT_TRUE(target && step);
  EarlyVideoSelectionDelayFailure reason{};
  const auto delay = ComputeEarlyVideoSelectionDelayNs(
      sample, now, *target, lead, margin, age, 20'000.0, refresh / 1000.0, &reason);
  ASSERT_TRUE(delay);
  EXPECT_EQ(reason, EarlyVideoSelectionDelayFailure::NONE);
  EXPECT_EQ(*delay, static_cast<uint64_t>(*step - now + 2 * refresh));
  EXPECT_EQ(ComputeLatchTargetedVblankNs(sample, now + *delay, lead, margin, age),
            *target + 3 * refresh);
  // A future anchor does not earn extra freshness or bypass other guards.
  EXPECT_EQ(ComputeEarlyVideoSelectionDelayNs(
      sample, now, *target, lead, margin, 2'000'000, 20'000.0, refresh / 1000.0),
      2'000'000U);
  EXPECT_FALSE(ComputeEarlyVideoSelectionDelayNs(
      sample, now, *target - refresh, lead, margin, age, 20'000.0, refresh / 1000.0, &reason));
  EXPECT_EQ(reason, EarlyVideoSelectionDelayFailure::TARGET_CHANGED_OR_STALE);
  EXPECT_EQ(ComputeEarlyVideoSelectionDelayNs(
      sample, now, *target, lead, margin, age, 4'000.0, refresh / 1000.0, &reason),
      static_cast<uint64_t>(*step - now));
  EXPECT_EQ(reason, EarlyVideoSelectionDelayFailure::NONE);
}

TEST(TestPresentationFeedbackTiming, EarlyVideoSelectionRejectsExcessiveFutureVblankSkew)
{
  constexpr int64_t lead = 1'500'000;
  constexpr int64_t margin = 1'000'000;
  constexpr int64_t age = 250'000'000;
  for (const int64_t refresh : {6'944'444LL, 2'000'000LL})
  {
    const PresentedVblankSample sample{1'000'000'000, refresh};
    const int64_t limit = std::min<int64_t>(1'000'000, refresh / 4);
    for (const int64_t extra : {0LL, 1LL})
    {
      const int64_t now = sample.presentedNs - limit - extra;
      const auto target = ComputeLatchTargetedVblankNs(sample, now, lead, margin, age);
      ASSERT_TRUE(target);
      EarlyVideoSelectionDelayFailure reason{};
      const auto delay = ComputeEarlyVideoSelectionDelayNs(
          sample, now, *target, lead, margin, age, 20'000.0, refresh / 1000.0, &reason);
      EXPECT_EQ(delay.has_value(), extra == 0);
      EXPECT_EQ(reason, extra == 0 ? EarlyVideoSelectionDelayFailure::NONE
                                  : EarlyVideoSelectionDelayFailure::INVALID_INPUT);
    }
  }
}

TEST(TestPresentationFeedbackTiming, CadenceUncertaintyWakesAtNextExactGridStep)
{
  constexpr int64_t lead = 1'500'000;
  constexpr int64_t margin = 1'000'000;
  constexpr int64_t age = 250'000'000;
  for (const int64_t refresh : {6'944'444LL, 8'333'333LL, 16'666'667LL})
  {
    const PresentedVblankSample sample{1'000'000'000, refresh};
    const int64_t now = sample.presentedNs + 1'000'000;
    const auto target = ComputeLatchTargetedVblankNs(sample, now, lead, margin, age);
    const auto step = ComputeNextLatchTargetStepNs(sample, now, lead, margin, age);
    ASSERT_TRUE(target && step);
    const double guardUs = refresh / 2000.0 + 1000.0;
    for (const double gap : {1.0, guardUs / 2.0, guardUs, guardUs + 1.0})
    {
      EarlyVideoSelectionDelayFailure reason{};
      const auto delay = ComputeEarlyVideoSelectionDelayNs(
          sample, now, *target, lead, margin, age, gap, refresh / 1000.0, &reason);
      ASSERT_TRUE(delay);
      EXPECT_EQ(*delay, static_cast<uint64_t>(*step - now));
      EXPECT_EQ(reason, EarlyVideoSelectionDelayFailure::NONE);
      EXPECT_EQ(ComputeLatchTargetedVblankNs(sample, *step, lead, margin, age),
                *target + refresh);
    }
    // An anchor expiring before the next grid step still wakes at expiry.
    EXPECT_EQ(ComputeEarlyVideoSelectionDelayNs(
                  sample, now, *target, lead, margin, 1'000'100, 1.0, refresh / 1000.0),
              100U);
    EXPECT_FALSE(ComputeEarlyVideoSelectionDelayNs(
        sample, now, *target - refresh, lead, margin, age, 1.0, refresh / 1000.0));
  }
}

TEST(TestPresentationFeedbackTiming, AlignedNearDueBoundarySkipsOnlyStrictlyEarlySteps)
{
  constexpr int64_t refresh = 6'944'444;
  const PresentedVblankSample sample{1'000'000'000, refresh};
  constexpr int64_t now = 1'001'000'000;
  constexpr int64_t lead = 1'500'000;
  constexpr int64_t margin = 1'000'000;
  constexpr int64_t age = 250'000'000;
  const auto target = ComputeLatchTargetedVblankNs(sample, now, lead, margin, age);
  const auto step = ComputeNextLatchTargetStepNs(sample, now, lead, margin, age);
  ASSERT_TRUE(target && step);
  using Bound = EarlyVideoSelectionCadenceBound;
  const auto delay = [&](double gapUs, Bound bound) {
    return ComputeEarlyVideoSelectionDelayNs(sample, now, *target, lead, margin, age,
                                            gapUs, refresh / 1000.0, nullptr, bound);
  };
  const double boundaryUs = (refresh * (1.0 + KODI::VIDEO::CADENCE_HOLD_MARGIN_PERIODS) +
                             1'000'000.0) / 1000.0;
  EXPECT_EQ(delay(10'000.0, Bound::MAXIMUM_OFFSET), static_cast<uint64_t>(*step - now));
  EXPECT_EQ(delay(10'000.0, Bound::ALIGNED_NEAR_DUE_BOUNDARY),
            static_cast<uint64_t>(*step - now + refresh));
  EXPECT_EQ(delay(boundaryUs - 0.001, Bound::ALIGNED_NEAR_DUE_BOUNDARY),
            static_cast<uint64_t>(*step - now));
  EXPECT_EQ(delay(boundaryUs + 0.001, Bound::ALIGNED_NEAR_DUE_BOUNDARY),
            static_cast<uint64_t>(*step - now + refresh));
  // The narrower bound never weakens target and freshness qualification.
  EXPECT_FALSE(ComputeEarlyVideoSelectionDelayNs(
      sample, now, *target - refresh, lead, margin, age, 10'000.0, refresh / 1000.0,
      nullptr, Bound::ALIGNED_NEAR_DUE_BOUNDARY));
  EXPECT_EQ(ComputeEarlyVideoSelectionDelayNs(
      sample, now, *target, lead, margin, 1'000'100, 10'000.0, refresh / 1000.0,
      nullptr, Bound::ALIGNED_NEAR_DUE_BOUNDARY), 100U);
}

TEST(TestPresentationFeedbackTiming, AlignedNearDueBoundPreservesCadenceEligibility)
{
  using Bound = EarlyVideoSelectionCadenceBound;
  constexpr int64_t lead = 1'500'000;
  constexpr int64_t margin = 1'000'000;
  constexpr int64_t age = 250'000'000;
  for (const int64_t refresh : {6'944'444LL, 8'333'333LL, 16'666'667LL})
  {
    const PresentedVblankSample sample{1'000'000'000, refresh};
    const int64_t now = sample.presentedNs + 1'000'000;
    const auto target = ComputeLatchTargetedVblankNs(sample, now, lead, margin, age);
    const auto step = ComputeNextLatchTargetStepNs(sample, now, lead, margin, age);
    ASSERT_TRUE(target && step);
    for (const double ratio : {0.995, 1.0, 1.005})
    {
      const double periodUs = refresh * ratio / 1000.0;
      const double holdMarginUs = periodUs * KODI::VIDEO::CADENCE_HOLD_MARGIN_PERIODS;
      for (double gapUs = 100.0; gapUs <= 50'000.0; gapUs += 100.0)
      {
        const auto delay = ComputeEarlyVideoSelectionDelayNs(
            sample, now, *target, lead, margin, age, gapUs, periodUs, nullptr,
            Bound::ALIGNED_NEAR_DUE_BOUNDARY);
        ASSERT_TRUE(delay);
        // Every skipped grid target must remain EARLY even at the most advanced
        // clock sample within the existing guard and for either cadence side.
        for (int64_t offset = *step - now, k = 1;
             offset < static_cast<int64_t>(*delay); offset += refresh, ++k)
        {
          for (const double jitterUs : {-1000.0, 0.0, 1000.0})
          {
            const double rawError = -periodUs - gapUs + k * refresh / 1000.0 + jitterUs;
            for (const int side : {-1, 0, 1})
            {
              const auto hold = KODI::VIDEO::HoldCadencePhase(
                  side, rawError, periodUs, holdMarginUs);
              ASSERT_TRUE(hold);
              ASSERT_LT(rawError + hold->offset, -periodUs);
            }
          }
        }
      }
    }
  }
}

TEST(TestPresentationFeedbackTiming, NearDueBoundRequiresQualifiedPqVideoExecution)
{
  using Bound = EarlyVideoSelectionCadenceBound;
  EXPECT_EQ(QualifyEarlyVideoSelectionCadenceBound(true, true, true, false),
            Bound::ALIGNED_NEAR_DUE_BOUNDARY);
  EXPECT_EQ(QualifyEarlyVideoSelectionCadenceBound(true, true, false, false),
            Bound::MAXIMUM_OFFSET);
  EXPECT_EQ(QualifyEarlyVideoSelectionCadenceBound(false, true, true, false),
            Bound::MAXIMUM_OFFSET);

  // Existing SDR admission and its narrower late-side certificate retain
  // their established classification.
  EXPECT_EQ(QualifyEarlyVideoSelectionCadenceBound(true, false, false, false),
            Bound::ALIGNED_NEAR_DUE_BOUNDARY);
  EXPECT_EQ(QualifyEarlyVideoSelectionCadenceBound(true, false, true, true),
            Bound::ALIGNED_LATE_CADENCE_SIDE);
  EXPECT_EQ(QualifyEarlyVideoSelectionCadenceBound(false, false, true, true),
            Bound::MAXIMUM_OFFSET);

  constexpr int64_t refresh = 8'333'333;
  constexpr int64_t lead = 1'500'000;
  constexpr int64_t margin = 1'000'000;
  constexpr int64_t age = 250'000'000;
  const PresentedVblankSample sample{1'000'000'000, refresh};
  const int64_t now = sample.presentedNs + 1'000'000;
  const auto target =
      ComputeLatchTargetedVblankNs(sample, now, lead, margin, age);
  ASSERT_TRUE(target);
  const auto nearDueBound = QualifyEarlyVideoSelectionCadenceBound(true, true, true, false);
  const auto pqDelay = ComputeEarlyVideoSelectionDelayNs(
      sample, now, *target, lead, margin, age, 30'000.0, refresh / 1000.0, nullptr,
      nearDueBound);
  const auto conservativeDelay = ComputeEarlyVideoSelectionDelayNs(
      sample, now, *target, lead, margin, age, 30'000.0, refresh / 1000.0, nullptr,
      Bound::MAXIMUM_OFFSET);
  ASSERT_TRUE(pqDelay && conservativeDelay);
  EXPECT_GT(*pqDelay, *conservativeDelay)
      << "the qualified PQ route must consume the aligned boundary's additional safe grid steps";
}

TEST(TestPresentationFeedbackTiming, StableLateCadenceSideSkipsOnlyEarlyStatePreservingSteps)
{
  using Bound = EarlyVideoSelectionCadenceBound;
  constexpr int64_t lead = 1'500'000;
  constexpr int64_t margin = 1'000'000;
  constexpr int64_t age = 250'000'000;
  size_t extended = 0;
  for (const int64_t refresh : {6'944'444LL, 8'333'333LL, 16'666'667LL})
  {
    const PresentedVblankSample sample{1'000'000'000, refresh};
    const int64_t now = sample.presentedNs + 1'000'000;
    const auto target = ComputeLatchTargetedVblankNs(sample, now, lead, margin, age);
    const auto step = ComputeNextLatchTargetStepNs(sample, now, lead, margin, age);
    ASSERT_TRUE(target && step);
    for (const double ratio : {0.99, 0.995, 1.0, 1.005, 1.01})
    {
      const double periodUs = refresh * ratio / 1000.0;
      const double holdMarginUs = periodUs * KODI::VIDEO::CADENCE_HOLD_MARGIN_PERIODS;
      for (double gapUs = 10.0; gapUs <= 50'000.0; gapUs += 10.0)
      {
        const auto ordinary = ComputeEarlyVideoSelectionDelayNs(
            sample, now, *target, lead, margin, age, gapUs, periodUs, nullptr,
            Bound::ALIGNED_NEAR_DUE_BOUNDARY);
        const auto late = ComputeEarlyVideoSelectionDelayNs(
            sample, now, *target, lead, margin, age, gapUs, periodUs, nullptr,
            Bound::ALIGNED_LATE_CADENCE_SIDE);
        ASSERT_EQ(ordinary.has_value(), late.has_value());
        if (!ordinary)
          continue;
        ASSERT_GE(*late, *ordinary);
        if (*late == *ordinary)
          continue;
        ++extended;
        for (int64_t offset = *step - now, k = 1;
             offset < static_cast<int64_t>(*late); offset += refresh, ++k)
        {
          // Every possible omitted evaluation must remain EARLY and retain
          // the established side; subsequent evaluations may independently
          // choose any jitter within the same clock guard.
          for (const double jitterUs : {-1000.0, -500.0, 0.0, 500.0, 1000.0})
          {
            const double rawError = -periodUs - gapUs + k * refresh / 1000.0 + jitterUs;
            const auto hold = KODI::VIDEO::HoldCadencePhase(-1, rawError, periodUs, holdMarginUs);
            ASSERT_TRUE(hold);
            ASSERT_EQ(hold->side, -1);
            ASSERT_LT(rawError + hold->offset, -periodUs);
          }
        }
      }
    }
  }
  EXPECT_GT(extended, 0U);

  constexpr int64_t refresh = 6'944'444;
  const PresentedVblankSample sample{1'000'000'000, refresh};
  const int64_t now = sample.presentedNs + 1'000'000;
  const auto target = ComputeLatchTargetedVblankNs(sample, now, lead, margin, age);
  ASSERT_TRUE(target);
  const auto delay = [&](double phaseGapUs, Bound bound) {
    return ComputeEarlyVideoSelectionDelayNs(sample, now, *target, lead, margin, age,
                                            2 * refresh / 1000.0 + phaseGapUs,
                                            refresh / 1000.0, nullptr, bound);
  };
  const auto stableOrdinary = delay(2100.0, Bound::ALIGNED_NEAR_DUE_BOUNDARY);
  const auto stableLate = delay(2100.0, Bound::ALIGNED_LATE_CADENCE_SIDE);
  ASSERT_TRUE(stableOrdinary && stableLate);
  EXPECT_EQ(*stableLate, *stableOrdinary + refresh);
  // The uncertainty can wrap at the half-period boundary. No tighter bound.
  EXPECT_EQ(delay(2600.0, Bound::ALIGNED_LATE_CADENCE_SIDE),
            delay(2600.0, Bound::ALIGNED_NEAR_DUE_BOUNDARY));
  EXPECT_FALSE(ComputeEarlyVideoSelectionDelayNs(
      sample, now, *target - refresh, lead, margin, age, 16000.0, refresh / 1000.0,
      nullptr, Bound::ALIGNED_LATE_CADENCE_SIDE));
  EXPECT_EQ(ComputeEarlyVideoSelectionDelayNs(
      sample, now, *target, lead, margin, 1'000'100, 16000.0, refresh / 1000.0,
      nullptr, Bound::ALIGNED_LATE_CADENCE_SIDE), 100U);
}

TEST(TestPresentationFeedbackTiming, Hdr10LateCadenceBoundRequiresItsOwnCertificate)
{
  using Bound = EarlyVideoSelectionCadenceBound;
  EXPECT_EQ(QualifyEarlyVideoSelectionCadenceBound(true, true, true, false, true),
            Bound::ALIGNED_LATE_CADENCE_SIDE);
  EXPECT_EQ(QualifyEarlyVideoSelectionCadenceBound(true, true, true, true, false),
            Bound::ALIGNED_NEAR_DUE_BOUNDARY);
  EXPECT_EQ(QualifyEarlyVideoSelectionCadenceBound(true, true, true, false, false),
            Bound::ALIGNED_NEAR_DUE_BOUNDARY);
  EXPECT_EQ(QualifyEarlyVideoSelectionCadenceBound(true, true, false, false, true),
            Bound::MAXIMUM_OFFSET);
  EXPECT_EQ(QualifyEarlyVideoSelectionCadenceBound(false, true, true, false, true),
            Bound::MAXIMUM_OFFSET);
  EXPECT_EQ(QualifyEarlyVideoSelectionCadenceBound(true, false, true, false, true),
            Bound::ALIGNED_NEAR_DUE_BOUNDARY);
  EXPECT_EQ(QualifyEarlyVideoSelectionCadenceBound(true, false, true, true, false),
            Bound::ALIGNED_LATE_CADENCE_SIDE);

  constexpr int64_t refresh = 6'944'444;
  constexpr int64_t lead = 1'500'000;
  constexpr int64_t margin = 1'000'000;
  constexpr int64_t age = 250'000'000;
  const PresentedVblankSample sample{1'000'000'000, refresh};
  const int64_t now = sample.presentedNs + 1'000'000;
  const auto target = ComputeLatchTargetedVblankNs(sample, now, lead, margin, age);
  ASSERT_TRUE(target);
  const auto late = QualifyEarlyVideoSelectionCadenceBound(true, true, true, false, true);
  const auto ordinary = QualifyEarlyVideoSelectionCadenceBound(true, true, true, false, false);
  const auto delay = [&](double gap, Bound bound) {
    return ComputeEarlyVideoSelectionDelayNs(sample, now, *target, lead, margin, age,
                                            2 * refresh / 1000.0 + gap,
                                            refresh / 1000.0, nullptr, bound);
  };
  const auto stable = delay(2100.0, ordinary);
  const auto extended = delay(2100.0, late);
  ASSERT_TRUE(stable && extended);
  EXPECT_EQ(*extended, *stable + refresh);
  EXPECT_EQ(delay(2600.0, late), delay(2600.0, ordinary)); // phase wrapping
  EXPECT_FALSE(ComputeEarlyVideoSelectionDelayNs(
      sample, now, *target - refresh, lead, margin, age, 16000.0, refresh / 1000.0,
      nullptr, late));
  EXPECT_FALSE(ComputeEarlyVideoSelectionDelayNs(
      sample, sample.presentedNs + age + 1, *target, lead, margin, age, 16000.0,
      refresh / 1000.0, nullptr, late));
}

TEST(TestPresentationFeedbackTiming, SelectionRecoveryUsesExactEvaluatedTarget)
{
  constexpr int64_t refresh = 6'944'444;
  constexpr int64_t lead = 1'500'000;
  constexpr int64_t margin = 1'000'000;
  constexpr int64_t age = 250'000'000;
  const PresentedVblankSample oldSample{1'000'000'000, refresh};
  // Six refreshes reported with a microsecond-granularity feedback timestamp.
  const PresentedVblankSample sample{oldSample.presentedNs + 41'667'000, refresh};
  constexpr int64_t now = 1'042'667'000;
  const auto oldTarget = ComputeLatchTargetedVblankNs(oldSample, now, lead, margin, age);
  const auto target = ComputeLatchTargetedVblankNs(sample, now, lead, margin, age);
  ASSERT_TRUE(oldTarget && target);
  ASSERT_EQ(*target - *oldTarget, 336);
  using Bound = EarlyVideoSelectionCadenceBound;
  using Failure = EarlyVideoSelectionDelayFailure;
  Failure failure{};
  std::optional<int64_t> evaluated;
  const auto evaluate = [&](int64_t observed, int64_t clock, double period) {
    return ComputeEarlyVideoSelectionDelayNs(sample, clock, observed, lead, margin, age,
                                            20'000.0, period, &failure,
                                            Bound::ALIGNED_NEAR_DUE_BOUNDARY, &evaluated);
  };
  for (const auto observed : {*oldTarget, *oldTarget - refresh})
  {
    EXPECT_FALSE(evaluate(observed, now, refresh / 1000.0));
    EXPECT_EQ(failure, Failure::TARGET_CHANGED_OR_STALE);
    EXPECT_EQ(evaluated, target) << "SELECTION_RECOVERY_REQUIRES_EVALUATED_TARGET";
  }
  EXPECT_TRUE(evaluate(*target, now, refresh / 1000.0));
  EXPECT_EQ(failure, Failure::NONE);
  EXPECT_EQ(evaluated, target);
  // An expired or incompatible anchor cannot leak a prior target into recovery.
  EXPECT_FALSE(evaluate(*target, sample.presentedNs + age + 1, refresh / 1000.0));
  EXPECT_EQ(failure, Failure::TARGET_CHANGED_OR_STALE);
  EXPECT_FALSE(evaluated);
  evaluated = target;
  EXPECT_FALSE(evaluate(*target, now, refresh / 500.0));
  EXPECT_EQ(failure, Failure::REFRESH_MISMATCH);
  EXPECT_FALSE(evaluated);
}
