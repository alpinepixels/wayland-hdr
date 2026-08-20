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

TEST(TestSecondaryVideoContributor, MailboxRejectsStaleTimelineWithoutTakingOwnership)
{
  ReleaseProbe probe;
  SecondaryVideoContributorMailbox mailbox{10};
  EXPECT_EQ(mailbox.Offer(MakeContributor(probe, {103, 9})),
            SecondaryVideoContributorMailboxOfferResult::STALE_TIMELINE);
  EXPECT_FALSE(mailbox.HasPendingContributor());
  EXPECT_TRUE(probe.released);
}

TEST(TestSecondaryVideoContributor, TimelineInvalidationReleasesPendingContributor)
{
  ReleaseProbe probe;
  SecondaryVideoContributorMailbox mailbox{11};
  EXPECT_EQ(mailbox.Offer(MakeContributor(probe, {104, 11})),
            SecondaryVideoContributorMailboxOfferResult::ACCEPTED);
  EXPECT_EQ(mailbox.SetActiveTimelineGeneration(12),
            SecondaryVideoContributorMailboxTimelineResult::APPLIED);
  EXPECT_FALSE(mailbox.HasPendingContributor());
  EXPECT_TRUE(probe.released);
}
