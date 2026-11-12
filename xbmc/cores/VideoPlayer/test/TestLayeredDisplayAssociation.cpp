/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/DVDCodecs/Video/LayeredDisplayAssociation.h"

#include <cstdint>
#include <vector>

#include <gtest/gtest.h>

namespace
{
constexpr uint64_t TIMELINE = 4;
constexpr uint32_t EPOCH = 3;
constexpr uint8_t TRAIL_N = 0;
constexpr uint8_t TRAIL_R = 1;
constexpr uint8_t RASL_N = 8;
constexpr uint8_t BLA_W_LP = 16;
constexpr uint8_t IDR_W_RADL = 19;
constexpr uint8_t CRA = 21;

using Outcome = LayeredDisplayAssociation::Outcome;
using Reason = LayeredDisplayAssociation::Reason;
using State = LayeredDisplayAssociation::State;

SourceContributorIdentity Id(uint64_t sequence)
{
  return {sequence, TIMELINE};
}

LayeredRecoveryFact Fact(uint64_t sequence, uint8_t nalType)
{
  // Mirrors the splitter contract: IDR eligible, CRA/BLA unknown, others not.
  const auto qualification = nalType == IDR_W_RADL
                                 ? LayeredRecoveryQualification::RECOVERY_ELIGIBLE
                                 : (nalType >= 16 ? LayeredRecoveryQualification::UNKNOWN
                                                  : LayeredRecoveryQualification::NOT_RECOVERY_ELIGIBLE);
  return {Id(sequence), EPOCH, qualification, nalType};
}

LayeredDisplayAssociation::SubmitResult Submit(LayeredDisplayAssociation& tracker,
                                               uint64_t sequence,
                                               uint8_t nalType)
{
  // Base layer in display order: presentation time follows the sequence.
  return tracker.OnSubmitted(Id(sequence), EPOCH, true, static_cast<int64_t>(sequence) * 1000,
                             Fact(sequence, nalType));
}

uint64_t Output(LayeredDisplayAssociation& tracker, uint64_t sequence)
{
  const auto result = tracker.OnOutput(Id(sequence), EPOCH, 1);
  EXPECT_EQ(result.outcome, Outcome::TRACKED);
  return result.association.packetSequence;
}
} // namespace

TEST(TestLayeredDisplayAssociation, UntouchedTrackerPassesSourcePacketThrough)
{
  LayeredDisplayAssociation tracker;
  const auto result = tracker.OnOutput(Id(7), EPOCH, 0);
  EXPECT_EQ(result.outcome, Outcome::PASS_THROUGH);
  EXPECT_EQ(result.association, Id(7));
}

TEST(TestLayeredDisplayAssociation, MissingPacketFactsLeaveSourcePacketAssociation)
{
  LayeredDisplayAssociation tracker;
  const auto submitted =
      tracker.OnSubmitted(Id(1), EPOCH, true, 1000,
                          {Id(1), EPOCH, LayeredRecoveryQualification::UNKNOWN, 0xff});
  EXPECT_EQ(submitted.outcome, Outcome::DISENGAGED);
  EXPECT_EQ(submitted.reason, Reason::FACTS_UNAVAILABLE);
  EXPECT_EQ(tracker.OnOutput(Id(1), EPOCH, 0).association, Id(1));
}

TEST(TestLayeredDisplayAssociation, ReorderedEnhancementIsAssociatedByDisplayPosition)
{
  // "DV FEL All Layers Test": base layer 1,2,3,4...; enhancement layer coded
  // P b b, output as access units 1,3,4,2,6,7,5.
  LayeredDisplayAssociation tracker;
  std::vector<uint64_t> associations;
  ASSERT_EQ(Submit(tracker, 1, IDR_W_RADL).outcome, Outcome::TRACKED);
  ASSERT_EQ(Submit(tracker, 2, TRAIL_R).outcome, Outcome::TRACKED);
  associations.push_back(Output(tracker, 1));
  ASSERT_EQ(Submit(tracker, 3, TRAIL_N).outcome, Outcome::TRACKED);
  associations.push_back(Output(tracker, 3));
  ASSERT_EQ(Submit(tracker, 4, TRAIL_N).outcome, Outcome::TRACKED);
  associations.push_back(Output(tracker, 4));
  ASSERT_EQ(Submit(tracker, 5, TRAIL_R).outcome, Outcome::TRACKED);
  associations.push_back(Output(tracker, 2));
  ASSERT_EQ(Submit(tracker, 6, TRAIL_N).outcome, Outcome::TRACKED);
  associations.push_back(Output(tracker, 6));
  ASSERT_EQ(Submit(tracker, 7, TRAIL_N).outcome, Outcome::TRACKED);
  associations.push_back(Output(tracker, 7));
  ASSERT_EQ(Submit(tracker, 8, TRAIL_R).outcome, Outcome::TRACKED);
  associations.push_back(Output(tracker, 5));

  EXPECT_EQ(associations, (std::vector<uint64_t>{1, 2, 3, 4, 5, 6, 7}));
  EXPECT_EQ(tracker.GetState(), State::DIVERGED);
}

