/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/VideoPlayer/VideoRenderers/PresentationScheduler.h"
#include "cores/VideoPlayer/VideoRenderers/PresentationPhase.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <random>

using namespace KODI::VIDEO;

TEST(TestPresentationPhase, AveragingAcrossPeriodBoundaryUsesCircularPhase)
{
  constexpr double period = 41'708.333333;
  CircularPhaseAccumulator samples;
  for (int i = 0; i < 16; ++i)
  {
    samples.Add(period * 0.98, period);
    samples.Add(period * 1.02, period);
  }

  ASSERT_EQ(samples.Samples(), 32);
  const auto mean = samples.Mean();
  ASSERT_TRUE(mean);
  EXPECT_NEAR(*mean, 0.0, period * 1e-12);
}

TEST(TestPresentationPhase, RateChangeStartsANewPhaseWindow)
{
  constexpr double periodA = 41'708.333333;
  constexpr double periodB = 6'946.759259;
  CircularPhaseAccumulator samples;
  samples.Add(periodA * 0.25, periodA);
  samples.Add(periodB * 0.25, periodB);

  EXPECT_EQ(samples.Samples(), 1);
  EXPECT_DOUBLE_EQ(samples.Period(), periodB);
  ASSERT_TRUE(samples.Mean());
  EXPECT_NEAR(*samples.Mean(), periodB * 0.25, periodB * 1e-12);
}

TEST(TestPresentationPhase, CadenceHoldFollowsPhaseOutsideMargin)
{
  constexpr double period = 8'333.391;
  constexpr double margin = period * CADENCE_HOLD_MARGIN_PERIODS;
  const auto later = HoldCadencePhase(1, -period - margin * 1.5, period, margin);
  ASSERT_TRUE(later);
  EXPECT_EQ(later->side, -1);
  EXPECT_DOUBLE_EQ(later->offset, 0.0);

  const auto earlier = HoldCadencePhase(-1, 5.0 * period + margin * 1.5, period, margin);
  ASSERT_TRUE(earlier);
  EXPECT_EQ(earlier->side, 1);
  EXPECT_DOUBLE_EQ(earlier->offset, 0.0);
}

TEST(TestPresentationPhase, CadenceHoldKeepsEstablishedSideInsideMargin)
{
  constexpr double period = 8'333.391;
  constexpr double margin = period * CADENCE_HOLD_MARGIN_PERIODS;

  // Jitter crossed the boundary: pushed back to the established side.
  const auto crossed = HoldCadencePhase(1, -period - 300.0, period, margin);
  ASSERT_TRUE(crossed);
  EXPECT_EQ(crossed->side, 1);
  EXPECT_NEAR(crossed->phase, -300.0, 1e-6);
  EXPECT_NEAR(crossed->phase + crossed->offset, margin, 1e-6);

  // Same side as established: no offset.
  const auto same = HoldCadencePhase(1, -period + 300.0, period, margin);
  ASSERT_TRUE(same);
  EXPECT_EQ(same->side, 1);
  EXPECT_DOUBLE_EQ(same->offset, 0.0);

  // No history: the observed side is taken.
  const auto fresh = HoldCadencePhase(0, -period - 300.0, period, margin);
  ASSERT_TRUE(fresh);
  EXPECT_EQ(fresh->side, -1);
  EXPECT_DOUBLE_EQ(fresh->offset, 0.0);
}

TEST(TestPresentationPhase, CadenceHoldRejectsInvalidInput)
{
  constexpr double period = 8'333.391;
  EXPECT_FALSE(HoldCadencePhase(1, std::numeric_limits<double>::quiet_NaN(), period, 100.0));
  EXPECT_FALSE(HoldCadencePhase(1, 0.0, 0.0, 100.0));
  EXPECT_FALSE(HoldCadencePhase(1, 0.0, period, 0.0));
  EXPECT_FALSE(HoldCadencePhase(1, 0.0, period, period / 2.0));
}

TEST(TestPresentationPhase, CadenceHoldTurnsJitteredDriftIntoOneCrossing)
{
  // 23.976 fps content on a 120 Hz display drifts about 1 ms per second through the boundary
  // while the media clock jitters by up to 0.9 ms between passes.
  constexpr double period = 8'333.391;
  constexpr double margin = period * CADENCE_HOLD_MARGIN_PERIODS;
  std::mt19937 random(7);
  std::uniform_real_distribution<double> jitter(-900.0, 900.0);

  int side = 0;
  int heldCrossings = 0;
  int rawCrossings = 0;
  int previousHeld = 0;
  int previousRaw = 0;
  for (double phase = 3'000.0; phase > -3'000.0; phase -= 1.0)
  {
    const double error = -period + phase + jitter(random);
    const auto hold = HoldCadencePhase(side, error, period, margin);
    ASSERT_TRUE(hold);
    side = hold->side;

    const int held = hold->phase + hold->offset > 0.0 ? 1 : -1;
    const int raw = hold->phase > 0.0 ? 1 : -1;
    if (previousHeld != 0 && held != previousHeld)
      ++heldCrossings;
    if (previousRaw != 0 && raw != previousRaw)
      ++rawCrossings;
    previousHeld = held;
    previousRaw = raw;
  }

  EXPECT_EQ(heldCrossings, 1);
  EXPECT_GT(rawCrossings, 10);
}

