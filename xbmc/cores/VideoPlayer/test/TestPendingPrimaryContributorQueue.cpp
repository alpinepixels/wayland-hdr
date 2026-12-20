/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/DVDCodecs/Video/PendingPrimaryContributorQueue.h"

#include <gtest/gtest.h>

namespace
{
void PopulatePrimary(VideoPicture& picture, uint64_t sequence, uint64_t timeline)
{
  picture.sourceContributorIdentity = {sequence, timeline};
  picture.sourcePacketSequence = sequence;
  picture.identity = {2, sequence, timeline};
}

SecondaryVideoContributorFrame MakeContributor(uint64_t sequence,
                                               uint64_t timeline,
                                               uint32_t decoderEpoch = 2)
{
  OwnedSecondaryVideoContributorFrame frame{av_frame_alloc()};
  EXPECT_NE(frame, nullptr);
  auto result = SecondaryVideoContributorFrame::Create({sequence, timeline}, std::move(frame),
                                                        {}, std::nullopt, decoderEpoch);
  EXPECT_TRUE(result.IsCreated());
  return std::move(*result.contributor);
}

void Offer(SecondaryVideoContributorMailbox& mailbox, uint64_t sequence, uint64_t timeline)
{
  EXPECT_EQ(mailbox.Offer(MakeContributor(sequence, timeline)),
            SecondaryVideoContributorMailboxOfferResult::ACCEPTED);
}

LayeredRecoveryFact RecoveryFact(uint64_t sequence,
                                 uint64_t timeline,
                                 LayeredRecoveryQualification qualification,
                                 uint8_t firstVclNalType = 0)
{
  return {{sequence, timeline}, 2, qualification, firstVclNalType};
}
} // unnamed namespace

TEST(TestPendingPrimaryContributorQueue, PrimaryWaitsForExactContributorThenCompletes)
{
  SecondaryVideoContributorMailbox mailbox{3};
  PendingPrimaryContributorQueue queue{3, 3};
  VideoPicture completed;
  VideoPicture primary;
  PopulatePrimary(primary, 5, 3);

  EXPECT_EQ(queue.Retain(primary, true),
            PendingPrimaryContributorQueue::RetainResult::RETAINED);
  EXPECT_EQ(queue.CompleteOldest(mailbox, completed),
            PendingPrimaryContributorQueue::CompleteResult::WAITING_FOR_EXACT_CONTRIBUTOR);
  EXPECT_FALSE(completed.enhancementContributor);

  Offer(mailbox, 5, 3);
  EXPECT_EQ(queue.CompleteOldest(mailbox, completed),
            PendingPrimaryContributorQueue::CompleteResult::COMPLETED);
  ASSERT_TRUE(completed.enhancementContributor);
  EXPECT_EQ(completed.sourceContributorIdentity, SourceContributorIdentity({5, 3}));
  EXPECT_EQ(completed.enhancementContributor->GetIdentity(), SourceContributorIdentity({5, 3}));
}

TEST(TestPendingPrimaryContributorQueue, ReadyLaterPrimariesDoNotLeapfrogOldest)
{
  SecondaryVideoContributorMailbox mailbox{3};
  PendingPrimaryContributorQueue queue{3, 3};
  VideoPicture completed;
  VideoPicture primary5;
  VideoPicture primary6;
  VideoPicture primary7;
  PopulatePrimary(primary5, 5, 3);
  PopulatePrimary(primary6, 6, 3);
  PopulatePrimary(primary7, 7, 3);

  ASSERT_EQ(queue.Retain(primary5, true),
            PendingPrimaryContributorQueue::RetainResult::RETAINED);
  ASSERT_EQ(queue.Retain(primary6, true),
            PendingPrimaryContributorQueue::RetainResult::RETAINED);
  ASSERT_EQ(queue.Retain(primary7, true),
            PendingPrimaryContributorQueue::RetainResult::RETAINED);
  Offer(mailbox, 6, 3);
  Offer(mailbox, 7, 3);

  EXPECT_EQ(queue.CompleteOldest(mailbox, completed),
            PendingPrimaryContributorQueue::CompleteResult::WAITING_FOR_EXACT_CONTRIBUTOR);
  EXPECT_EQ(queue.Size(), 3U);

  Offer(mailbox, 5, 3);
  ASSERT_EQ(queue.CompleteOldest(mailbox, completed),
            PendingPrimaryContributorQueue::CompleteResult::COMPLETED);
  EXPECT_EQ(completed.sourceContributorIdentity.packetSequence, 5U);
  ASSERT_EQ(queue.CompleteOldest(mailbox, completed),
            PendingPrimaryContributorQueue::CompleteResult::COMPLETED);
  EXPECT_EQ(completed.sourceContributorIdentity.packetSequence, 6U);
  ASSERT_EQ(queue.CompleteOldest(mailbox, completed),
            PendingPrimaryContributorQueue::CompleteResult::COMPLETED);
  EXPECT_EQ(completed.sourceContributorIdentity.packetSequence, 7U);
}

