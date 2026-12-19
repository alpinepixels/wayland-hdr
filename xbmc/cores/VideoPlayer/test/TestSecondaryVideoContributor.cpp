/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/SecondaryVideoContributor.h"

extern "C"
{
#include <libavutil/buffer.h>
}

#include <gtest/gtest.h>

#include <vector>

namespace
{
struct ReleaseProbe
{
  bool released{false};
};

void ReleaseProbeBuffer(void* opaque, uint8_t* data)
{
  static_cast<ReleaseProbe*>(opaque)->released = true;
  delete[] data;
}

OwnedSecondaryVideoContributorFrame MakeTrackedFrame(ReleaseProbe& probe)
{
  OwnedSecondaryVideoContributorFrame frame{av_frame_alloc()};
  EXPECT_NE(frame, nullptr);
  if (!frame)
    return frame;

  frame->buf[0] = av_buffer_create(new uint8_t[1], 1, ReleaseProbeBuffer, &probe, 0);
  EXPECT_NE(frame->buf[0], nullptr);
  return frame;
}

SecondaryVideoContributorFrame MakeContributor(ReleaseProbe& probe,
                                                SourceContributorIdentity identity)
{
  auto result = SecondaryVideoContributorFrame::Create(
      identity, MakeTrackedFrame(probe), {1.25, 1.0}, std::nullopt);
  EXPECT_TRUE(result.IsCreated());
  return std::move(*result.contributor);
}
} // unnamed namespace

TEST(TestSecondaryVideoContributor, CreationTransfersDecodedFrameOwnership)
{
  ReleaseProbe probe;
  {
    SecondaryVideoContributorFrame contributor = MakeContributor(probe, {101, 7});
    ASSERT_TRUE(contributor.IsValid());
    EXPECT_EQ(contributor.GetIdentity(), SourceContributorIdentity({101, 7}));
    EXPECT_DOUBLE_EQ(contributor.GetTimestamps().pts, 1.25);
    EXPECT_DOUBLE_EQ(contributor.GetTimestamps().dts, 1.0);
    EXPECT_NE(contributor.GetDecodedFrame(), nullptr);
    EXPECT_FALSE(contributor.GetColorState().has_value());
    EXPECT_FALSE(probe.released);
  }
  EXPECT_TRUE(probe.released);
}

TEST(TestSecondaryVideoContributor, MailboxPreservesIdentityWithoutPresentationOwnership)
{
  ReleaseProbe probe;
  SecondaryVideoContributorMailbox mailbox{9};
  EXPECT_EQ(mailbox.Offer(MakeContributor(probe, {102, 9})),
            SecondaryVideoContributorMailboxOfferResult::ACCEPTED);
  ASSERT_TRUE(mailbox.HasPendingContributor());

  auto contributor = mailbox.Take();
  ASSERT_TRUE(contributor.has_value());
  EXPECT_EQ(contributor->GetIdentity(), SourceContributorIdentity({102, 9}));
  EXPECT_EQ(contributor->GetIdentity().timelineGeneration, mailbox.GetActiveTimelineGeneration());
  EXPECT_NE(contributor->GetDecodedFrame(), nullptr);
  EXPECT_FALSE(mailbox.HasPendingContributor());
}

TEST(TestSecondaryVideoContributor, ExactAssociationConsumesMailboxEntry)
{
  ReleaseProbe probe;
  SecondaryVideoContributorMailbox mailbox{9};
  ASSERT_EQ(mailbox.Offer(MakeContributor(probe, {102, 9})),
            SecondaryVideoContributorMailboxOfferResult::ACCEPTED);

  auto exact = mailbox.TakeExact({102, 9});
  ASSERT_TRUE(exact.has_value());
  EXPECT_EQ(exact->GetIdentity(), SourceContributorIdentity({102, 9}));
  EXPECT_EQ(mailbox.Size(), 0U);
}

TEST(TestSecondaryVideoContributor, LongSequenceSecondaryOwnershipRemainsBounded)
{
  constexpr std::size_t CAPACITY = 4;
  constexpr std::size_t FRAME_COUNT = 10000;
  std::vector<ReleaseProbe> probes(FRAME_COUNT);
  SecondaryVideoContributorMailbox mailbox{9};
  mailbox.SetMaximumDepth(CAPACITY);

  std::size_t accepted = 0;
  for (std::size_t index = 0; index < FRAME_COUNT; ++index)
  {
    const auto result = mailbox.Offer(
        MakeContributor(probes[index], {static_cast<uint64_t>(index + 1), 9}));
    if (result == SecondaryVideoContributorMailboxOfferResult::ACCEPTED)
      ++accepted;
    EXPECT_LE(mailbox.Size(), CAPACITY);
  }

  EXPECT_EQ(accepted, CAPACITY);
  EXPECT_EQ(mailbox.Size(), CAPACITY);
}

