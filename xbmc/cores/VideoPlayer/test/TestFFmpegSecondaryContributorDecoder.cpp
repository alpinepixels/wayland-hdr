/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/DVDCodecs/Video/FFmpegSecondaryContributorDecoder.h"

#include <gtest/gtest.h>

namespace
{
OwnedSecondaryVideoContributorFrame MakeFrame(SourceContributorIdentity identity, int64_t pts)
{
  OwnedSecondaryVideoContributorFrame frame{av_frame_alloc()};
  EXPECT_NE(frame, nullptr);
  if (!frame)
    return frame;
  frame->pts = pts;
  frame->opaque_ref = av_buffer_alloc(sizeof(FFmpegVideoPacketProvenance));
  EXPECT_NE(frame->opaque_ref, nullptr);
  if (frame->opaque_ref)
    *reinterpret_cast<FFmpegVideoPacketProvenance*>(frame->opaque_ref->data) = {identity, 1};
  return frame;
}
} // unnamed namespace

TEST(TestFFmpegSecondaryContributorDecoder, CapabilityGateReflectsRuntimeAvailability)
{
  SecondaryVideoContributorMailbox mailbox{1};
  FFmpegSecondaryContributorDecoder decoder{mailbox};
  AVCodecParameters parameters{};
  parameters.codec_id = AV_CODEC_ID_HEVC;
  const auto result = decoder.Initialize(parameters, {1, 1000});
  if (FFmpegSecondaryContributorDecoder::IsDoviSplitElAvailable())
    EXPECT_EQ(result, FFmpegSecondaryContributorDecoderStatus::READY);
  else
    EXPECT_EQ(result, FFmpegSecondaryContributorDecoderStatus::CAPABILITY_UNAVAILABLE);
}

TEST(TestFFmpegSecondaryContributorDecoder, UnsupportedCodecFailsClosed)
{
  SecondaryVideoContributorMailbox mailbox{1};
  FFmpegSecondaryContributorDecoder decoder{mailbox};
  AVCodecParameters parameters{};
  parameters.codec_id = AV_CODEC_ID_H264;
  EXPECT_EQ(decoder.Initialize(parameters, {1, 1000}),
            FFmpegSecondaryContributorDecoderStatus::CAPABILITY_UNAVAILABLE);
}

TEST(TestFFmpegSecondaryContributorDecoder, DecodedFramePreservesOpaqueContributorIdentity)
{
  SecondaryVideoContributorMailbox mailbox{7};
  FFmpegSecondaryContributorDecoder decoder{mailbox};
  EXPECT_EQ(decoder.AdmitDecodedFrame(MakeFrame({301, 7}, 500)),
            FFmpegSecondaryContributorDecoderStatus::READY);
  auto contributor = decoder.TakeContributor();
  ASSERT_TRUE(contributor.has_value());
  EXPECT_EQ(contributor->GetIdentity(), SourceContributorIdentity({301, 7}));
  EXPECT_DOUBLE_EQ(contributor->GetTimestamps().pts, DVD_NOPTS_VALUE);
}

TEST(TestFFmpegSecondaryContributorDecoder, StaleDecodedFrameIsRejectedBeforeMailboxAdmission)
{
  SecondaryVideoContributorMailbox mailbox{8};
  FFmpegSecondaryContributorDecoder decoder{mailbox};
  EXPECT_EQ(decoder.AdmitDecodedFrame(MakeFrame({302, 7}, 500)),
            FFmpegSecondaryContributorDecoderStatus::STALE_TIMELINE);
  EXPECT_FALSE(mailbox.HasPendingContributor());
}

TEST(TestFFmpegSecondaryContributorDecoder, ResetInvalidatesPendingContributor)
{
  SecondaryVideoContributorMailbox mailbox{9};
  FFmpegSecondaryContributorDecoder decoder{mailbox};
  ASSERT_EQ(decoder.AdmitDecodedFrame(MakeFrame({303, 9}, 500)),
            FFmpegSecondaryContributorDecoderStatus::READY);
  ASSERT_TRUE(mailbox.HasPendingContributor());

  decoder.Reset(10);
  EXPECT_EQ(mailbox.GetActiveTimelineGeneration(), 10U);
  EXPECT_FALSE(mailbox.HasPendingContributor());
}