TEST(TestPendingPrimaryContributorQueue,
     LaterExactContributorFreesMailboxForPendingDecoderOutput)
{
  // This reproduces the FEL stall: primary 6 is the FIFO head, primary 2 is
  // retained behind it, and the bounded mailbox contains 2 plus an unrelated
  // later contributor. Before the fix, only 6 was probed, so the mailbox
  // remained full and a decoded pending contributor could not be promoted.
  SecondaryVideoContributorMailbox mailbox{3};
  mailbox.SetMaximumDepth(2);
  PendingPrimaryContributorQueue queue{3, 16};
  VideoPicture completed;
  VideoPicture primary6;
  VideoPicture primary2;
  PopulatePrimary(primary6, 6, 3);
  PopulatePrimary(primary2, 2, 3);

  ASSERT_EQ(queue.Retain(primary6, true),
            PendingPrimaryContributorQueue::RetainResult::RETAINED);
  ASSERT_EQ(queue.Retain(primary2, true),
            PendingPrimaryContributorQueue::RetainResult::RETAINED);
  Offer(mailbox, 2, 3);
  Offer(mailbox, 56, 3);

  EXPECT_EQ(mailbox.Offer(MakeContributor(58, 3)),
            SecondaryVideoContributorMailboxOfferResult::OCCUPIED);
  EXPECT_EQ(queue.CompleteOldest(mailbox, completed),
            PendingPrimaryContributorQueue::CompleteResult::WAITING_FOR_EXACT_CONTRIBUTOR);
  EXPECT_EQ(queue.Size(), 2U);
  EXPECT_EQ(mailbox.Size(), 1U);

  // The exact 2:3 contributor was consumed into its retained primary without
  // leapfrogging FIFO head 6:3. Capacity is now available for 58:3.
  EXPECT_EQ(mailbox.Offer(MakeContributor(58, 3)),
            SecondaryVideoContributorMailboxOfferResult::ACCEPTED);
  EXPECT_EQ(queue.CompleteOldest(mailbox, completed),
            PendingPrimaryContributorQueue::CompleteResult::WAITING_FOR_EXACT_CONTRIBUTOR);
  EXPECT_EQ(mailbox.Size(), 2U);
}

TEST(TestPendingPrimaryContributorQueue,
     DecodedPrimariesDrainBehindBlockedHeadAndPublishInPrimaryOrder)
{
  // Models the post-reset codec edge: avcodec_send_packet requires receive
  // progress while EL165 is delayed. Retaining 166 and 167 frees primary
  // decoder progress without publishing either past 165.
  SecondaryVideoContributorMailbox mailbox{4};
  PendingPrimaryContributorQueue queue{4, 16};
  VideoPicture completed;
  VideoPicture primary165;
  VideoPicture primary166;
  VideoPicture primary167;
  PopulatePrimary(primary165, 165, 4);
  PopulatePrimary(primary166, 166, 4);
  PopulatePrimary(primary167, 167, 4);

  ASSERT_EQ(queue.Retain(primary165, true),
            PendingPrimaryContributorQueue::RetainResult::RETAINED);
  ASSERT_EQ(queue.CompleteOldest(mailbox, completed),
            PendingPrimaryContributorQueue::CompleteResult::WAITING_FOR_EXACT_CONTRIBUTOR);

  // Later receive_frame results are retained in primary output order. Their
  // exact contributors may become available first but cannot bypass 165.
  ASSERT_EQ(queue.Retain(primary166, true),
            PendingPrimaryContributorQueue::RetainResult::RETAINED);
  ASSERT_EQ(queue.Retain(primary167, true),
            PendingPrimaryContributorQueue::RetainResult::RETAINED);
  EXPECT_EQ(queue.Size(), 3U);
  Offer(mailbox, 166, 4);
  Offer(mailbox, 167, 4);

  EXPECT_EQ(queue.CompleteOldest(mailbox, completed),
            PendingPrimaryContributorQueue::CompleteResult::WAITING_FOR_EXACT_CONTRIBUTOR);
  Offer(mailbox, 165, 4);

  ASSERT_EQ(queue.CompleteOldest(mailbox, completed),
            PendingPrimaryContributorQueue::CompleteResult::COMPLETED);
  EXPECT_EQ(completed.sourceContributorIdentity, SourceContributorIdentity({165, 4}));
  ASSERT_EQ(queue.CompleteOldest(mailbox, completed),
            PendingPrimaryContributorQueue::CompleteResult::COMPLETED);
  EXPECT_EQ(completed.sourceContributorIdentity, SourceContributorIdentity({166, 4}));
  ASSERT_EQ(queue.CompleteOldest(mailbox, completed),
            PendingPrimaryContributorQueue::CompleteResult::COMPLETED);
  EXPECT_EQ(completed.sourceContributorIdentity, SourceContributorIdentity({167, 4}));
}