TEST(TestSecondaryVideoContributor, MailboxCapacityRejectsWithoutReusingLiveTexture)
{
  ReleaseProbe first;
  ReleaseProbe second;
  ReleaseProbe rejected;
  SecondaryVideoContributorMailbox mailbox{9};
  mailbox.SetMaximumDepth(1);

  ASSERT_EQ(mailbox.Offer(MakeContributor(first, {1, 9})),
            SecondaryVideoContributorMailboxOfferResult::ACCEPTED);
  EXPECT_EQ(mailbox.Offer(MakeContributor(rejected, {2, 9})),
            SecondaryVideoContributorMailboxOfferResult::OCCUPIED);
  EXPECT_TRUE(rejected.released);
  EXPECT_EQ(mailbox.Size(), 1U);

  auto exact = mailbox.TakeExact({1, 9});
  ASSERT_TRUE(exact);
  exact.reset();
  EXPECT_TRUE(first.released);
  EXPECT_TRUE(rejected.released);

  ASSERT_EQ(mailbox.Offer(MakeContributor(second, {2, 9})),
            SecondaryVideoContributorMailboxOfferResult::ACCEPTED);
  EXPECT_EQ(mailbox.Size(), 1U);
}

TEST(TestSecondaryVideoContributor, ExactAvailabilityDoesNotTransferOwnership)
{
  ReleaseProbe probe;
  SecondaryVideoContributorMailbox mailbox{9};
  ASSERT_EQ(mailbox.Offer(MakeContributor(probe, {102, 9})),
            SecondaryVideoContributorMailboxOfferResult::ACCEPTED);

  EXPECT_TRUE(mailbox.HasExact({102, 9}));
  EXPECT_FALSE(mailbox.HasExact({103, 9}));
  EXPECT_TRUE(mailbox.HasPendingContributor());
  EXPECT_FALSE(probe.released);
}

TEST(TestSecondaryVideoContributor, MailboxRejectsStaleTimelineWithoutTakingOwnership)
{
  ReleaseProbe probe;
  SecondaryVideoContributorMailbox mailbox{10};
  EXPECT_EQ(mailbox.Offer(MakeContributor(probe, {103, 9})),
            SecondaryVideoContributorMailboxOfferResult::STALE_TIMELINE);
  EXPECT_FALSE(mailbox.HasPendingContributor());
  EXPECT_TRUE(probe.released);
}

TEST(TestSecondaryVideoContributor, MailboxOfferDiagnosticNamesAreStable)
{
  EXPECT_STREQ(SecondaryVideoContributorMailboxOfferResultName(
                   SecondaryVideoContributorMailboxOfferResult::ACCEPTED),
               "accepted");
  EXPECT_STREQ(SecondaryVideoContributorMailboxOfferResultName(
                   SecondaryVideoContributorMailboxOfferResult::INVALID_CONTRIBUTOR),
               "invalid-contributor");
  EXPECT_STREQ(SecondaryVideoContributorMailboxOfferResultName(
                   SecondaryVideoContributorMailboxOfferResult::STALE_TIMELINE),
               "stale-timeline");
  EXPECT_STREQ(SecondaryVideoContributorMailboxOfferResultName(
                   SecondaryVideoContributorMailboxOfferResult::OCCUPIED),
               "occupied");
}

TEST(TestSecondaryVideoContributor, TimelineInvalidationReleasesPendingContributor)
{
  ReleaseProbe firstProbe;
  ReleaseProbe secondProbe;
  SecondaryVideoContributorMailbox mailbox{11};
  EXPECT_EQ(mailbox.Offer(MakeContributor(firstProbe, {104, 11})),
            SecondaryVideoContributorMailboxOfferResult::ACCEPTED);
  EXPECT_EQ(mailbox.Offer(MakeContributor(secondProbe, {105, 11})),
            SecondaryVideoContributorMailboxOfferResult::ACCEPTED);
  EXPECT_EQ(mailbox.SetActiveTimelineGeneration(12),
            SecondaryVideoContributorMailboxTimelineResult::APPLIED);
  EXPECT_FALSE(mailbox.HasPendingContributor());
  EXPECT_TRUE(firstProbe.released);
  EXPECT_TRUE(secondProbe.released);
}

