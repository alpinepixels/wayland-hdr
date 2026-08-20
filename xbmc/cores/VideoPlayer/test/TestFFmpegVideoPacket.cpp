/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/DVDCodecs/Video/FFmpegVideoPacket.h"

#include <array>

#include <gtest/gtest.h>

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

TEST(TestFFmpegVideoPacket, RejectsInvalidSourceWithoutBorrowing)
{
  DemuxPacket source;
  source.iSize = 1;
  const MakeOwnedFFmpegVideoPacketResult result = MakeOwnedFFmpegVideoPacket(source, 1);
  EXPECT_EQ(result.status, MakeOwnedFFmpegVideoPacketStatus::INVALID_INPUT);
  EXPECT_FALSE(result.packet);
}
