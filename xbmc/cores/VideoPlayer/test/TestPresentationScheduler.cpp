/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/VideoPlayer/VideoRenderers/PresentationScheduler.h"

#include <gtest/gtest.h>

#include <cmath>
#include <limits>
#include <random>

using namespace KODI::VIDEO;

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
    int lateFrameHistory = 0)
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

  const double firstInside = std::nextafter(boundary, std::numeric_limits<double>::infinity());
  const auto insideBoundary =
      EvaluatePresentation(Snapshot(firstInside, {Frame(1, framePts)}));
  EXPECT_EQ(insideBoundary.type, PresentationDecisionType::PRESENT);
  EXPECT_EQ(insideBoundary.reason, PresentationDecisionReason::NEAR_DUE);

  const auto due = EvaluatePresentation(Snapshot(framePts, {Frame(1, framePts)}));
  EXPECT_EQ(due.reason, PresentationDecisionReason::DUE);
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

TEST(TestPresentationScheduler, RejectsStaleTimelineAndGeneration)
{
  auto staleTimeline = Snapshot(100.0, {Frame(1, 100.0)});
  staleTimeline.queue.front().identity.timelineGeneration = 8;
  EXPECT_EQ(EvaluatePresentation(staleTimeline).reason,
            PresentationDecisionReason::STALE_TIMELINE);

  auto staleGeneration = Snapshot(100.0, {Frame(1, 100.0)});
  staleGeneration.queue.front().observedGenerationCurrent = false;
  EXPECT_EQ(EvaluatePresentation(staleGeneration).reason,
            PresentationDecisionReason::SUPERSEDED);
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
  queuedWhileOwnershipBlocked.resources.physicalRetirements = 1;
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
  retiring.resources.physicalRetirements = 1;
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
  EXPECT_EQ(EvaluatePresentation(rejected).type, PresentationDecisionType::REJECT_STALE);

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
