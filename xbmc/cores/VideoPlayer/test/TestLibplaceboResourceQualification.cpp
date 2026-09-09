/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboResourceQualification.h"

#include <gtest/gtest.h>

using namespace KODI::VIDEO;
using namespace KODI::VIDEO::LIBPLACEBO;

namespace
{
bool GpuIsNotFailed(pl_gpu)
{
  return false;
}

bool GpuIsFailed(pl_gpu)
{
  return true;
}

LibplaceboBackendSnapshot Backend(struct pl_gpu_t& gpu,
                                  pl_fmt* formats,
                                  int formatCount,
                                  uint64_t generation = 7)
{
  gpu = {};
  gpu.formats = formats;
  gpu.num_formats = formatCount;
  gpu.limits.max_tex_2d_dim = 4096;
  return {reinterpret_cast<pl_log>(1), &gpu,
          {GraphicsBackendType::OPENGL, GraphicsPhysicalDeviceIdentity::UNKNOWN, generation},
          {}, true,
          {LibplaceboExecutionDomainKind::CONTEXT_AFFINE, generation}};
}

LibplaceboResourceQualificationRequest Request(pl_fmt format,
                                               pl_fmt_caps requiredCaps = PL_FMT_CAP_SAMPLEABLE,
                                               uint32_t width = 1920,
                                               uint32_t height = 1080)
{
  return {format, requiredCaps, width, height};
}
} // namespace

TEST(TestLibplaceboResourceQualification, NoActiveBackendIsUnavailable)
{
  const LibplaceboBackendSnapshot backend;
  EXPECT_FALSE(QualifyLibplaceboResourceOperation(backend, {}));
}

TEST(TestLibplaceboResourceQualification, FailedGpuIsUnavailable)
{
  struct pl_gpu_t gpu{};
  pl_fmt formats[1]{};
  const auto backend = Backend(gpu, formats, 0);
  const auto result = QualifyLibplaceboResourceOperation(
      backend, {}, {GpuIsFailed});
  EXPECT_FALSE(result);
}

TEST(TestLibplaceboResourceQualification, InvalidExecutionContextIsUnavailable)
{
  struct pl_gpu_t gpu{};
  pl_fmt formats[1]{};
  const auto backend = Backend(gpu, formats, 0, 0);
  const auto result = QualifyLibplaceboResourceOperation(
      backend, {}, {GpuIsNotFailed});
  EXPECT_FALSE(result);
}

TEST(TestLibplaceboResourceQualification, MatchingFormatCapsAndExtentAreSupported)
{
  struct pl_fmt_t format{};
  format.caps = static_cast<pl_fmt_caps>(PL_FMT_CAP_SAMPLEABLE | PL_FMT_CAP_LINEAR |
                                         PL_FMT_CAP_RENDERABLE);
  pl_fmt formats[] = {&format};
  struct pl_gpu_t gpu{};
  const auto backend = Backend(gpu, formats, 1);

  const auto result = QualifyLibplaceboResourceOperation(
      backend,
      Request(&format,
              static_cast<pl_fmt_caps>(PL_FMT_CAP_SAMPLEABLE | PL_FMT_CAP_LINEAR)),
      {GpuIsNotFailed});
  ASSERT_TRUE(result);
  EXPECT_EQ(result->support, RendererCapabilitySupport::SUPPORTED);
  ASSERT_TRUE(result->executionContext);
  EXPECT_EQ(*result->executionContext, backend.executionContext);
}

TEST(TestLibplaceboResourceQualification, FormatNotInActiveInventoryIsUnsupported)
{
  struct pl_fmt_t requested{};
  struct pl_fmt_t available{};
  available.caps = PL_FMT_CAP_SAMPLEABLE;
  pl_fmt formats[] = {&available};
  struct pl_gpu_t gpu{};
  const auto backend = Backend(gpu, formats, 1);

  const auto result = QualifyLibplaceboResourceOperation(
      backend, Request(&requested), {GpuIsNotFailed});
  ASSERT_TRUE(result);
  EXPECT_EQ(result->support, RendererCapabilitySupport::UNSUPPORTED);
}