namespace
{
PresentationUnit Frame(uint64_t sequence, double pts, int index = 1)
{
  PresentationUnit unit;
  unit.identity = {4, sequence, 9};
  unit.handle = {index, sequence + 100};
  unit.pts = pts;
  unit.duration = 40.0;
  unit.metadata = {true, sequence % 2 == 0};
  return unit;
}

PresentationSchedulerSnapshot Snapshot(
    double mediaTime,
    std::vector<PresentationUnit> queue,
    PresentationDirection direction = PresentationDirection::FORWARD,
    bool discontinuity = false,
    bool paused = false,
    double speedMagnitude = 1.0,
    int lateFrameHistory = 0,
    bool recovering = false)
{
  PresentationTimingSample timing;
  timing.mediaTime = mediaTime;
  timing.frameDuration = 40.0;
  timing.timelineGeneration = 9;
  timing.playbackStateGeneration = 1;
  timing.direction = direction;
  timing.playbackSpeed = direction == PresentationDirection::REVERSE ? -speedMagnitude
                                                                      : speedMagnitude;
  timing.discontinuity = discontinuity;
  timing.paused = paused;
  timing.lateFrameCount = lateFrameHistory;
  timing.lateFrameHistory = lateFrameHistory;
  timing.recovering = recovering;
  auto construction = CreatePresentationTimingSnapshot(timing);
  PresentationSchedulerSnapshot snapshot(*construction.snapshot);
  snapshot.playback.mode = direction == PresentationDirection::REVERSE
                               ? PresentationPlaybackMode::REVERSE
                               : PresentationPlaybackMode::NORMAL_FORWARD;
  snapshot.queue = std::move(queue);
  return snapshot;
}

struct TimingCase
{
  const char* name;
  double mediaTime;
  std::vector<double> pts;
  PresentationDecisionType type;
  PresentationDecisionReason reason;
  uint64_t selectedSequence;
  size_t skipped;
};
} // namespace

class TestPresentationSchedulerTiming : public testing::TestWithParam<TimingCase>
{
};

TEST_P(TestPresentationSchedulerTiming, EvaluatesFakeTimeDeterministically)
{
  const TimingCase& param = GetParam();
  std::vector<PresentationUnit> queue;
  for (size_t index = 0; index < param.pts.size(); ++index)
    queue.push_back(Frame(index + 1, param.pts[index], static_cast<int>(index + 1)));

  const PresentationDecision decision = EvaluatePresentation(Snapshot(param.mediaTime, queue));
  EXPECT_EQ(decision.type, param.type) << param.name;
  EXPECT_EQ(decision.reason, param.reason) << param.name;
  ASSERT_TRUE(decision.selected.has_value()) << param.name;
  EXPECT_EQ(decision.selected->identity.sequence, param.selectedSequence) << param.name;
  EXPECT_EQ(decision.skipped.size(), param.skipped) << param.name;
}

INSTANTIATE_TEST_SUITE_P(
    FakeTime,
    TestPresentationSchedulerTiming,
    testing::Values(TimingCase{"early", 40.0, {100.0}, PresentationDecisionType::WAIT,
                               PresentationDecisionReason::EARLY, 1, 0},
                    TimingCase{"due", 100.0, {100.0}, PresentationDecisionType::PRESENT,
                               PresentationDecisionReason::DUE, 1, 0},
                    TimingCase{"late", 180.0, {100.0, 140.0, 220.0},
                               PresentationDecisionType::SKIP,
                               PresentationDecisionReason::LATE, 2, 1}));

TEST(TestPresentationScheduler, EmptyQueueRequestsBuffer)
{
  const auto decision = EvaluatePresentation(Snapshot(0.0, {}));
  EXPECT_EQ(decision.state, PresentationSchedulerState::EMPTY);
  EXPECT_EQ(decision.type, PresentationDecisionType::REQUEST_BUFFER);
}

TEST(TestPresentationScheduler, NearDueBoundaryPreservesStrictLegacyComparison)
{
  const double frameDuration = 40.0;
  const double framePts = 100.0;
  const double boundary = framePts - frameDuration;
  const auto atBoundary =
      EvaluatePresentation(Snapshot(boundary, {Frame(1, framePts)}));
  EXPECT_EQ(atBoundary.type, PresentationDecisionType::WAIT);
  EXPECT_EQ(atBoundary.reason, PresentationDecisionReason::EARLY);
  ASSERT_TRUE(atBoundary.nextSelectionAfterPts);
  EXPECT_DOUBLE_EQ(*atBoundary.nextSelectionAfterPts, boundary);

  const double firstInside = std::nextafter(boundary, std::numeric_limits<double>::infinity());
  const auto insideBoundary =
      EvaluatePresentation(Snapshot(firstInside, {Frame(1, framePts)}));
  EXPECT_EQ(insideBoundary.type, PresentationDecisionType::PRESENT);
  EXPECT_EQ(insideBoundary.reason, PresentationDecisionReason::NEAR_DUE);
  EXPECT_FALSE(insideBoundary.nextSelectionAfterPts);

  const auto due = EvaluatePresentation(Snapshot(framePts, {Frame(1, framePts)}));
  EXPECT_EQ(due.reason, PresentationDecisionReason::DUE);
  EXPECT_FALSE(due.nextSelectionAfterPts);
}

TEST(TestPresentationScheduler, EarlySelectionBoundaryTracksExactQueueFrontier)
{
  auto snapshot = Snapshot(20.0, {Frame(1, 100.0), Frame(2, 140.0, 2)});
  const auto original = EvaluatePresentation(snapshot);
  ASSERT_TRUE(original.nextSelectionAfterPts);
  ASSERT_TRUE(original.selected);
  EXPECT_DOUBLE_EQ(*original.nextSelectionAfterPts, 60.0);
  EXPECT_EQ(original.selected->handle, snapshot.queue.front().handle);

  snapshot.queue.push_back(Frame(3, 180.0, 3));
  const auto replenished = EvaluatePresentation(snapshot);
  EXPECT_EQ(replenished.nextSelectionAfterPts, original.nextSelectionAfterPts);
  ASSERT_TRUE(replenished.selected);
  EXPECT_EQ(replenished.selected->handle, original.selected->handle);

  snapshot.queue.erase(snapshot.queue.begin());
  const auto changed = EvaluatePresentation(snapshot);
  ASSERT_TRUE(changed.nextSelectionAfterPts);
  ASSERT_TRUE(changed.selected);
  EXPECT_DOUBLE_EQ(*changed.nextSelectionAfterPts, 100.0);
  EXPECT_EQ(changed.selected->handle, snapshot.queue.front().handle);
}

