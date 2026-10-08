/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/DVDCodecs/Video/FFmpegVideoPacket.h"
#include "cores/VideoPlayer/DVDCodecs/Video/VideoDecodeOverride.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodecFFmpeg.h"

#include <array>

extern "C"
{
#include <libavutil/frame.h>
}

#include <gtest/gtest.h>

namespace
{
constexpr SourceContributorIdentity PRIMARY{91, 14};
constexpr SourceContributorIdentity ENHANCEMENT{92, 14};

constexpr LayeredContributionAssociation ExternalAssociation()
{
  return {{5, 19},
          14,
          LayeredContributionFormat::LCEVC,
          LayeredContributionAuthority::CONTAINER_DEMUX,
          PRIMARY,
          ENHANCEMENT};
}
} // unnamed namespace

TEST(TestFFmpegVideoPacket, PackedProfile7SoftwarePrimaryProbeIsExplicitAndProfileScoped)
{
  CDVDStreamInfo profile7;
  profile7.codec = AV_CODEC_ID_HEVC;
  profile7.dovi.dv_profile = 7;

  EXPECT_TRUE(CDVDVideoCodecFFmpeg::ShouldForcePackedP7SoftwarePrimary(profile7, true));
  EXPECT_FALSE(CDVDVideoCodecFFmpeg::ShouldForcePackedP7SoftwarePrimary(profile7, false));

  CDVDStreamInfo profile8{profile7};
  profile8.dovi.dv_profile = 8;
  EXPECT_FALSE(CDVDVideoCodecFFmpeg::ShouldForcePackedP7SoftwarePrimary(profile8, true));

  CDVDStreamInfo nonHevc{profile7};
  nonHevc.codec = AV_CODEC_ID_H264;
  EXPECT_FALSE(CDVDVideoCodecFFmpeg::ShouldForcePackedP7SoftwarePrimary(nonHevc, true));
}

TEST(TestFFmpegVideoPacket, PrimaryOnlyDecodeIntentIsExplicitAndDoesNotUseIdentityHeuristics)
{
  CDVDStreamInfo profile7;
  profile7.codec = AV_CODEC_ID_HEVC;
  profile7.dovi.dv_profile = 7;

  EXPECT_NE(CODEC_PRIMARY_ONLY, CODEC_FORCE_SOFTWARE);
  EXPECT_NE(CODEC_PRIMARY_ONLY, CODEC_ALLOW_FALLBACK);
  EXPECT_FALSE(CDVDVideoCodecFFmpeg::IsPrimaryOnlyDecodeIntent(profile7));

  profile7.codecOptions = CODEC_PRIMARY_ONLY;
  EXPECT_TRUE(CDVDVideoCodecFFmpeg::IsPrimaryOnlyDecodeIntent(profile7));

  CDVDStreamInfo nonProfile7{profile7};
  nonProfile7.codec = AV_CODEC_ID_HEVC;
  nonProfile7.dovi.dv_profile = 8;
  EXPECT_TRUE(CDVDVideoCodecFFmpeg::IsPrimaryOnlyDecodeIntent(nonProfile7));
}

TEST(TestFFmpegVideoPacket, PrimaryOnlyIntentAllowsPictureWithoutPresentationIdentity)
{
  CDVDStreamInfo normal;
  EXPECT_FALSE(CDVDVideoCodecFFmpeg::AllowsPrimaryOnlyPicturePublication(normal));

  CDVDStreamInfo primaryOnly;
  primaryOnly.codecOptions = CODEC_PRIMARY_ONLY;
  EXPECT_TRUE(CDVDVideoCodecFFmpeg::AllowsPrimaryOnlyPicturePublication(primaryOnly));
}

TEST(TestFFmpegVideoPacket, PackedProfile7ResidualRequiredEnablesExactEnhancementConsumer)
{
  KODI::VIDEO::VideoSourceColorState source;
  source.classification = KODI::VIDEO::VideoSourceClassification::DOLBY_VISION_PROFILE_7;
  source.dolbyVision.emplace();
  source.dolbyVision->profile = 7;
  source.dolbyVision->baseLayerPresent = true;
  source.dolbyVision->enhancementLayerPresent = true;
  source.dolbyVision->residualRequirement =
      KODI::VIDEO::DolbyVisionResidualRequirement::REQUIRED;

  EXPECT_EQ(CDVDVideoCodecFFmpeg::ResolvePackedP7SecondaryProductionDecision(source),
            CDVDVideoCodecFFmpeg::PackedP7SecondaryProductionDecision::ENABLED);
}

