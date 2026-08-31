/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */

#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/StandaloneVideoRenderExtent.h"

#include <limits>

#include <gtest/gtest.h>

using namespace KODI::VIDEO::LIBPLACEBO;

namespace
{
StandaloneVideoRenderExtent Resolve(float x1, float y1, float x2, float y2)
{
  const auto extent = ResolveStandaloneVideoRenderExtent({x1, y1, x2, y2});
  return extent.value_or(StandaloneVideoRenderExtent{});
}

GraphicsExecutionContextIdentity Context(uint64_t generation = 17)
{
  return {GraphicsBackendType::OPENGL, GraphicsPhysicalDeviceIdentity::UNKNOWN, generation};
}

LibplaceboRenderTargetDescriptor Target(uint32_t width = 3840,
                                        uint32_t height = 2160,
                                        uint64_t contextGeneration = 17)
{
  return {{Context(contextGeneration), 29},
          width,
          height,
          LibplaceboRenderTargetFormat::FLOAT_RGBA_16_OR_BETTER};
}

StandaloneTargetSynchronizationRequest Request(StandaloneVideoRenderExtent extent,
                                               uint32_t backbufferWidth = 3840,
                                               uint32_t backbufferHeight = 2160,
                                               uint64_t contextGeneration = 17)
{
  return {extent, backbufferWidth, backbufferHeight, Context(contextGeneration)};
}
} // namespace

TEST(StandaloneVideoRenderExtentTest, UsesDestinationRasterSpanNotPosition)
{
  EXPECT_EQ(Resolve(0.0F, 0.0F, 3840.0F, 2160.0F), (StandaloneVideoRenderExtent{3840, 2160}));
  EXPECT_EQ(Resolve(0.0F, 1.0F, 3840.0F, 2161.0F), (StandaloneVideoRenderExtent{3840, 2160}));
  EXPECT_EQ(Resolve(0.0F, 0.5F, 3840.0F, 2160.5F), (StandaloneVideoRenderExtent{3840, 2160}));
  EXPECT_EQ(Resolve(100.0F, 50.0F, 2020.0F, 1130.0F), (StandaloneVideoRenderExtent{1920, 1080}));
}

TEST(StandaloneVideoRenderExtentTest, RejectsInvalidDestinationGeometry)
{
  EXPECT_FALSE(ResolveStandaloneVideoRenderExtent({0.0F, 0.0F, 0.0F, 2160.0F}));
  EXPECT_FALSE(ResolveStandaloneVideoRenderExtent({0.0F, 0.0F, 3840.0F, 0.0F}));
  EXPECT_FALSE(ResolveStandaloneVideoRenderExtent({3840.0F, 0.0F, 0.0F, 2160.0F}));
  EXPECT_FALSE(ResolveStandaloneVideoRenderExtent(
      {0.0F, 0.0F, std::numeric_limits<float>::quiet_NaN(), 2160.0F}));
  EXPECT_FALSE(ResolveStandaloneVideoRenderExtent(
      {0.0F, 0.0F, std::numeric_limits<float>::infinity(), 2160.0F}));
  EXPECT_FALSE(
      ResolveStandaloneVideoRenderExtent({0.0F, 0.0F, std::numeric_limits<float>::max(), 2160.0F}));
}

TEST(StandaloneVideoRenderExtentTest, BackingOnlyChangeDoesNotReplaceTarget)
{
  const auto target = Target();
  const auto extent = StandaloneVideoRenderExtent{3840, 2160};

  EXPECT_EQ(ResolveStandaloneTargetSynchronization(target, Request(extent, 3840, 2160)),
            StandaloneTargetSynchronizationRequirement::NONE);
  EXPECT_EQ(ResolveStandaloneTargetSynchronization(target, Request(extent, 3840, 2161)),
            StandaloneTargetSynchronizationRequirement::NONE);
}

TEST(StandaloneVideoRenderExtentTest, SemanticExtentChangeReplacesTarget)
{
  EXPECT_EQ(ResolveStandaloneTargetSynchronization(Target(), Request({3840, 1608}, 3840, 2161)),
            StandaloneTargetSynchronizationRequirement::VIDEO_EXTENT_REPLACEMENT);
}

TEST(StandaloneVideoRenderExtentTest, ContextChangeReplacesPhysicalTarget)
{
  EXPECT_EQ(ResolveStandaloneTargetSynchronization(Target(), Request({3840, 2160}, 3840, 2161, 18)),
            StandaloneTargetSynchronizationRequirement::EXECUTION_CONTEXT_REPLACEMENT);
}

TEST(StandaloneVideoRenderExtentTest, InvalidTargetSynchronizationFailsClosed)
{
  EXPECT_EQ(ResolveStandaloneTargetSynchronization(Target(0), Request({3840, 2160})),
            StandaloneTargetSynchronizationRequirement::INVALID);
  EXPECT_EQ(ResolveStandaloneTargetSynchronization(Target(), Request({}, 3840, 2160)),
            StandaloneTargetSynchronizationRequirement::INVALID);
  EXPECT_EQ(ResolveStandaloneTargetSynchronization(Target(), Request({3840, 2160}, 0, 2160)),
            StandaloneTargetSynchronizationRequirement::INVALID);
}
