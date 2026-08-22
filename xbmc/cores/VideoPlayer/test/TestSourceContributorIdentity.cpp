/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h"
#include "cores/VideoPlayer/DVDCodecs/Video/FFmpegVideoPacketProvenance.h"

extern "C"
{
#include <libavutil/buffer.h>
#include <libavutil/frame.h>
}

#include <gtest/gtest.h>

namespace
{
void SetFrameProvenance(AVFrame& frame, const FFmpegVideoPacketProvenance& provenance)
{
  frame.opaque_ref = av_buffer_alloc(sizeof(FFmpegVideoPacketProvenance));
  ASSERT_NE(frame.opaque_ref, nullptr);
  *reinterpret_cast<FFmpegVideoPacketProvenance*>(frame.opaque_ref->data) = provenance;
}

} // unnamed namespace

TEST(TestSourceContributorIdentity, ValidityEqualityAndResetAreExact)
{
  const SourceContributorIdentity valid{41, 7};
  const SourceContributorIdentity same{41, 7};
  const SourceContributorIdentity different{42, 7};
  const SourceContributorIdentity invalidSequence{0, 7};
  const SourceContributorIdentity invalidTimeline{41, 0};
  EXPECT_TRUE(valid.IsValid());
  EXPECT_EQ(valid, same);
  EXPECT_NE(valid, different);
  EXPECT_FALSE(invalidSequence.IsValid());
  EXPECT_FALSE(invalidTimeline.IsValid());

  SourceContributorIdentity reset = valid;
  reset.Reset();
  EXPECT_FALSE(reset.IsValid());
  EXPECT_EQ(reset, SourceContributorIdentity{});
}

TEST(TestSourceContributorIdentity, FFmpegProvenanceKeepsContributorSeparateFromDecoderEpoch)
{
  const SourceContributorIdentity contributor{51, 8};
  const FFmpegVideoPacketProvenance first{contributor, 3, FFmpegVideoPacketProvenance::LayeredAssociationState::NONE, {}};
  const FFmpegVideoPacketProvenance second{contributor, 4, FFmpegVideoPacketProvenance::LayeredAssociationState::NONE, {}};

  EXPECT_EQ(first.contributor, second.contributor);
  EXPECT_NE(first.decoderEpoch, second.decoderEpoch);
  EXPECT_EQ(GetFFmpegVideoPacketProvenanceResult(true, &first, sizeof(first)),
            FFmpegVideoPacketProvenanceResult::VALID);
  EXPECT_EQ(GetFFmpegVideoPacketProvenanceResult(true, nullptr, sizeof(first)),
            FFmpegVideoPacketProvenanceResult::MALFORMED);
  EXPECT_EQ(GetFFmpegVideoPacketProvenanceResult(false, nullptr, 0),
            FFmpegVideoPacketProvenanceResult::MISSING);

  const FFmpegVideoPacketProvenance invalid{{0, 8}, 3, FFmpegVideoPacketProvenance::LayeredAssociationState::NONE, {}};
  EXPECT_EQ(GetFFmpegVideoPacketProvenanceResult(true, &invalid, sizeof(invalid)),
            FFmpegVideoPacketProvenanceResult::INVALID_CONTRIBUTOR);
}

TEST(TestSourceContributorIdentity, PrimaryAVFrameOpaqueRecoveryIsExact)
{
  AVFrame* frame = av_frame_alloc();
  ASSERT_NE(frame, nullptr);

  const FFmpegVideoPacketProvenance expected{{61, 9}, 5, FFmpegVideoPacketProvenance::LayeredAssociationState::NONE, {}};
  SetFrameProvenance(*frame, expected);

  const auto* recovered = GetFFmpegVideoPacketProvenance(frame->opaque_ref);
  ASSERT_NE(recovered, nullptr);
  EXPECT_EQ(GetFFmpegVideoPacketProvenanceResult(true, recovered, frame->opaque_ref->size),
            FFmpegVideoPacketProvenanceResult::VALID);
  EXPECT_EQ(recovered->contributor, expected.contributor);
  EXPECT_EQ(recovered->decoderEpoch, expected.decoderEpoch);

  av_frame_free(&frame);
}