TEST(TestSecondaryVideoContributor, ExactTakeRejectsMismatchAndPreservesPendingContributor)
{
  ReleaseProbe probe;
  SecondaryVideoContributorMailbox mailbox{13};
  EXPECT_EQ(mailbox.Offer(MakeContributor(probe, {105, 13})),
            SecondaryVideoContributorMailboxOfferResult::ACCEPTED);

  EXPECT_FALSE(mailbox.TakeExact({106, 13}));
  EXPECT_TRUE(mailbox.HasPendingContributor());

  auto exact = mailbox.TakeExact({105, 13});
  ASSERT_TRUE(exact);
  EXPECT_EQ(exact->GetIdentity(), SourceContributorIdentity({105, 13}));
  EXPECT_FALSE(mailbox.HasPendingContributor());
}

TEST(TestSecondaryVideoContributor, ExactTakeToleratesSecondaryDecodeReordering)
{
  ReleaseProbe firstProbe;
  ReleaseProbe secondProbe;
  SecondaryVideoContributorMailbox mailbox{14};
  EXPECT_EQ(mailbox.Offer(MakeContributor(firstProbe, {106, 14})),
            SecondaryVideoContributorMailboxOfferResult::ACCEPTED);
  EXPECT_EQ(mailbox.Offer(MakeContributor(secondProbe, {107, 14})),
            SecondaryVideoContributorMailboxOfferResult::ACCEPTED);

  auto second = mailbox.TakeExact({107, 14});
  ASSERT_TRUE(second);
  EXPECT_EQ(second->GetIdentity(), SourceContributorIdentity({107, 14}));
  EXPECT_TRUE(mailbox.HasPendingContributor());

  auto first = mailbox.TakeExact({106, 14});
  ASSERT_TRUE(first);
  EXPECT_EQ(first->GetIdentity(), SourceContributorIdentity({106, 14}));
  EXPECT_FALSE(mailbox.HasPendingContributor());
}

TEST(TestSecondaryVideoContributor, WithdrawnPrimaryRetiresItsContributorNowOrOnArrival)
{
  ReleaseProbe pending;
  ReleaseProbe late;
  ReleaseProbe other;
  SecondaryVideoContributorMailbox mailbox{9};
  mailbox.SetMaximumDepth(1);
  ASSERT_EQ(mailbox.Offer(MakeContributor(pending, {201, 9})),
            SecondaryVideoContributorMailboxOfferResult::ACCEPTED);

  // Already pending: retired at once, freeing the bounded slot.
  mailbox.Withdraw({201, 9});
  EXPECT_EQ(mailbox.Size(), 0U);
  EXPECT_TRUE(pending.released);

  // Not yet decoded: the later offer is accepted without occupying the mailbox,
  // and the contributor is released immediately.
  mailbox.Withdraw({202, 9});
  ASSERT_EQ(mailbox.Offer(MakeContributor(late, {202, 9})),
            SecondaryVideoContributorMailboxOfferResult::ACCEPTED);
  EXPECT_EQ(mailbox.Size(), 0U);
  EXPECT_TRUE(late.released);
  EXPECT_FALSE(mailbox.HasExact({202, 9}));

  // A withdrawal is consumed once and never affects other identities.
  ASSERT_EQ(mailbox.Offer(MakeContributor(other, {203, 9})),
            SecondaryVideoContributorMailboxOfferResult::ACCEPTED);
  EXPECT_TRUE(mailbox.HasExact({203, 9}));
  EXPECT_FALSE(other.released);
}

TEST(TestSecondaryVideoContributor, WithdrawalIsScopedToTheActiveTimeline)
{
  ReleaseProbe probe;
  SecondaryVideoContributorMailbox mailbox{9};
  mailbox.Withdraw({301, 9});
  mailbox.Withdraw({302, 8});
  ASSERT_EQ(mailbox.SetActiveTimelineGeneration(10),
            SecondaryVideoContributorMailboxTimelineResult::APPLIED);
  // The new timeline starts with no withdrawals.
  ASSERT_EQ(mailbox.Offer(MakeContributor(probe, {301, 10})),
            SecondaryVideoContributorMailboxOfferResult::ACCEPTED);
  EXPECT_TRUE(mailbox.HasExact({301, 10}));
  EXPECT_FALSE(probe.released);
}