TEST(TestPendingPrimaryContributorQueue, HevcDecodedPrimaryContainmentIsBounded)
{
  // FFmpeg enforces HEVC MaxDpbSize at 16. The codec configures this queue to
  // the same bound so receive-side draining remains finite while its head is
  // waiting for an exact enhancement contributor.
  constexpr std::size_t hevcMaxDecodedPictures = 16;
  PendingPrimaryContributorQueue queue{4, hevcMaxDecodedPictures};
  VideoPicture primary;
  for (uint64_t sequence = 165; sequence < 165 + hevcMaxDecodedPictures; ++sequence)
  {
    PopulatePrimary(primary, sequence, 4);
    EXPECT_EQ(queue.Retain(primary, true),
              PendingPrimaryContributorQueue::RetainResult::RETAINED);
  }
  PopulatePrimary(primary, 181, 4);
  EXPECT_EQ(queue.Retain(primary, true),
            PendingPrimaryContributorQueue::RetainResult::CAPACITY_EXHAUSTED);
  EXPECT_EQ(queue.Size(), hevcMaxDecodedPictures);
}

TEST(TestPendingPrimaryContributorQueue, TimelineTransitionInvalidatesRetainedPrimaryAndRejectsStaleEl)
{
  SecondaryVideoContributorMailbox mailbox{3};
  PendingPrimaryContributorQueue queue{3, 2};
  VideoPicture completed;
  VideoPicture oldPrimary;
  VideoPicture newPrimary;
  PopulatePrimary(oldPrimary, 5, 3);
  PopulatePrimary(newPrimary, 5, 4);

  ASSERT_EQ(queue.Retain(oldPrimary, true),
            PendingPrimaryContributorQueue::RetainResult::RETAINED);
  VideoPicture oldPrimaryLater;
  PopulatePrimary(oldPrimaryLater, 6, 3);
  ASSERT_EQ(queue.Retain(oldPrimaryLater, true),
            PendingPrimaryContributorQueue::RetainResult::RETAINED);
  EXPECT_EQ(queue.Invalidate(4), std::vector<SourceContributorIdentity>({{5, 3}, {6, 3}}));
  EXPECT_FALSE(queue.HasPending());
  EXPECT_EQ(mailbox.SetActiveTimelineGeneration(4),
            SecondaryVideoContributorMailboxTimelineResult::APPLIED);

  ASSERT_EQ(queue.Retain(newPrimary, true),
            PendingPrimaryContributorQueue::RetainResult::RETAINED);
  EXPECT_EQ(mailbox.Offer(MakeContributor(5, 3)),
            SecondaryVideoContributorMailboxOfferResult::STALE_TIMELINE);
  EXPECT_EQ(queue.CompleteOldest(mailbox, completed),
            PendingPrimaryContributorQueue::CompleteResult::WAITING_FOR_EXACT_CONTRIBUTOR);

  Offer(mailbox, 5, 4);
  ASSERT_EQ(queue.CompleteOldest(mailbox, completed),
            PendingPrimaryContributorQueue::CompleteResult::COMPLETED);
  ASSERT_TRUE(completed.enhancementContributor);
  EXPECT_EQ(completed.enhancementContributor->GetIdentity(), SourceContributorIdentity({5, 4}));
}

TEST(TestPendingPrimaryContributorQueue, IncompleteResidualPrimaryCannotLeaveQueue)
{
  SecondaryVideoContributorMailbox mailbox{9};
  PendingPrimaryContributorQueue queue{9, 1};
  VideoPicture completed;
  VideoPicture primary11;
  VideoPicture primary12;
  PopulatePrimary(primary11, 11, 9);
  PopulatePrimary(primary12, 12, 9);

  ASSERT_EQ(queue.Retain(primary11, true),
            PendingPrimaryContributorQueue::RetainResult::RETAINED);
  EXPECT_TRUE(queue.IsAtCapacity());
  EXPECT_EQ(queue.Retain(primary12, true),
            PendingPrimaryContributorQueue::RetainResult::CAPACITY_EXHAUSTED);
  EXPECT_EQ(queue.CompleteOldest(mailbox, completed),
            PendingPrimaryContributorQueue::CompleteResult::WAITING_FOR_EXACT_CONTRIBUTOR);
  EXPECT_FALSE(completed.sourceContributorIdentity.IsValid());
}