TEST(TestFFmpegVideoPacket, PackedProfile7ResidualNotRequiredDoesNotAccumulateUnusedEnhancement)
{
  KODI::VIDEO::VideoSourceColorState source;
  source.classification = KODI::VIDEO::VideoSourceClassification::DOLBY_VISION_PROFILE_7;
  source.dolbyVision.emplace();
  source.dolbyVision->profile = 7;
  source.dolbyVision->baseLayerPresent = true;
  source.dolbyVision->enhancementLayerPresent = true;
  source.dolbyVision->residualRequirement = KODI::VIDEO::DolbyVisionResidualRequirement::NONE;

  EXPECT_EQ(CDVDVideoCodecFFmpeg::ResolvePackedP7SecondaryProductionDecision(source),
            CDVDVideoCodecFFmpeg::PackedP7SecondaryProductionDecision::DISABLED);
}

TEST(TestFFmpegVideoPacket, NoRegressionForMelOrNoResidualProfile7)
{
  KODI::VIDEO::VideoSourceColorState source;
  source.classification = KODI::VIDEO::VideoSourceClassification::DOLBY_VISION_PROFILE_7;
  source.dolbyVision.emplace();
  source.dolbyVision->profile = 7;
  source.dolbyVision->enhancementLayerPresent = true;

  EXPECT_EQ(CDVDVideoCodecFFmpeg::ResolvePackedP7SecondaryProductionDecision(source),
            CDVDVideoCodecFFmpeg::PackedP7SecondaryProductionDecision::DISABLED);

  source.classification = KODI::VIDEO::VideoSourceClassification::HDR10;
  EXPECT_EQ(CDVDVideoCodecFFmpeg::ResolvePackedP7SecondaryProductionDecision(source),
            CDVDVideoCodecFFmpeg::PackedP7SecondaryProductionDecision::UNKNOWN);
}

TEST(TestFFmpegVideoPacket, ForcedHardwareNegotiationFailureIsTerminalWithoutReopen)
{
  using KODI::VIDEO::DECODE::HardwareNegotiationFailureAction;

  EXPECT_EQ(KODI::VIDEO::DECODE::ResolveHardwareNegotiationFailure(
                StartupDecodeOverride::VAAPI),
            HardwareNegotiationFailureAction::TERMINAL);
  EXPECT_EQ(KODI::VIDEO::DECODE::ResolveHardwareNegotiationFailure(
                StartupDecodeOverride::VULKAN),
            HardwareNegotiationFailureAction::TERMINAL);
  EXPECT_EQ(KODI::VIDEO::DECODE::ResolveHardwareNegotiationFailure(
                StartupDecodeOverride::AUTO),
            HardwareNegotiationFailureAction::REOPEN);
  EXPECT_EQ(KODI::VIDEO::DECODE::ResolveHardwareNegotiationFailure(
                StartupDecodeOverride::SOFTWARE),
            HardwareNegotiationFailureAction::REOPEN);
}

TEST(TestFFmpegVideoPacket, OwnsPayloadSideDataAndContributorProvenance)
{
  std::array<uint8_t, 4> payload{1, 2, 3, 4};
  std::array<uint8_t, 3> sidePayload{5, 6, 7};
  AVPacketSideData sideData{};
  sideData.type = AV_PKT_DATA_NEW_EXTRADATA;
  sideData.data = sidePayload.data();
  sideData.size = sidePayload.size();

  DemuxPacket source;
  source.pData = payload.data();
  source.iSize = payload.size();
  source.pSideData = &sideData;
  source.iSideDataElems = 1;
  source.pts = 1.0;
  source.dts = 0.5;
  source.m_packetSequence = 91;
  source.m_timelineGeneration = 14;

  MakeOwnedFFmpegVideoPacketResult result = MakeOwnedFFmpegVideoPacket(source, 8);
  ASSERT_TRUE(result.IsSuccess());
  ASSERT_NE(result.packet, nullptr);
  ASSERT_NE(result.packet->data, source.pData);
  ASSERT_EQ(result.packet->size, source.iSize);
  ASSERT_EQ(result.packet->side_data_elems, 1);
  ASSERT_NE(result.packet->side_data[0].data, sideData.data);
  EXPECT_EQ(result.packet->side_data[0].type, sideData.type);
  EXPECT_EQ(result.packet->side_data[0].size, sideData.size);
  EXPECT_EQ(result.packet->data[0], 1U);
  EXPECT_EQ(result.packet->side_data[0].data[0], 5U);

  payload[0] = 11;
  sidePayload[0] = 15;
  source.pData = nullptr;
  source.pSideData = nullptr;
  EXPECT_EQ(result.packet->data[0], 1U);
  EXPECT_EQ(result.packet->side_data[0].data[0], 5U);

#if LIBAVCODEC_VERSION_MAJOR >= 60
  const auto* provenance = GetFFmpegVideoPacketProvenance(result.packet->opaque_ref);
  const SourceContributorIdentity expectedContributor{91, 14};
  ASSERT_NE(provenance, nullptr);
  EXPECT_EQ(provenance->contributor, expectedContributor);
  EXPECT_EQ(provenance->decoderEpoch, 8U);
#endif
}