TEST(TestPresentationScheduler, NonTimingDependenciesDoNotAdvertiseSelectionBoundary)
{
  EXPECT_FALSE(EvaluatePresentation(Snapshot(20.0, {})).nextSelectionAfterPts);
  EXPECT_FALSE(EvaluatePresentation(Snapshot(20.0, {Frame(1, 100.0)},
                                            PresentationDirection::FORWARD, true))
                   .nextSelectionAfterPts);
  auto draining = Snapshot(20.0, {Frame(1, 100.0)});
  draining.lifecycle = PresentationLifecycleState::DRAINING;
  EXPECT_FALSE(EvaluatePresentation(draining).nextSelectionAfterPts);

  auto paused = Snapshot(20.0, {Frame(1, 100.0)}, PresentationDirection::FORWARD,
                         false, true, 0.0);
  paused.playback.mode = PresentationPlaybackMode::PAUSED_HOLD;
  EXPECT_FALSE(EvaluatePresentation(paused).nextSelectionAfterPts);

  auto trick = Snapshot(20.0, {Frame(1, 100.0)}, PresentationDirection::FORWARD,
                        false, false, 2.0);
  trick.playback.mode = PresentationPlaybackMode::TRICK_PLAY_FORWARD;
  EXPECT_FALSE(EvaluatePresentation(trick).nextSelectionAfterPts);
}

TEST(TestPresentationScheduler, NearDueRemainsEligibleWithRetainedPastOwnership)
{
  // PRESENT_PAST is renderer ownership retained for the existing presentation
  // lifecycle. It is not playback-history evidence and must not suppress the
  // forward near-due timing policy after steady-state playback has begun.
  auto snapshot = Snapshot(61.0, {Frame(3, 100.0, 3)});
  snapshot.current = Frame(2, 60.0, 2);
  snapshot.past = Frame(1, 20.0, 1);

  const auto decision = EvaluatePresentation(snapshot);

  EXPECT_EQ(decision.type, PresentationDecisionType::PRESENT);
  EXPECT_EQ(decision.reason, PresentationDecisionReason::NEAR_DUE);
  ASSERT_TRUE(decision.selected.has_value());
  EXPECT_EQ(decision.selected->handle, snapshot.queue.front().handle);
}

TEST(TestPresentationScheduler, LateSkipBoundaryAndHistoryCutoffAreExact)
{
  const std::vector<PresentationUnit> queue{Frame(1, 0.0), Frame(2, 100.0, 2)};
  const double stableThreshold =
      100.0 + PresentationLatenessPolicy::STABLE_HISTORY_SKIP_FACTOR * 40.0;
  const double immediatelyBelow =
      std::nextafter(stableThreshold, -std::numeric_limits<double>::infinity());

  const auto before = EvaluatePresentation(
      Snapshot(immediatelyBelow, queue, PresentationDirection::FORWARD,
               false, false, 1.0, PresentationLatenessPolicy::LATE_HISTORY_CUTOFF));
  EXPECT_EQ(before.type, PresentationDecisionType::PRESENT);
  EXPECT_EQ(before.selected->identity.sequence, 1U);

  const auto at = EvaluatePresentation(
      Snapshot(stableThreshold, queue, PresentationDirection::FORWARD,
               false, false, 1.0, PresentationLatenessPolicy::LATE_HISTORY_CUTOFF));
  EXPECT_EQ(at.type, PresentationDecisionType::SKIP);
  EXPECT_EQ(at.selected->identity.sequence, 2U);

  const auto unstable = EvaluatePresentation(
      Snapshot(100.0, queue, PresentationDirection::FORWARD, false, false, 1.0,
               PresentationLatenessPolicy::LATE_HISTORY_CUTOFF + 1));
  EXPECT_EQ(unstable.type, PresentationDecisionType::SKIP);
  EXPECT_EQ(unstable.selected->identity.sequence, 2U);
}

TEST(TestPresentationScheduler, LateSelectionReturnsExactSkippedPrefix)
{
  const auto decision = EvaluatePresentation(
      Snapshot(119.2, {Frame(1, 0.0), Frame(2, 40.0, 2), Frame(3, 80.0, 3),
                       Frame(4, 160.0, 4)}));
  ASSERT_EQ(decision.type, PresentationDecisionType::SKIP);
  ASSERT_TRUE(decision.selected.has_value());
  EXPECT_EQ(decision.selected->identity.sequence, 3U);
  EXPECT_EQ(decision.skipped,
            (std::vector<RenderFrameHandle>{{1, 101}, {2, 102}}));
}

TEST(TestPresentationScheduler, PauseHoldsCurrent)
{
  auto snapshot = Snapshot(100.0, {Frame(2, 100.0, 2)},
                           PresentationDirection::FORWARD, false, true);
  snapshot.current = Frame(1, 60.0);
  snapshot.playback.mode = PresentationPlaybackMode::PAUSED_HOLD;
  const auto decision = EvaluatePresentation(snapshot);
  EXPECT_EQ(decision.state, PresentationSchedulerState::PAUSED);
  EXPECT_EQ(decision.type, PresentationDecisionType::HOLD_CURRENT);
  ASSERT_TRUE(decision.selected.has_value());
  EXPECT_EQ(decision.selected->identity.sequence, 1U);
}

TEST(TestPresentationScheduler, PauseRejectsStaleCurrentGeneration)
{
  auto snapshot = Snapshot(100.0, {Frame(2, 100.0, 2)},
                           PresentationDirection::FORWARD, false, true);
  snapshot.current = Frame(1, 60.0);
  snapshot.current->observedGenerationCurrent = false;
  snapshot.playback.mode = PresentationPlaybackMode::PAUSED_HOLD;
  const auto decision = EvaluatePresentation(snapshot);
  EXPECT_EQ(decision.type, PresentationDecisionType::REJECT_STALE);
  EXPECT_EQ(decision.reason, PresentationDecisionReason::SUPERSEDED);
  ASSERT_TRUE(decision.stale.has_value());
  EXPECT_EQ(decision.stale->role, PresentationOwnershipRole::CURRENT);
  EXPECT_EQ(decision.stale->unit.handle, snapshot.current->handle);
  EXPECT_EQ(decision.stale->unit.identity.sequence, snapshot.current->identity.sequence);
}