TEST(TestPendingPrimaryContributorQueue, PrimaryOnlyEntryDoesNotRequireAnEnhancementContributor)
{
  SecondaryVideoContributorMailbox mailbox{9};
  PendingPrimaryContributorQueue queue{9, 1};
  VideoPicture primary;
  VideoPicture completed;
  PopulatePrimary(primary, 12, 9);

  ASSERT_EQ(queue.Retain(primary, false), PendingPrimaryContributorQueue::RetainResult::RETAINED);
  ASSERT_EQ(queue.CompleteOldest(mailbox, completed),
            PendingPrimaryContributorQueue::CompleteResult::COMPLETED);
  EXPECT_EQ(completed.sourceContributorIdentity, SourceContributorIdentity({12, 9}));
  EXPECT_FALSE(completed.enhancementContributor);
}

TEST(TestPendingPrimaryContributorQueue,
     NonRecoverableSecondaryHeadRetiresThenExactLaterHeadCompletes)
{
  SecondaryVideoContributorMailbox mailbox{4};
  PendingPrimaryContributorQueue queue{4, 4};
  VideoPicture completed;
  VideoPicture primary219;
  VideoPicture primary220;
  PopulatePrimary(primary219, 219, 4);
  PopulatePrimary(primary220, 220, 4);
  ASSERT_EQ(queue.Retain(primary219, true),
            PendingPrimaryContributorQueue::RetainResult::RETAINED);
  ASSERT_EQ(queue.Retain(primary220, true),
            PendingPrimaryContributorQueue::RetainResult::RETAINED);
  Offer(mailbox, 220, 4);

  EXPECT_EQ(queue.CompleteOldest(
                mailbox, completed,
                RecoveryFact(219, 4, LayeredRecoveryQualification::NOT_RECOVERY_ELIGIBLE),
                LayeredRecoveryState::UNRESOLVED),
            PendingPrimaryContributorQueue::CompleteResult::SECONDARY_RECOVERY_UNAVAILABLE);
  EXPECT_EQ(queue.OldestIdentity(), SourceContributorIdentity({220, 4}));
  ASSERT_EQ(queue.CompleteOldest(mailbox, completed, std::nullopt,
                                 LayeredRecoveryState::UNRESOLVED),
            PendingPrimaryContributorQueue::CompleteResult::COMPLETED);
  EXPECT_EQ(completed.sourceContributorIdentity, SourceContributorIdentity({220, 4}));
}

TEST(TestPendingPrimaryContributorQueue, MultipleNonRecoverableHeadsRetireStrictlyFifo)
{
  SecondaryVideoContributorMailbox mailbox{5};
  PendingPrimaryContributorQueue queue{5, 16};
  VideoPicture completed;
  for (uint64_t sequence = 336; sequence <= 346; ++sequence)
  {
    VideoPicture primary;
    PopulatePrimary(primary, sequence, 5);
    ASSERT_EQ(queue.Retain(primary, true),
              PendingPrimaryContributorQueue::RetainResult::RETAINED);
  }
  Offer(mailbox, 346, 5);

  for (uint64_t sequence = 336; sequence < 346; ++sequence)
  {
    EXPECT_EQ(queue.CompleteOldest(
                  mailbox, completed,
                  RecoveryFact(sequence, 5, LayeredRecoveryQualification::NOT_RECOVERY_ELIGIBLE),
                  LayeredRecoveryState::UNRESOLVED),
              PendingPrimaryContributorQueue::CompleteResult::SECONDARY_RECOVERY_UNAVAILABLE);
  }
  ASSERT_EQ(queue.CompleteOldest(mailbox, completed, std::nullopt,
                                 LayeredRecoveryState::UNRESOLVED),
            PendingPrimaryContributorQueue::CompleteResult::COMPLETED);
  EXPECT_EQ(completed.sourceContributorIdentity, SourceContributorIdentity({346, 5}));
}

