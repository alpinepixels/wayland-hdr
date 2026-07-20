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
  source.dolbyVisionReshape.status = DolbyVisionReshapeStatus::INVALID;
  source.dolbyVisionReshape.components[0].pivots = {0.0, 0.5, 1.0};

  VideoColorRenderRequest request;
  request.source = source;
  request.processing.toneMap = ToneMapMode::HDR_TO_SDR;
  request.processing.toneMapMethod = VideoToneMapMethod::HABLE;
  request.processing.toneMapParameter = 1.75;
  request.processing.fallback = {VideoColorFallbackMode::LEGACY_DIRECT,
                                 VideoColorFallbackTrigger::RENDER_FAILURE};
  request.visibleCrop = {4, 6, 8, 10};

  source.dynamicMetadata.hdr10Plus.payload.clear();
  source.dolbyVisionReshape.components[0].pivots.clear();
  EXPECT_EQ(request.source.dynamicMetadata.hdr10Plus.payload, (std::vector<uint8_t>{1, 2, 3}));
  EXPECT_EQ(request.visibleCrop.left, 4U);
  EXPECT_EQ(request.visibleCrop.top, 6U);
  EXPECT_EQ(request.visibleCrop.right, 8U);
  EXPECT_EQ(request.visibleCrop.bottom, 10U);
  EXPECT_EQ(request.source.dolbyVisionReshape.components[0].pivots.size(), 3U);
  EXPECT_EQ(request.processing.toneMapMethod, VideoToneMapMethod::HABLE);
  EXPECT_DOUBLE_EQ(request.processing.toneMapParameter, 1.75);
  EXPECT_EQ(request.processing.fallback.mode, VideoColorFallbackMode::LEGACY_DIRECT);
}

TEST(TestVideoColorRenderRequest, ResultDoesNotDefaultToFabricatedSuccess)
{
  const VideoColorRenderResult result;
  EXPECT_EQ(result.status, VideoColorRenderStatus::STALE_PRESENTATION);
}