TEST(TestPresentationScheduler, PausedInterlacedPolicyKeepsCurrentAndPastUnchanged)
{
  auto snapshot = Snapshot(100.0, {Frame(3, 140.0, 3)},
                           PresentationDirection::FORWARD, false, true);
  snapshot.current = Frame(2, 100.0, 2);
  snapshot.current->field = PresentationField::TOP;
  snapshot.current->method = PresentationMethod::BOB;
  snapshot.past = Frame(1, 60.0, 1);
  snapshot.past->field = PresentationField::BOTTOM;
  snapshot.past->method = PresentationMethod::BOB;
  snapshot.playback.mode = PresentationPlaybackMode::PAUSED_HOLD;

  const auto decision = EvaluatePresentation(snapshot);
  EXPECT_EQ(decision.type, PresentationDecisionType::HOLD_CURRENT);
  ASSERT_TRUE(decision.selected.has_value());
  EXPECT_EQ(decision.selected->handle, snapshot.current->handle);
  EXPECT_EQ(decision.selected->field, PresentationField::TOP);
  EXPECT_TRUE(decision.skipped.empty());
  EXPECT_EQ(snapshot.past->field, PresentationField::BOTTOM);
}

TEST(TestPresentationScheduler, FrameAdvanceIsEligibleButIntentIsNotConsumed)
{
  auto snapshot = Snapshot(0.0, {Frame(2, 1000.0)},
                           PresentationDirection::FORWARD, false, true);
  snapshot.playback.mode = PresentationPlaybackMode::FRAME_ADVANCE;
  snapshot.queue.front().oneShotIntent = PresentationOneShotIntent::FRAME_ADVANCE;
  const auto decision = EvaluatePresentation(snapshot);
  EXPECT_EQ(decision.type, PresentationDecisionType::PRESENT);
  EXPECT_EQ(decision.reason, PresentationDecisionReason::FRAME_ADVANCE);
}

TEST(TestPresentationScheduler, ForcedPresentationIsDeterministicPolicyOnly)
{
  auto snapshot = Snapshot(0.0, {Frame(2, 1000.0)});
  snapshot.playback.mode = PresentationPlaybackMode::FORCED_PRESENTATION;
  const auto first = EvaluatePresentation(snapshot);
  const auto second = EvaluatePresentation(snapshot);
  EXPECT_EQ(first.type, PresentationDecisionType::PRESENT);
  EXPECT_EQ(first.selected->handle, second.selected->handle);
}

TEST(TestPresentationScheduler, TrickPlayModesPreserveDirectionPolicy)
{
  auto forward = Snapshot(100.0, {Frame(1, 100.0)}, PresentationDirection::FORWARD,
                          false, false, 2.0);
  forward.playback.mode = PresentationPlaybackMode::TRICK_PLAY_FORWARD;
  EXPECT_EQ(EvaluatePresentation(forward).reason, PresentationDecisionReason::DUE);

  auto reverse = Snapshot(100.0, {Frame(1, 120.0)}, PresentationDirection::REVERSE,
                          false, false, 2.0);
  reverse.playback.mode = PresentationPlaybackMode::TRICK_PLAY_REVERSE;
  const auto decision = EvaluatePresentation(reverse);
  EXPECT_EQ(decision.type, PresentationDecisionType::PRESENT);
  EXPECT_EQ(decision.reason, PresentationDecisionReason::REVERSE_PLAYBACK);
}

TEST(TestPresentationScheduler, RejectsContradictoryPlaybackModeFacts)
{
  auto reverseAsForward =
      Snapshot(100.0, {Frame(1, 120.0)}, PresentationDirection::REVERSE);
  reverseAsForward.playback.mode = PresentationPlaybackMode::NORMAL_FORWARD;
  EXPECT_EQ(EvaluatePresentation(reverseAsForward).reason,
            PresentationDecisionReason::INVALID_PLAYBACK_INTENT);

  auto unpausedHold = Snapshot(100.0, {Frame(1, 100.0)});
  unpausedHold.playback.mode = PresentationPlaybackMode::PAUSED_HOLD;
  EXPECT_EQ(EvaluatePresentation(unpausedHold).type,
            PresentationDecisionType::INVALID_INPUT);

  auto normalSpeedTrick = Snapshot(100.0, {Frame(1, 100.0)});
  normalSpeedTrick.playback.mode = PresentationPlaybackMode::TRICK_PLAY_FORWARD;
  EXPECT_EQ(EvaluatePresentation(normalSpeedTrick).reason,
            PresentationDecisionReason::INVALID_PLAYBACK_INTENT);
}

TEST(TestPresentationScheduler, RefusesToSkipOrTransferLaterOneShotIntent)
{
  for (const size_t position : {0U, 1U, 2U})
  {
    auto snapshot = Snapshot(
        220.0, {Frame(1, 100.0), Frame(2, 140.0, 2), Frame(3, 180.0, 3),
                Frame(4, 260.0, 4)});
    snapshot.queue[position].oneShotIntent = PresentationOneShotIntent::FRAME_ADVANCE;
    const auto decision = EvaluatePresentation(snapshot);
    EXPECT_EQ(decision.type, PresentationDecisionType::INVALID_INPUT) << position;
    EXPECT_EQ(decision.reason, PresentationDecisionReason::INVALID_PLAYBACK_INTENT)
        << position;
    EXPECT_FALSE(decision.selected.has_value()) << position;
    EXPECT_TRUE(decision.skipped.empty()) << position;
  }
}

TEST(TestPresentationScheduler, OneShotFrontierRejectsForwardCrossingNormal)
{
  const std::vector<PresentationOneShotFrontierEntry> queue{{PresentationOneShotIntent::RECOVERY,
                                                              0.0}};
  EXPECT_EQ(QualifyOneShotFrontierAdmission(false, PresentationOneShotIntent::NONE, -0.020,
                                            queue),
            PresentationOneShotFrontierDecision::REJECT_ONE_SHOT_FRONTIER_CROSSING);
}

