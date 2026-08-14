/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboRenderParamsBuilder.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboTargetFrameBuilder.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/OpenGLLibplaceboRenderTargetProvider.h"

#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <type_traits>

#include <gtest/gtest.h>

using namespace KODI::VIDEO;
using namespace KODI::VIDEO::LIBPLACEBO;

namespace
{
int g_log;
int g_gpu;
pl_fmt_t g_format{};
pl_tex_t g_texture{};

pl_log Log()
{
  return reinterpret_cast<pl_log>(&g_log);
}

pl_gpu Gpu()
{
  return reinterpret_cast<pl_gpu>(&g_gpu);
}

GraphicsExecutionContextIdentity Context()
{
  return {GraphicsBackendType::OPENGL, GraphicsPhysicalDeviceIdentity::UNKNOWN, 31};
}

LibplaceboBackendSnapshot Backend()
{
  return {Log(), Gpu(), Context(), {false, false, true, 0}, true,
          {LibplaceboExecutionDomainKind::CONTEXT_AFFINE, 31}};
}

pl_fmt FindFormat(pl_gpu, enum pl_fmt_type, int, int, int, enum pl_fmt_caps)
{
  return &g_format;
}

pl_tex CreateTexture(pl_gpu, const pl_tex_params* params)
{
  g_texture = {};
  g_texture.params = *params;
  return &g_texture;
}

void DestroyTexture(pl_gpu, pl_tex* texture)
{
  *texture = nullptr;
}

VideoColorRenderRequest Request()
{
  VideoColorRenderRequest request;
  request.identity = {1, 2, 3};
  request.handle = {0, 4};
  request.rendererGeneration = 5;
  request.rendererExecutionGeneration = 6;
  request.displayGeneration = 7;
  request.settingsGeneration = 8;
  request.disposition = PolicyDisposition::SUPPORTED;
  request.execution = ColorExecutionDisposition::QUALIFIED;
  request.processing.path = ProcessingPath::COLOR_PROCESSOR;
  request.desiredOutput.encoding = OutputEncoding::SDR_BT709;
  request.desiredOutput.mode = VideoOutputMode::SDR;
  return request;
}

std::unique_ptr<LibplaceboRenderTargetResource> Target()
{
  COpenGLLibplaceboRenderTargetProvider provider{{FindFormat, CreateTexture, DestroyTexture}};
  auto result = provider.Create(Backend(), {Context(), 32, 18});
  EXPECT_EQ(result.status, LibplaceboRenderTargetStatus::SUCCESS);
  return std::move(result.target);
}

LibplaceboTargetFrameBuildResult BuildTarget(
    LibplaceboRenderTargetResource& target, const VideoColorRenderRequest& request)
{
  auto borrow = target.Borrow();
  EXPECT_TRUE(borrow.has_value());
  return CLibplaceboTargetFrameBuilder{}.Build(std::move(*borrow), request);
}

class LibplaceboStaticColorExecutionTest : public testing::Test
{
protected:
  void SetUp() override
  {
    g_format = {};
    g_format.type = PL_FMT_FLOAT;
    g_format.num_components = 4;
    g_format.component_depth[0] = 16;
    g_format.component_depth[1] = 16;
    g_format.component_depth[2] = 16;
    g_format.component_depth[3] = 16;
    g_format.caps = static_cast<pl_fmt_caps>(PL_FMT_CAP_RENDERABLE | PL_FMT_CAP_SAMPLEABLE);
    g_texture = {};
  }
};
} // namespace

TEST_F(LibplaceboStaticColorExecutionTest, SdrTargetIsBt709Bt1886WithoutTargetHdrMetadata)
{
  auto target = Target();
  ASSERT_NE(target, nullptr);
  const auto result = BuildTarget(*target, Request());

  ASSERT_TRUE(result.IsSuccess());
  const auto& frame = result.prepared->Frame();
  EXPECT_EQ(frame.num_planes, 1);
  EXPECT_EQ(frame.repr.sys, PL_COLOR_SYSTEM_RGB);
  EXPECT_EQ(frame.repr.levels, PL_COLOR_LEVELS_FULL);
  EXPECT_EQ(frame.repr.alpha, PL_ALPHA_INDEPENDENT);
  EXPECT_EQ(frame.repr.bits.sample_depth, 16);
  EXPECT_EQ(frame.repr.bits.color_depth, 16);
  EXPECT_EQ(frame.color.primaries, PL_COLOR_PRIM_BT_709);
  EXPECT_EQ(frame.color.transfer, PL_COLOR_TRC_BT_1886);
  EXPECT_EQ(frame.color.hdr.max_luma, 0.0F);
  EXPECT_EQ(frame.acquire, nullptr);
  EXPECT_EQ(frame.release, nullptr);
  EXPECT_EQ(frame.crop.x1, 32.0F);
  EXPECT_EQ(frame.crop.y1, 18.0F);
}

TEST_F(LibplaceboStaticColorExecutionTest, PqTargetUsesOnlyQualifiedLuminanceFacts)
{
  auto request = Request();
  request.desiredOutput.encoding = OutputEncoding::PQ_BT2020;
  request.desiredOutput.mode = VideoOutputMode::HDR_PQ;
  request.desiredOutput.renderTarget.minimumLuminanceNits = 0.005F;
  request.desiredOutput.renderTarget.peakLuminanceNits = 1000.0F;
  request.desiredOutput.renderTarget.luminanceSource = HdrOutputLuminanceSource::USER_SETTING;
  auto target = Target();
  ASSERT_NE(target, nullptr);
  const auto result = BuildTarget(*target, request);

  ASSERT_TRUE(result.IsSuccess());
  const auto& frame = result.prepared->Frame();
  EXPECT_EQ(frame.color.primaries, PL_COLOR_PRIM_BT_2020);
  EXPECT_EQ(frame.color.transfer, PL_COLOR_TRC_PQ);
  EXPECT_EQ(frame.color.hdr.min_luma, 0.005F);
  EXPECT_EQ(frame.color.hdr.max_luma, 1000.0F);
}