TEST(TestFFmpegVideoPacket, PreservesValidatedExternalAssociationInOwnedProvenance)
{
  std::array<uint8_t, 1> payload{1};
  DemuxPacket source;
  source.pData = payload.data();
  source.iSize = payload.size();
  source.m_packetSequence = PRIMARY.packetSequence;
  source.m_timelineGeneration = PRIMARY.timelineGeneration;

  MakeOwnedFFmpegVideoPacketResult result =
      MakeOwnedFFmpegVideoPacket(source, 9, ExternalAssociation());
  ASSERT_TRUE(result.IsSuccess());

#if LIBAVCODEC_VERSION_MAJOR >= 60
  const auto* provenance = GetFFmpegVideoPacketProvenance(result.packet->opaque_ref);
  ASSERT_NE(provenance, nullptr);
  EXPECT_TRUE(provenance->HasLayeredAssociation());
  EXPECT_EQ(provenance->layeredAssociation, ExternalAssociation());

  AVFrame* frame = av_frame_alloc();
  ASSERT_NE(frame, nullptr);
  frame->opaque_ref = av_buffer_ref(result.packet->opaque_ref);
  ASSERT_NE(frame->opaque_ref, nullptr);
  const auto* recovered = GetFFmpegVideoPacketProvenance(frame->opaque_ref);
  ASSERT_NE(recovered, nullptr);
  EXPECT_TRUE(recovered->HasLayeredAssociation());
  EXPECT_EQ(recovered->layeredAssociation, ExternalAssociation());
  av_frame_free(&frame);
#endif
}

TEST(TestFFmpegVideoPacket, MissingExternalAssociationPreservesPrimaryOnlyProvenance)
{
  std::array<uint8_t, 1> payload{1};
  DemuxPacket source;
  source.pData = payload.data();
  source.iSize = payload.size();
  source.m_packetSequence = PRIMARY.packetSequence;
  source.m_timelineGeneration = PRIMARY.timelineGeneration;

  MakeOwnedFFmpegVideoPacketResult result = MakeOwnedFFmpegVideoPacket(source, 9);
  ASSERT_TRUE(result.IsSuccess());

#if LIBAVCODEC_VERSION_MAJOR >= 60
  const auto* provenance = GetFFmpegVideoPacketProvenance(result.packet->opaque_ref);
  ASSERT_NE(provenance, nullptr);
  EXPECT_FALSE(provenance->HasLayeredAssociation());
#endif
}

TEST(TestFFmpegVideoPacket, RejectsAssociationThatDoesNotNameTheSourceContributor)
{
  std::array<uint8_t, 1> payload{1};
  DemuxPacket source;
  source.pData = payload.data();
  source.iSize = payload.size();
  source.m_packetSequence = 93;
  source.m_timelineGeneration = PRIMARY.timelineGeneration;

  const MakeOwnedFFmpegVideoPacketResult result =
      MakeOwnedFFmpegVideoPacket(source, 9, ExternalAssociation());
  EXPECT_EQ(result.status, MakeOwnedFFmpegVideoPacketStatus::INVALID_INPUT);
  EXPECT_FALSE(result.packet);
}

TEST(TestFFmpegVideoPacket, RejectsInvalidSourceWithoutBorrowing)
{
  DemuxPacket source;
  source.iSize = 1;
  const MakeOwnedFFmpegVideoPacketResult result = MakeOwnedFFmpegVideoPacket(source, 1);
  EXPECT_EQ(result.status, MakeOwnedFFmpegVideoPacketStatus::INVALID_INPUT);
  EXPECT_FALSE(result.packet);
}