TEST(TestPresentationScheduler, OneShotFrontierAllowsFollowingAndEqualPts)
{
  const std::vector<PresentationOneShotFrontierEntry> queue{{PresentationOneShotIntent::RECOVERY,
                                                              12.880}};
  EXPECT_EQ(QualifyOneShotFrontierAdmission(false, PresentationOneShotIntent::NONE, 12.920,
                                            queue),
            PresentationOneShotFrontierDecision::ALLOW);
  EXPECT_EQ(QualifyOneShotFrontierAdmission(false, PresentationOneShotIntent::NONE, 12.880,
                                            queue),
            PresentationOneShotFrontierDecision::ALLOW);
}

TEST(TestPresentationScheduler, OneShotFrontierAllowsOrdinaryReorderWithoutBarrier)
{
  const std::vector<PresentationOneShotFrontierEntry> queue{{PresentationOneShotIntent::NONE,
                                                              12.880}};
  EXPECT_EQ(QualifyOneShotFrontierAdmission(false, PresentationOneShotIntent::NONE, 12.810,
                                            queue),
            PresentationOneShotFrontierDecision::ALLOW);
}

TEST(TestPresentationScheduler, OneShotFrontierIsSymmetricForReversePlayback)
{
  const std::vector<PresentationOneShotFrontierEntry> queue{{PresentationOneShotIntent::RECOVERY,
                                                              12.880}};
  EXPECT_EQ(QualifyOneShotFrontierAdmission(true, PresentationOneShotIntent::NONE, 12.920,
                                            queue),
            PresentationOneShotFrontierDecision::REJECT_ONE_SHOT_FRONTIER_CROSSING);
  EXPECT_EQ(QualifyOneShotFrontierAdmission(true, PresentationOneShotIntent::NONE, 12.810,
                                            queue),
            PresentationOneShotFrontierDecision::ALLOW);
}

TEST(TestPresentationScheduler, OneShotFrontierCoversFrameAdvance)
{
  const std::vector<PresentationOneShotFrontierEntry> queue{{PresentationOneShotIntent::FRAME_ADVANCE,
                                                              10.0}};
  EXPECT_EQ(QualifyOneShotFrontierAdmission(false, PresentationOneShotIntent::NONE, 9.0, queue),
            PresentationOneShotFrontierDecision::REJECT_ONE_SHOT_FRONTIER_CROSSING);
}

TEST(TestPresentationScheduler, RejectsStaleTimelineAndGeneration)
{
  auto staleTimeline = Snapshot(100.0, {Frame(1, 100.0)});
  staleTimeline.queue.front().identity.timelineGeneration = 8;
  const auto staleTimelineDecision = EvaluatePresentation(staleTimeline);
  EXPECT_EQ(staleTimelineDecision.reason, PresentationDecisionReason::STALE_TIMELINE);
  ASSERT_TRUE(staleTimelineDecision.stale.has_value());
  EXPECT_EQ(staleTimelineDecision.stale->role, PresentationOwnershipRole::QUEUED);
  EXPECT_EQ(staleTimelineDecision.stale->unit.handle, staleTimeline.queue.front().handle);
  EXPECT_EQ(staleTimelineDecision.stale->unit.identity.timelineGeneration, 8U);

  auto staleGeneration = Snapshot(100.0, {Frame(1, 100.0)});
  staleGeneration.queue.front().observedGenerationCurrent = false;
  const auto staleGenerationDecision = EvaluatePresentation(staleGeneration);
  EXPECT_EQ(staleGenerationDecision.reason, PresentationDecisionReason::SUPERSEDED);
  ASSERT_TRUE(staleGenerationDecision.stale.has_value());
  EXPECT_EQ(staleGenerationDecision.stale->role, PresentationOwnershipRole::QUEUED);
  EXPECT_EQ(staleGenerationDecision.stale->unit.handle, staleGeneration.queue.front().handle);
  EXPECT_FALSE(staleGenerationDecision.stale->unit.observedGenerationCurrent);
}

TEST(TestPresentationScheduler, ReversePlaybackUsesReverseEligibility)
{
  auto snapshot = Snapshot(100.0, {Frame(1, 120.0), Frame(2, 80.0, 2)},
                           PresentationDirection::REVERSE);
  const auto decision = EvaluatePresentation(snapshot);
  EXPECT_EQ(decision.type, PresentationDecisionType::PRESENT);
  EXPECT_EQ(decision.reason, PresentationDecisionReason::REVERSE_PLAYBACK);
  ASSERT_TRUE(decision.selected.has_value());
  EXPECT_EQ(decision.selected->identity.sequence, 1U);
}

TEST(TestPresentationScheduler, OrderedForwardQueueSelectsAndSkipsWithoutReordering)
{
  const auto decision =
      EvaluatePresentation(Snapshot(180.0, {Frame(1, 100.0), Frame(2, 140.0, 2),
                                            Frame(3, 220.0, 3)}));
  ASSERT_EQ(decision.type, PresentationDecisionType::SKIP);
  ASSERT_TRUE(decision.selected.has_value());
  EXPECT_EQ(decision.selected->identity.sequence, 2U);
  ASSERT_EQ(decision.skipped.size(), 1U);
  EXPECT_EQ(decision.skipped.front(), (RenderFrameHandle{1, 101}));
}

TEST(TestPresentationScheduler, OrderedReverseQueuePreservesLegacyFirstSelectionThreshold)
{
  auto snapshot = Snapshot(
      180.0, {Frame(1, 240.0), Frame(2, 200.0, 2), Frame(3, 160.0, 3)},
      PresentationDirection::REVERSE);
  const auto decision = EvaluatePresentation(snapshot);
  ASSERT_EQ(decision.type, PresentationDecisionType::PRESENT);
  ASSERT_TRUE(decision.selected.has_value());
  EXPECT_EQ(decision.selected->identity.sequence, 1U);
  EXPECT_TRUE(decision.skipped.empty());
}