TEST(TestLayeredDisplayAssociation, SeekPrefixAndRaslRemoveEarliestPositions)
{
  // Flight niwEUT timeline 4: submitted 207/0 208/21 209/8 210/8 211/1 212/0
  // 213/0 214/1; the decoder output 208 212 213 211 and never output
  // 207, 209, 210.
  LayeredDisplayAssociation tracker;
  EXPECT_EQ(Submit(tracker, 207, TRAIL_N).unavailablePosition, Id(207));
  EXPECT_FALSE(tracker.IsDiverged());
  EXPECT_FALSE(Submit(tracker, 208, CRA).unavailablePosition.IsValid());
  const auto firstRasl = Submit(tracker, 209, RASL_N);
  EXPECT_EQ(firstRasl.unavailablePosition, Id(208));
  EXPECT_TRUE(firstRasl.divergedNow);
  EXPECT_EQ(Submit(tracker, 210, RASL_N).unavailablePosition, Id(209));
  EXPECT_TRUE(tracker.IsPositionUnavailable(Id(207)));
  EXPECT_TRUE(tracker.IsPositionUnavailable(Id(208)));
  EXPECT_TRUE(tracker.IsPositionUnavailable(Id(209)));
  EXPECT_FALSE(tracker.IsPositionUnavailable(Id(210)));

  ASSERT_EQ(Submit(tracker, 211, TRAIL_R).outcome, Outcome::TRACKED);
  EXPECT_EQ(Output(tracker, 208), 210u);
  ASSERT_EQ(Submit(tracker, 212, TRAIL_N).outcome, Outcome::TRACKED);
  EXPECT_EQ(Output(tracker, 212), 211u);
  ASSERT_EQ(Submit(tracker, 213, TRAIL_N).outcome, Outcome::TRACKED);
  EXPECT_EQ(Output(tracker, 213), 212u);
  ASSERT_EQ(Submit(tracker, 214, TRAIL_R).outcome, Outcome::TRACKED);
  EXPECT_EQ(Output(tracker, 211), 213u);

  tracker.ForgetPosition(Id(208));
  EXPECT_FALSE(tracker.IsPositionUnavailable(Id(208)));
}

TEST(TestLayeredDisplayAssociation, RaslAfterMidStreamCraIsOutputButAfterBlaIsNot)
{
  LayeredDisplayAssociation tracker;
  ASSERT_EQ(Submit(tracker, 1, IDR_W_RADL).outcome, Outcome::TRACKED);
  ASSERT_EQ(Submit(tracker, 2, CRA).outcome, Outcome::TRACKED);
  EXPECT_FALSE(Submit(tracker, 3, RASL_N).unavailablePosition.IsValid());
  ASSERT_EQ(Submit(tracker, 4, BLA_W_LP).outcome, Outcome::TRACKED);
  EXPECT_TRUE(Submit(tracker, 5, RASL_N).unavailablePosition.IsValid());
}