TEST(TestPendingPrimaryContributorQueue, RecoverableOrUnknownHeadWaitsForExactContributor)
{
  SecondaryVideoContributorMailbox mailbox{6};
  PendingPrimaryContributorQueue queue{6, 2};
  VideoPicture completed;
  VideoPicture primary;
  PopulatePrimary(primary, 448, 6);
  ASSERT_EQ(queue.Retain(primary, true),
            PendingPrimaryContributorQueue::RetainResult::RETAINED);

  EXPECT_EQ(queue.CompleteOldest(
                mailbox, completed,
                RecoveryFact(448, 6, LayeredRecoveryQualification::RECOVERY_ELIGIBLE),
                LayeredRecoveryState::UNRESOLVED),
            PendingPrimaryContributorQueue::CompleteResult::WAITING_FOR_EXACT_CONTRIBUTOR);
  EXPECT_EQ(queue.CompleteOldest(
                mailbox, completed,
                RecoveryFact(448, 6, LayeredRecoveryQualification::UNKNOWN),
                LayeredRecoveryState::UNRESOLVED),
            PendingPrimaryContributorQueue::CompleteResult::WAITING_FOR_EXACT_CONTRIBUTOR);
  EXPECT_EQ(queue.Size(), 1U);

  Offer(mailbox, 448, 6);
  EXPECT_EQ(queue.CompleteOldest(
                mailbox, completed,
                RecoveryFact(448, 6, LayeredRecoveryQualification::NOT_RECOVERY_ELIGIBLE),
                LayeredRecoveryState::UNRESOLVED),
            PendingPrimaryContributorQueue::CompleteResult::COMPLETED);
  EXPECT_EQ(completed.sourceContributorIdentity, SourceContributorIdentity({448, 6}));
}

TEST(TestPendingPrimaryContributorQueue, ConvergedRecoveryDoesNotGateLaterExactAssociation)
{
  SecondaryVideoContributorMailbox mailbox{7};
  PendingPrimaryContributorQueue queue{7, 1};
  VideoPicture completed;
  VideoPicture primary;
  PopulatePrimary(primary, 500, 7);
  ASSERT_EQ(queue.Retain(primary, true),
            PendingPrimaryContributorQueue::RetainResult::RETAINED);

  EXPECT_EQ(queue.CompleteOldest(
                mailbox, completed,
                RecoveryFact(500, 7, LayeredRecoveryQualification::NOT_RECOVERY_ELIGIBLE),
                LayeredRecoveryState::CONVERGED),
            PendingPrimaryContributorQueue::CompleteResult::WAITING_FOR_EXACT_CONTRIBUTOR);
  Offer(mailbox, 500, 7);
  EXPECT_EQ(queue.CompleteOldest(mailbox, completed, std::nullopt,
                                 LayeredRecoveryState::CONVERGED),
            PendingPrimaryContributorQueue::CompleteResult::COMPLETED);
}

TEST(TestPendingPrimaryContributorQueue,
     ExactCraPublishesThenMissingRaslRetiresBeforeExactTrailConverges)
{
  SecondaryVideoContributorMailbox mailbox{4};
  PendingPrimaryContributorQueue queue{4, 4};
  VideoPicture completed;
  for (const uint64_t sequence : {259ULL, 260ULL, 261ULL, 262ULL})
  {
    VideoPicture primary;
    PopulatePrimary(primary, sequence, 4);
    ASSERT_EQ(queue.Retain(primary, true),
              PendingPrimaryContributorQueue::RetainResult::RETAINED);
  }

  const auto cra = RecoveryFact(259, 4, LayeredRecoveryQualification::UNKNOWN,
                                21 /* CRA_NUT */);
  Offer(mailbox, 259, 4);
  ASSERT_EQ(queue.CompleteOldest(mailbox, completed, cra, LayeredRecoveryState::UNRESOLVED),
            PendingPrimaryContributorQueue::CompleteResult::COMPLETED);
  EXPECT_EQ(completed.sourceContributorIdentity, SourceContributorIdentity({259, 4}));
  LayeredRecoveryState state = AdvanceLayeredRecoveryState(LayeredRecoveryState::UNRESOLVED, cra);
  EXPECT_EQ(state, LayeredRecoveryState::CRA_LEADING_PICTURES);

  const auto rasl260 = RecoveryFact(260, 4,
                                    LayeredRecoveryQualification::NOT_RECOVERY_ELIGIBLE,
                                    8 /* RASL_N */);
  EXPECT_EQ(queue.CompleteOldest(mailbox, completed, rasl260, state),
            PendingPrimaryContributorQueue::CompleteResult::SECONDARY_RECOVERY_UNAVAILABLE);
  const auto rasl261 = RecoveryFact(261, 4,
                                    LayeredRecoveryQualification::NOT_RECOVERY_ELIGIBLE,
                                    8 /* RASL_N */);
  EXPECT_EQ(queue.CompleteOldest(mailbox, completed, rasl261, state),
            PendingPrimaryContributorQueue::CompleteResult::SECONDARY_RECOVERY_UNAVAILABLE);

  const auto trail = RecoveryFact(262, 4,
                                  LayeredRecoveryQualification::NOT_RECOVERY_ELIGIBLE,
                                  1 /* TRAIL_R */);
  Offer(mailbox, 262, 4);
  ASSERT_EQ(queue.CompleteOldest(mailbox, completed, trail, state),
            PendingPrimaryContributorQueue::CompleteResult::COMPLETED);
  EXPECT_EQ(completed.sourceContributorIdentity, SourceContributorIdentity({262, 4}));
  state = AdvanceLayeredRecoveryState(state, trail);
  EXPECT_EQ(state, LayeredRecoveryState::CONVERGED);
}

