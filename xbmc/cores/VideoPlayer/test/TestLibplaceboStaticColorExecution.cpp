/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/DVDCodecs/Video/VideoColorStateFFmpeg.h"
#include "cores/VideoPlayer/VideoColorRenderExecution.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboRenderParamsBuilder.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboSourceFrameDescription.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboTargetFrameBuilder.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/OpenGLLibplaceboRenderTargetProvider.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <cstdint>
#include <iterator>
#include <limits>
#include <memory>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <vector>

#include <gtest/gtest.h>

#include <libplacebo/config.h>
#include <libplacebo/dummy.h>
#include <libplacebo/colorspace.h>
#if defined(PL_HAVE_VULKAN)
#include <libplacebo/vulkan.h>
#include <libplacebo/dispatch.h>
#endif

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
  return {GraphicsBackendType::OPENGL, GraphicsPhysicalDeviceIdentity{7}, 31};
}

LibplaceboBackendSnapshot Backend()
{
  return {Log(), Gpu(), Context(), {false, false, true, 0}, true,
          {LibplaceboExecutionDomainKind::CONTEXT_AFFINE, 31}};
}

pl_fmt FindFormat(pl_gpu, enum pl_fmt_type type, int components, int minDepth, int, enum pl_fmt_caps caps)
{
  g_format = {};
  g_format.type = type;
  g_format.num_components = components;
  g_format.num_planes = 0;
  for (int index = 0; index < components && index < 4; ++index)
  {
    g_format.component_depth[index] = minDepth;
    g_format.sample_order[index] = index;
  }
  g_format.caps = caps;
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

OutputEnvironmentSnapshot LinearEnvironment(float referenceWhite);

VideoColorRenderRequest SdrToPqRequest()
{
  auto request = Request();
  const VideoSourceColorEncoding encoding{AVCOL_PRI_BT709, AVCOL_TRC_BT709, AVCOL_SPC_BT709,
                                          VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};
  request.source = BuildUnknownVideoSourceColorState(16, 8, 16, 8, AV_PIX_FMT_YUV420P, encoding);
  request.source.classification = VideoSourceClassification::SDR;
  request.processing.colorMap.mode = VideoColorMapMode::SDR_TO_PQ_REFERENCE_WHITE;
  request.desiredOutput.encoding = OutputEncoding::PQ_BT2020;
  request.desiredOutput.mode = VideoOutputMode::HDR_PQ;
  request.desiredOutput.renderTarget.mode =
      VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT;
  request.desiredOutput.renderTarget.peakLuminanceNits = 1000.0F;
  request.desiredOutput.renderTarget.luminanceSource = HdrOutputLuminanceSource::ACTIVE_DISPLAY;
  request.desiredOutput.outputSignal.decision = OutputStaticMetadataDecision::OMIT;
  request.outputEnvironment = LinearEnvironment(146.0F);

  VideoOutputProcessingIntent intent;
  intent.applicationRequest = {41, KODI::WINDOWING::RuntimeOutputDomain::HDR,
                               KODI::WINDOWING::RuntimeOutputParticipants::VIDEO_GUI};
  intent.sourceRequirement = {KODI::WINDOWING::RuntimeContentRequirement::SDR,
                              42,
                              request.identity.epoch,
                              request.identity.sequence,
                              request.identity.timelineGeneration,
                              43,
                              request.rendererExecutionGeneration,
                              request.rendererGeneration,
                              request.displayGeneration,
                              request.settingsGeneration};
  intent.outputEnvironment = request.outputEnvironment->Identity();
  intent.outputRange = *request.outputEnvironment->range;
  intent.guiReferenceWhiteNits = *request.outputEnvironment->guiReferenceWhiteNits;
  intent.guiReferenceWhiteProvenance =
      request.outputEnvironment->guiReferenceWhiteProvenance;
  intent.preparationIntentGeneration = 44;
  request.outputProcessingIntent = intent;
  return request;
}

OutputEnvironmentSnapshot LinearEnvironment(float referenceWhite = 146.0F)
{
  OutputEnvironmentSnapshot environment;
  environment.rangeStatus = OutputEnvironmentFactStatus::AVAILABLE;
  environment.range = OutputColorRange::FULL;
  environment.guiReferenceWhiteStatus = OutputEnvironmentFactStatus::AVAILABLE;
  environment.guiReferenceWhiteNits = referenceWhite;
  environment.guiReferenceWhiteProvenance = GuiReferenceWhiteProvenance::USER_POLICY;
  environment.displayGeneration = 7;
  environment.settingsGeneration = 8;
  return environment;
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

VideoColorRenderRequest DolbyVisionRequest(VideoSourceClassification classification,
                                           DolbyVisionReshapeMode reshapeMode)
{
  const auto transfer = classification == VideoSourceClassification::DOLBY_VISION_PROFILE_8_4
                            ? AVCOL_TRC_ARIB_STD_B67
                            : AVCOL_TRC_SMPTE2084;
  auto request = SourceRequest(classification, transfer);
  const uint8_t profile = classification == VideoSourceClassification::DOLBY_VISION_PROFILE_5
                              ? 5
                              : classification == VideoSourceClassification::DOLBY_VISION_PROFILE_7
                                  ? 7
                              : classification == VideoSourceClassification::DOLBY_VISION_PROFILE_10
                                  ? 10
                              : 8;
  const uint8_t compatibility =
      classification == VideoSourceClassification::DOLBY_VISION_PROFILE_8_1 ? 1 :
      classification == VideoSourceClassification::DOLBY_VISION_PROFILE_8_4 ? 4 :
      classification == VideoSourceClassification::DOLBY_VISION_PROFILE_10 ? 1 : 0;
  request.source.dolbyVision = {
      profile,
      9,
      compatibility,
      true,
      false,
      DolbyVisionResidualRequirement::NONE,
      classification == VideoSourceClassification::DOLBY_VISION_PROFILE_8_1
          ? DolbyVisionBaseLayerCompatibility::HDR10_COMPATIBLE
      : classification == VideoSourceClassification::DOLBY_VISION_PROFILE_8_4
          ? DolbyVisionBaseLayerCompatibility::HLG_COMPATIBLE
      : classification == VideoSourceClassification::DOLBY_VISION_PROFILE_10
          ? DolbyVisionBaseLayerCompatibility::HDR10_COMPATIBLE
          : DolbyVisionBaseLayerCompatibility::UNPROVEN};
  request.source.dynamicMetadata.dolbyVisionRpu = {
      DynamicMetadataStatus::VALID, DynamicMetadataRole::PRIMARY, true, {1, 2, 3}};
  auto& reshape = request.source.dolbyVisionReshape;
  reshape.status = DolbyVisionReshapeStatus::COMPLETE;
  reshape.baseLayerBitDepth = 10;
  reshape.enhancementLayerBitDepth = 10;
  reshape.outputBitDepth = 12;
  reshape.residualDisabled = true;
  reshape.nonlinearOffsets = {0.125, -0.25, 0.375};
  reshape.nonlinearMatrix = {1.0, 0.1, 0.2, 0.3, 1.1, 0.4, 0.5, 0.6, 1.2};
  reshape.linearMatrix = {0.9, 0.08, 0.07, 0.06, 0.8, 0.05, 0.04, 0.03, 0.7};
  for (std::size_t component = 0; component < reshape.components.size(); ++component)
  {
    auto& curve = reshape.components[component];
    curve.pivots = {0.0, 0.4 + 0.1 * component, 1.0};
    DolbyVisionReshapePiece polynomial;
    polynomial.polynomial.order = 2;
    polynomial.polynomial.coefficients = {0.01 + component, 0.9, 0.02};
    curve.pieces.emplace_back(polynomial);
    DolbyVisionReshapePiece mmr;
    mmr.method = DolbyVisionMappingMethod::MMR;
    mmr.mmr.order = 2;
    mmr.mmr.constant = 0.03 + component;
    mmr.mmr.coefficients[0] = {0.1, 0.2, 0.3, 0.4, 0.5, 0.6, 0.7};
    mmr.mmr.coefficients[1] = {0.8, 0.9, 1.0, 1.1, 1.2, 1.3, 1.4};
    curve.pieces.emplace_back(mmr);
  }
  request.source.dolbyVisionLuminance = {true, 7, 3079, 0.758F, 0.321F};
  request.processing.dolbyVisionReshape = reshapeMode;
  request.processing.dynamicMetadata = DynamicMetadataMode::PROCESS;
  request.processing.colorMap.mode = VideoColorMapMode::DISPLAY_PEAK_ADAPTATION;
  request.processing.colorMap.toneMapMethod = VideoToneMapMethod::OFF;
  request.processing.colorMap.toneMapParameter = 1.0;
  request.desiredOutput.encoding = OutputEncoding::PQ_BT2020;
  request.desiredOutput.mode = VideoOutputMode::HDR_PQ;
  request.desiredOutput.renderTarget.peakLuminanceNits = 600.0F;
  request.desiredOutput.renderTarget.minimumLuminanceNits = 0.005F;
  request.desiredOutput.renderTarget.luminanceSource = HdrOutputLuminanceSource::ACTIVE_DISPLAY;
  return request;
}

std::vector<uint8_t> Hdr10PlusPayload(uint8_t applicationVersion = 0)
{
  AVDynamicHDRPlus metadata{};
  metadata.application_version = applicationVersion;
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
  auto result = provider.Create(
      Backend(), {Context(), 32, 18, LibplaceboRenderTargetFormat::FLOAT_RGBA_16});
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

LibplaceboTargetFrameBuildResult BuildDirectTarget(
    LibplaceboRenderTargetResource& target,
    const DirectVideoExecutionAuthorization& authorization)
{
  auto borrow = target.Borrow();
  EXPECT_TRUE(borrow.has_value());
  return CLibplaceboTargetFrameBuilder{}.BuildDirect(std::move(*borrow), authorization);
}

DirectVideoExecutionAuthorization DirectAuthorization(const VideoColorRenderRequest& request)
{
  DirectVideoExecutionAuthorization authorization;
  authorization.identity = request.identity;
  authorization.handle = request.handle;
  authorization.source = request.source;
  authorization.processing = request.processing;
  authorization.processing.path = ProcessingPath::DIRECT;
  authorization.desiredOutput = request.desiredOutput;
  authorization.disposition = PolicyDisposition::SUPPORTED;
  authorization.execution = ColorExecutionDisposition::DIRECT;
  authorization.reason = PolicyReason::NONE;
  authorization.rendererGeneration = request.rendererGeneration;
  authorization.rendererExecutionGeneration = request.rendererExecutionGeneration;
  authorization.displayGeneration = request.displayGeneration;
  authorization.settingsGeneration = request.settingsGeneration;
  authorization.scanMode = request.scanMode;
  authorization.visibleCrop = request.visibleCrop;
  authorization.outputEnvironment = request.outputEnvironment;
  return authorization;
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

TEST_F(LibplaceboStaticColorExecutionTest, SdrTargetUsesExplicitBt709ReferenceWhiteMetadata)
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
  EXPECT_EQ(frame.color.hdr.max_luma, PL_COLOR_SDR_WHITE);
  EXPECT_EQ(frame.color.hdr.min_luma, PL_COLOR_SDR_WHITE / PL_COLOR_SDR_CONTRAST);
  EXPECT_EQ(frame.acquire, nullptr);
  EXPECT_EQ(frame.release, nullptr);
  EXPECT_EQ(frame.crop.x1, 32.0F);
  EXPECT_EQ(frame.crop.y1, 18.0F);
}

TEST_F(LibplaceboStaticColorExecutionTest, SdrLinearCompositionUsesBt709Linear)
{
  auto request = Request();
  request.desiredOutput.renderTarget.mode =
      VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT;
  request.outputEnvironment = LinearEnvironment();
  auto target = Target();
  ASSERT_NE(target, nullptr);
  const auto result = BuildTarget(*target, request);
  ASSERT_TRUE(result.IsSuccess());
  EXPECT_EQ(result.prepared->Frame().color.primaries, PL_COLOR_PRIM_BT_709);
  EXPECT_EQ(result.prepared->Frame().color.transfer, PL_COLOR_TRC_LINEAR);
  EXPECT_EQ(result.prepared->Frame().color.hdr.max_luma, PL_COLOR_SDR_WHITE);
  EXPECT_EQ(result.prepared->Frame().color.hdr.min_luma,
            PL_COLOR_SDR_WHITE / PL_COLOR_SDR_CONTRAST);
  EXPECT_EQ(request.outputEnvironment->guiReferenceWhiteNits, 146.0F);
  EXPECT_EQ(request.outputEnvironment->guiReferenceWhiteProvenance,
            GuiReferenceWhiteProvenance::USER_POLICY);
}

TEST_F(LibplaceboStaticColorExecutionTest, DirectSdrLinearCompositionUsesBt709Linear)
{
  auto request = SourceRequest(VideoSourceClassification::SDR, AVCOL_TRC_BT709);
  request.source.encoding = {AVCOL_PRI_BT709, AVCOL_TRC_BT709, AVCOL_SPC_BT709,
                             VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};
  request.desiredOutput.renderTarget.mode =
      VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT;
  request.outputEnvironment = LinearEnvironment();
  const auto authorization = DirectAuthorization(request);
  ASSERT_TRUE(authorization.IsGenerationQualified());

  auto target = Target();
  ASSERT_NE(target, nullptr);
  const auto result = BuildDirectTarget(*target, authorization);
  ASSERT_TRUE(result.IsSuccess());
  EXPECT_EQ(result.prepared->Frame().color.primaries, PL_COLOR_PRIM_BT_709);
  EXPECT_EQ(result.prepared->Frame().color.transfer, PL_COLOR_TRC_LINEAR);
}

TEST_F(LibplaceboStaticColorExecutionTest,
       DirectAndQualifiedBuildersAgreeOnLinearSdrTargetSemantics)
{
  auto request = SourceRequest(VideoSourceClassification::SDR, AVCOL_TRC_BT709);
  request.source.encoding = {AVCOL_PRI_BT709, AVCOL_TRC_BT709, AVCOL_SPC_BT709,
                             VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};
  request.desiredOutput.renderTarget.mode =
      VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT;
  request.outputEnvironment = LinearEnvironment();
  const auto authorization = DirectAuthorization(request);

  auto qualifiedTarget = Target();
  auto directTarget = Target();
  ASSERT_NE(qualifiedTarget, nullptr);
  ASSERT_NE(directTarget, nullptr);
  const auto qualified = BuildTarget(*qualifiedTarget, request);
  const auto direct = BuildDirectTarget(*directTarget, authorization);
  ASSERT_TRUE(qualified.IsSuccess());
  ASSERT_TRUE(direct.IsSuccess());

  const auto& qualifiedFrame = qualified.prepared->Frame();
  const auto& directFrame = direct.prepared->Frame();
  EXPECT_EQ(directFrame.repr.sys, qualifiedFrame.repr.sys);
  EXPECT_EQ(directFrame.repr.levels, qualifiedFrame.repr.levels);
  EXPECT_EQ(directFrame.repr.alpha, qualifiedFrame.repr.alpha);
  EXPECT_EQ(directFrame.repr.bits.sample_depth, qualifiedFrame.repr.bits.sample_depth);
  EXPECT_EQ(directFrame.repr.bits.color_depth, qualifiedFrame.repr.bits.color_depth);
  EXPECT_EQ(directFrame.color.primaries, qualifiedFrame.color.primaries);
  EXPECT_EQ(directFrame.color.transfer, qualifiedFrame.color.transfer);
  EXPECT_EQ(directFrame.color.hdr.max_luma, PL_COLOR_SDR_WHITE);
  EXPECT_EQ(directFrame.color.hdr.min_luma,
            PL_COLOR_SDR_WHITE / PL_COLOR_SDR_CONTRAST);
  EXPECT_EQ(directFrame.color.hdr.min_luma, qualifiedFrame.color.hdr.min_luma);
  EXPECT_EQ(directFrame.color.hdr.max_luma, qualifiedFrame.color.hdr.max_luma);
}

TEST_F(LibplaceboStaticColorExecutionTest, DirectSdrLegacyOutputRetainsBt1886Transfer)
{
  auto request = SourceRequest(VideoSourceClassification::SDR, AVCOL_TRC_BT709);
  request.source.encoding = {AVCOL_PRI_BT709, AVCOL_TRC_BT709, AVCOL_SPC_BT709,
                             VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};
  const auto authorization = DirectAuthorization(request);
  auto target = Target();
  ASSERT_NE(target, nullptr);
  const auto result = BuildDirectTarget(*target, authorization);
  ASSERT_TRUE(result.IsSuccess());
  EXPECT_EQ(result.prepared->Frame().color.transfer, PL_COLOR_TRC_BT_1886);
}

TEST_F(LibplaceboStaticColorExecutionTest, HdrLinearCompositionUsesBt2020LinearWithHeadroom)
{
  auto request = Request();
  request.desiredOutput.encoding = OutputEncoding::PQ_BT2020;
  request.desiredOutput.mode = VideoOutputMode::HDR_PQ;
  request.desiredOutput.renderTarget.mode =
      VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT;
  request.desiredOutput.renderTarget.minimumLuminanceNits = 0.005F;
  request.desiredOutput.renderTarget.peakLuminanceNits = 1000.0F;
  request.desiredOutput.renderTarget.luminanceSource = HdrOutputLuminanceSource::ACTIVE_DISPLAY;
  request.outputEnvironment = LinearEnvironment(151.0F);
  auto target = Target();
  ASSERT_NE(target, nullptr);
  const auto result = BuildTarget(*target, request);
  ASSERT_TRUE(result.IsSuccess());
  EXPECT_EQ(result.prepared->Frame().color.primaries, PL_COLOR_PRIM_BT_2020);
  EXPECT_EQ(result.prepared->Frame().color.transfer, PL_COLOR_TRC_LINEAR);
  EXPECT_EQ(result.prepared->Frame().color.hdr.min_luma, 0.005F);
  EXPECT_EQ(result.prepared->Frame().color.hdr.max_luma, 1000.0F);
  EXPECT_EQ(request.outputEnvironment->guiReferenceWhiteNits, 151.0F);
}

TEST_F(LibplaceboStaticColorExecutionTest, LinearCompositionRequiresCurrentQualifiedEnvironment)
{
  auto request = Request();
  request.desiredOutput.renderTarget.mode =
      VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT;
  auto target = Target();
  ASSERT_NE(target, nullptr);
  EXPECT_EQ(BuildTarget(*target, request).status,
            LibplaceboTargetFrameBuildStatus::INVALID_TARGET_LUMINANCE);
  request.outputEnvironment = LinearEnvironment();
  request.outputEnvironment->displayGeneration = 99;
  EXPECT_EQ(BuildTarget(*target, request).status,
            LibplaceboTargetFrameBuildStatus::INVALID_TARGET_LUMINANCE);
}

TEST_F(LibplaceboStaticColorExecutionTest, Bt601SourceFamiliesMapExactlyToLibplacebo)
{
  pl_frame frame{};

  auto ntsc = SourceRequest(VideoSourceClassification::SDR, AVCOL_TRC_SMPTE170M);
  ntsc.source.encoding = {AVCOL_PRI_SMPTE170M, AVCOL_TRC_SMPTE170M, AVCOL_SPC_SMPTE170M,
                          VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};
  ASSERT_EQ(PopulateLibplaceboSourceFrameDescription(ntsc, ImportedSourceLayout(), frame),
            LibplaceboSourceFrameDescriptionStatus::SUCCESS);
  EXPECT_EQ(frame.repr.sys, PL_COLOR_SYSTEM_BT_601);
  EXPECT_EQ(frame.color.primaries, PL_COLOR_PRIM_BT_601_525);
  EXPECT_EQ(frame.color.transfer, PL_COLOR_TRC_BT_1886);

  frame = {};
  auto pal = SourceRequest(VideoSourceClassification::SDR, AVCOL_TRC_SMPTE170M);
  pal.source.encoding = {AVCOL_PRI_BT470BG, AVCOL_TRC_SMPTE170M, AVCOL_SPC_BT470BG,
                         VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};
  ASSERT_EQ(PopulateLibplaceboSourceFrameDescription(pal, ImportedSourceLayout(), frame),
            LibplaceboSourceFrameDescriptionStatus::SUCCESS);
  EXPECT_EQ(frame.repr.sys, PL_COLOR_SYSTEM_BT_601);
  EXPECT_EQ(frame.color.primaries, PL_COLOR_PRIM_BT_601_625);
  EXPECT_EQ(frame.color.transfer, PL_COLOR_TRC_BT_1886);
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
  EXPECT_EQ(defaults.prepared->Params().deinterlace_params, nullptr);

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

  auto invalidReinhard = reinhard;
  invalidReinhard.processing.colorMap.toneMapParameter = 1.0;
  EXPECT_EQ(builder.Build(invalidReinhard).status,
            LibplaceboRenderParamsBuildStatus::INVALID_QUALIFIED_REQUEST);

  auto hable = reinhard;
  hable.processing.colorMap.toneMapMethod = VideoToneMapMethod::HABLE;
  hable.processing.colorMap.toneMapParameter = 1.0;
  auto hableParams = builder.Build(hable);
  ASSERT_TRUE(hableParams.IsSuccess());
  EXPECT_EQ(hableParams.prepared->Params().color_map_params->tone_mapping_function,
            &pl_tone_map_hable);
  hable.processing.colorMap.toneMapParameter = 0.75;
  EXPECT_EQ(builder.Build(hable).status,
            LibplaceboRenderParamsBuildStatus::INVALID_QUALIFIED_REQUEST);

  auto aces = reinhard;
  aces.processing.colorMap.toneMapMethod = VideoToneMapMethod::ACES;
  EXPECT_EQ(builder.Build(aces).status,
            LibplaceboRenderParamsBuildStatus::UNSUPPORTED_PROCESSING);

  auto spline = hable;
  spline.processing.colorMap.toneMapMethod = VideoToneMapMethod::SPLINE;
  spline.processing.colorMap.toneMapParameter = 1.0;
  auto splineParams = builder.Build(spline);
  ASSERT_TRUE(splineParams.IsSuccess());
  EXPECT_EQ(splineParams.prepared->Params().color_map_params->tone_mapping_function,
            &pl_tone_map_spline);

  auto bt2390 = spline;
  bt2390.processing.colorMap.toneMapMethod = VideoToneMapMethod::BT2390;
  auto bt2390Params = builder.Build(bt2390);
  ASSERT_TRUE(bt2390Params.IsSuccess());
  EXPECT_EQ(bt2390Params.prepared->Params().color_map_params->tone_mapping_function,
            &pl_tone_map_bt2390);
  bt2390.processing.colorMap.toneMapParameter = 0.5;
  EXPECT_NE(builder.Build(bt2390).status, LibplaceboRenderParamsBuildStatus::SUCCESS);
}

TEST_F(LibplaceboStaticColorExecutionTest, PeakDetectionExecutesOnTheHdr10ToSdrToneMap)
{
  auto request = Request();
  request.source.classification = VideoSourceClassification::HDR10;
  request.processing.toneMap = ToneMapMode::HDR_TO_SDR;
  request.processing.colorMap.mode = VideoColorMapMode::EXPLICIT_TONE_MAP;
  request.processing.colorMap.toneMapMethod = VideoToneMapMethod::SPLINE;
  request.processing.colorMap.toneMapParameter = 1.0;
  request.processing.colorMap.peakDetection = VideoPeakDetectionMode::ENABLED;
  ASSERT_TRUE(IsVideoColorPeakDetectionQualified(request));

  CLibplaceboRenderParamsBuilder builder;
  auto prepared = builder.Build(request);
  ASSERT_TRUE(prepared.IsSuccess());
  EXPECT_NE(prepared.prepared->Params().peak_detect_params, nullptr);

  // Peak detection never rides along a tone map that is not HDR10-to-SDR.
  auto noToneMap = request;
  noToneMap.processing.toneMap = ToneMapMode::NONE;
  noToneMap.processing.colorMap.mode = VideoColorMapMode::LIBPLACEBO_DEFAULTS;
  noToneMap.processing.colorMap.toneMapMethod = VideoToneMapMethod::OFF;
  EXPECT_FALSE(IsVideoColorPeakDetectionQualified(noToneMap));
  auto sdrSource = request;
  sdrSource.source.classification = VideoSourceClassification::SDR;
  EXPECT_FALSE(IsVideoColorPeakDetectionQualified(sdrSource));
}

TEST_F(LibplaceboStaticColorExecutionTest, DebandIsGrainFreeAndKeepsTheSamplerFamilyQualified)
{
  CLibplaceboRenderParamsBuilder builder;
  auto plain = builder.Build(Request());
  ASSERT_TRUE(plain.IsSuccess());
  EXPECT_EQ(plain.prepared->Params().deband_params, nullptr) << "OFF builds no debanding";

  for (const auto preset :
       {VideoDebandPreset::LOW, VideoDebandPreset::MEDIUM, VideoDebandPreset::HIGH})
  {
    auto request = Request();
    request.processing.reconstruction.deband = preset;
    auto prepared = builder.Build(request);
    ASSERT_TRUE(prepared.IsSuccess());
    const auto* const deband = prepared.prepared->Params().deband_params;
    ASSERT_NE(deband, nullptr);
    EXPECT_EQ(deband->grain, 0.0F);
    EXPECT_GT(deband->iterations, 0);
    EXPECT_EQ(builder.DiagnoseOneToOneSamplerFamily(prepared.prepared->Params()).failure,
              builder.DiagnoseOneToOneSamplerFamily(plain.prepared->Params()).failure)
        << "grain-free debanding leaves the one-to-one envelope qualification unchanged";

    // Grain would add noise outside the source envelope; it stays unqualified.
    pl_deband_params grainy = *deband;
    grainy.grain = 6.0F;
    pl_render_params withGrain = prepared.prepared->Params();
    withGrain.deband_params = &grainy;
    EXPECT_EQ(builder.DiagnoseOneToOneSamplerFamily(withGrain).failure,
              LibplaceboSamplerFamilyFailure::DEBANDING_ENABLED);
  }
}

TEST_F(LibplaceboStaticColorExecutionTest,
       SdrToPqUsesExactReferenceWhiteScaleInLinearOutputHook)
{
  auto request = SdrToPqRequest();
  ASSERT_TRUE(request.source.IsStructurallyValid());
  ASSERT_TRUE(IsSdrToPqReferenceWhiteProcessingQualified(request));
  ASSERT_TRUE(IsS081StaticProcessingAdmitted(request));

  CLibplaceboRenderParamsBuilder builder;
  auto prepared = builder.Build(request);
  ASSERT_TRUE(prepared.IsSuccess());
  ASSERT_EQ(prepared.prepared->Params().num_hooks, 1U);
  ASSERT_NE(prepared.prepared->Params().hooks, nullptr);
  EXPECT_EQ(prepared.prepared->Params().hooks[0]->stages, PL_HOOK_OUTPUT);
  EXPECT_FALSE(prepared.prepared->Hdr10ContainmentEnabled());
  EXPECT_FALSE(prepared.prepared->SdrToPqReferenceWhiteApplied());
  EXPECT_TRUE(builder.QualifyOneToOneSamplerFamily(prepared.prepared->Params()).IsValid());

  auto missingIntent = request;
  missingIntent.outputProcessingIntent.reset();
  EXPECT_FALSE(IsS081StaticProcessingAdmitted(missingIntent));
  EXPECT_EQ(builder.Build(missingIntent).status,
            LibplaceboRenderParamsBuildStatus::INVALID_QUALIFIED_REQUEST);

  auto hdr10MapOnSdr = request;
  hdr10MapOnSdr.processing.colorMap.mode = VideoColorMapMode::DISPLAY_PEAK_ADAPTATION;
  hdr10MapOnSdr.outputProcessingIntent.reset();
  EXPECT_FALSE(IsSdrToPqReferenceWhiteProcessingQualified(hdr10MapOnSdr));
  EXPECT_FALSE(IsS081StaticProcessingAdmitted(hdr10MapOnSdr));
}

TEST_F(LibplaceboStaticColorExecutionTest, DefaultSamplerFamilyGainComesFromGeneratedFilterWeights)
{
  CLibplaceboRenderParamsBuilder builder;
  auto defaults = builder.Build(Request());
  ASSERT_TRUE(defaults.IsSuccess());

  const auto& params = defaults.prepared->Params();
  ASSERT_NE(params.upscaler, nullptr);
  ASSERT_NE(params.downscaler, nullptr);
  EXPECT_STREQ(params.upscaler->name, pl_filter_lanczos.name);
  EXPECT_STREQ(params.downscaler->name, pl_filter_hermite.name);
  EXPECT_EQ(params.plane_upscaler, nullptr);
  EXPECT_EQ(params.plane_downscaler, nullptr);
  EXPECT_EQ(params.sigmoid_params, pl_render_default_params.sigmoid_params);
  EXPECT_EQ(params.deband_params, nullptr);
  EXPECT_EQ(params.num_hooks, 0);
  EXPECT_EQ(params.hooks, nullptr);
  EXPECT_EQ(params.color_adjustment, pl_render_default_params.color_adjustment);

  const auto gain = builder.QualifyOneToOneSamplerFamily(params);
  ASSERT_TRUE(gain.IsValid());
  EXPECT_NE(gain.qualificationIdentity, 0U);
  EXPECT_NEAR(gain.maximumGain, 2.3822980278039929, 1e-5);

  auto unsupported = defaults.prepared->Params();
  unsupported.upscaler = &pl_filter_bicubic;
  EXPECT_FALSE(builder.QualifyOneToOneSamplerFamily(unsupported).IsValid());
  auto customSigmoid = pl_sigmoid_default_params;
  customSigmoid.slope = 7.0F;
  unsupported = defaults.prepared->Params();
  unsupported.sigmoid_params = &customSigmoid;
  EXPECT_FALSE(builder.QualifyOneToOneSamplerFamily(unsupported).IsValid());
}

TEST_F(LibplaceboStaticColorExecutionTest, PictureAdjustmentExecutesAsLibplaceboColorAdjustment)
{
  CLibplaceboRenderParamsBuilder builder;
  const auto neutral = builder.Build(Request());
  ASSERT_TRUE(neutral.IsSuccess());
  EXPECT_EQ(neutral.prepared->Params().color_adjustment, &pl_color_adjustment_neutral);

  auto request = Request();
  request.processing.pictureAdjustment = {0.1F, 1.2F};
  auto built = builder.Build(request);
  ASSERT_TRUE(built.IsSuccess());
  // The adjustment is owned by the prepared params and survives moving them.
  const auto prepared = std::move(*built.prepared);
  const auto* const adjustment = prepared.Params().color_adjustment;
  ASSERT_NE(adjustment, nullptr);
  ASSERT_NE(adjustment, &pl_color_adjustment_neutral);
  EXPECT_FLOAT_EQ(adjustment->brightness, 0.1F);
  EXPECT_FLOAT_EQ(adjustment->contrast, 1.2F);
  EXPECT_FLOAT_EQ(adjustment->saturation, 1.0F);
  EXPECT_FLOAT_EQ(adjustment->gamma, 1.0F);
  EXPECT_FLOAT_EQ(adjustment->hue, 0.0F);
  EXPECT_FLOAT_EQ(adjustment->temperature, 0.0F);
  // A colour transform, not sample reconstruction: the sampler family still qualifies.
  EXPECT_TRUE(builder.QualifyOneToOneSamplerFamily(prepared.Params()).IsValid());

  auto outOfRange = Request();
  outOfRange.processing.pictureAdjustment = {0.6F, 1.0F};
  EXPECT_EQ(builder.Build(outOfRange).status,
            LibplaceboRenderParamsBuildStatus::INVALID_QUALIFIED_REQUEST);
}

TEST_F(LibplaceboStaticColorExecutionTest, ScalerPresetsExecuteAndQualifyFromGeneratedWeights)
{
  CLibplaceboRenderParamsBuilder builder;
  const auto defaults = builder.Build(Request());
  ASSERT_TRUE(defaults.IsSuccess());
  const auto defaultGain = builder.QualifyOneToOneSamplerFamily(defaults.prepared->Params());
  ASSERT_TRUE(defaultGain.IsValid());

  struct Expected
  {
    VideoScalerPreset preset;
    const pl_filter_config* filter;
  };
  for (const auto& expected :
       {Expected{VideoScalerPreset::LANCZOS, &pl_filter_lanczos},
        Expected{VideoScalerPreset::BILINEAR, &pl_filter_bilinear},
        Expected{VideoScalerPreset::MITCHELL, &pl_filter_mitchell},
        Expected{VideoScalerPreset::CATMULL_ROM, &pl_filter_catmull_rom},
        Expected{VideoScalerPreset::SPLINE36, &pl_filter_spline36}})
  {
    SCOPED_TRACE(expected.filter->name);
    auto request = Request();
    request.processing.reconstruction.scaler = expected.preset;
    const auto built = builder.Build(request);
    ASSERT_TRUE(built.IsSuccess());
    const auto& params = built.prepared->Params();
    ASSERT_NE(params.upscaler, nullptr);
    EXPECT_TRUE(pl_filter_config_eq(params.upscaler, expected.filter));
    ASSERT_NE(params.downscaler, nullptr);
    EXPECT_STREQ(params.downscaler->name, pl_filter_hermite.name)
        << "downscaling stays the qualified hermite filter for every preset";
    EXPECT_EQ(params.plane_upscaler, nullptr) << "chroma follows the main upscaler";

    const auto gain = builder.QualifyOneToOneSamplerFamily(params);
    ASSERT_TRUE(gain.IsValid());
    EXPECT_GE(gain.maximumGain, 1.0);
    if (expected.preset == VideoScalerPreset::LANCZOS)
    {
      EXPECT_DOUBLE_EQ(gain.maximumGain, defaultGain.maximumGain);
      EXPECT_EQ(gain.qualificationIdentity, defaultGain.qualificationIdentity);
    }
    else
      EXPECT_NE(gain.qualificationIdentity, defaultGain.qualificationIdentity);
    if (expected.preset == VideoScalerPreset::BILINEAR)
    {
      EXPECT_NEAR(gain.maximumGain, 1.0, 1e-5) << "a convex kernel cannot widen the signal";
    }
  }

  // A chroma filter different from the main upscaler is not a qualified family.
  auto mixed = defaults.prepared->Params();
  mixed.plane_upscaler = &pl_filter_mitchell;
  const auto mixedDiagnosis = builder.DiagnoseOneToOneSamplerFamily(mixed);
  EXPECT_FALSE(mixedDiagnosis.IsValid());
  EXPECT_EQ(mixedDiagnosis.failure, LibplaceboSamplerFamilyFailure::PLANE_UPSCALER_CONFIGURATION);

  // A filter outside the preset table stays unqualified.
  auto polar = defaults.prepared->Params();
  polar.upscaler = &pl_filter_ewa_lanczossharp;
  EXPECT_EQ(builder.DiagnoseOneToOneSamplerFamily(polar).failure,
            LibplaceboSamplerFamilyFailure::UPSCALER_CONFIGURATION);

  // An out-of-range preset is an invalid request, never a silent default.
  auto invalid = Request();
  invalid.processing.reconstruction.scaler = static_cast<VideoScalerPreset>(99);
  EXPECT_EQ(builder.Build(invalid).status,
            LibplaceboRenderParamsBuildStatus::INVALID_QUALIFIED_REQUEST);
}

TEST_F(LibplaceboStaticColorExecutionTest, BobFieldPassAttestsLineAverageReconstruction)
{
  CLibplaceboRenderParamsBuilder builder;
  auto frame = builder.Build(Request());
  ASSERT_TRUE(frame.IsSuccess());
  const auto whole = builder.QualifyOneToOneSamplerFamily(frame.prepared->Params());
  ASSERT_TRUE(whole.IsValid());
  EXPECT_EQ(whole.fieldOperation, VideoReconstructionFieldOperation::NONE);

  auto field = builder.Build(Request(), {RendererFieldSelection::TOP, RendererFieldPass::FIELD0});
  ASSERT_TRUE(field.IsSuccess());
  ASSERT_NE(field.prepared->Params().deinterlace_params, nullptr);
  EXPECT_EQ(field.prepared->Params().deinterlace_params->algo, PL_DEINTERLACE_BOB);
  const auto bob = builder.QualifyOneToOneSamplerFamily(field.prepared->Params());
  ASSERT_TRUE(bob.IsValid());
  EXPECT_EQ(bob.fieldOperation, VideoReconstructionFieldOperation::BOB_LINE_AVERAGE);
  EXPECT_DOUBLE_EQ(bob.maximumGain, whole.maximumGain);
  EXPECT_NE(bob.qualificationIdentity, whole.qualificationIdentity);

  // Any other field algorithm has no qualified envelope contract.
  for (const auto algo : {PL_DEINTERLACE_WEAVE, PL_DEINTERLACE_YADIF, PL_DEINTERLACE_BWDIF})
  {
    pl_deinterlace_params other = pl_deinterlace_default_params;
    other.algo = algo;
    auto params = field.prepared->Params();
    params.deinterlace_params = &other;
    const auto diagnosis = builder.DiagnoseOneToOneSamplerFamily(params);
    EXPECT_FALSE(diagnosis.IsValid());
    EXPECT_EQ(diagnosis.failure, LibplaceboSamplerFamilyFailure::DEINTERLACE_ENABLED);
  }
}

TEST_F(LibplaceboStaticColorExecutionTest,
       Hdr10ContainmentHookIsRouteScopedAndMoveStable)
{
  auto hdr10 = SourceRequest(VideoSourceClassification::HDR10, AVCOL_TRC_SMPTE2084);
  const VideoSourceColorEncoding hdr10Encoding{AVCOL_PRI_BT2020, AVCOL_TRC_SMPTE2084,
                                                AVCOL_SPC_BT2020_NCL,
                                                VideoColorRange::LIMITED,
                                                AVCHROMA_LOC_LEFT};
  hdr10.source = BuildUnknownVideoSourceColorState(
      16, 8, 16, 8, AV_PIX_FMT_YUV420P10LE, hdr10Encoding);
  hdr10.source.classification = VideoSourceClassification::HDR10;
  hdr10.desiredOutput.encoding = OutputEncoding::PQ_BT2020;
  hdr10.desiredOutput.mode = VideoOutputMode::HDR_PQ;
  hdr10.desiredOutput.renderTarget.mode =
      VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT;
  hdr10.desiredOutput.renderTarget.peakLuminanceNits = 600.0F;
  hdr10.desiredOutput.renderTarget.luminanceSource = HdrOutputLuminanceSource::ACTIVE_DISPLAY;
  hdr10.processing.colorMap.mode = VideoColorMapMode::DISPLAY_PEAK_ADAPTATION;
  hdr10.processing.colorMap.toneMapMethod = VideoToneMapMethod::OFF;
  hdr10.processing.colorMap.toneMapParameter = 1.0;

  CLibplaceboRenderParamsBuilder builder;
  auto ordinary = builder.Build(hdr10, {RendererFieldSelection::FULL, RendererFieldPass::FRAME});
  ASSERT_TRUE(ordinary.IsSuccess());
  EXPECT_EQ(ordinary.prepared->Params().num_hooks, 0);
  EXPECT_FALSE(ordinary.prepared->Hdr10ContainmentEvidence().IsValid());

  auto contained = builder.Build(hdr10,
                                 {RendererFieldSelection::FULL, RendererFieldPass::FRAME}, true);
  ASSERT_TRUE(contained.IsSuccess());
  ASSERT_EQ(contained.prepared->Params().num_hooks, 1);
  ASSERT_NE(contained.prepared->Params().hooks, nullptr);
  const pl_hook* const hook = contained.prepared->Params().hooks[0];
  ASSERT_NE(hook, nullptr);
  EXPECT_EQ(hook->stages,
            static_cast<pl_hook_stage>(PL_HOOK_RGB | PL_HOOK_OUTPUT));
  EXPECT_EQ(hook->input, PL_HOOK_SIG_COLOR);
  EXPECT_NE(hook->signature, 0U);
  EXPECT_EQ(builder.FindHdr10ContainmentHook(ordinary.prepared->Params()), nullptr);
  EXPECT_EQ(builder.FindHdr10ContainmentHook(contained.prepared->Params()), hook);

  // Lookup is independent of array position, not of complete sampler-family proof.
  pl_hook unrelated = *hook;
  unrelated.signature ^= UINT64_C(1);
  const pl_hook* hooks[] = {&unrelated, hook};
  auto multiple = contained.prepared->Params();
  multiple.hooks = hooks;
  multiple.num_hooks = 2;
  EXPECT_EQ(builder.FindHdr10ContainmentHook(multiple), hook);
  EXPECT_EQ(builder.DiagnoseOneToOneSamplerFamily(multiple).failure,
            LibplaceboSamplerFamilyFailure::HOOKS_ENABLED);
  std::swap(hooks[0], hooks[1]);
  EXPECT_EQ(builder.FindHdr10ContainmentHook(multiple), hook);
  hooks[1] = hook;
  EXPECT_EQ(builder.FindHdr10ContainmentHook(multiple), nullptr);
  EXPECT_EQ(builder.DiagnoseOneToOneSamplerFamily(multiple).failure,
            LibplaceboSamplerFamilyFailure::HOOKS_ENABLED);
  hooks[1] = nullptr;
  EXPECT_EQ(builder.FindHdr10ContainmentHook(multiple), nullptr);
  auto impostor = *hook;
  impostor.hook = nullptr;
  hooks[0] = &impostor;
  hooks[1] = &unrelated;
  EXPECT_EQ(builder.FindHdr10ContainmentHook(multiple), nullptr);
  hooks[0] = hook;
  hooks[1] = &impostor;
  EXPECT_EQ(builder.FindHdr10ContainmentHook(multiple), nullptr);
  multiple.hooks = nullptr;
  EXPECT_EQ(builder.FindHdr10ContainmentHook(multiple), nullptr);
  multiple.hooks = hooks;
  multiple.num_hooks = 0;
  EXPECT_EQ(builder.FindHdr10ContainmentHook(multiple), nullptr);
  multiple.num_hooks = -1;
  EXPECT_EQ(builder.FindHdr10ContainmentHook(multiple), nullptr);
  ASSERT_NE(hook->reset, nullptr);
  ASSERT_NE(hook->hook, nullptr);
  EXPECT_FALSE(contained.prepared->Hdr10ContainmentEvidence().IsValid());
  ASSERT_TRUE(contained.prepared->BindHdr10ContainmentExecution({hdr10.identity, 19, 29}));

  pl_shader_params shaderParameters{};
  shaderParameters.glsl.version = 450;
  pl_shader shader = pl_shader_alloc(nullptr, &shaderParameters);
  ASSERT_NE(shader, nullptr);
  hook->reset(hook->priv);
  pl_hook_params hookParameters{};
  hookParameters.sh = shader;
  hookParameters.stage = PL_HOOK_RGB;
  // The RGB stage can arrive with no fixed shader size. Use the current
  // stage extent, not the destination rectangle, to preserve its dimensions.
  hookParameters.rect = {0.25F, 0.5F, 16.25F, 8.5F};
  hookParameters.dst_rect = {0, 0, 32, 16};
  int rgbWidth{}, rgbHeight{};
  EXPECT_FALSE(pl_shader_output_size(shader, &rgbWidth, &rgbHeight));
  const auto rgbResult = hook->hook(hook->priv, &hookParameters);
  EXPECT_FALSE(rgbResult.failed);
  EXPECT_EQ(rgbResult.output, PL_HOOK_SIG_COLOR);
  EXPECT_TRUE(pl_shader_output_size(shader, &rgbWidth, &rgbHeight));
  EXPECT_EQ(rgbWidth, 16);
  EXPECT_EQ(rgbHeight, 8);
  EXPECT_FALSE(contained.prepared->Hdr10ContainmentEvidence().IsValid());
  hookParameters.stage = PL_HOOK_OUTPUT;
  hookParameters.rect = {0.0F, 0.0F, 16.0F, 8.0F};
  const auto outputResult = hook->hook(hook->priv, &hookParameters);
  EXPECT_FALSE(outputResult.failed);
  const auto containmentEvidence = contained.prepared->Hdr10ContainmentEvidence();
  ASSERT_TRUE(containmentEvidence.IsValid());
  EXPECT_EQ(containmentEvidence.execution.presentation.sequence, hdr10.identity.sequence);
  EXPECT_EQ(containmentEvidence.execution.targetGeneration, 19U);
  EXPECT_EQ(containmentEvidence.execution.operationGeneration, 29U);

  hook->reset(hook->priv);
  hookParameters.stage = PL_HOOK_RGB;
  EXPECT_FALSE(hook->hook(hook->priv, &hookParameters).failed);
  EXPECT_FALSE(contained.prepared->Hdr10ContainmentEvidence().IsValid());
  hookParameters.sh = nullptr;
  hookParameters.stage = PL_HOOK_OUTPUT;
  EXPECT_TRUE(hook->hook(hook->priv, &hookParameters).failed);
  EXPECT_FALSE(contained.prepared->Hdr10ContainmentEvidence().IsValid());

  const auto* const shaderResult = pl_shader_finalize(shader);
  ASSERT_NE(shaderResult, nullptr);
  const std::string_view shaderSource{shaderResult->glsl};
  const auto preTransferClamp =
      shaderSource.find("color.rgb = clamp(color.rgb, vec3(0.0), vec3(1.0));");
  const auto linearTargetClamp =
      shaderSource.find("color.rgb = clamp(color.rgb, vec3(0.0), vec3(10000.0 / 203.0));");
  ASSERT_NE(preTransferClamp, std::string_view::npos);
  ASSERT_NE(linearTargetClamp, std::string_view::npos);
  EXPECT_LT(preTransferClamp, linearTargetClamp);

  pl_shader_free(&shader);
  EXPECT_TRUE(builder.DiagnoseOneToOneSamplerFamily(contained.prepared->Params()).IsValid());

  auto moved = std::move(*contained.prepared);
  ASSERT_EQ(moved.Params().num_hooks, 1);
  ASSERT_NE(moved.Params().hooks, nullptr);
  EXPECT_EQ(moved.Params().hooks[0], hook);
  EXPECT_EQ(builder.FindHdr10ContainmentHook(moved.Params()), hook);

  auto sdr = Request();
  const auto rejected = builder.Build(
      sdr, {RendererFieldSelection::FULL, RendererFieldPass::FRAME}, true);
  EXPECT_EQ(rejected.status, LibplaceboRenderParamsBuildStatus::INVALID_QUALIFIED_REQUEST);
  EXPECT_FALSE(rejected.prepared.has_value());
}

TEST_F(LibplaceboStaticColorExecutionTest,
       PqOutputDomainHookRejectsWrongStageAndTargetTransfer)
{
  auto request = DolbyVisionRequest(VideoSourceClassification::DOLBY_VISION_PROFILE_8_1,
                                    DolbyVisionReshapeMode::OPTIONAL_APPLY);
  request.desiredOutput.renderTarget.mode =
      VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT;
  request.desiredOutput.outputSignal.decision = OutputStaticMetadataDecision::OMIT;
  request.outputEnvironment = LinearEnvironment();

  CLibplaceboRenderParamsBuilder builder;
  auto built = builder.Build(request, {RendererFieldSelection::FULL, RendererFieldPass::FRAME});
  ASSERT_TRUE(built.IsSuccess());
  ASSERT_TRUE(built.prepared->OutputDomainContainmentEnabled());
  const auto& params = built.prepared->Params();
  ASSERT_EQ(params.num_hooks, 1);
  ASSERT_NE(params.hooks, nullptr);
  const pl_hook* const hook = params.hooks[0];
  ASSERT_NE(hook, nullptr);
  ASSERT_EQ(hook->stages, PL_HOOK_OUTPUT);
  ASSERT_TRUE(built.prepared->BindOutputDomainContainmentExecution(
      {request.identity, 19, 29}));

  pl_shader_params shaderParameters{};
  shaderParameters.glsl.version = 450;
  pl_shader shader = pl_shader_alloc(nullptr, &shaderParameters);
  ASSERT_NE(shader, nullptr);
  hook->reset(hook->priv);

  pl_hook_params hookParameters{};
  hookParameters.sh = shader;
  hookParameters.repr.sys = PL_COLOR_SYSTEM_RGB;
  hookParameters.color.primaries = PL_COLOR_PRIM_BT_2020;
  hookParameters.color.transfer = PL_COLOR_TRC_LINEAR;
  hookParameters.components = 3;
  hookParameters.stage = PL_HOOK_RGB;
  EXPECT_TRUE(hook->hook(hook->priv, &hookParameters).failed);
  EXPECT_FALSE(built.prepared->OutputDomainContainmentEvidence().IsOutputDomainQualified());

  hookParameters.stage = PL_HOOK_OUTPUT;
  hookParameters.color.transfer = PL_COLOR_TRC_PQ;
  EXPECT_TRUE(hook->hook(hook->priv, &hookParameters).failed);
  EXPECT_FALSE(built.prepared->OutputDomainContainmentEvidence().IsOutputDomainQualified());

  hookParameters.color.transfer = PL_COLOR_TRC_LINEAR;
  hookParameters.color.primaries = PL_COLOR_PRIM_BT_709;
  EXPECT_TRUE(hook->hook(hook->priv, &hookParameters).failed);
  EXPECT_FALSE(built.prepared->OutputDomainContainmentEvidence().IsOutputDomainQualified());

  pl_shader_free(&shader);
}

TEST_F(LibplaceboStaticColorExecutionTest, LinearCompositionValidatesRequestAndPreservesDefault)
{
  auto request = SdrToPqRequest();
  pl_fmt_t format{};
  format.type = PL_FMT_FLOAT;
  format.num_components = 4;
  format.caps = static_cast<pl_fmt_caps>(PL_FMT_CAP_RENDERABLE | PL_FMT_CAP_SAMPLEABLE);
  std::fill(std::begin(format.component_depth), std::end(format.component_depth), 16);
  const std::array<int, 4> rgbaSampleOrder{0, 1, 2, 3};
  std::copy(rgbaSampleOrder.begin(), rgbaSampleOrder.end(), std::begin(format.sample_order));
  pl_tex_t gui{};
  gui.params.w = 16;
  gui.params.h = 8;
  gui.params.format = &format;
  gui.params.sampleable = true;
  gui.sampler_type = PL_SAMPLER_NORMAL;
  pl_tex_t target = gui;
  target.params.renderable = true;
  const LibplaceboLinearCompositionRequest composition{
      Gpu(), &gui, &target, LibplaceboRenderTargetFormat::FLOAT_RGBA_16,
      {GuiColorModel::RGB, GuiColorPrimaries::BT709, GuiColorTransfer::LINEAR,
       GuiColorDomainQualification::QUALIFIED},
      GuiCompositeAlphaSemantics::Canonical(), LibplaceboGuiRowOrder::MATCH_DESTINATION,
      PL_COLOR_TRC_LINEAR};
  const RendererFieldRealizationIdentity field{RendererFieldSelection::FULL,
                                                RendererFieldPass::FRAME};
  CLibplaceboRenderParamsBuilder builder;
  auto ordinary = builder.Build(request, field);
  ASSERT_TRUE(ordinary.IsSuccess());
  ASSERT_EQ(ordinary.prepared->Params().num_hooks, 1);
  EXPECT_EQ(ordinary.prepared->LinearCompositionHookStatus(),
            LibplaceboCompositionHookStatus::NOT_REQUESTED);
  auto built = builder.BuildWithLinearComposition(request, field, false, composition);
  ASSERT_TRUE(built.IsSuccess());
  EXPECT_EQ(built.prepared->Params().num_hooks, 2);
  EXPECT_EQ(built.prepared->LinearCompositionHookStatus(),
            LibplaceboCompositionHookStatus::NOT_INVOKED);
  EXPECT_EQ(builder.DiagnoseOneToOneSamplerFamily(built.prepared->Params()).failure,
            LibplaceboSamplerFamilyFailure::HOOKS_ENABLED);
  const auto reject = [&](const auto& video, const auto& input)
  {
    const auto result = builder.BuildWithLinearComposition(video, field, false, input);
    EXPECT_FALSE(result.IsSuccess());
    EXPECT_FALSE(result.prepared.has_value());
  };
  auto invalid = composition;
  invalid.guiTexture = &target;
  reject(request, invalid);
  invalid = composition;
  invalid.guiAlpha = {};
  reject(request, invalid);
  invalid = composition;
  invalid.guiDomain.primaries = GuiColorPrimaries::BT2020;
  reject(request, invalid);
  invalid = composition;
  invalid.rowOrder = LibplaceboGuiRowOrder::UNKNOWN;
  reject(request, invalid);
  invalid = composition;
  invalid.destinationTransfer = PL_COLOR_TRC_UNKNOWN;
  reject(request, invalid);
  invalid.destinationTransfer = PL_COLOR_TRC_BT_1886;
  reject(request, invalid);
  invalid = composition;
  invalid.gpu = nullptr;
  reject(request, invalid);
  target.params.w = 15;
  reject(request, composition);
  target.params.w = 16;
  format.component_depth[3] = 10;
  reject(request, composition);
  format.component_depth[3] = 16;
  auto video = request;
  video.outputEnvironment.reset();
  reject(video, composition);
  video = request;
  ++video.outputEnvironment->displayGeneration;
  reject(video, composition);
  video = request;
  video.outputEnvironment->guiReferenceWhiteNits = std::numeric_limits<float>::infinity();
  reject(video, composition);
  video = request;
  video.outputEnvironment->guiReferenceWhiteNits = 200.0F;
  reject(video, composition); // disagrees with the existing processing intent
  video = request;
  video.desiredOutput.renderTarget.mode =
      VideoRenderTargetColorState::TargetMode::LEGACY_ENCODED_OUTPUT;
  reject(video, composition);

  invalid = composition;
  invalid.targetFormat = LibplaceboRenderTargetFormat::UNORM_A2B10G10R10;
  reject(request, invalid); // descriptor cannot claim packed 10-bit storage for the FP16 texture

  const auto originalCaps = format.caps;
  format.caps = static_cast<pl_fmt_caps>(PL_FMT_CAP_SAMPLEABLE);
  reject(request, composition);
  format.caps = static_cast<pl_fmt_caps>(PL_FMT_CAP_RENDERABLE);
  reject(request, composition);
  format.caps = originalCaps;
  target.params.sampleable = false;
  reject(request, composition);
  target.params.sampleable = true;
  target.params.renderable = false;
  reject(request, composition);
  target.params.renderable = true;
  format.opaque = true;
  reject(request, composition);
  format.opaque = false;
}

TEST_F(LibplaceboStaticColorExecutionTest, DestinationFormatsAreQualifiedByTheirOutputEncoding)
{
  const std::array cases{
      std::tuple{LibplaceboRenderTargetFormat::FLOAT_RGBA_16, true, true},
      std::tuple{LibplaceboRenderTargetFormat::UNORM_RGBA_16, true, true},
      std::tuple{LibplaceboRenderTargetFormat::UNORM_A2B10G10R10, false, true},
      std::tuple{LibplaceboRenderTargetFormat::UNORM_RGBA_8, true, false},
      std::tuple{LibplaceboRenderTargetFormat::UNORM_BGRA_8, true, false},
      std::tuple{LibplaceboRenderTargetFormat::NONE, false, false},
  };
  for (const auto& [format, sdr, pq] : cases)
  {
    EXPECT_EQ(IsLibplaceboRenderTargetFormatSupportedForOutput(format,
                                                               OutputEncoding::SDR_BT709),
              sdr);
    EXPECT_EQ(IsLibplaceboRenderTargetFormatSupportedForOutput(format,
                                                               OutputEncoding::PQ_BT2020),
              pq);
    EXPECT_FALSE(IsLibplaceboRenderTargetFormatSupportedForOutput(format,
                                                                  OutputEncoding::HLG_BT2020));
    EXPECT_FALSE(IsLibplaceboRenderTargetFormatSupportedForOutput(
        format, OutputEncoding::NATIVE_DOLBY_VISION));
  }

  pl_fmt_t format{};
  pl_tex_t texture{};
  texture.params.format = &format;
  texture.params.renderable = true;
  texture.params.sampleable = true;
  format.num_components = 4;
  format.num_planes = 0;
  format.caps = static_cast<pl_fmt_caps>(PL_FMT_CAP_RENDERABLE | PL_FMT_CAP_SAMPLEABLE);
  format.type = PL_FMT_UNORM;
  std::fill(std::begin(format.component_depth), std::end(format.component_depth), 8);
  const std::array<int, 4> rgbaOrder{0, 1, 2, 3};
  std::copy(rgbaOrder.begin(), rgbaOrder.end(), std::begin(format.sample_order));
  EXPECT_TRUE(IsLibplaceboRenderTargetTextureCompatible(
      LibplaceboRenderTargetFormat::UNORM_RGBA_8, &texture));
  EXPECT_FALSE(IsLibplaceboRenderTargetTextureCompatible(
      LibplaceboRenderTargetFormat::UNORM_BGRA_8, &texture));
  EXPECT_FALSE(IsLibplaceboRenderTargetTextureCompatible(
      LibplaceboRenderTargetFormat::FLOAT_RGBA_16, &texture));
  EXPECT_FALSE(IsLibplaceboRenderTargetTextureCompatible(
      LibplaceboRenderTargetFormat::UNORM_A2B10G10R10, &texture));
  const auto compatibleCaps = format.caps;
  format.caps = static_cast<pl_fmt_caps>(PL_FMT_CAP_SAMPLEABLE);
  EXPECT_FALSE(IsLibplaceboRenderTargetTextureCompatible(
      LibplaceboRenderTargetFormat::UNORM_RGBA_8, &texture));
  format.caps = static_cast<pl_fmt_caps>(PL_FMT_CAP_RENDERABLE);
  EXPECT_FALSE(IsLibplaceboRenderTargetTextureCompatible(
      LibplaceboRenderTargetFormat::UNORM_RGBA_8, &texture));
  format.caps = compatibleCaps;
  texture.params.sampleable = false;
  EXPECT_FALSE(IsLibplaceboRenderTargetTextureCompatible(
      LibplaceboRenderTargetFormat::UNORM_RGBA_8, &texture));
  texture.params.sampleable = true;
  texture.params.renderable = false;
  EXPECT_FALSE(IsLibplaceboRenderTargetTextureCompatible(
      LibplaceboRenderTargetFormat::UNORM_RGBA_8, &texture));
  texture.params.renderable = true;
  format.opaque = true;
  EXPECT_FALSE(IsLibplaceboRenderTargetTextureCompatible(
      LibplaceboRenderTargetFormat::UNORM_RGBA_8, &texture));
  format.opaque = false;
  const std::array<int, 4> bgraOrder{2, 1, 0, 3};
  std::copy(bgraOrder.begin(), bgraOrder.end(), std::begin(format.sample_order));
  EXPECT_TRUE(IsLibplaceboRenderTargetTextureCompatible(
      LibplaceboRenderTargetFormat::UNORM_BGRA_8, &texture));
  EXPECT_FALSE(IsLibplaceboRenderTargetTextureCompatible(
      LibplaceboRenderTargetFormat::UNORM_RGBA_8, &texture));
  texture.params.renderable = false;
  EXPECT_FALSE(IsLibplaceboRenderTargetTextureCompatible(
      LibplaceboRenderTargetFormat::UNORM_RGBA_8, &texture));
}

TEST_F(LibplaceboStaticColorExecutionTest,
       LinearCompositionBuildsAndEncodesEveryQualifiedDestinationFormat)
{
  struct Destination
  {
    LibplaceboRenderTargetFormat targetFormat;
    pl_fmt_type type;
    std::array<int, 4> depth;
    std::array<int, 4> sampleOrder;
    OutputEncoding encoding;
    pl_color_transfer transfer;
  };
  const std::array destinations{
      Destination{LibplaceboRenderTargetFormat::FLOAT_RGBA_16, PL_FMT_FLOAT,
                  {16, 16, 16, 16}, {0, 1, 2, 3}, OutputEncoding::PQ_BT2020,
                  PL_COLOR_TRC_LINEAR},
      Destination{LibplaceboRenderTargetFormat::FLOAT_RGBA_16, PL_FMT_FLOAT,
                  {16, 16, 16, 16}, {0, 1, 2, 3}, OutputEncoding::PQ_BT2020, PL_COLOR_TRC_PQ},
      Destination{LibplaceboRenderTargetFormat::UNORM_RGBA_16, PL_FMT_UNORM,
                  {16, 16, 16, 16}, {0, 1, 2, 3}, OutputEncoding::PQ_BT2020, PL_COLOR_TRC_PQ},
      Destination{LibplaceboRenderTargetFormat::UNORM_A2B10G10R10, PL_FMT_UNORM,
                  {10, 10, 10, 2}, {0, 1, 2, 3}, OutputEncoding::PQ_BT2020, PL_COLOR_TRC_PQ},
      Destination{LibplaceboRenderTargetFormat::UNORM_RGBA_8, PL_FMT_UNORM,
                  {8, 8, 8, 8}, {0, 1, 2, 3}, OutputEncoding::SDR_BT709, PL_COLOR_TRC_BT_1886},
      Destination{LibplaceboRenderTargetFormat::UNORM_BGRA_8, PL_FMT_UNORM,
                  {8, 8, 8, 8}, {2, 1, 0, 3}, OutputEncoding::SDR_BT709, PL_COLOR_TRC_BT_1886},
  };

  struct Resources
  {
    pl_gpu gpu{pl_gpu_dummy_create(nullptr, nullptr)};
    pl_tex gui{};
    ~Resources()
    {
      if (gui)
        pl_tex_destroy(gpu, &gui);
      if (gpu)
        pl_gpu_dummy_destroy(&gpu);
    }
  } resources;
  ASSERT_NE(resources.gpu, nullptr);
  const pl_fmt guiFormat = pl_find_fmt(
      resources.gpu, PL_FMT_FLOAT, 4, 16, 16,
      static_cast<pl_fmt_caps>(PL_FMT_CAP_SAMPLEABLE | PL_FMT_CAP_RENDERABLE));
  ASSERT_NE(guiFormat, nullptr);
  pl_tex_params guiParameters{};
  guiParameters.w = 16;
  guiParameters.h = 8;
  guiParameters.format = guiFormat;
  guiParameters.sampleable = true;
  guiParameters.renderable = true;
  resources.gui = pl_tex_create(resources.gpu, &guiParameters);
  ASSERT_NE(resources.gui, nullptr);

  for (const auto& destination : destinations)
  {
    SCOPED_TRACE(static_cast<int>(destination.targetFormat));
    pl_fmt_t targetFormat{};
    targetFormat.type = destination.type;
    targetFormat.num_components = 4;
    targetFormat.num_planes = 0;
    targetFormat.caps = static_cast<pl_fmt_caps>(PL_FMT_CAP_RENDERABLE |
                                                 PL_FMT_CAP_SAMPLEABLE);
    std::copy(destination.depth.begin(), destination.depth.end(),
              std::begin(targetFormat.component_depth));
    std::copy(destination.sampleOrder.begin(), destination.sampleOrder.end(),
              std::begin(targetFormat.sample_order));
    pl_tex_t target{};
    target.params.w = 16;
    target.params.h = 8;
    target.params.format = &targetFormat;
    target.params.renderable = true;
    target.params.sampleable = true;

    auto request = SdrToPqRequest();
    if (destination.encoding == OutputEncoding::SDR_BT709)
    {
      request.desiredOutput.encoding = OutputEncoding::SDR_BT709;
      request.desiredOutput.mode = VideoOutputMode::SDR;
      request.desiredOutput.renderTarget.peakLuminanceNits.reset();
      request.desiredOutput.renderTarget.minimumLuminanceNits.reset();
      request.desiredOutput.renderTarget.luminanceSource = HdrOutputLuminanceSource::NONE;
      request.processing.colorMap.mode = VideoColorMapMode::LIBPLACEBO_DEFAULTS;
      request.processing.toneMap = ToneMapMode::NONE;
      request.processing.dynamicMetadata = DynamicMetadataMode::NONE;
      request.outputProcessingIntent.reset();
    }
    const LibplaceboLinearCompositionRequest composition{
        resources.gpu, resources.gui, &target, destination.targetFormat,
        {GuiColorModel::RGB, GuiColorPrimaries::BT709, GuiColorTransfer::LINEAR,
         GuiColorDomainQualification::QUALIFIED},
        GuiCompositeAlphaSemantics::Canonical(), LibplaceboGuiRowOrder::MATCH_DESTINATION,
        destination.transfer};
    auto built = CLibplaceboRenderParamsBuilder{}.BuildWithLinearComposition(
        request, {RendererFieldSelection::FULL, RendererFieldPass::FRAME}, false, composition);
    ASSERT_TRUE(built.IsSuccess());
    ASSERT_TRUE(built.prepared);
    if (destination.type == PL_FMT_UNORM)
    {
      auto invalid = composition;
      invalid.destinationTransfer = PL_COLOR_TRC_LINEAR;
      EXPECT_FALSE(CLibplaceboRenderParamsBuilder{}.BuildWithLinearComposition(
          request, {RendererFieldSelection::FULL, RendererFieldPass::FRAME}, false, invalid)
                       .IsSuccess());
    }
    const auto& params = built.prepared->Params();
    ASSERT_GT(params.num_hooks, 0);
    const auto* const compositionHook = params.hooks[params.num_hooks - 1];
    ASSERT_NE(compositionHook, nullptr);

    pl_shader_params shaderParameters{};
    shaderParameters.gpu = resources.gpu;
    pl_shader shader = pl_shader_alloc(nullptr, &shaderParameters);
    ASSERT_NE(shader, nullptr);
    compositionHook->reset(compositionHook->priv);
    pl_hook_params hookParameters{};
    hookParameters.gpu = resources.gpu;
    hookParameters.sh = shader;
    hookParameters.stage = PL_HOOK_OUTPUT;
    hookParameters.repr = pl_color_repr_rgb;
    hookParameters.color.primaries = destination.encoding == OutputEncoding::PQ_BT2020
                                          ? PL_COLOR_PRIM_BT_2020
                                          : PL_COLOR_PRIM_BT_709;
    hookParameters.color.transfer = PL_COLOR_TRC_LINEAR;
    hookParameters.components = 3;
    hookParameters.rect = {0, 0, 16, 8};
    hookParameters.dst_rect = {0, 0, 16, 8};
    if (params.num_hooks > 1)
    {
      const auto* const processingHook = params.hooks[0];
      ASSERT_NE(processingHook, nullptr);
      processingHook->reset(processingHook->priv);
      ASSERT_FALSE(processingHook->hook(processingHook->priv, &hookParameters).failed);
    }
    const auto result = compositionHook->hook(compositionHook->priv, &hookParameters);
    EXPECT_FALSE(result.failed);
    EXPECT_EQ(result.color.primaries, destination.encoding == OutputEncoding::PQ_BT2020
                                          ? PL_COLOR_PRIM_BT_2020
                                          : PL_COLOR_PRIM_BT_709);
    EXPECT_EQ(result.color.transfer, destination.transfer);
    EXPECT_EQ(built.prepared->LinearCompositionHookStatus(),
              LibplaceboCompositionHookStatus::APPLIED);
    const auto* const shaderResult = pl_shader_finalize(shader);
    ASSERT_NE(shaderResult, nullptr);
    const std::string_view glsl{shaderResult->glsl};
    const auto blend = glsl.find(destination.encoding == OutputEncoding::PQ_BT2020
                                     ? "color.rgb = mapped + color.rgb * (1.0 - gui.a)"
                                     : "color.rgb = gui.rgb + color.rgb * (1.0 - gui.a)");
    const auto encode = glsl.find("// pl_shader_delinearize");
    ASSERT_NE(blend, std::string_view::npos);
    if (destination.transfer == PL_COLOR_TRC_LINEAR)
      EXPECT_EQ(encode, std::string_view::npos);
    else
    {
      ASSERT_NE(encode, std::string_view::npos);
      EXPECT_GT(encode, blend);
    }
    pl_shader_free(&shader);
  }
}

TEST_F(LibplaceboStaticColorExecutionTest, LinearCompositionEncodesSdrAfterBt709Blend)
{
  struct Resources
  {
    pl_gpu gpu{pl_gpu_dummy_create(nullptr, nullptr)};
    pl_tex gui{};
    pl_tex target{};
    pl_shader shader{};
    ~Resources()
    {
      if (shader)
        pl_shader_free(&shader);
      if (gui)
        pl_tex_destroy(gpu, &gui);
      if (target)
        pl_tex_destroy(gpu, &target);
      if (gpu)
        pl_gpu_dummy_destroy(&gpu);
    }
  } resources;
  ASSERT_NE(resources.gpu, nullptr);
  const pl_fmt format = pl_find_fmt(resources.gpu, PL_FMT_FLOAT, 4, 16, 16,
                                    static_cast<pl_fmt_caps>(PL_FMT_CAP_SAMPLEABLE |
                                                             PL_FMT_CAP_RENDERABLE));
  ASSERT_NE(format, nullptr);
  pl_tex_params textureParameters{};
  textureParameters.w = 16;
  textureParameters.h = 8;
  textureParameters.format = format;
  textureParameters.sampleable = true;
  textureParameters.renderable = true;
  resources.gui = pl_tex_create(resources.gpu, &textureParameters);
  resources.target = pl_tex_create(resources.gpu, &textureParameters);
  ASSERT_NE(resources.gui, nullptr);
  ASSERT_NE(resources.target, nullptr);

  auto request = SdrToPqRequest();
  request.desiredOutput.encoding = OutputEncoding::SDR_BT709;
  request.desiredOutput.mode = VideoOutputMode::SDR;
  request.desiredOutput.renderTarget.peakLuminanceNits.reset();
  request.desiredOutput.renderTarget.minimumLuminanceNits.reset();
  request.desiredOutput.renderTarget.luminanceSource = HdrOutputLuminanceSource::NONE;
  request.processing.colorMap.mode = VideoColorMapMode::LIBPLACEBO_DEFAULTS;
  request.processing.toneMap = ToneMapMode::NONE;
  request.processing.dynamicMetadata = DynamicMetadataMode::NONE;
  request.outputProcessingIntent.reset();

  const LibplaceboLinearCompositionRequest composition{
      resources.gpu, resources.gui, resources.target,
      LibplaceboRenderTargetFormat::FLOAT_RGBA_16,
      {GuiColorModel::RGB, GuiColorPrimaries::BT709, GuiColorTransfer::LINEAR,
       GuiColorDomainQualification::QUALIFIED},
      GuiCompositeAlphaSemantics::Canonical(), LibplaceboGuiRowOrder::MATCH_DESTINATION,
      PL_COLOR_TRC_BT_1886};
  auto built = CLibplaceboRenderParamsBuilder{}.BuildWithLinearComposition(
      request, {RendererFieldSelection::FULL, RendererFieldPass::FRAME}, false, composition);
  ASSERT_TRUE(built.IsSuccess());
  ASSERT_EQ(built.prepared->Params().num_hooks, 1);
  const auto* const hook = built.prepared->Params().hooks[0];
  ASSERT_NE(hook, nullptr);

  pl_shader_params shaderParameters{};
  shaderParameters.gpu = resources.gpu;
  resources.shader = pl_shader_alloc(nullptr, &shaderParameters);
  ASSERT_NE(resources.shader, nullptr);
  pl_hook_params hookParameters{};
  hookParameters.gpu = resources.gpu;
  hookParameters.sh = resources.shader;
  hookParameters.stage = PL_HOOK_OUTPUT;
  hookParameters.repr = pl_color_repr_rgb;
  hookParameters.color.primaries = PL_COLOR_PRIM_BT_709;
  hookParameters.color.transfer = PL_COLOR_TRC_LINEAR;
  hookParameters.components = 3;
  hookParameters.rect = {0, 0, 16, 8};
  hookParameters.dst_rect = {0, 0, 16, 8};
  hook->reset(hook->priv);
  const auto result = hook->hook(hook->priv, &hookParameters);
  ASSERT_FALSE(result.failed);
  EXPECT_EQ(result.color.primaries, PL_COLOR_PRIM_BT_709);
  EXPECT_EQ(result.color.transfer, PL_COLOR_TRC_BT_1886);
  EXPECT_FLOAT_EQ(result.color.hdr.max_luma, PL_COLOR_SDR_WHITE);
  EXPECT_EQ(built.prepared->LinearCompositionHookStatus(),
            LibplaceboCompositionHookStatus::APPLIED);
  const auto* const shaderResult = pl_shader_finalize(resources.shader);
  ASSERT_NE(shaderResult, nullptr);
  const std::string_view glsl{shaderResult->glsl};
  const auto blend = glsl.find("color.rgb = gui.rgb + color.rgb * (1.0 - gui.a)");
  ASSERT_NE(blend, std::string_view::npos);
  EXPECT_NE(glsl.find("pow("), std::string_view::npos)
      << "BT.1886 delinearization must follow the linear BT.709 blend";
  EXPECT_EQ(glsl.find("0.6274040"), std::string_view::npos)
      << "SDR BT.709 must not use the PQ path's BT.709-to-BT.2020 transform";
}

TEST_F(LibplaceboStaticColorExecutionTest, LinearCompositionHookOrderingLifetimeAndEvidence)
{
  // The dummy backend constructs actual libplacebo shader descriptors and GLSL,
  // not a physical render. The separate physical G3 probes cover GPU execution.
  struct Resources
  {
    pl_gpu gpu{pl_gpu_dummy_create(nullptr, nullptr)};
    pl_tex gui{};
    pl_tex target{};
    pl_shader shader{};
    ~Resources()
    {
      if (shader)
        pl_shader_free(&shader);
      if (gui)
        pl_tex_destroy(gpu, &gui);
      if (target)
        pl_tex_destroy(gpu, &target);
      if (gpu)
        pl_gpu_dummy_destroy(&gpu);
    }
  } resources;
  ASSERT_NE(resources.gpu, nullptr);
  const pl_fmt format = pl_find_fmt(resources.gpu, PL_FMT_FLOAT, 4, 16, 16,
                                   static_cast<pl_fmt_caps>(PL_FMT_CAP_SAMPLEABLE |
                                                            PL_FMT_CAP_RENDERABLE));
  ASSERT_NE(format, nullptr);
  pl_tex_params textureParameters{};
  textureParameters.w = 16;
  textureParameters.h = 8;
  textureParameters.format = format;
  textureParameters.sampleable = true;
  textureParameters.renderable = true;
  resources.gui = pl_tex_create(resources.gpu, &textureParameters);
  resources.target = pl_tex_create(resources.gpu, &textureParameters);
  ASSERT_NE(resources.gui, nullptr);
  ASSERT_NE(resources.target, nullptr);
  const LibplaceboLinearCompositionRequest composition{
      resources.gpu, resources.gui, resources.target,
      LibplaceboRenderTargetFormat::FLOAT_RGBA_16,
      {GuiColorModel::RGB, GuiColorPrimaries::BT709, GuiColorTransfer::LINEAR,
       GuiColorDomainQualification::QUALIFIED},
      GuiCompositeAlphaSemantics::Canonical(), LibplaceboGuiRowOrder::REVERSE_DESTINATION,
      PL_COLOR_TRC_PQ};
  const auto request = SdrToPqRequest();
  CLibplaceboRenderParamsBuilder builder;
  auto built = builder.BuildWithLinearComposition(
      request, {RendererFieldSelection::FULL, RendererFieldPass::FRAME}, false, composition);
  ASSERT_TRUE(built.IsSuccess());
  ASSERT_EQ(built.prepared->Params().num_hooks, 2);
  const auto* const videoHook = built.prepared->Params().hooks[0];
  const auto* const guiHook = built.prepared->Params().hooks[1];
  ASSERT_NE(videoHook, nullptr);
  ASSERT_NE(guiHook, nullptr);
  EXPECT_NE(videoHook->signature, guiHook->signature);
  EXPECT_EQ(videoHook->stages, PL_HOOK_OUTPUT);
  EXPECT_EQ(guiHook->stages, PL_HOOK_OUTPUT);
  auto moved = std::move(*built.prepared);
  EXPECT_EQ(moved.Params().hooks[0], videoHook);
  EXPECT_EQ(moved.Params().hooks[1], guiHook);
  EXPECT_EQ(moved.LinearCompositionHookStatus(), LibplaceboCompositionHookStatus::NOT_INVOKED);

  pl_shader_params shaderParameters{};
  shaderParameters.gpu = resources.gpu;
  resources.shader = pl_shader_alloc(nullptr, &shaderParameters);
  ASSERT_NE(resources.shader, nullptr);
  pl_hook_params hookParameters{};
  hookParameters.gpu = resources.gpu;
  hookParameters.sh = resources.shader;
  hookParameters.stage = PL_HOOK_OUTPUT;
  hookParameters.repr = pl_color_repr_rgb;
  hookParameters.color.primaries = PL_COLOR_PRIM_BT_2020;
  hookParameters.color.transfer = PL_COLOR_TRC_LINEAR;
  hookParameters.components = 3;
  hookParameters.rect = {0, 0, 16, 8};
  hookParameters.dst_rect = {0, 0, 16, 8};
  videoHook->reset(videoHook->priv);
  guiHook->reset(guiHook->priv);
  EXPECT_TRUE(guiHook->hook(guiHook->priv, &hookParameters).failed); // wrong order
  EXPECT_EQ(moved.LinearCompositionHookStatus(), LibplaceboCompositionHookStatus::FAILED);
  int outputWidth{}, outputHeight{};
  EXPECT_FALSE(pl_shader_output_size(resources.shader, &outputWidth, &outputHeight));
  EXPECT_FALSE(videoHook->hook(videoHook->priv, &hookParameters).failed);
  EXPECT_TRUE(pl_shader_output_size(resources.shader, &outputWidth, &outputHeight));
  EXPECT_EQ(outputWidth, 16);
  EXPECT_EQ(outputHeight, 8);
  EXPECT_TRUE(moved.SdrToPqReferenceWhiteApplied());
  EXPECT_TRUE(guiHook->hook(guiHook->priv, &hookParameters).failed); // sticky until reset
  guiHook->reset(guiHook->priv);
  EXPECT_EQ(moved.LinearCompositionHookStatus(), LibplaceboCompositionHookStatus::NOT_INVOKED);
  auto invalid = hookParameters;
  invalid.color.transfer = PL_COLOR_TRC_PQ;
  EXPECT_TRUE(guiHook->hook(guiHook->priv, &invalid).failed);
  guiHook->reset(guiHook->priv);
  invalid = hookParameters;
  invalid.dst_rect.x0 = 1;
  EXPECT_TRUE(guiHook->hook(guiHook->priv, &invalid).failed);
  guiHook->reset(guiHook->priv);
  invalid = hookParameters;
  invalid.components = 4;
  EXPECT_TRUE(guiHook->hook(guiHook->priv, &invalid).failed);
  guiHook->reset(guiHook->priv);
  const auto compositionResult = guiHook->hook(guiHook->priv, &hookParameters);
  ASSERT_FALSE(compositionResult.failed);
  EXPECT_EQ(compositionResult.color.transfer, PL_COLOR_TRC_PQ);
  EXPECT_EQ(moved.LinearCompositionHookStatus(), LibplaceboCompositionHookStatus::APPLIED);
  const auto* const shaderResult = pl_shader_finalize(resources.shader);
  ASSERT_NE(shaderResult, nullptr);
  const std::string_view glsl{shaderResult->glsl};
  const auto referenceWhite = glsl.find("color.rgb = clamp(color.rgb *");
  const auto compositionPosition = glsl.find("color.rgb = mapped + color.rgb * (1.0 - gui.a)");
  const auto pqEncodingPosition = glsl.find("// pl_shader_delinearize");
  ASSERT_NE(referenceWhite, std::string_view::npos);
  ASSERT_NE(compositionPosition, std::string_view::npos);
  ASSERT_NE(pqEncodingPosition, std::string_view::npos);
  EXPECT_LT(referenceWhite, compositionPosition);
  EXPECT_GT(pqEncodingPosition, compositionPosition)
      << "PQ delinearization must follow linear composition";
  EXPECT_EQ(glsl.find("packHalf2x16"), std::string_view::npos);
  ASSERT_EQ(shaderResult->num_descriptors, 1);
  EXPECT_EQ(shaderResult->descriptors[0].binding.object, resources.gui);
  ASSERT_EQ(shaderResult->num_vertex_attribs, 1);
  const auto& coordinates = shaderResult->vertex_attribs[0];
  EXPECT_FLOAT_EQ(static_cast<const float*>(coordinates.data[0])[1], 1.0F);
  EXPECT_FLOAT_EQ(static_cast<const float*>(coordinates.data[2])[1], 0.0F);
  ASSERT_EQ(shaderResult->num_variables, 1);
  EXPECT_FLOAT_EQ(*static_cast<const float*>(shaderResult->variables[0].data), 146.0F / 203.0F);
  EXPECT_TRUE(guiHook->hook(guiHook->priv, &hookParameters).failed); // duplicate
  EXPECT_EQ(moved.LinearCompositionHookStatus(), LibplaceboCompositionHookStatus::FAILED);
}

TEST_F(LibplaceboStaticColorExecutionTest, Hdr10ContainmentBoundsActualLibplaceboPqLinearization)
{
  constexpr float maximumWorkingValue =
      static_cast<float>(HDR10_PQ_OUTPUT_MAX_NITS) / PL_COLOR_SDR_WHITE;
  const std::array<float, 8> reconstructedValues{-0.125F,   0.0F, 0.25F,    1.0F,
                                                 1.000001F, 1.5F, 1.99206F, 2.25F};

  for (const float reconstructed : reconstructedValues)
  {
    const float contained = std::clamp(reconstructed, static_cast<float>(HDR10_PQ_COMPONENT_MIN),
                                       static_cast<float>(HDR10_PQ_COMPONENT_MAX));
    ASSERT_GE(contained, 0.0F);
    ASSERT_LE(contained, 1.0F);
    EXPECT_FLOAT_EQ(contained, reconstructed < 0.0F   ? 0.0F
                               : reconstructed > 1.0F ? 1.0F
                                                      : reconstructed);

    float rgb[3]{contained, contained, contained};
    pl_color_linearize(&pl_color_space_hdr10, rgb);
    for (const float linear : rgb)
    {
      EXPECT_TRUE(std::isfinite(linear));
      EXPECT_GE(linear, 0.0F);
      EXPECT_LE(linear, maximumWorkingValue);
    }
  }

  float peak[3]{1.0F, 1.0F, 1.0F};
  pl_color_linearize(&pl_color_space_hdr10, peak);
  EXPECT_NEAR(peak[0], maximumWorkingValue, 1e-4F);
  EXPECT_NEAR(peak[1], maximumWorkingValue, 1e-4F);
  EXPECT_NEAR(peak[2], maximumWorkingValue, 1e-4F);
}

TEST_F(LibplaceboStaticColorExecutionTest,
       ExactBobParamsAreExplicitAndMoveStable)
{
  CLibplaceboRenderParamsBuilder builder;

  auto topField0 = builder.Build(
      Request(),
      {RendererFieldSelection::TOP, RendererFieldPass::FIELD0});

  ASSERT_TRUE(topField0.IsSuccess());
  ASSERT_TRUE(topField0.prepared.has_value());

  const pl_deinterlace_params* const beforeMove =
      topField0.prepared->Params().deinterlace_params;

  ASSERT_NE(beforeMove, nullptr);
  EXPECT_EQ(beforeMove->algo, PL_DEINTERLACE_BOB);

  // The prepared params object is move-only. Its internal pl_render_params
  // pointer must continue to refer to the same heap-backed Bob parameters.
  auto moved = std::move(*topField0.prepared);

  ASSERT_NE(moved.Params().deinterlace_params, nullptr);
  EXPECT_EQ(moved.Params().deinterlace_params, beforeMove);
  EXPECT_EQ(moved.Params().deinterlace_params->algo,
            PL_DEINTERLACE_BOB);

  auto bottomField1 = builder.Build(
      Request(),
      {RendererFieldSelection::BOTTOM, RendererFieldPass::FIELD1});

  ASSERT_TRUE(bottomField1.IsSuccess());
  ASSERT_NE(bottomField1.prepared->Params().deinterlace_params, nullptr);
  EXPECT_EQ(bottomField1.prepared->Params().deinterlace_params->algo,
            PL_DEINTERLACE_BOB);
}

TEST_F(LibplaceboStaticColorExecutionTest,
       UnorderedPhysicalFieldParamsFailClosed)
{
  CLibplaceboRenderParamsBuilder builder;

  for (const auto field :
       {RendererFieldSelection::TOP, RendererFieldSelection::BOTTOM})
  {
    const auto result = builder.Build(
        Request(),
        {field, RendererFieldPass::FRAME});

    EXPECT_EQ(result.status,
              LibplaceboRenderParamsBuildStatus::UNSUPPORTED_PROCESSING);
    EXPECT_FALSE(result.prepared.has_value());
  }

  const auto invalidFullField0 = builder.Build(
      Request(),
      {RendererFieldSelection::FULL, RendererFieldPass::FIELD0});

  EXPECT_EQ(invalidFullField0.status,
            LibplaceboRenderParamsBuildStatus::UNSUPPORTED_PROCESSING);
  EXPECT_FALSE(invalidFullField0.prepared.has_value());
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
       Hdr10ProcessingParametersAreSharedAcrossEncodedAndLinearPqTargets)
{
  auto encodedTargetRequest = SourceRequest(VideoSourceClassification::HDR10, AVCOL_TRC_SMPTE2084);
  encodedTargetRequest.desiredOutput.encoding = OutputEncoding::PQ_BT2020;
  encodedTargetRequest.desiredOutput.mode = VideoOutputMode::HDR_PQ;
  encodedTargetRequest.desiredOutput.renderTarget.minimumLuminanceNits = 0.005F;
  encodedTargetRequest.desiredOutput.renderTarget.peakLuminanceNits = 600.0F;
  encodedTargetRequest.desiredOutput.renderTarget.luminanceSource =
      HdrOutputLuminanceSource::ACTIVE_DISPLAY;
  encodedTargetRequest.processing.colorMap.mode = VideoColorMapMode::DISPLAY_PEAK_ADAPTATION;
  encodedTargetRequest.desiredOutput.renderTarget.mode =
      VideoRenderTargetColorState::TargetMode::LEGACY_ENCODED_OUTPUT;

  auto linearTargetRequest = encodedTargetRequest;
  linearTargetRequest.desiredOutput.renderTarget.mode =
      VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT;
  linearTargetRequest.outputEnvironment = LinearEnvironment();

  CLibplaceboRenderParamsBuilder paramsBuilder;
  auto encodedParams = paramsBuilder.Build(encodedTargetRequest);
  auto linearParams = paramsBuilder.Build(linearTargetRequest);
  ASSERT_TRUE(encodedParams.IsSuccess());
  ASSERT_TRUE(linearParams.IsSuccess());

  const auto& encoded = encodedParams.prepared->Params();
  const auto& linear = linearParams.prepared->Params();
  ASSERT_NE(encoded.color_map_params, nullptr);
  ASSERT_NE(linear.color_map_params, nullptr);
  EXPECT_EQ(encoded.color_map_params->tone_mapping_function,
            linear.color_map_params->tone_mapping_function);
  EXPECT_EQ(encoded.color_map_params->tone_mapping_function, &pl_tone_map_spline);
  EXPECT_EQ(encoded.peak_detect_params, linear.peak_detect_params);
  EXPECT_EQ(encoded.peak_detect_params, nullptr);
  EXPECT_EQ(encoded.upscaler, linear.upscaler);
  EXPECT_EQ(encoded.downscaler, linear.downscaler);

  auto encodedTarget = Target();
  auto linearTarget = Target();
  ASSERT_NE(encodedTarget, nullptr);
  ASSERT_NE(linearTarget, nullptr);
  auto encodedFrame = BuildTarget(*encodedTarget, encodedTargetRequest);
  auto linearFrame = BuildTarget(*linearTarget, linearTargetRequest);
  ASSERT_TRUE(encodedFrame.IsSuccess());
  ASSERT_TRUE(linearFrame.IsSuccess());

  const auto& encodedColor = encodedFrame.prepared->Frame().color;
  const auto& linearColor = linearFrame.prepared->Frame().color;
  EXPECT_EQ(encodedColor.primaries, PL_COLOR_PRIM_BT_2020);
  EXPECT_EQ(linearColor.primaries, encodedColor.primaries);
  EXPECT_EQ(encodedColor.transfer, PL_COLOR_TRC_PQ);
  EXPECT_EQ(linearColor.transfer, PL_COLOR_TRC_LINEAR);
  EXPECT_FLOAT_EQ(encodedColor.hdr.max_luma, 600.0F);
  EXPECT_FLOAT_EQ(linearColor.hdr.max_luma, encodedColor.hdr.max_luma);
  EXPECT_FLOAT_EQ(encodedColor.hdr.min_luma, linearColor.hdr.min_luma);

  auto invalidLinearTarget = linearTargetRequest;
  invalidLinearTarget.outputEnvironment.reset();
  EXPECT_EQ(paramsBuilder.Build(invalidLinearTarget).status,
            LibplaceboRenderParamsBuildStatus::SUCCESS);
  auto invalidTarget = Target();
  ASSERT_NE(invalidTarget, nullptr);
  EXPECT_EQ(BuildTarget(*invalidTarget, invalidLinearTarget).status,
            LibplaceboTargetFrameBuildStatus::INVALID_TARGET_LUMINANCE);
}

TEST_F(LibplaceboStaticColorExecutionTest,
       QualifiedHdr10PeakDetectionUsesMoveStableLibplaceboDefaults)
{
  auto request = SourceRequest(VideoSourceClassification::HDR10, AVCOL_TRC_SMPTE2084);
  request.desiredOutput.encoding = OutputEncoding::PQ_BT2020;
  request.desiredOutput.mode = VideoOutputMode::HDR_PQ;
  request.desiredOutput.renderTarget.peakLuminanceNits = 600.0F;
  request.desiredOutput.renderTarget.luminanceSource = HdrOutputLuminanceSource::ACTIVE_DISPLAY;
  request.processing.colorMap.mode = VideoColorMapMode::DISPLAY_PEAK_ADAPTATION;
  request.processing.colorMap.peakDetection = VideoPeakDetectionMode::ENABLED;

  auto result = CLibplaceboRenderParamsBuilder{}.Build(request);
  ASSERT_TRUE(result.IsSuccess());
  ASSERT_TRUE(result.prepared.has_value());
  const auto* const beforeMove = result.prepared->Params().peak_detect_params;
  ASSERT_NE(beforeMove, nullptr);
  EXPECT_FLOAT_EQ(beforeMove->smoothing_period, pl_peak_detect_default_params.smoothing_period);
  EXPECT_FLOAT_EQ(beforeMove->scene_threshold_low,
                  pl_peak_detect_default_params.scene_threshold_low);
  EXPECT_FLOAT_EQ(beforeMove->scene_threshold_high,
                  pl_peak_detect_default_params.scene_threshold_high);
  EXPECT_FLOAT_EQ(beforeMove->percentile, pl_peak_detect_default_params.percentile);
  EXPECT_FLOAT_EQ(beforeMove->black_cutoff, pl_peak_detect_default_params.black_cutoff);
  EXPECT_EQ(beforeMove->allow_delayed, pl_peak_detect_default_params.allow_delayed);

  auto moved = std::move(*result.prepared);
  EXPECT_EQ(moved.Params().peak_detect_params, beforeMove);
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
       Hdr10PlusProfileAAndBUseLibplacebo387NitsUnits)
{
  for (const uint8_t applicationVersion : {uint8_t{0}, uint8_t{1}})
  {
    auto request = SourceRequest(VideoSourceClassification::HDR10_PLUS, AVCOL_TRC_SMPTE2084);
    request.processing.dynamicMetadata = DynamicMetadataMode::PROCESS;
    request.source.dynamicMetadata.hdr10Plus = {
        DynamicMetadataStatus::VALID, DynamicMetadataRole::PRIMARY, true,
        Hdr10PlusPayload(applicationVersion)};

    pl_frame frame{};
    ASSERT_EQ(PopulateLibplaceboSourceFrameDescription(request, ImportedSourceLayout(), frame),
              LibplaceboSourceFrameDescriptionStatus::SUCCESS)
        << "application_version=" << static_cast<int>(applicationVersion);
    EXPECT_FLOAT_EQ(frame.color.hdr.scene_max[0], 1000.0F);
    EXPECT_FLOAT_EQ(frame.color.hdr.scene_max[1], 1000.0F);
    EXPECT_FLOAT_EQ(frame.color.hdr.scene_max[2], 1000.0F);
    EXPECT_FLOAT_EQ(frame.color.hdr.scene_avg, 500.0F);
  }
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

TEST_F(LibplaceboStaticColorExecutionTest,
       PolicyAuthorizedNoNlqDolbyVisionCopiesStableCallScopedDescriptionBacking)
{
  for (const auto [classification, reshapeMode] :
       {std::pair{VideoSourceClassification::DOLBY_VISION_PROFILE_5,
                  DolbyVisionReshapeMode::REQUIRED},
        std::pair{VideoSourceClassification::DOLBY_VISION_PROFILE_8_1,
                  DolbyVisionReshapeMode::OPTIONAL_APPLY},
        std::pair{VideoSourceClassification::DOLBY_VISION_PROFILE_8_4,
                  DolbyVisionReshapeMode::REQUIRED},
        std::pair{VideoSourceClassification::DOLBY_VISION_PROFILE_10,
                  DolbyVisionReshapeMode::REQUIRED},
        std::pair{VideoSourceClassification::DOLBY_VISION_UNSUPPORTED,
                  DolbyVisionReshapeMode::REQUIRED}})
  {
    auto request = DolbyVisionRequest(classification, reshapeMode);
    if (classification == VideoSourceClassification::DOLBY_VISION_UNSUPPORTED)
      request.source.dynamicMetadata.dolbyVisionRpu = {};
    ASSERT_TRUE(request.source.IsStructurallyValid());
    ASSERT_TRUE(IsS083DolbyVisionProcessingAdmitted(request));
    pl_frame frame{};
    LibplaceboFrameDescriptionBacking backing;
    ASSERT_EQ(PopulateLibplaceboSourceFrameDescription(request, ImportedSourceLayout(), frame),
              LibplaceboSourceFrameDescriptionStatus::SUCCESS);
    ASSERT_EQ(PopulateLibplaceboDolbyVisionDescription(request, backing, frame),
              LibplaceboSourceFrameDescriptionStatus::SUCCESS);
    ASSERT_TRUE(backing.dolbyVision.has_value());
    EXPECT_EQ(frame.repr.sys, PL_COLOR_SYSTEM_DOLBYVISION);
    EXPECT_EQ(frame.repr.dovi, &*backing.dolbyVision);
    EXPECT_EQ(frame.color.primaries, PL_COLOR_PRIM_BT_2020);
    EXPECT_EQ(frame.color.transfer, PL_COLOR_TRC_PQ);
    EXPECT_FLOAT_EQ(frame.repr.dovi->nonlinear_offset[0], 0.125F);
    EXPECT_FLOAT_EQ(frame.repr.dovi->comp[1].poly_coeffs[0][0], 1.01F);
    EXPECT_EQ(frame.repr.dovi->comp[2].method[1], 1);
    EXPECT_FLOAT_EQ(frame.repr.dovi->comp[2].mmr_coeffs[1][1][6], 1.4F);
    EXPECT_FLOAT_EQ(frame.color.hdr.max_pq_y, 0.758F);
    request.source.dynamicMetadata.dolbyVisionRpu.payload.clear();
    EXPECT_FLOAT_EQ(frame.repr.dovi->comp[1].poly_coeffs[0][0], 1.01F);
  }
}

#if PL_API_VER >= 387 && defined(PL_HAVE_DOVI)
TEST_F(LibplaceboStaticColorExecutionTest,
       Libplacebo387UsesCodeDepthPivotsAndFELInputMaximum)
{
  auto request = DolbyVisionRequest(VideoSourceClassification::DOLBY_VISION_PROFILE_7,
                                    DolbyVisionReshapeMode::REQUIRED);
  auto& reshape = request.source.dolbyVisionReshape;
  reshape.components[0].pivots = {0.0, 512.0 / 1023.0, 1.0};

  pl_frame frame{};
  LibplaceboFrameDescriptionBacking backing;
  ASSERT_EQ(PopulateLibplaceboSourceFrameDescription(request, ImportedSourceLayout(), frame),
            LibplaceboSourceFrameDescriptionStatus::SUCCESS);
  ASSERT_EQ(PopulateLibplaceboDolbyVisionDescription(request, backing, frame),
            LibplaceboSourceFrameDescriptionStatus::SUCCESS);
  ASSERT_TRUE(backing.dolbyVision.has_value());
  EXPECT_FLOAT_EQ(backing.dolbyVision->comp[0].pivots[0], 0.0F);
  EXPECT_FLOAT_EQ(backing.dolbyVision->comp[0].pivots[1], 512.0F / 1024.0F);
  EXPECT_FLOAT_EQ(backing.dolbyVision->comp[0].pivots[2], 1023.0F / 1024.0F);

  request.source.dolbyVision->enhancementLayerPresent = true;
  request.source.dolbyVision->residualRequirement = DolbyVisionResidualRequirement::REQUIRED;
  reshape.residualDisabled = false;
  reshape.hasNlq = true;
  reshape.horizontalPartitions = 1;
  reshape.verticalPartitions = 1;
  reshape.nlqPivots = {1, 2};
  reshape.coefficientLog2Denominator = 12;
  reshape.nlq[0] = {32, 2048, 128, 64};
  reshape.nlq[1].inputMaximum = 4096;
  reshape.nlq[2].inputMaximum = 4096;
  ASSERT_TRUE(IsS084DolbyVisionFelProcessingAdmitted(request));

  frame = {};
  backing = {};
  ASSERT_EQ(PopulateLibplaceboSourceFrameDescription(request, ImportedSourceLayout(), frame),
            LibplaceboSourceFrameDescriptionStatus::SUCCESS);
  ASSERT_EQ(PopulateLibplaceboDolbyVisionDescription(request, backing, frame),
            LibplaceboSourceFrameDescriptionStatus::SUCCESS);
  ASSERT_TRUE(backing.dolbyVision.has_value());
  ASSERT_TRUE(backing.dolbyVision->nlq_active);
  EXPECT_FLOAT_EQ(backing.dolbyVision->nlq[0].hdr_in_max, 0.5F);
  EXPECT_FLOAT_EQ(backing.dolbyVision->nlq[1].hdr_in_max, 1.0F);
  // 7.387 takes the offset in raw EL codes and the slope and threshold divided
  // only by the coefficient denominator, as pl_map_avdovi_metadata() does.
  EXPECT_FLOAT_EQ(backing.dolbyVision->nlq[0].offset, 32.0F);
  EXPECT_FLOAT_EQ(backing.dolbyVision->nlq[0].deadzone_slope, 128.0F / 4096.0F);
  EXPECT_FLOAT_EQ(backing.dolbyVision->nlq[0].deadzone_threshold, 64.0F / 4096.0F);
}
#endif

TEST_F(LibplaceboStaticColorExecutionTest, JoinedNativePqAdmissionIsTheQualifiedPqProcessingSubset)
{
  // Dolby Vision 5, 8.1 and 7 (MEL: neutral NLQ) join exactly through their S08.3 contract.
  for (const auto [classification, reshapeMode] :
       {std::pair{VideoSourceClassification::DOLBY_VISION_PROFILE_5,
                  DolbyVisionReshapeMode::REQUIRED},
        std::pair{VideoSourceClassification::DOLBY_VISION_PROFILE_8_1,
                  DolbyVisionReshapeMode::OPTIONAL_APPLY},
        std::pair{VideoSourceClassification::DOLBY_VISION_PROFILE_7,
                  DolbyVisionReshapeMode::REQUIRED}})
  {
    SCOPED_TRACE(static_cast<int>(classification));
    auto request = DolbyVisionRequest(classification, reshapeMode);
    if (classification == VideoSourceClassification::DOLBY_VISION_PROFILE_7)
      request.source.dolbyVision->baseLayerCompatibility =
          DolbyVisionBaseLayerCompatibility::HDR10_COMPATIBLE;
    ASSERT_TRUE(request.source.IsStructurallyValid());
    ASSERT_TRUE(IsS083DolbyVisionProcessingAdmitted(request));
    EXPECT_TRUE(IsJoinedNativePqProcessingAdmitted(request));

    auto direct = request; // P8.1 base-layer direct presentation stays conventional
    direct.disposition = PolicyDisposition::SAFE_FALLBACK;
    direct.execution = ColorExecutionDisposition::SAFE_FALLBACK;
    direct.safeFallbackExecution = SafeFallbackExecution::DIRECT_PRESENTATION;
    EXPECT_FALSE(IsJoinedNativePqProcessingAdmitted(direct));

    auto sdr = request; // the joined native-PQ class never covers an SDR output
    sdr.desiredOutput.encoding = OutputEncoding::SDR_BT709;
    sdr.desiredOutput.mode = VideoOutputMode::SDR;
    EXPECT_FALSE(IsJoinedNativePqProcessingAdmitted(sdr));

    auto unqualified = request;
    unqualified.execution = ColorExecutionDisposition::DIRECT;
    EXPECT_FALSE(IsJoinedNativePqProcessingAdmitted(unqualified));

    auto residual = request; // a mandatory residual without its FEL contract is not admitted
    residual.source.dolbyVision->residualRequirement = DolbyVisionResidualRequirement::REQUIRED;
    EXPECT_FALSE(IsJoinedNativePqProcessingAdmitted(residual));
  }

  // Profiles outside the joined coverage keep the conventional route even where S08.3 admits.
  for (const auto classification : {VideoSourceClassification::DOLBY_VISION_PROFILE_8_4,
                                    VideoSourceClassification::DOLBY_VISION_PROFILE_10})
  {
    const auto request = DolbyVisionRequest(classification, DolbyVisionReshapeMode::REQUIRED);
    ASSERT_TRUE(IsS083DolbyVisionProcessingAdmitted(request));
    EXPECT_FALSE(IsJoinedNativePqProcessingAdmitted(request));
  }

  // HLG converted to PQ joins through S08.2; HLG tone mapped to SDR does not.
  auto hlg = SourceRequest(VideoSourceClassification::HLG, AVCOL_TRC_ARIB_STD_B67);
  hlg.desiredOutput.encoding = OutputEncoding::PQ_BT2020;
  hlg.desiredOutput.mode = VideoOutputMode::HDR_PQ;
  hlg.desiredOutput.renderTarget.peakLuminanceNits = 1000.0F;
  hlg.desiredOutput.renderTarget.luminanceSource = HdrOutputLuminanceSource::ACTIVE_DISPLAY;
  hlg.processing.toneMap = ToneMapMode::HLG_TO_PQ;
  hlg.processing.colorMap.mode = VideoColorMapMode::DISPLAY_PEAK_ADAPTATION;
  hlg.processing.colorMap.toneMapMethod = VideoToneMapMethod::OFF;
  hlg.processing.colorMap.toneMapParameter = 1.0;
  ASSERT_TRUE(IsS082Hdr10PlusOrHlgProcessingAdmitted(hlg));
  EXPECT_TRUE(IsJoinedNativePqProcessingAdmitted(hlg));
  auto hlgSdr = hlg;
  hlgSdr.desiredOutput.encoding = OutputEncoding::SDR_BT709;
  hlgSdr.desiredOutput.mode = VideoOutputMode::SDR;
  hlgSdr.processing.toneMap = ToneMapMode::HLG_TO_SDR;
  hlgSdr.processing.colorMap.mode = VideoColorMapMode::EXPLICIT_TONE_MAP;
  hlgSdr.processing.colorMap.toneMapMethod = VideoToneMapMethod::REINHARD;
  hlgSdr.processing.colorMap.toneMapParameter = 0.6;
  EXPECT_FALSE(IsJoinedNativePqProcessingAdmitted(hlgSdr));

  // HDR10 keeps its unchanged F13 R3 admission; SDR sources never join through the PQ class.
  auto hdr10 = SourceRequest(VideoSourceClassification::HDR10, AVCOL_TRC_SMPTE2084);
  hdr10.desiredOutput.encoding = OutputEncoding::PQ_BT2020;
  hdr10.desiredOutput.mode = VideoOutputMode::HDR_PQ;
  EXPECT_TRUE(IsJoinedNativePqProcessingAdmitted(hdr10));
  hdr10.safeFallbackExecution = SafeFallbackExecution::DIRECT_PRESENTATION;
  EXPECT_FALSE(IsJoinedNativePqProcessingAdmitted(hdr10));
  auto sdrSource = Request();
  sdrSource.desiredOutput.encoding = OutputEncoding::PQ_BT2020;
  sdrSource.desiredOutput.mode = VideoOutputMode::HDR_PQ;
  EXPECT_FALSE(IsJoinedNativePqProcessingAdmitted(sdrSource));
}

TEST_F(LibplaceboStaticColorExecutionTest, DolbyVisionNlqOrResidualNeverReachesLibplacebo)
{
  auto request = DolbyVisionRequest(VideoSourceClassification::DOLBY_VISION_PROFILE_5,
                                    DolbyVisionReshapeMode::REQUIRED);
  request.source.dolbyVisionReshape.hasNlq = true;
  request.source.dolbyVisionReshape.horizontalPartitions = 1;
  request.source.dolbyVisionReshape.verticalPartitions = 1;
  request.source.dolbyVisionReshape.nlqPivots = {1, 2};
  EXPECT_FALSE(IsS083DolbyVisionProcessingAdmitted(request));
  LibplaceboFrameDescriptionBacking backing;
  pl_frame frame{};
  EXPECT_EQ(PopulateLibplaceboDolbyVisionDescription(request, backing, frame),
            LibplaceboSourceFrameDescriptionStatus::INVALID_DOLBY_VISION);
  EXPECT_FALSE(backing.dolbyVision.has_value());

  request = DolbyVisionRequest(VideoSourceClassification::DOLBY_VISION_PROFILE_5,
                                DolbyVisionReshapeMode::REQUIRED);
  request.source.dolbyVision->residualRequirement = DolbyVisionResidualRequirement::REQUIRED;
  EXPECT_FALSE(IsS083DolbyVisionProcessingAdmitted(request));
}

TEST_F(LibplaceboStaticColorExecutionTest,
       QualifiedCompatibleBaseFallbacksDoNotAttachDolbyVisionBacking)
{
  auto hdr10Base = DolbyVisionRequest(VideoSourceClassification::DOLBY_VISION_PROFILE_8_1,
                                      DolbyVisionReshapeMode::OPTIONAL_SKIP);
  hdr10Base.disposition = PolicyDisposition::SAFE_FALLBACK;
  hdr10Base.execution = ColorExecutionDisposition::SAFE_FALLBACK;
  hdr10Base.safeFallbackExecution = SafeFallbackExecution::QUALIFIED_PROCESSING;
  hdr10Base.processing.dynamicMetadata = DynamicMetadataMode::NONE;
  hdr10Base.processing.toneMap = ToneMapMode::HDR_TO_SDR;
  hdr10Base.processing.colorMap.mode = VideoColorMapMode::EXPLICIT_TONE_MAP;
  hdr10Base.processing.colorMap.toneMapMethod = VideoToneMapMethod::REINHARD;
  hdr10Base.processing.colorMap.toneMapParameter = 0.5;
  hdr10Base.desiredOutput.encoding = OutputEncoding::SDR_BT709;
  hdr10Base.desiredOutput.mode = VideoOutputMode::SDR;
  hdr10Base.desiredOutput.renderTarget = {};
  ASSERT_TRUE(hdr10Base.source.IsStructurallyValid());
  ASSERT_TRUE(IsVideoColorProcessingStateValid(hdr10Base.processing));
  ASSERT_TRUE(IsVideoColorOutputStateValid(hdr10Base.desiredOutput));
  ASSERT_TRUE(IsS081StaticProcessingAdmitted(hdr10Base));
  ASSERT_TRUE(IsS083DolbyVisionProcessingAdmitted(hdr10Base));
  pl_frame frame{};
  LibplaceboFrameDescriptionBacking backing;
  ASSERT_EQ(PopulateLibplaceboSourceFrameDescription(hdr10Base, ImportedSourceLayout(), frame),
            LibplaceboSourceFrameDescriptionStatus::SUCCESS);
  EXPECT_EQ(PopulateLibplaceboDolbyVisionDescription(hdr10Base, backing, frame),
            LibplaceboSourceFrameDescriptionStatus::SUCCESS);
  EXPECT_EQ(frame.repr.dovi, nullptr);
  EXPECT_EQ(frame.color.transfer, PL_COLOR_TRC_PQ);

  auto hlgBase = DolbyVisionRequest(VideoSourceClassification::DOLBY_VISION_PROFILE_8_4,
                                    DolbyVisionReshapeMode::OPTIONAL_SKIP);
  hlgBase.disposition = PolicyDisposition::SAFE_FALLBACK;
  hlgBase.execution = ColorExecutionDisposition::SAFE_FALLBACK;
  hlgBase.safeFallbackExecution = SafeFallbackExecution::QUALIFIED_PROCESSING;
  hlgBase.processing.dynamicMetadata = DynamicMetadataMode::RETAIN_ONLY;
  hlgBase.processing.toneMap = ToneMapMode::HLG_TO_SDR;
  hlgBase.processing.colorMap.mode = VideoColorMapMode::EXPLICIT_TONE_MAP;
  hlgBase.processing.colorMap.toneMapMethod = VideoToneMapMethod::REINHARD;
  hlgBase.processing.colorMap.toneMapParameter = 0.5;
  hlgBase.desiredOutput.encoding = OutputEncoding::SDR_BT709;
  hlgBase.desiredOutput.mode = VideoOutputMode::SDR;
  hlgBase.desiredOutput.renderTarget = {};
  ASSERT_TRUE(hlgBase.source.IsStructurallyValid());
  ASSERT_TRUE(IsS083DolbyVisionProcessingAdmitted(hlgBase));
  frame = {};
  backing = {};
  ASSERT_EQ(PopulateLibplaceboSourceFrameDescription(hlgBase, ImportedSourceLayout(), frame),
            LibplaceboSourceFrameDescriptionStatus::SUCCESS);
  EXPECT_EQ(PopulateLibplaceboDolbyVisionDescription(hlgBase, backing, frame),
            LibplaceboSourceFrameDescriptionStatus::SUCCESS);
  EXPECT_EQ(frame.repr.dovi, nullptr);
  EXPECT_EQ(frame.color.transfer, PL_COLOR_TRC_HLG);
}

static_assert(!std::is_copy_constructible_v<LibplaceboPreparedRenderParams>);

#if defined(PL_HAVE_VULKAN)
TEST_F(LibplaceboStaticColorExecutionTest, PhysicalG3LinearComposition)
{
  if (!std::getenv("KODI_G3_PHYSICAL"))
    GTEST_SKIP() << "Opt-in physical G3 production-hook qualification";
  constexpr int width = 16;
  constexpr int height = 8;
  constexpr int count = width * height * 4;
  struct Resources
  {
    pl_log log{};
    pl_vulkan vk{};
    pl_renderer renderer{};
    pl_tex source{}, gui{}, reference{}, baseline{}, output{};
    ~Resources()
    {
      if (vk)
      {
        pl_gpu_finish(vk->gpu);
        if (renderer)
          pl_renderer_destroy(&renderer);
        for (auto* texture : {&source, &gui, &reference, &baseline, &output})
          pl_tex_destroy(vk->gpu, texture);
        pl_vulkan_destroy(&vk);
      }
      if (log)
        pl_log_destroy(&log);
    }
  } resources;
  pl_log_params logParams{};
  logParams.log_cb = pl_log_simple;
  logParams.log_priv = stderr;
  logParams.log_level = PL_LOG_DEBUG;
  resources.log = pl_log_create(PL_API_VER, &logParams);
  ASSERT_NE(resources.log, nullptr);
  auto vkParams = pl_vulkan_default_params;
  vkParams.allow_software = false;
  vkParams.device_name = std::getenv("G3_DEVICE");
  resources.vk = pl_vulkan_create(resources.log, &vkParams);
  ASSERT_NE(resources.vk, nullptr) << "Physical Vulkan device required";
  const pl_gpu gpu = resources.vk->gpu;
  const pl_fmt half = pl_find_named_fmt(gpu, "rgba16hf");
  const pl_fmt full = pl_find_named_fmt(gpu, "rgba32f");
  ASSERT_NE(half, nullptr);
  ASSERT_NE(full, nullptr);
  ASSERT_EQ(half->texel_size, 8U);
  ASSERT_EQ(full->texel_size, 16U);
  ASSERT_TRUE(pl_fmt_is_ordered(half));
  ASSERT_TRUE(pl_fmt_is_ordered(full));
  ASSERT_FALSE(half->emulated);
  ASSERT_FALSE(full->emulated);
  const auto decode = [](uint16_t h) -> double
  {
    const int exp = (h >> 10) & 31;
    const int frac = h & 1023;
    if (exp == 31)
      return std::numeric_limits<double>::quiet_NaN();
    const double v = exp == 0 ? std::ldexp(static_cast<double>(frac), -24)
                               : std::ldexp(1.0 + static_cast<double>(frac) / 1024.0, exp - 15);
    return (h & 0x8000U) ? -v : v;
  };
  // All GUI values are exactly representable binary16; no CPU rounding assumption.
  constexpr std::array<uint16_t, 5> alpha{0x0000, 0x3400, 0x3800, 0x3a00, 0x3c00};
  std::array<uint16_t, count> gui{};
  std::array<float, count> video{};
  for (int y = 0; y < height; ++y)
  {
    for (int x = 0; x < width; ++x)
    {
      const auto i = static_cast<size_t>(4 * (y * width + x));
      const auto a = alpha[static_cast<size_t>((x + 2 * y) % 5)];
      gui[i] = x % 2 ? a : 0;
      gui[i + 1] = y % 3 ? a : 0;
      gui[i + 2] = (x + y) % 3 ? a : 0;
      gui[i + 3] = a;
      video[i] = static_cast<float>(1 + x) / 20.0F;
      video[i + 1] = static_cast<float>(1 + y) / 12.0F;
      video[i + 2] = static_cast<float>(1 + (x + y) % 12) / 16.0F;
      video[i + 3] = 1.0F;
    }
  }
  const auto makeTexture = [&](pl_fmt format, const void* data, bool target)
  {
    pl_tex_params p{};
    p.w = width;
    p.h = height;
    p.format = format;
    p.sampleable = true;
    p.initial_data = data;
    p.renderable = target;
    p.host_readable = target;
    p.storable = target && (format->caps & PL_FMT_CAP_STORABLE);
    return pl_tex_create(gpu, &p);
  };
  resources.source = makeTexture(full, video.data(), false);
  resources.gui = makeTexture(half, gui.data(), false);
  resources.reference = makeTexture(full, nullptr, true);
  resources.baseline = makeTexture(half, nullptr, true);
  resources.output = makeTexture(half, nullptr, true);
  ASSERT_NE(resources.source, nullptr);
  ASSERT_NE(resources.gui, nullptr);
  ASSERT_NE(resources.reference, nullptr);
  ASSERT_NE(resources.baseline, nullptr);
  ASSERT_NE(resources.output, nullptr);
  const auto frame = [&](pl_tex texture, bool target, bool hdr, float peak)
  {
    pl_frame f{};
    f.num_planes = 1;
    f.planes[0].texture = texture;
    f.planes[0].components = target ? 4 : 3;
    for (int i = 0; i < f.planes[0].components; ++i)
      f.planes[0].component_mapping[i] = i;
    f.repr.sys = PL_COLOR_SYSTEM_RGB;
    f.repr.levels = PL_COLOR_LEVELS_FULL;
    f.repr.alpha = target ? PL_ALPHA_INDEPENDENT : PL_ALPHA_NONE;
    f.repr.bits.sample_depth = texture->params.format->component_depth[0];
    f.repr.bits.color_depth = f.repr.bits.sample_depth;
    f.color = hdr || target ? pl_color_space_hdr10 : pl_color_space_bt709;
    if (target)
    {
      f.color = {};
      f.color.primaries = PL_COLOR_PRIM_BT_2020;
      f.color.transfer = PL_COLOR_TRC_LINEAR;
      f.color.hdr.min_luma = PL_COLOR_HDR_BLACK;
      f.color.hdr.max_luma = peak;
    }
    else if (hdr)
    {
      f.color.hdr.max_luma = 1000.0F;
      f.color.hdr.min_luma = PL_COLOR_HDR_BLACK;
    }
    f.crop = {0.0F, 0.0F, static_cast<float>(width), static_cast<float>(height)};
    return f;
  };
  struct Evidence
  {
    int passes{};
    int marked{};
  };
  const auto callback = [](void* opaque, const pl_render_info* info)
  {
    auto& e = *static_cast<Evidence*>(opaque);
    if (!info || !info->pass)
      return;
    ++e.passes;
    const auto* s = info->pass->shader;
    const std::string_view desc = s && s->description ? s->description : "";
    if (desc.find("Kodi G3 linear retained GUI source over") != std::string_view::npos)
      ++e.marked;
    std::cout << "G3_PASS " << info->index << " " << info->pass->signature << " " << desc << '\n';
  };
  // A fresh renderer per operation prevents disabled-hook/cache state leaking across controls.
  const auto render = [&](const pl_frame& input, const pl_frame& dest,
                          const pl_render_params& original, Evidence& e, void* pixels)
  {
    if (resources.renderer)
      pl_renderer_destroy(&resources.renderer);
    resources.renderer = pl_renderer_create(resources.log, gpu);
    if (!resources.renderer)
      return false;
    auto p = original;
    p.info_callback = callback;
    p.info_priv = &e;
    const bool ok = pl_render_image(resources.renderer, &input, &dest, &p);
    pl_gpu_finish(gpu);
    const auto errors = pl_renderer_get_errors(resources.renderer);
    std::cout << "G3_RENDER ok=" << ok << " errors=" << errors.errors
              << " disabled=" << errors.num_disabled_hooks << " passes=" << e.passes
              << " marked=" << e.marked << '\n';
    if (!ok || errors.errors || errors.num_disabled_hooks || pl_gpu_is_failed(gpu))
      return false;
    if (!pixels)
      return true;
    pl_tex_transfer_params transfer{};
    transfer.tex = dest.planes[0].texture;
    transfer.ptr = pixels;
    return pl_tex_download(gpu, &transfer);
  };
  const RendererFieldRealizationIdentity field{RendererFieldSelection::FULL,
                                                RendererFieldPass::FRAME};
  const CLibplaceboRenderParamsBuilder builder;
  constexpr double matrix[3][3]{{0.6274040, 0.3292820, 0.0433136},
                                {0.0690970, 0.9195400, 0.0113620},
                                {0.0163916, 0.0880132, 0.8955950}};
  const auto composition = [&](LibplaceboGuiRowOrder order,
                               pl_color_transfer transfer = PL_COLOR_TRC_LINEAR)
  {
    return LibplaceboLinearCompositionRequest{
        gpu, resources.gui, resources.output,
        LibplaceboRenderTargetFormat::FLOAT_RGBA_16,
        {GuiColorModel::RGB, GuiColorPrimaries::BT709, GuiColorTransfer::LINEAR,
         GuiColorDomainQualification::QUALIFIED},
        GuiCompositeAlphaSemantics::Canonical(), order, transfer};
  };
  for (const bool hdr : {false, true})
  {
    for (const float white : {80.0F, 146.0F, 203.0F})
    {
      auto request = SdrToPqRequest();
      if (hdr)
      {
        request = SourceRequest(VideoSourceClassification::HDR10, AVCOL_TRC_SMPTE2084);
        const VideoSourceColorEncoding encoding{AVCOL_PRI_BT2020, AVCOL_TRC_SMPTE2084,
                                                AVCOL_SPC_BT2020_NCL, VideoColorRange::LIMITED,
                                                AVCHROMA_LOC_LEFT};
        request.source = BuildUnknownVideoSourceColorState(
            width, height, width, height, AV_PIX_FMT_YUV420P10LE, encoding);
        request.source.classification = VideoSourceClassification::HDR10;
        request.desiredOutput.encoding = OutputEncoding::PQ_BT2020;
        request.desiredOutput.mode = VideoOutputMode::HDR_PQ;
        request.desiredOutput.renderTarget.mode =
            VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT;
        request.desiredOutput.renderTarget.peakLuminanceNits = 600.0F;
        request.desiredOutput.renderTarget.luminanceSource = HdrOutputLuminanceSource::ACTIVE_DISPLAY;
        request.processing.colorMap.mode = VideoColorMapMode::DISPLAY_PEAK_ADAPTATION;
        request.processing.colorMap.toneMapMethod = VideoToneMapMethod::OFF;
        request.processing.colorMap.toneMapParameter = 1.0;
      }
      request.outputEnvironment = LinearEnvironment(white);
      if (request.outputProcessingIntent)
      {
        request.outputProcessingIntent->guiReferenceWhiteNits = white;
        request.outputProcessingIntent->outputEnvironment = request.outputEnvironment->Identity();
      }
      const float peak = *request.desiredOutput.renderTarget.peakLuminanceNits;
      pl_color_space encodedPqColor{};
      encodedPqColor.primaries = PL_COLOR_PRIM_BT_2020;
      encodedPqColor.transfer = PL_COLOR_TRC_PQ;
      encodedPqColor.hdr.min_luma = request.desiredOutput.renderTarget.minimumLuminanceNits &&
                                            *request.desiredOutput.renderTarget.minimumLuminanceNits >
                                                0.0F
                                        ? *request.desiredOutput.renderTarget.minimumLuminanceNits
                                        : PL_COLOR_HDR_BLACK;
      encodedPqColor.hdr.max_luma = peak;
      const auto input = frame(resources.source, false, hdr, peak);
      const auto reference = frame(resources.reference, true, hdr, peak);
      const auto baseline = frame(resources.baseline, true, hdr, peak);
      const auto output = frame(resources.output, true, hdr, peak);
      std::cout << "G3_CASE hdr=" << hdr << " white=" << white << std::endl;
      auto plain = builder.Build(request, field, hdr);
      ASSERT_TRUE(plain.IsSuccess());
      if (hdr)
      {
        ASSERT_TRUE(plain.prepared->BindHdr10ContainmentExecution({request.identity, 19, 29}));
      }
      std::array<float, count> ref{};
      std::array<uint16_t, count> base{}, actual{};
      Evidence refEvidence{}, baseEvidence{};
      ASSERT_TRUE(render(input, reference, plain.prepared->Params(), refEvidence, ref.data()));
      ASSERT_TRUE(render(input, baseline, plain.prepared->Params(), baseEvidence, base.data()));
      ASSERT_GT(baseEvidence.passes, 0);
      EXPECT_EQ(baseEvidence.marked, 0);
      if (hdr)
        EXPECT_TRUE(plain.prepared->Hdr10ContainmentEvidence().IsValid());
      else
        EXPECT_TRUE(plain.prepared->SdrToPqReferenceWhiteApplied());
      for (const auto transfer : {PL_COLOR_TRC_LINEAR, PL_COLOR_TRC_PQ})
      {
        for (const auto order : {LibplaceboGuiRowOrder::MATCH_DESTINATION,
                                 LibplaceboGuiRowOrder::REVERSE_DESTINATION})
        {
          SCOPED_TRACE(testing::Message() << "hdr=" << hdr << " white=" << white
                                           << " order=" << static_cast<int>(order)
                                           << " transfer=" << static_cast<int>(transfer));
          auto built = builder.BuildWithLinearComposition(request, field, hdr, composition(order, transfer));
          ASSERT_TRUE(built.IsSuccess());
          auto prepared = std::move(*built.prepared);
          if (hdr)
          {
            ASSERT_TRUE(prepared.BindHdr10ContainmentExecution({request.identity, 19, 29}));
          }
          Evidence e{};
          ASSERT_TRUE(render(input, output, prepared.Params(), e, actual.data()));
          EXPECT_EQ(prepared.LinearCompositionHookStatus(), LibplaceboCompositionHookStatus::APPLIED);
          if (hdr)
            EXPECT_TRUE(prepared.Hdr10ContainmentEvidence().IsValid());
          else
            EXPECT_TRUE(prepared.SdrToPqReferenceWhiteApplied());
          EXPECT_EQ(e.marked, 1);
          EXPECT_EQ(e.passes, baseEvidence.passes);
          double maxError = 0.0;
          int bad = 0, transparent = 0, opaque = 0, extended = 0;
          for (int y = 0; y < height; ++y)
          {
            for (int x = 0; x < width; ++x)
            {
              const auto i = static_cast<size_t>(4 * (y * width + x));
              const int gy = order == LibplaceboGuiRowOrder::MATCH_DESTINATION ? y : height - 1 - y;
              const auto j = static_cast<size_t>(4 * (gy * width + x));
              const double a = decode(gui[j + 3]);
              transparent += a == 0.0;
              opaque += a == 1.0;
              EXPECT_EQ(actual[i + 3], 0x3c00U);
              std::array<float, 3> expectedLinear{};
              for (size_t c = 0; c < expectedLinear.size(); ++c)
              {
                double expected = static_cast<double>(ref[i + c]) * (1.0 - a);
                for (size_t k = 0; k < 3; ++k)
                  expected += matrix[c][k] * decode(gui[j + k]) * static_cast<double>(white) / 203.0;
                expectedLinear[c] = static_cast<float>(expected);
                extended += expected > 1.0;
              }
              // Both storages bound the logical PQ signal interval. Native linear HDR then
              // stores absolute linear BT.2020 normalised to the PQ peak (1.0 = 10000 cd/m2),
              // matching its ext_linear description; PQ storage encodes the same interval.
              constexpr double pqPeakInReferenceWhite = 10000.0 / 203.0;
              const bool linearHdrStorage = transfer == PL_COLOR_TRC_LINEAR;
              for (auto& component : expectedLinear)
              {
                component = static_cast<float>(
                    std::clamp(static_cast<double>(component), 0.0, pqPeakInReferenceWhite));
                if (linearHdrStorage)
                  component = static_cast<float>(static_cast<double>(component) / pqPeakInReferenceWhite);
              }
              if (transfer == PL_COLOR_TRC_PQ)
                pl_color_delinearize(&encodedPqColor, expectedLinear.data());
              // The FP32 allowance scales with the stored representation.
              const double allowance =
                  linearHdrStorage ? 0.00001 / pqPeakInReferenceWhite : 0.00001;
              for (size_t c = 0; c < expectedLinear.size(); ++c)
              {
                const double expected = expectedLinear[c];
                const double got = decode(actual[i + c]);
                const double error = std::abs(got - expected);
                // One binary16 ULP (toward zero or nearest) plus a small FP32 allowance.
                const double ulp = expected == 0.0 ? std::ldexp(1.0, -24) :
                    std::max(std::ldexp(1.0, -24), std::ldexp(1.0, std::ilogb(std::abs(expected)) - 10));
                if (!std::isfinite(got) || !std::isfinite(expected) || error > ulp + allowance)
                  ++bad;
                maxError = std::max(maxError, error);
              }
            }
          }
          std::cout << "G3_NUMERIC hdr=" << hdr << " white=" << white << " order="
                    << static_cast<int>(order) << " transfer="
                    << (transfer == PL_COLOR_TRC_LINEAR ? "linear" : "pq") << " components=" << width * height * 3
                    << " bad=" << bad << " max_error=" << maxError << " transparent="
                    << transparent << " opaque=" << opaque << " extended=" << extended << '\n';
          EXPECT_EQ(bad, 0);
          EXPECT_GT(transparent, 0);
          EXPECT_GT(opaque, 0);
        }
      }
      // Negative controls: omission is not a successful composed frame even when render returns true.
      auto missing = builder.BuildWithLinearComposition(
          request, field, hdr, composition(LibplaceboGuiRowOrder::MATCH_DESTINATION));
      ASSERT_TRUE(missing.IsSuccess());
      auto p = missing.prepared->Params();
      ASSERT_EQ(p.num_hooks, 2);
      --p.num_hooks;
      Evidence omitted{};
      ASSERT_TRUE(render(input, output, p, omitted, nullptr));
      EXPECT_EQ(missing.prepared->LinearCompositionHookStatus(),
                LibplaceboCompositionHookStatus::NOT_INVOKED);
      EXPECT_EQ(omitted.marked, 0);
      auto reordered = builder.BuildWithLinearComposition(
          request, field, hdr, composition(LibplaceboGuiRowOrder::MATCH_DESTINATION));
      ASSERT_TRUE(reordered.IsSuccess());
      p = reordered.prepared->Params();
      const pl_hook* onlyGui[] = {p.hooks[1]};
      p.hooks = onlyGui;
      p.num_hooks = 1;
      Evidence invalid{};
      EXPECT_FALSE(render(input, output, p, invalid, nullptr));
      EXPECT_EQ(reordered.prepared->LinearCompositionHookStatus(),
                LibplaceboCompositionHookStatus::FAILED);
      EXPECT_EQ(invalid.marked, 0);
      ASSERT_FALSE(pl_gpu_is_failed(gpu));
    }
  }
}
#endif