TEST(TestSourceContributorIdentity, DecoderReorderRetainsEachExactContributor)
{
  AVFrame* firstSubmitted = av_frame_alloc();
  AVFrame* secondSubmitted = av_frame_alloc();
  AVFrame* firstOutput = av_frame_alloc();
  AVFrame* secondOutput = av_frame_alloc();
  ASSERT_NE(firstSubmitted, nullptr);
  ASSERT_NE(secondSubmitted, nullptr);
  ASSERT_NE(firstOutput, nullptr);
  ASSERT_NE(secondOutput, nullptr);

  const FFmpegVideoPacketProvenance first{{71, 10}, 6, FFmpegVideoPacketProvenance::LayeredAssociationState::NONE, {}};
  const FFmpegVideoPacketProvenance second{{72, 10}, 6, FFmpegVideoPacketProvenance::LayeredAssociationState::NONE, {}};
  SetFrameProvenance(*firstSubmitted, first);
  SetFrameProvenance(*secondSubmitted, second);
  firstOutput->opaque_ref = av_buffer_ref(secondSubmitted->opaque_ref);
  secondOutput->opaque_ref = av_buffer_ref(firstSubmitted->opaque_ref);
  ASSERT_NE(firstOutput->opaque_ref, nullptr);
  ASSERT_NE(secondOutput->opaque_ref, nullptr);

  const auto* firstRecovered = GetFFmpegVideoPacketProvenance(firstOutput->opaque_ref);
  const auto* secondRecovered = GetFFmpegVideoPacketProvenance(secondOutput->opaque_ref);
  ASSERT_NE(firstRecovered, nullptr);
  ASSERT_NE(secondRecovered, nullptr);
  EXPECT_EQ(firstRecovered->contributor, second.contributor);
  EXPECT_EQ(secondRecovered->contributor, first.contributor);

  av_frame_free(&firstSubmitted);
  av_frame_free(&secondSubmitted);
  av_frame_free(&firstOutput);
  av_frame_free(&secondOutput);
}

TEST(TestSourceContributorIdentity, VideoPictureCopiesResetsAndProtectsContributorIdentity)
{
  VideoPicture source;
  source.sourceContributorIdentity = {81, 11};
  source.sourcePacketSequence = source.sourceContributorIdentity.packetSequence;
  source.layeredContribution = {{7, 31},
                                11,
                                LayeredContributionFormat::DOLBY_VISION,
                                LayeredContributionAuthority::PACKED_ACCESS_UNIT,
                                source.sourceContributorIdentity,
                                source.sourceContributorIdentity};
  source.identity = {3, 19, 11};
  source.sourceColorState.classification = KODI::VIDEO::VideoSourceClassification::SDR;

  VideoPicture copied;
  copied.CopyRef(source);
  EXPECT_EQ(copied.sourceContributorIdentity, source.sourceContributorIdentity);
  EXPECT_EQ(copied.layeredContribution, source.layeredContribution);
  EXPECT_EQ(copied.sourceColorState.classification, source.sourceColorState.classification);

  copied.identity = {4, 20, 12};
  EXPECT_EQ(copied.sourceContributorIdentity, source.sourceContributorIdentity);

  copied.ResetFrameMetadata();
  EXPECT_FALSE(copied.sourceContributorIdentity.IsValid());
  EXPECT_EQ(copied.sourcePacketSequence, 0U);
  EXPECT_FALSE(copied.layeredContribution);
  EXPECT_EQ(copied.sourceColorState.classification,
            KODI::VIDEO::VideoSourceClassification::UNKNOWN);

  VideoPicture reused;
  reused.CopyRef(source);
  VideoPicture replacement;
  replacement.identity = {5, 21, 13};
  reused.CopyRef(replacement);
  EXPECT_FALSE(reused.sourceContributorIdentity.IsValid());
  EXPECT_FALSE(reused.layeredContribution);
  EXPECT_EQ(reused.identity.epoch, replacement.identity.epoch);
  EXPECT_EQ(reused.identity.sequence, replacement.identity.sequence);
  EXPECT_EQ(reused.identity.timelineGeneration, replacement.identity.timelineGeneration);
}