TEST_F(LibplaceboStaticColorExecutionTest, InvalidPqLuminanceFailsClosedBeforeRendering)
{
  auto request = Request();
  request.desiredOutput.encoding = OutputEncoding::PQ_BT2020;
  request.desiredOutput.mode = VideoOutputMode::HDR_PQ;
  request.desiredOutput.renderTarget.luminanceSource = HdrOutputLuminanceSource::USER_SETTING;
  auto target = Target();
  ASSERT_NE(target, nullptr);

  EXPECT_EQ(BuildTarget(*target, request).status,
            LibplaceboTargetFrameBuildStatus::INVALID_TARGET_LUMINANCE);
  request.desiredOutput.renderTarget.peakLuminanceNits = 100.0F;
  request.desiredOutput.renderTarget.minimumLuminanceNits = 101.0F;
  EXPECT_EQ(BuildTarget(*target, request).status,
            LibplaceboTargetFrameBuildStatus::INVALID_TARGET_LUMINANCE);
}

TEST_F(LibplaceboStaticColorExecutionTest, HlgAndNativeDolbyVisionTargetsAreNotInvented)
{
  auto target = Target();
  ASSERT_NE(target, nullptr);
  auto hlg = Request();
  hlg.desiredOutput.encoding = OutputEncoding::HLG_BT2020;
  hlg.desiredOutput.mode = VideoOutputMode::HDR_HLG;
  EXPECT_EQ(BuildTarget(*target, hlg).status,
            LibplaceboTargetFrameBuildStatus::UNSUPPORTED_PROCESSING);
  auto native = Request();
  native.desiredOutput.encoding = OutputEncoding::NATIVE_DOLBY_VISION;
  native.desiredOutput.mode = VideoOutputMode::NATIVE_DOLBY_VISION;
  EXPECT_EQ(BuildTarget(*target, native).status,
            LibplaceboTargetFrameBuildStatus::UNSUPPORTED_PROCESSING);
}

TEST_F(LibplaceboStaticColorExecutionTest, QualifiedParamsMapOnlyFaithfulStaticPolicies)
{
  CLibplaceboRenderParamsBuilder builder;
  auto defaults = builder.Build(Request());
  ASSERT_TRUE(defaults.IsSuccess());
  EXPECT_EQ(defaults.prepared->Params().color_map_params->tone_mapping_function,
            pl_color_map_default_params.tone_mapping_function);
  EXPECT_EQ(defaults.prepared->Params().peak_detect_params, nullptr);

  auto reinhard = Request();
  reinhard.source.classification = VideoSourceClassification::HDR10;
  reinhard.processing.toneMap = ToneMapMode::HDR_TO_SDR;
  reinhard.processing.colorMap.mode = VideoColorMapMode::EXPLICIT_TONE_MAP;
  reinhard.processing.colorMap.toneMapMethod = VideoToneMapMethod::REINHARD;
  reinhard.processing.colorMap.toneMapParameter = 0.45;
  auto reinhardParams = builder.Build(reinhard);
  ASSERT_TRUE(reinhardParams.IsSuccess());
  EXPECT_EQ(reinhardParams.prepared->Params().color_map_params->tone_mapping_function,
            &pl_tone_map_reinhard);
  EXPECT_FLOAT_EQ(reinhardParams.prepared->Params().color_map_params->tone_constants
                      .reinhard_contrast,
                  0.45F);

  auto hable = reinhard;
  hable.processing.colorMap.toneMapMethod = VideoToneMapMethod::HABLE;
  hable.processing.colorMap.toneMapParameter = 1.0;
  auto hableParams = builder.Build(hable);
  ASSERT_TRUE(hableParams.IsSuccess());
  EXPECT_EQ(hableParams.prepared->Params().color_map_params->tone_mapping_function,
            &pl_tone_map_hable);
  hable.processing.colorMap.toneMapParameter = 0.75;
  EXPECT_EQ(builder.Build(hable).status,
            LibplaceboRenderParamsBuildStatus::UNSUPPORTED_PROCESSING);

  auto aces = reinhard;
  aces.processing.colorMap.toneMapMethod = VideoToneMapMethod::ACES;
  EXPECT_EQ(builder.Build(aces).status,
            LibplaceboRenderParamsBuildStatus::UNSUPPORTED_PROCESSING);
}

TEST_F(LibplaceboStaticColorExecutionTest, DisplayPeakAdaptationUsesSplineWithoutTemporalPeakDetection)
{
  auto request = Request();
  request.desiredOutput.encoding = OutputEncoding::PQ_BT2020;
  request.desiredOutput.mode = VideoOutputMode::HDR_PQ;
  request.desiredOutput.renderTarget.peakLuminanceNits = 600.0F;
  request.desiredOutput.renderTarget.luminanceSource = HdrOutputLuminanceSource::ACTIVE_DISPLAY;
  request.processing.colorMap.mode = VideoColorMapMode::DISPLAY_PEAK_ADAPTATION;

  const auto result = CLibplaceboRenderParamsBuilder{}.Build(request);
  ASSERT_TRUE(result.IsSuccess());
  EXPECT_EQ(result.prepared->Params().color_map_params->tone_mapping_function,
            &pl_tone_map_spline);
  EXPECT_EQ(result.prepared->Params().peak_detect_params, nullptr);
}

static_assert(!std::is_copy_constructible_v<LibplaceboPreparedRenderParams>);