TEST(TestPresentationScheduler, ReverseMultipleDueFramesNeverUseForwardPrefixSkipping)
{
  auto snapshot = Snapshot(
      200.0, {Frame(1, 240.0), Frame(2, 200.0, 2), Frame(3, 160.0, 3)},
      PresentationDirection::REVERSE, false, false, 1.0,
      PresentationLatenessPolicy::LATE_HISTORY_CUTOFF + 1);
  const auto decision = EvaluatePresentation(snapshot);
  EXPECT_EQ(decision.type, PresentationDecisionType::PRESENT);
  ASSERT_TRUE(decision.selected.has_value());
  EXPECT_EQ(decision.selected->identity.sequence, 1U);
  EXPECT_TRUE(decision.skipped.empty());
}

TEST(TestPresentationScheduler, EqualPtsRetainsInputOrderWithoutPrematureSkip)
{
  for (const int history : {PresentationLatenessPolicy::LATE_HISTORY_CUTOFF,
                            PresentationLatenessPolicy::LATE_HISTORY_CUTOFF + 1})
  {
    const auto decision = EvaluatePresentation(
        Snapshot(100.0, {Frame(1, 100.0), Frame(2, 100.0, 2)},
                 PresentationDirection::FORWARD, false, false, 1.0, history));
    ASSERT_EQ(decision.type, PresentationDecisionType::PRESENT) << history;
    ASSERT_TRUE(decision.selected.has_value()) << history;
    EXPECT_EQ(decision.selected->identity.sequence, 1U) << history;
    EXPECT_TRUE(decision.skipped.empty()) << history;
  }
}

TEST(TestPresentationScheduler, RejectsMalformedQueueOrderConservatively)
{
  const auto forward =
      EvaluatePresentation(Snapshot(100.0, {Frame(1, 120.0), Frame(2, 80.0, 2)}));
  EXPECT_EQ(forward.type, PresentationDecisionType::INVALID_INPUT);
  EXPECT_EQ(forward.reason, PresentationDecisionReason::INVALID_QUEUE_ORDER);
  EXPECT_FALSE(forward.selected.has_value());
  EXPECT_TRUE(forward.skipped.empty());

  auto reverse = Snapshot(100.0, {Frame(1, 80.0), Frame(2, 120.0, 2)},
                          PresentationDirection::REVERSE);
  const auto reverseDecision = EvaluatePresentation(reverse);
  EXPECT_EQ(reverseDecision.type, PresentationDecisionType::INVALID_INPUT);
  EXPECT_EQ(reverseDecision.reason, PresentationDecisionReason::INVALID_QUEUE_ORDER);
}

TEST(TestPresentationScheduler, DistinguishesStarvationAndResourceBlocking)
{
  auto starved = Snapshot(0.0, {});
  EXPECT_EQ(EvaluatePresentation(starved).reason, PresentationDecisionReason::STARVATION);

  auto backendBlocked = Snapshot(0.0, {});
  backendBlocked.resources.producerBlock =
      PresentationResourceFacts::ProducerBlock::BACKEND_CAPACITY;
  EXPECT_EQ(EvaluatePresentation(backendBlocked).reason,
            PresentationDecisionReason::BACKEND_CAPACITY);

  auto queuedWhileBackendBlocked = Snapshot(100.0, {Frame(1, 80.0)});
  queuedWhileBackendBlocked.resources.producerBlock =
      PresentationResourceFacts::ProducerBlock::BACKEND_CAPACITY;
  EXPECT_EQ(EvaluatePresentation(queuedWhileBackendBlocked).type,
            PresentationDecisionType::PRESENT);

  auto queuedWhileOwnershipBlocked = Snapshot(100.0, {Frame(1, 80.0)});
  queuedWhileOwnershipBlocked.resources.logicalFreeSlots = 0;
  queuedWhileOwnershipBlocked.resources.reservationSlots = 0;
  queuedWhileOwnershipBlocked.resources.retiringLifetimes = 1;
  queuedWhileOwnershipBlocked.resources.producerBlock =
      PresentationResourceFacts::ProducerBlock::LOGICAL_OWNERSHIP;
  EXPECT_EQ(EvaluatePresentation(queuedWhileOwnershipBlocked).type,
            PresentationDecisionType::PRESENT);

  auto noSlot = Snapshot(0.0, {});
  noSlot.resources.logicalFreeSlots = 0;
  noSlot.resources.reservationSlots = 0;
  noSlot.resources.producerBlock =
      PresentationResourceFacts::ProducerBlock::LOGICAL_OWNERSHIP;
  EXPECT_EQ(EvaluatePresentation(noSlot).reason,
            PresentationDecisionReason::NO_LOGICAL_SLOT);

  auto retiring = Snapshot(0.0, {});
  retiring.resources.logicalFreeSlots = 0;
  retiring.resources.reservationSlots = 0;
  retiring.resources.retiringLifetimes = 1;
  retiring.resources.producerBlock =
      PresentationResourceFacts::ProducerBlock::LOGICAL_OWNERSHIP;
  EXPECT_EQ(EvaluatePresentation(retiring).reason,
            PresentationDecisionReason::PHYSICAL_RETIREMENT_PENDING);
}

