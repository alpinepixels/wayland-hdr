/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboRendererCapability.h"

#include <gtest/gtest.h>

using namespace KODI::VIDEO;
using namespace KODI::VIDEO::LIBPLACEBO;
using KODI::RENDERING::GraphicsBackendType;
using KODI::RENDERING::GraphicsExecutionContextIdentity;
using KODI::RENDERING::GraphicsPhysicalDeviceIdentity;

namespace
{
pl_fmt FakeFormat(pl_gpu,
                  enum pl_fmt_type,
                  int,
                  int,
                  int,
                  enum pl_fmt_caps)
{
  static pl_fmt_t format{};
  return &format;
}

bool GpuIsNotFailed(pl_gpu)
{
  return false;
}

bool GpuIsFailed(pl_gpu)
{
  return true;
}

pl_gpu MakeGpu(struct pl_gpu_t& gpu, size_t maxSsboSize = 1)
{
  gpu = {};
  gpu.limits.max_ssbo_size = maxSsboSize;
  return &gpu;
}
} // namespace

TEST(TestLibplaceboRendererCapability, NullGpuIsUnavailable)
{
  EXPECT_FALSE(BuildRendererCapabilitySnapshot(
      nullptr, {GraphicsBackendType::OPENGL, {1}, 1}, GraphicsBackendType::OPENGL));
}

TEST(TestLibplaceboRendererCapability, FailedGpuIsUnavailable)
{
  struct pl_gpu_t gpu{};
  const auto result = BuildRendererCapabilitySnapshot(
      MakeGpu(gpu), {GraphicsBackendType::OPENGL, {1}, 1}, GraphicsBackendType::OPENGL, {},
      {GpuIsFailed});
  EXPECT_FALSE(result);
}

TEST(TestLibplaceboRendererCapability, PublishesOpenGlAndSupportedPeakDetection)
{
  struct pl_gpu_t gpu{};
  LibplaceboPeakDetectionApi peakApi{FakeFormat};
  const auto result = BuildRendererCapabilitySnapshot(
      MakeGpu(gpu), {GraphicsBackendType::OPENGL, {1}, 3}, GraphicsBackendType::OPENGL, peakApi,
      {GpuIsNotFailed});

  ASSERT_TRUE(result);
  EXPECT_EQ(result->backend, GraphicsBackendType::OPENGL);
  ASSERT_TRUE(result->executionContext);
  EXPECT_EQ(result->executionContext->contextGeneration, 3U);
  EXPECT_EQ(result->processing.peakDetection, RendererCapabilitySupport::SUPPORTED);
  EXPECT_FALSE(result->device.name);
  EXPECT_FALSE(result->device.vendor);
}

TEST(TestLibplaceboRendererCapability, MissingProbeIsUnknown)
{
  struct pl_gpu_t gpu{};
  const auto result = BuildRendererCapabilitySnapshot(
      MakeGpu(gpu), {GraphicsBackendType::OPENGL, {1}, 4}, GraphicsBackendType::OPENGL,
      {nullptr}, {GpuIsNotFailed});

  ASSERT_TRUE(result);
  EXPECT_EQ(result->processing.peakDetection, RendererCapabilitySupport::UNKNOWN);
}

TEST(TestLibplaceboRendererCapability, MissingStorageBufferIsUnsupported)
{
  struct pl_gpu_t gpu{};
  LibplaceboPeakDetectionApi peakApi{FakeFormat};
  const auto result = BuildRendererCapabilitySnapshot(
      MakeGpu(gpu, 0), {GraphicsBackendType::OPENGL, {1}, 5}, GraphicsBackendType::OPENGL,
      peakApi, {GpuIsNotFailed});

  ASSERT_TRUE(result);
  EXPECT_EQ(result->processing.peakDetection, RendererCapabilitySupport::UNSUPPORTED);
}

TEST(TestLibplaceboRendererCapability, SamePayloadAcrossCapabilityGenerations)
{
  struct pl_gpu_t firstGpu{};
  struct pl_gpu_t secondGpu{};
  LibplaceboPeakDetectionApi peakApi{FakeFormat};
  const auto first = BuildRendererCapabilitySnapshot(
      MakeGpu(firstGpu), {GraphicsBackendType::OPENGL, {1}, 6}, GraphicsBackendType::OPENGL,
      peakApi, {GpuIsNotFailed});
  const auto second = BuildRendererCapabilitySnapshot(
      MakeGpu(secondGpu), {GraphicsBackendType::OPENGL, {1}, 7}, GraphicsBackendType::OPENGL,
      peakApi, {GpuIsNotFailed});

  ASSERT_TRUE(first);
  ASSERT_TRUE(second);
  EXPECT_TRUE(SameRendererCapabilityPayload(*first, *second));
  EXPECT_NE(first->executionContext, second->executionContext);
}

TEST(TestLibplaceboRendererCapability, NormalizedEvidenceSupportsEitherBackendIdentity)
{
  struct pl_gpu_t openGlGpu{};
  struct pl_gpu_t vulkanGpu{};
  LibplaceboPeakDetectionApi peakApi{FakeFormat};

  const auto openGl = BuildRendererCapabilitySnapshot(
      MakeGpu(openGlGpu), {GraphicsBackendType::OPENGL, {1}, 8}, GraphicsBackendType::OPENGL,
      peakApi, {GpuIsNotFailed});
  const auto vulkan = BuildRendererCapabilitySnapshot(
      MakeGpu(vulkanGpu), {GraphicsBackendType::VULKAN, {1}, 9}, GraphicsBackendType::VULKAN,
      peakApi, {GpuIsNotFailed});

  ASSERT_TRUE(openGl);
  ASSERT_TRUE(vulkan);
  EXPECT_EQ(openGl->backend, GraphicsBackendType::OPENGL);
  EXPECT_EQ(vulkan->backend, GraphicsBackendType::VULKAN);
  EXPECT_EQ(openGl->processing, vulkan->processing);
}

TEST(TestLibplaceboRendererCapability, InvalidExecutionContextIsUnavailable)
{
  struct pl_gpu_t gpu{};
  EXPECT_FALSE(BuildRendererCapabilitySnapshot(
      MakeGpu(gpu), GraphicsExecutionContextIdentity{}, GraphicsBackendType::OPENGL));
}

TEST(TestLibplaceboRendererCapability, UnknownPhysicalDeviceIsUnavailable)
{
  struct pl_gpu_t gpu{};
  const GraphicsExecutionContextIdentity context{GraphicsBackendType::OPENGL,
                                                GraphicsPhysicalDeviceIdentity::UNKNOWN, 1};

  EXPECT_FALSE(BuildRendererCapabilitySnapshot(
      MakeGpu(gpu), context, GraphicsBackendType::OPENGL));
}