TEST(TestPendingPrimaryContributorQueue, ExactRaslWinsDuringCraLeadingPictures)
{
  SecondaryVideoContributorMailbox mailbox{4};
  PendingPrimaryContributorQueue queue{4, 1};
  VideoPicture completed;
  VideoPicture primary;
  PopulatePrimary(primary, 260, 4);
  ASSERT_EQ(queue.Retain(primary, true),
            PendingPrimaryContributorQueue::RetainResult::RETAINED);
  Offer(mailbox, 260, 4);

  EXPECT_EQ(queue.CompleteOldest(
                mailbox, completed,
                RecoveryFact(260, 4, LayeredRecoveryQualification::NOT_RECOVERY_ELIGIBLE,
                             8 /* RASL_N */),
                LayeredRecoveryState::CRA_LEADING_PICTURES),
            PendingPrimaryContributorQueue::CompleteResult::COMPLETED);
  EXPECT_EQ(completed.sourceContributorIdentity, SourceContributorIdentity({260, 4}));
}

TEST(TestPendingPrimaryContributorQueue, IdrConvergesImmediatelyButCraAndRadlDoNot)
{
  const auto idr = RecoveryFact(448, 6, LayeredRecoveryQualification::RECOVERY_ELIGIBLE,
                                19 /* IDR_W_RADL */);
  EXPECT_EQ(AdvanceLayeredRecoveryState(LayeredRecoveryState::UNRESOLVED, idr),
            LayeredRecoveryState::CONVERGED);

  const auto cra = RecoveryFact(259, 6, LayeredRecoveryQualification::UNKNOWN,
                                21 /* CRA_NUT */);
  EXPECT_EQ(AdvanceLayeredRecoveryState(LayeredRecoveryState::UNRESOLVED, cra),
            LayeredRecoveryState::CRA_LEADING_PICTURES);

  const auto radl = RecoveryFact(260, 6,
                                 LayeredRecoveryQualification::NOT_RECOVERY_ELIGIBLE,
                                 6 /* RADL_N */);
  EXPECT_EQ(AdvanceLayeredRecoveryState(LayeredRecoveryState::CRA_LEADING_PICTURES, radl),
            LayeredRecoveryState::CRA_LEADING_PICTURES);

  const auto exactTrail = RecoveryFact(261, 6,
                                       LayeredRecoveryQualification::NOT_RECOVERY_ELIGIBLE,
                                       1 /* TRAIL_R */);
  EXPECT_EQ(AdvanceLayeredRecoveryState(LayeredRecoveryState::UNRESOLVED, exactTrail),
            LayeredRecoveryState::CONVERGED);
}

TEST(TestPendingPrimaryContributorQueue, UnknownOrBlaFactRemainsFailClosed)
{
  SecondaryVideoContributorMailbox mailbox{4};
  PendingPrimaryContributorQueue queue{4, 1};
  VideoPicture completed;
  VideoPicture primary;
  PopulatePrimary(primary, 500, 4);
  ASSERT_EQ(queue.Retain(primary, true),
            PendingPrimaryContributorQueue::RetainResult::RETAINED);

  const auto bla = RecoveryFact(500, 4, LayeredRecoveryQualification::UNKNOWN,
                                16 /* BLA_W_LP */);
  EXPECT_EQ(AdvanceLayeredRecoveryState(LayeredRecoveryState::UNRESOLVED, bla),
            LayeredRecoveryState::UNRESOLVED);
  EXPECT_EQ(queue.CompleteOldest(mailbox, completed, bla, LayeredRecoveryState::UNRESOLVED),
            PendingPrimaryContributorQueue::CompleteResult::WAITING_FOR_EXACT_CONTRIBUTOR);
}

