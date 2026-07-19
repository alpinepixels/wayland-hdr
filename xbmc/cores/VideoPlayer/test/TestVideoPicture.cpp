/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h"
#include "cores/VideoPlayer/DVDCodecs/Video/VideoFrameIdentity.h"

#include <gtest/gtest.h>

TEST(TestVideoPicture, AssignDecodedPictureIdentity)
{
  VideoPictureIdentity identity;
  identity.timelineGeneration = 9;
  uint64_t sequence = 0;

  ASSERT_TRUE(AssignDecodedPictureIdentity(identity, 3, sequence));
  EXPECT_EQ(identity.epoch, 3U);
  EXPECT_EQ(identity.sequence, 1U);
  EXPECT_EQ(identity.timelineGeneration, 9U);

  identity.sequence = 42;
  ASSERT_TRUE(AssignDecodedPictureIdentity(identity, 3, sequence));
  EXPECT_EQ(identity.sequence, 2U);

  const VideoPictureIdentity current = identity;
  identity.epoch = 2;
  EXPECT_FALSE(AssignDecodedPictureIdentity(identity, 3, sequence));
  EXPECT_EQ(sequence, 2U);
  EXPECT_EQ(identity.epoch, 2U);

  identity = current;
  sequence = UINT64_MAX;
  ASSERT_TRUE(AssignDecodedPictureIdentity(identity, 3, sequence));
  EXPECT_EQ(identity.sequence, 1U);
}

TEST(TestVideoPicture, ResetFrameMetadata)
{
  VideoPicture picture;
  picture.identity = {3, 7, 9};
  picture.sourcePacketSequence = 11;
  picture.hdrType = StreamHdrType::HDR_TYPE_DOLBYVISION;
  picture.hdrTypeAlt = StreamHdrType::HDR_TYPE_HDR10PLUS;
  picture.strDVELType = "FEL";
  picture.hasDoviMetadata = true;
  picture.doviMaxPqY = 0.75f;
  picture.doviRpuData = {1, 2, 3};
  picture.doviMetadataBlob = {4, 5, 6};
  picture.hasDisplayMetadata = true;
  picture.hasLightMetadata = true;
  picture.pixelFormat = AV_PIX_FMT_YUV420P;
  picture.m_originalColorPrimaries = AVCOL_PRI_BT2020;

  picture.ResetFrameMetadata();

  EXPECT_FALSE(picture.identity.IsValid());
  EXPECT_EQ(picture.sourcePacketSequence, 0U);
  EXPECT_EQ(picture.hdrType, StreamHdrType::HDR_TYPE_NONE);
  EXPECT_EQ(picture.hdrTypeAlt, StreamHdrType::HDR_TYPE_NONE);
  EXPECT_TRUE(picture.strDVELType.empty());
  EXPECT_FALSE(picture.hasDoviMetadata);
  EXPECT_FLOAT_EQ(picture.doviMaxPqY, 0.0f);
  EXPECT_TRUE(picture.doviRpuData.empty());
  EXPECT_TRUE(picture.doviMetadataBlob.empty());
  EXPECT_FALSE(picture.hasDisplayMetadata);
  EXPECT_FALSE(picture.hasLightMetadata);
  EXPECT_EQ(picture.pixelFormat, AV_PIX_FMT_NONE);
  EXPECT_EQ(picture.m_originalColorPrimaries, AVCOL_PRI_UNSPECIFIED);
}