TEST(TestLibplaceboResourceQualification, MissingRequiredCapsAreUnsupported)
{
  struct pl_fmt_t format{};
  format.caps = PL_FMT_CAP_SAMPLEABLE;
  pl_fmt formats[] = {&format};
  struct pl_gpu_t gpu{};
  const auto backend = Backend(gpu, formats, 1);

  const auto result = QualifyLibplaceboResourceOperation(
      backend,
      Request(&format,
              static_cast<pl_fmt_caps>(PL_FMT_CAP_SAMPLEABLE | PL_FMT_CAP_LINEAR)),
      {GpuIsNotFailed});
  ASSERT_TRUE(result);
  EXPECT_EQ(result->support, RendererCapabilitySupport::UNSUPPORTED);
}

TEST(TestLibplaceboResourceQualification, ExtentLimitsAreExact)
{
  struct pl_fmt_t format{};
  format.caps = PL_FMT_CAP_SAMPLEABLE;
  pl_fmt formats[] = {&format};
  struct pl_gpu_t gpu{};
  const auto backend = Backend(gpu, formats, 1);

  EXPECT_EQ(QualifyLibplaceboResourceOperation(
                backend, Request(&format, PL_FMT_CAP_SAMPLEABLE, 4096, 4096), {GpuIsNotFailed})
                ->support,
            RendererCapabilitySupport::SUPPORTED);
  EXPECT_EQ(QualifyLibplaceboResourceOperation(
                backend, Request(&format, PL_FMT_CAP_SAMPLEABLE, 4097, 4096), {GpuIsNotFailed})
                ->support,
            RendererCapabilitySupport::UNSUPPORTED);
  EXPECT_EQ(QualifyLibplaceboResourceOperation(
                backend, Request(&format, PL_FMT_CAP_SAMPLEABLE, 4096, 4097), {GpuIsNotFailed})
                ->support,
            RendererCapabilitySupport::UNSUPPORTED);
}

TEST(TestLibplaceboResourceQualification, MalformedRequestIsNotHardwareUnsupported)
{
  struct pl_fmt_t format{};
  pl_fmt formats[] = {&format};
  struct pl_gpu_t gpu{};
  const auto backend = Backend(gpu, formats, 1);

  EXPECT_FALSE(QualifyLibplaceboResourceOperation(
      backend, Request(nullptr), {GpuIsNotFailed}));
  EXPECT_FALSE(QualifyLibplaceboResourceOperation(
      backend, Request(&format, {}, 0, 1080), {GpuIsNotFailed}));
}

TEST(TestLibplaceboResourceQualification, IndeterminateInventoryIsUnknown)
{
  struct pl_gpu_t gpu{};
  const auto backend = Backend(gpu, nullptr, -1);
  struct pl_fmt_t format{};

  const auto result = QualifyLibplaceboResourceOperation(
      backend, Request(&format), {GpuIsNotFailed});
  ASSERT_TRUE(result);
  EXPECT_EQ(result->support, RendererCapabilitySupport::UNKNOWN);
}

TEST(TestLibplaceboResourceQualification, ExactContextProvenanceMatchesContextAuthority)
{
  struct pl_fmt_t format{};
  format.caps = PL_FMT_CAP_SAMPLEABLE;
  pl_fmt formats[] = {&format};
  struct pl_gpu_t gpu{};
  const auto backend = Backend(gpu, formats, 1, 12);
  const auto result = QualifyLibplaceboResourceOperation(
      backend, Request(&format), {GpuIsNotFailed});

  ASSERT_TRUE(result);
  ASSERT_TRUE(result->executionContext);
  EXPECT_EQ(*result->executionContext, backend.executionContext);
}