TEST(TestPendingPrimaryContributorQueue, TerminalSecondaryReleasesHeadsInFifoOrder)
{
  SecondaryVideoContributorMailbox mailbox{3};
  PendingPrimaryContributorQueue queue{3, 3};
  VideoPicture completed;
  VideoPicture primary5;
  VideoPicture primary6;
  VideoPicture primary7;
  PopulatePrimary(primary5, 5, 3);
  PopulatePrimary(primary6, 6, 3);
  PopulatePrimary(primary7, 7, 3);
  ASSERT_EQ(queue.Retain(primary5, true),
            PendingPrimaryContributorQueue::RetainResult::RETAINED);
  ASSERT_EQ(queue.Retain(primary6, true),
            PendingPrimaryContributorQueue::RetainResult::RETAINED);
  ASSERT_EQ(queue.Retain(primary7, true),
            PendingPrimaryContributorQueue::RetainResult::RETAINED);
  Offer(mailbox, 6, 3);

  // While the secondary decoder can still produce, the head waits.
  EXPECT_EQ(queue.CompleteOldest(mailbox, completed),
            PendingPrimaryContributorQueue::CompleteResult::WAITING_FOR_EXACT_CONTRIBUTOR);

  // Once it is terminal the head is released without its contributor, and an
  // associated later picture still completes in order behind it.
  EXPECT_EQ(queue.CompleteOldest(mailbox, completed, std::nullopt,
                                 LayeredRecoveryState::CONVERGED, true),
            PendingPrimaryContributorQueue::CompleteResult::SECONDARY_TERMINAL);
  EXPECT_EQ(completed.sourceContributorIdentity, SourceContributorIdentity({5, 3}));
  EXPECT_FALSE(completed.enhancementContributor);

  EXPECT_EQ(queue.CompleteOldest(mailbox, completed, std::nullopt,
                                 LayeredRecoveryState::CONVERGED, true),
            PendingPrimaryContributorQueue::CompleteResult::COMPLETED);
  EXPECT_EQ(completed.sourceContributorIdentity, SourceContributorIdentity({6, 3}));
  ASSERT_TRUE(completed.enhancementContributor);

  EXPECT_EQ(queue.CompleteOldest(mailbox, completed, std::nullopt,
                                 LayeredRecoveryState::CONVERGED, true),
            PendingPrimaryContributorQueue::CompleteResult::SECONDARY_TERMINAL);
  EXPECT_EQ(completed.sourceContributorIdentity, SourceContributorIdentity({7, 3}));
  EXPECT_FALSE(queue.HasPending());
  EXPECT_EQ(queue.CompleteOldest(mailbox, completed, std::nullopt,
                                 LayeredRecoveryState::CONVERGED, true),
            PendingPrimaryContributorQueue::CompleteResult::EMPTY);
}

TEST(TestPendingPrimaryContributorQueue, ContributorFromAnotherDecoderEpochIsNeverAssociated)
{
  SecondaryVideoContributorMailbox mailbox{3};
  PendingPrimaryContributorQueue queue{3, 3};
  VideoPicture completed;
  VideoPicture primary5;
  VideoPicture primary6;
  PopulatePrimary(primary5, 5, 3);
  PopulatePrimary(primary6, 6, 3);
  ASSERT_EQ(queue.Retain(primary5, true),
            PendingPrimaryContributorQueue::RetainResult::RETAINED);
  ASSERT_EQ(queue.Retain(primary6, true),
            PendingPrimaryContributorQueue::RetainResult::RETAINED);

  // Same packet identities, decoded under another epoch: both are discarded,
  // for the head and for the later retained primary alike.
  ASSERT_EQ(mailbox.Offer(MakeContributor(5, 3, 7)),
            SecondaryVideoContributorMailboxOfferResult::ACCEPTED);
  ASSERT_EQ(mailbox.Offer(MakeContributor(6, 3, 7)),
            SecondaryVideoContributorMailboxOfferResult::ACCEPTED);
  EXPECT_EQ(queue.CompleteOldest(mailbox, completed),
            PendingPrimaryContributorQueue::CompleteResult::WAITING_FOR_EXACT_CONTRIBUTOR);
  EXPECT_EQ(mailbox.Size(), 0U);
  EXPECT_EQ(queue.Size(), 2U);

  // The primaries' own contributors still complete them in order.
  Offer(mailbox, 5, 3);
  Offer(mailbox, 6, 3);
  EXPECT_EQ(queue.CompleteOldest(mailbox, completed),
            PendingPrimaryContributorQueue::CompleteResult::COMPLETED);
  EXPECT_EQ(completed.sourceContributorIdentity, SourceContributorIdentity({5, 3}));
  ASSERT_TRUE(completed.enhancementContributor);
  EXPECT_EQ(completed.enhancementContributor->GetFacts().decoderEpoch, 2U);
  EXPECT_EQ(queue.CompleteOldest(mailbox, completed),
            PendingPrimaryContributorQueue::CompleteResult::COMPLETED);
  EXPECT_EQ(completed.sourceContributorIdentity, SourceContributorIdentity({6, 3}));
}