TEST(TestPresentationScheduler, RecoveryBoundaryRejectsThenRequestsClockCorrectionAsData)
{
  auto rejected = Snapshot(100.0, {Frame(1, 80.0)});
  rejected.playback.mode = PresentationPlaybackMode::RECOVERY;
  rejected.queue.front().oneShotIntent = PresentationOneShotIntent::RECOVERY;
  rejected.playback.recoveryBoundaryPts = 90.0;
  const auto rejectedDecision = EvaluatePresentation(rejected);
  EXPECT_EQ(rejectedDecision.type, PresentationDecisionType::REJECT_STALE);
  EXPECT_EQ(rejectedDecision.reason, PresentationDecisionReason::RECOVERY_BOUNDARY);
  ASSERT_TRUE(rejectedDecision.stale.has_value());
  EXPECT_EQ(rejectedDecision.stale->role, PresentationOwnershipRole::QUEUED);
  EXPECT_EQ(rejectedDecision.stale->unit.handle, rejected.queue.front().handle);

  auto accepted = Snapshot(100.0, {Frame(2, 100.0)});
  accepted.playback.mode = PresentationPlaybackMode::RECOVERY;
  accepted.queue.front().oneShotIntent = PresentationOneShotIntent::RECOVERY;
  accepted.playback.recoveryBoundaryPts = 90.0;
  const auto decision = EvaluatePresentation(accepted);
  EXPECT_EQ(decision.type, PresentationDecisionType::PRESENT);
  EXPECT_EQ(decision.clockCorrection.type, ClockCorrectionType::DISCONTINUITY);
  EXPECT_DOUBLE_EQ(decision.clockCorrection.targetMediaTime, 100.0);
}

TEST(TestPresentationScheduler, DiscontinuityWaitsForExplicitRecoveryPolicy)
{
  auto snapshot = Snapshot(100.0, {Frame(1, 100.0)}, PresentationDirection::FORWARD, true);
  const auto decision = EvaluatePresentation(snapshot);
  EXPECT_EQ(decision.state, PresentationSchedulerState::RECOVERING);
  EXPECT_EQ(decision.type, PresentationDecisionType::WAIT);
  EXPECT_EQ(decision.reason, PresentationDecisionReason::DISCONTINUITY);
}

TEST(TestPresentationScheduler, ReconfigureAndShutdownAreTerminalPolicyFacts)
{
  auto reconfigure = Snapshot(100.0, {Frame(1, 100.0)});
  reconfigure.lifecycle = PresentationLifecycleState::RECONFIGURING;
  EXPECT_EQ(EvaluatePresentation(reconfigure).reason,
            PresentationDecisionReason::RECONFIGURE);

  auto shutdown = reconfigure;
  shutdown.lifecycle = PresentationLifecycleState::SHUTDOWN;
  const auto decision = EvaluatePresentation(shutdown);
  EXPECT_EQ(decision.state, PresentationSchedulerState::STOPPED);
  EXPECT_EQ(decision.reason, PresentationDecisionReason::SHUTDOWN);

  auto draining = reconfigure;
  draining.lifecycle = PresentationLifecycleState::DRAINING;
  const auto drainingDecision = EvaluatePresentation(draining);
  EXPECT_EQ(drainingDecision.state, PresentationSchedulerState::DRAINING);
  EXPECT_EQ(drainingDecision.reason, PresentationDecisionReason::DRAINING);
}

TEST(TestPresentationScheduler, MetadataIsOpaqueAndRepeatedEvaluationIsDeterministic)
{
  auto first = Snapshot(100.0, {Frame(1, 100.0)});
  first.queue.front().field = PresentationField::TOP;
  first.queue.front().method = PresentationMethod::BOB;
  auto second = first;
  second.queue.front().metadata = {false, false};
  const auto firstDecision = EvaluatePresentation(first);
  const auto secondDecision = EvaluatePresentation(second);
  EXPECT_EQ(firstDecision.type, secondDecision.type);
  EXPECT_EQ(firstDecision.reason, secondDecision.reason);
  EXPECT_EQ(firstDecision.selected->handle, secondDecision.selected->handle);
  EXPECT_EQ(firstDecision.selected->field, PresentationField::TOP);
  EXPECT_EQ(firstDecision.selected->method, PresentationMethod::BOB);

  const auto repeated = EvaluatePresentation(first);
  EXPECT_EQ(firstDecision.type, repeated.type);
  EXPECT_EQ(firstDecision.reason, repeated.reason);
  EXPECT_EQ(firstDecision.selected->handle, repeated.selected->handle);
}

TEST(TestPresentationScheduler, FixedSeedModelAlwaysSelectsQualifiedQueuedUnit)
{
  std::mt19937 generator(0x4b4f4449U);
  std::uniform_int_distribution<int> countDistribution(1, 8);
  std::uniform_int_distribution<int> initialDistribution(800, 1200);
  std::uniform_int_distribution<int> deltaDistribution(0, 80);
  std::bernoulli_distribution reverseDistribution;

  for (int iteration = 0; iteration < 256; ++iteration)
  {
    const int count = countDistribution(generator);
    const bool reverse = reverseDistribution(generator);
    std::vector<PresentationUnit> queue;
    double pts = initialDistribution(generator);
    for (int index = 0; index < count; ++index)
    {
      queue.push_back(Frame(index + 1, pts, index + 1));
      pts += reverse ? -deltaDistribution(generator) : deltaDistribution(generator);
    }

    auto snapshot = Snapshot(1000.0, queue,
                             reverse ? PresentationDirection::REVERSE
                                     : PresentationDirection::FORWARD);
    const auto first = EvaluatePresentation(snapshot);
    const auto second = EvaluatePresentation(snapshot);
    EXPECT_EQ(first.type, second.type);
    EXPECT_EQ(first.reason, second.reason);
    EXPECT_EQ(first.skipped, second.skipped);
    if (first.selected.has_value())
    {
      EXPECT_TRUE(first.selected->IsActionable());
      EXPECT_EQ(first.selected->identity.timelineGeneration,
                snapshot.timing.TimelineGeneration());
      EXPECT_EQ(first.selected->handle, second.selected->handle);
    }
  }
}