TEST(TestLayeredDisplayAssociation, ReorderedBaseLayerDisengagesBeforeAnyDivergence)
{
  // Conformant stream: both layers reordered. The second access unit already
  // has an earlier presentation time, before the decoder can output anything
  // out of submission order.
  LayeredDisplayAssociation tracker;
  ASSERT_EQ(tracker.OnSubmitted(Id(1), EPOCH, true, 3000, Fact(1, CRA)).outcome, Outcome::TRACKED);
  const auto second = tracker.OnSubmitted(Id(2), EPOCH, true, 1000, Fact(2, RASL_N));
  EXPECT_EQ(second.outcome, Outcome::DISENGAGED);
  EXPECT_EQ(second.reason, Reason::BASE_LAYER_REORDERED);
  EXPECT_FALSE(second.unavailablePosition.IsValid());
  EXPECT_EQ(tracker.OnOutput(Id(1), EPOCH, 1).association, Id(1));
  EXPECT_FALSE(tracker.IsStreamUnsupported());

  tracker.Restart();
  EXPECT_EQ(tracker.GetState(), State::OBSERVING);
}

TEST(TestLayeredDisplayAssociation, IntegrityLossAfterDivergenceIsReportedAndSticky)
{
  LayeredDisplayAssociation tracker;
  ASSERT_EQ(Submit(tracker, 1, IDR_W_RADL).outcome, Outcome::TRACKED);
  ASSERT_EQ(Submit(tracker, 2, TRAIL_R).outcome, Outcome::TRACKED);
  EXPECT_EQ(Output(tracker, 1), 1u);
  ASSERT_EQ(Submit(tracker, 3, TRAIL_N).outcome, Outcome::TRACKED);
  EXPECT_EQ(Output(tracker, 3), 2u);
  ASSERT_TRUE(tracker.IsDiverged());

  // The base layer turns out to be reordered as well.
  const auto lost = tracker.OnSubmitted(Id(4), EPOCH, true, 500, Fact(4, TRAIL_N));
  EXPECT_EQ(lost.outcome, Outcome::INTEGRITY_LOST);
  EXPECT_TRUE(tracker.IsStreamUnsupported());

  tracker.Restart();
  EXPECT_EQ(tracker.GetState(), State::PASS_THROUGH);
  EXPECT_EQ(Submit(tracker, 10, IDR_W_RADL).outcome, Outcome::PASS_THROUGH);
}

TEST(TestLayeredDisplayAssociation, UnpredictedOutputAndMissingOutputStopTracking)
{
  LayeredDisplayAssociation unexpected;
  EXPECT_TRUE(Submit(unexpected, 1, TRAIL_N).unavailablePosition.IsValid());
  // The decoder output a picture predicted as discarded.
  const auto output = unexpected.OnOutput(Id(1), EPOCH, 1);
  EXPECT_EQ(output.outcome, Outcome::DISENGAGED);
  EXPECT_EQ(output.reason, Reason::UNEXPECTED_OUTPUT);
  EXPECT_EQ(output.association, Id(1));

  LayeredDisplayAssociation missing;
  ASSERT_EQ(Submit(missing, 1, IDR_W_RADL).outcome, Outcome::TRACKED);
  ASSERT_EQ(Submit(missing, 2, TRAIL_R).outcome, Outcome::TRACKED);
  const uint64_t last = 3 + LayeredDisplayAssociation::OUTPUT_LEAD_MARGIN + 1;
  for (uint64_t sequence = 3; sequence <= last; ++sequence)
    ASSERT_EQ(Submit(missing, sequence, TRAIL_R).outcome, Outcome::TRACKED);
  EXPECT_EQ(Output(missing, 1), 1u);
  // Access unit 2 was never output although far newer pictures are.
  const auto late = missing.OnOutput(Id(last), EPOCH, 1);
  EXPECT_EQ(late.reason, Reason::OUTPUT_MISSING);
}

TEST(TestLayeredDisplayAssociation, EpochChangeIsAcceptedOnlyAfterFlush)
{
  LayeredDisplayAssociation tracker;
  EXPECT_EQ(tracker.OnEpochChanged(EPOCH).outcome, Outcome::PASS_THROUGH);
  ASSERT_EQ(Submit(tracker, 1, IDR_W_RADL).outcome, Outcome::TRACKED);
  const auto changed = tracker.OnEpochChanged(EPOCH + 1);
  EXPECT_EQ(changed.outcome, Outcome::DISENGAGED);
  EXPECT_EQ(changed.reason, Reason::EPOCH_CHANGED_WITHOUT_FLUSH);
}
