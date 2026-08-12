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
  request.rendererExecutionGeneration = 19;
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
  source.dolbyVisionLuminance = {true, 7, 3079, 0.75F, std::nullopt};
  source.dolbyVisionReshape.status = DolbyVisionReshapeStatus::INVALID;
  source.dolbyVisionReshape.components[0].pivots = {0.0, 0.5, 1.0};

  VideoColorRenderRequest request;
  request.source = source;
  request.processing.toneMap = ToneMapMode::HDR_TO_SDR;
  request.processing.colorMap.mode = VideoColorMapMode::EXPLICIT_TONE_MAP;
  request.processing.colorMap.toneMapMethod = VideoToneMapMethod::HABLE;
  request.processing.colorMap.toneMapParameter = 1.75;
  request.processing.fallback = {VideoColorFallbackMode::LEGACY_DIRECT,
                                 VideoColorFallbackTrigger::RENDER_FAILURE};
  request.desiredOutput.encoding = OutputEncoding::PQ_BT2020;
  request.desiredOutput.mode = VideoOutputMode::HDR_PQ;
  request.desiredOutput.renderTarget.minimumLuminanceNits = 0.001F;
  request.desiredOutput.renderTarget.peakLuminanceNits = 1000.0F;
  request.desiredOutput.renderTarget.luminanceSource =
      HdrOutputLuminanceSource::PLATFORM_FALLBACK;
  request.visibleCrop = {4, 6, 8, 10};

  source.dynamicMetadata.hdr10Plus.payload.clear();
  source.dolbyVisionLuminance = {};
  source.dolbyVisionReshape.components[0].pivots.clear();
  EXPECT_EQ(request.source.dynamicMetadata.hdr10Plus.payload, (std::vector<uint8_t>{1, 2, 3}));
  EXPECT_EQ(request.source.dolbyVisionLuminance.sourceMinimumPq, 7);
  EXPECT_EQ(request.source.dolbyVisionLuminance.sourceMaximumPq, 3079);
  ASSERT_TRUE(request.source.dolbyVisionLuminance.maximumPqY);
  EXPECT_FLOAT_EQ(*request.source.dolbyVisionLuminance.maximumPqY, 0.75F);
  EXPECT_EQ(request.visibleCrop.left, 4U);
  EXPECT_EQ(request.visibleCrop.top, 6U);
  EXPECT_EQ(request.visibleCrop.right, 8U);
  EXPECT_EQ(request.visibleCrop.bottom, 10U);
  EXPECT_EQ(request.source.dolbyVisionReshape.components[0].pivots.size(), 3U);
  EXPECT_EQ(request.processing.colorMap.toneMapMethod, VideoToneMapMethod::HABLE);
  EXPECT_DOUBLE_EQ(request.processing.colorMap.toneMapParameter, 1.75);
  EXPECT_EQ(request.processing.colorMap.mode, VideoColorMapMode::EXPLICIT_TONE_MAP);
  EXPECT_EQ(request.processing.colorMap.peakDetection, VideoPeakDetectionMode::DISABLED);
  EXPECT_EQ(request.processing.fallback.mode, VideoColorFallbackMode::LEGACY_DIRECT);
  EXPECT_EQ(request.desiredOutput.mode, VideoOutputMode::HDR_PQ);
  ASSERT_TRUE(request.desiredOutput.renderTarget.minimumLuminanceNits);
  EXPECT_FLOAT_EQ(*request.desiredOutput.renderTarget.minimumLuminanceNits, 0.001F);
  ASSERT_TRUE(request.desiredOutput.renderTarget.peakLuminanceNits);
  EXPECT_FLOAT_EQ(*request.desiredOutput.renderTarget.peakLuminanceNits, 1000.0F);
  EXPECT_EQ(request.desiredOutput.renderTarget.luminanceSource,
            HdrOutputLuminanceSource::PLATFORM_FALLBACK);
}

TEST(TestVideoColorRenderRequest, ResultDoesNotDefaultToFabricatedSuccess)
{
  const VideoColorRenderResult result;
  EXPECT_EQ(result.status, VideoColorRenderStatus::STALE_PRESENTATION);
}

TEST(TestVideoColorRenderRequest, DolbyVisionProfilesRetainOwnedLuminance)
{
  for (const auto classification : {VideoSourceClassification::DOLBY_VISION_PROFILE_5,
                                    VideoSourceClassification::DOLBY_VISION_PROFILE_8_1})
  {
    VideoSourceColorState source;
    source.classification = classification;
    source.dolbyVisionLuminance = {true, 7, 3079, 0.75F, 0.25F};

    VideoColorRenderRequest request;
    request.source = source;
    source.dolbyVisionLuminance = {};

    EXPECT_EQ(request.source.classification, classification);
    EXPECT_TRUE(request.source.dolbyVisionLuminance.present);
    EXPECT_EQ(request.source.dolbyVisionLuminance.sourceMinimumPq, 7);
    EXPECT_EQ(request.source.dolbyVisionLuminance.sourceMaximumPq, 3079);
    ASSERT_TRUE(request.source.dolbyVisionLuminance.maximumPqY);
    EXPECT_FLOAT_EQ(*request.source.dolbyVisionLuminance.maximumPqY, 0.75F);
    ASSERT_TRUE(request.source.dolbyVisionLuminance.averagePqY);
    EXPECT_FLOAT_EQ(*request.source.dolbyVisionLuminance.averagePqY, 0.25F);
  }
}