TEST(TestPresentationScheduler, FixedSeedAdversarialLifecycleAndResourceModelIsPure)
{
  constexpr uint32_t seed{0x50333038U};
  std::mt19937 generator(seed);
  std::uniform_int_distribution<int> countDistribution(0, 8);
  std::uniform_int_distribution<int> deltaDistribution(1, 80);
  std::array<bool, 8> modesSeen{};
  std::array<bool, 4> lifecyclesSeen{};
  std::array<bool, 5> resourcesSeen{};
  std::array<bool, 8> decisionsSeen{};
  std::array<bool, 3> staleClassesSeen{};

  for (int iteration = 0; iteration < 1024; ++iteration)
  {
    const auto mode = static_cast<PresentationPlaybackMode>(iteration % modesSeen.size());
    const auto lifecycle =
        static_cast<PresentationLifecycleState>((iteration / modesSeen.size()) %
                                                lifecyclesSeen.size());
    const size_t resourceCase = (iteration / 32) % resourcesSeen.size();
    const size_t staleCase = (iteration / 160) % staleClassesSeen.size();
    const bool reverse = mode == PresentationPlaybackMode::REVERSE ||
                         mode == PresentationPlaybackMode::TRICK_PLAY_REVERSE;
    const bool paused = mode == PresentationPlaybackMode::PAUSED_HOLD ||
                        mode == PresentationPlaybackMode::FRAME_ADVANCE;
    const bool recovering = mode == PresentationPlaybackMode::RECOVERY;
    const int count = (mode == PresentationPlaybackMode::FRAME_ADVANCE || recovering)
                          ? std::max(1, countDistribution(generator))
                          : countDistribution(generator);
    std::vector<PresentationUnit> queue;
    double pts = 1000.0;
    for (int index = 0; index < count; ++index)
    {
      queue.push_back(Frame(index + 1, pts, index + 1));
      pts += reverse ? -deltaDistribution(generator) : deltaDistribution(generator);
    }

    auto snapshot = Snapshot(1000.0 + static_cast<double>(iteration % 161), queue,
                             reverse ? PresentationDirection::REVERSE
                                     : PresentationDirection::FORWARD,
                             false, paused,
                             mode == PresentationPlaybackMode::TRICK_PLAY_FORWARD ||
                                     mode == PresentationPlaybackMode::TRICK_PLAY_REVERSE
                                 ? 2.0
                                 : 1.0,
                             0, recovering);
    snapshot.observedLifecycleGeneration = static_cast<uint64_t>(iteration + 1);
    snapshot.lifecycle = lifecycle;
    snapshot.playback.mode = mode;
    modesSeen[static_cast<size_t>(mode)] = true;
    lifecyclesSeen[static_cast<size_t>(lifecycle)] = true;

    switch (resourceCase)
    {
      case 0:
        snapshot.resources.logicalFreeSlots = 0;
        snapshot.resources.reservationSlots = 0;
        snapshot.resources.producerBlock =
            PresentationResourceFacts::ProducerBlock::LOGICAL_OWNERSHIP;
        break;
      case 1:
        snapshot.resources.retiringLifetimes = 2;
        break;
      case 2:
        snapshot.resources.backendCapacity =
            PresentationResourceFacts::BackendCapacity::BLOCKED;
        snapshot.resources.producerBlock =
            PresentationResourceFacts::ProducerBlock::BACKEND_CAPACITY;
        break;
      case 3:
        snapshot.resources.producerBlock =
            PresentationResourceFacts::ProducerBlock::ADMISSION_CLOSED;
        break;
      default:
        break;
    }
    resourcesSeen[resourceCase] = true;

    if (!snapshot.queue.empty() && mode == PresentationPlaybackMode::FRAME_ADVANCE)
      snapshot.queue.front().oneShotIntent = PresentationOneShotIntent::FRAME_ADVANCE;
    else if (!snapshot.queue.empty() && recovering)
      snapshot.queue.front().oneShotIntent = PresentationOneShotIntent::RECOVERY;

    // These are observed stale facts only. Authoritative slot-reuse rejection
    // remains covered at the RenderManager application boundary.
    if (!snapshot.queue.empty() && lifecycle == PresentationLifecycleState::RUNNING)
    {
      if (staleCase == 1)
        snapshot.queue.front().identity.timelineGeneration -= 1;
      else if (staleCase == 2)
        snapshot.queue.front().observedGenerationCurrent = false;
      staleClassesSeen[staleCase] = true;
    }
    if (snapshot.queue.size() > 1 && lifecycle == PresentationLifecycleState::RUNNING &&
        iteration % 31 == 0)
    {
      std::swap(snapshot.queue[0], snapshot.queue[1]);
    }

    const auto queueBefore = snapshot.queue;
    const PresentationDecision first = EvaluatePresentation(snapshot);
    const PresentationDecision second = EvaluatePresentation(snapshot);
    EXPECT_EQ(first.type, second.type);
    EXPECT_EQ(first.reason, second.reason);
    EXPECT_EQ(first.skipped, second.skipped);
    EXPECT_EQ(first.selected.has_value(), second.selected.has_value());
    decisionsSeen[static_cast<size_t>(first.type)] = true;
    EXPECT_EQ(snapshot.queue.size(), queueBefore.size());
    for (size_t index = 0; index < snapshot.queue.size(); ++index)
    {
      EXPECT_EQ(snapshot.queue[index].handle, queueBefore[index].handle);
      EXPECT_EQ(snapshot.queue[index].oneShotIntent, queueBefore[index].oneShotIntent);
    }
    if (first.selected.has_value())
    {
      const auto selected = std::find_if(
          snapshot.queue.begin(), snapshot.queue.end(), [&](const PresentationUnit& unit)
          { return unit.handle == first.selected->handle; });
      EXPECT_NE(selected, snapshot.queue.end());
    }
  }

  EXPECT_TRUE(std::all_of(modesSeen.begin(), modesSeen.end(), [](bool seen) { return seen; }));
  EXPECT_TRUE(std::all_of(lifecyclesSeen.begin(), lifecyclesSeen.end(),
                          [](bool seen) { return seen; }));
  EXPECT_TRUE(std::all_of(resourcesSeen.begin(), resourcesSeen.end(),
                          [](bool seen) { return seen; }));
  EXPECT_TRUE(std::all_of(decisionsSeen.begin(), decisionsSeen.end(),
                          [](bool seen) { return seen; }));
  EXPECT_TRUE(std::all_of(staleClassesSeen.begin(), staleClassesSeen.end(),
                          [](bool seen) { return seen; }));
}
