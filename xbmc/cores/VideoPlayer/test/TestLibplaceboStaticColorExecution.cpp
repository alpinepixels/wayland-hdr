/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboRenderParamsBuilder.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboSourceFrameDescription.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboTargetFrameBuilder.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/OpenGLLibplaceboRenderTargetProvider.h"

#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <type_traits>
#include <vector>

#include <gtest/gtest.h>

extern "C"
{
#include <libavutil/hdr_dynamic_metadata.h>
#include <libavutil/mem.h>
}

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

VideoColorRenderRequest SourceRequest(VideoSourceClassification classification,
                                      AVColorTransferCharacteristic transfer)
{
  auto request = Request();
  request.source.classification = classification;
  request.source.encoding = {AVCOL_PRI_BT2020, transfer, AVCOL_SPC_BT2020_NCL,
                             VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};
  request.source.layout.kind = VideoSourceLayoutKind::SOFTWARE_PLANES;
  request.source.layout.decodedWidth = 16;
  request.source.layout.decodedHeight = 8;
  request.source.layout.visibleWidth = 16;
  request.source.layout.visibleHeight = 8;
  request.source.layout.codedWidth = 16;
  request.source.layout.codedHeight = 8;
  request.source.layout.pixelFormat = AV_PIX_FMT_P010LE;
  request.source.layout.planeCount = 2;
  request.source.layout.sampleDepth = 10;
  request.source.layout.storageDepth = 16;
  request.source.layout.packing = {10, 16, 6, VideoSamplePacking::MSB_ALIGNED};
  request.importedLayout.importedTextureCount = 2;
  request.importedLayout.libplaceboPlaneCount = 2;
  request.importedLayout.planes[0] = {1, 0, 0};
  request.importedLayout.planes[1] = {2, 1, 1};
  request.importedLayout.packing = request.source.layout.packing;
  return request;
}

LibplaceboImportedResourceLayout ImportedSourceLayout()
{
  LibplaceboImportedResourceLayout layout;
  layout.sourceLayoutKind = VideoSourceLayoutKind::SOFTWARE_PLANES;
  layout.decodedWidth = 16;
  layout.decodedHeight = 8;
  layout.sampleDepth = 10;
  layout.storageDepth = 16;
  layout.bitShift = 6;
  layout.planes = {{0, 16, 8, 1, {PL_CHANNEL_Y}}, {1, 8, 4, 2, {PL_CHANNEL_CB, PL_CHANNEL_CR}}};
  return layout;
}

std::vector<uint8_t> Hdr10PlusPayload()
{
  AVDynamicHDRPlus metadata{};
  metadata.application_version = 0;
  metadata.num_windows = 1;
  metadata.targeted_system_display_maximum_luminance = {1000, 1};
  for (AVRational& maxScl : metadata.params[0].maxscl)
    maxScl = {1, 10};
  metadata.params[0].average_maxrgb = {1, 20};
  metadata.params[0].fraction_bright_pixels = {0, 1};
  uint8_t* serialized{};
  size_t size{};
  EXPECT_EQ(av_dynamic_hdr_plus_to_t35(&metadata, &serialized, &size), 0);
  std::vector<uint8_t> result(serialized, serialized + size);
  av_free(serialized);
  return result;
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

TEST_F(LibplaceboStaticColorExecutionTest,
       Hdr10PlusMetadataIsMappedFromRequestOwnedPayloadWithoutPointerRetention)
{
  auto request = SourceRequest(VideoSourceClassification::HDR10_PLUS, AVCOL_TRC_SMPTE2084);
  request.processing.dynamicMetadata = DynamicMetadataMode::PROCESS;
  request.source.dynamicMetadata.hdr10Plus = {DynamicMetadataStatus::VALID,
                                              DynamicMetadataRole::PRIMARY, true, Hdr10PlusPayload()};
  pl_frame frame{};
  ASSERT_EQ(PopulateLibplaceboSourceFrameDescription(request, ImportedSourceLayout(), frame),
            LibplaceboSourceFrameDescriptionStatus::SUCCESS);
  EXPECT_EQ(frame.color.transfer, PL_COLOR_TRC_PQ);
  EXPECT_GT(frame.color.hdr.scene_max[0], 0.0F);
  const float mappedSceneMax = frame.color.hdr.scene_max[0];
  request.source.dynamicMetadata.hdr10Plus.payload.clear();
  EXPECT_EQ(frame.color.hdr.scene_max[0], mappedSceneMax);
}

TEST_F(LibplaceboStaticColorExecutionTest,
       MalformedHdr10PlusAndQualifiedHlgPathsAreDistinguishedBeforeWork)
{
  auto hdr10Plus = SourceRequest(VideoSourceClassification::HDR10_PLUS, AVCOL_TRC_SMPTE2084);
  hdr10Plus.processing.dynamicMetadata = DynamicMetadataMode::PROCESS;
  hdr10Plus.source.dynamicMetadata.hdr10Plus = {DynamicMetadataStatus::VALID,
                                                DynamicMetadataRole::PRIMARY, true, {0xff}};
  pl_frame frame{};
  EXPECT_EQ(PopulateLibplaceboSourceFrameDescription(hdr10Plus, ImportedSourceLayout(), frame),
            LibplaceboSourceFrameDescriptionStatus::INVALID_DYNAMIC_METADATA);

  auto hlg = SourceRequest(VideoSourceClassification::HLG, AVCOL_TRC_ARIB_STD_B67);
  hlg.processing.toneMap = ToneMapMode::HLG_TO_SDR;
  hlg.processing.colorMap.mode = VideoColorMapMode::EXPLICIT_TONE_MAP;
  hlg.processing.colorMap.toneMapMethod = VideoToneMapMethod::REINHARD;
  hlg.processing.colorMap.toneMapParameter = 0.6;
  EXPECT_TRUE(IsS082Hdr10PlusOrHlgProcessingAdmitted(hlg));
  ASSERT_EQ(PopulateLibplaceboSourceFrameDescription(hlg, ImportedSourceLayout(), frame),
            LibplaceboSourceFrameDescriptionStatus::SUCCESS);
  EXPECT_EQ(frame.color.transfer, PL_COLOR_TRC_HLG);
  ASSERT_TRUE(CLibplaceboRenderParamsBuilder{}.Build(hlg).IsSuccess());

  hlg.desiredOutput.encoding = OutputEncoding::PQ_BT2020;
  hlg.desiredOutput.mode = VideoOutputMode::HDR_PQ;
  hlg.desiredOutput.renderTarget.peakLuminanceNits = 1000.0F;
  hlg.desiredOutput.renderTarget.luminanceSource = HdrOutputLuminanceSource::ACTIVE_DISPLAY;
  hlg.processing.toneMap = ToneMapMode::HLG_TO_PQ;
  hlg.processing.colorMap.mode = VideoColorMapMode::DISPLAY_PEAK_ADAPTATION;
  hlg.processing.colorMap.toneMapMethod = VideoToneMapMethod::OFF;
  hlg.processing.colorMap.toneMapParameter = 1.0;
  EXPECT_TRUE(IsS082Hdr10PlusOrHlgProcessingAdmitted(hlg));
  ASSERT_TRUE(CLibplaceboRenderParamsBuilder{}.Build(hlg).IsSuccess());
}

static_assert(!std::is_copy_constructible_v<LibplaceboPreparedRenderParams>);