TEST(TestPendingPrimaryContributorQueue, StockFfmpegFilteredRecoveryRetiresOnlyExactPreAnchorHeads)
{
  // Four-byte NAL length, independently filtered EL TRAIL_R.
  const uint8_t trail[]{0, 0, 0, 3, 2, 1, 0x80};
  // Annex B CRA; this is not proof that the decoder can recover.
  const uint8_t cra[]{0, 0, 0, 1, 42, 1, 0x80};
  SecondaryVideoContributorMailbox mailbox{4};
  PendingPrimaryContributorQueue queue{4, 16};
  VideoPicture completed;
  for (uint64_t sequence = 194; sequence <= 198; ++sequence)
  {
    VideoPicture primary;
    PopulatePrimary(primary, sequence, 4);
    ASSERT_EQ(queue.Retain(primary, true),
              PendingPrimaryContributorQueue::RetainResult::RETAINED);
  }
  Offer(mailbox, 198, 4);
  for (uint64_t sequence = 194; sequence < 198; ++sequence)
  {
    const auto fact = ClassifyFilteredHevcRecovery({sequence, 4}, 2, trail, 4, false);
    ASSERT_EQ(fact.qualification, LayeredRecoveryQualification::NOT_RECOVERY_ELIGIBLE);
    EXPECT_EQ(queue.CompleteOldest(mailbox, completed, fact, LayeredRecoveryState::UNRESOLVED),
              PendingPrimaryContributorQueue::CompleteResult::SECONDARY_RECOVERY_UNAVAILABLE);
  }
  const auto anchor = ClassifyFilteredHevcRecovery({198, 4}, 2, cra, 0, false);
  EXPECT_EQ(anchor.qualification, LayeredRecoveryQualification::UNKNOWN);
  ASSERT_EQ(queue.CompleteOldest(mailbox, completed, anchor, LayeredRecoveryState::UNRESOLVED),
            PendingPrimaryContributorQueue::CompleteResult::COMPLETED);
  EXPECT_EQ(completed.sourceContributorIdentity, SourceContributorIdentity({198, 4}));
  EXPECT_EQ(AdvanceLayeredRecoveryState(LayeredRecoveryState::UNRESOLVED, anchor),
            LayeredRecoveryState::CRA_LEADING_PICTURES);
}

TEST(TestPendingPrimaryContributorQueue, StockFfmpegFilteredRecoveryRejectsMalformedAndUnprovenIrap)
{
  const uint8_t truncated[]{0, 0, 0, 4, 2, 1, 0x80};
  const uint8_t trailingCorruption[]{0, 0, 0, 3, 2, 1, 0x80, 0};
  const uint8_t missingTemporalId[]{0, 0, 1, 2, 0, 0x80};
  const uint8_t idr[]{0, 0, 1, 38, 1, 0x80};
  const uint8_t rasl[]{0, 0, 1, 16, 1, 0x80};
  const uint8_t noVcl[]{0, 0, 1, 64, 1, 0x80};
  const uint8_t leadingParameterSet[]{0, 3, 64, 1, 0x80, 0, 3, 2, 1, 0x80};

  EXPECT_EQ(ClassifyFilteredHevcRecovery({1, 4}, 2, truncated, 4, false).firstVclNalType, 0xff);
  EXPECT_EQ(ClassifyFilteredHevcRecovery({1, 4}, 2, trailingCorruption, 4, false).firstVclNalType, 0xff);
  EXPECT_EQ(ClassifyFilteredHevcRecovery({1, 4}, 2, missingTemporalId, 0, false).firstVclNalType, 0xff);
  EXPECT_EQ(ClassifyFilteredHevcRecovery({1, 4}, 2, noVcl, 0, false).firstVclNalType, 0xff);
  const auto idrFact = ClassifyFilteredHevcRecovery({1, 4}, 2, idr, 0, false);
  EXPECT_EQ(idrFact.firstVclNalType, 19);
  EXPECT_EQ(idrFact.qualification, LayeredRecoveryQualification::UNKNOWN);
  const auto raslFact = ClassifyFilteredHevcRecovery({1, 4}, 2, rasl, 0, false);
  EXPECT_TRUE(IsHevcRaslVcl(raslFact.firstVclNalType));
  EXPECT_EQ(raslFact.qualification, LayeredRecoveryQualification::NOT_RECOVERY_ELIGIBLE);
  EXPECT_EQ(ClassifyFilteredHevcRecovery({1, 4}, 2, leadingParameterSet, 2, false).firstVclNalType, 1);
}
