/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/VideoColorRenderRequest.h"

#include <gtest/gtest.h>

using namespace KODI::VIDEO;

TEST(TestVideoColorRenderRequest, RequiresCompleteGenerationQualification)
{
  VideoColorRenderRequest request;
  EXPECT_FALSE(request.IsGenerationQualified());

  request.identity = {3, 7, 11};
  request.handle = {2, 13};
  request.rendererGeneration = 17;
  request.displayGeneration = 19;
  request.settingsGeneration = 23;
  EXPECT_TRUE(request.IsGenerationQualified());

  request.displayGeneration = 0;
  EXPECT_FALSE(request.IsGenerationQualified());
}

TEST(TestVideoColorRenderRequest, OwnsDynamicPayloadsAndCrop)
{
  VideoSourceColorState source;
  source.dynamicMetadata.hdr10Plus.payload = {1, 2, 3};

  VideoColorRenderRequest request;
  request.source = source;
  request.visibleCrop = {4, 6, 8, 10};

  source.dynamicMetadata.hdr10Plus.payload.clear();
  EXPECT_EQ(request.source.dynamicMetadata.hdr10Plus.payload, (std::vector<uint8_t>{1, 2, 3}));
  EXPECT_EQ(request.visibleCrop.left, 4U);
  EXPECT_EQ(request.visibleCrop.top, 6U);
  EXPECT_EQ(request.visibleCrop.right, 8U);
  EXPECT_EQ(request.visibleCrop.bottom, 10U);
}

TEST(TestVideoColorRenderRequest, ResultDoesNotDefaultToFabricatedSuccess)
{
  const VideoColorRenderResult result;
  EXPECT_EQ(result.status, VideoColorRenderStatus::STALE_PRESENTATION);
}
