/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/VideoRenderers/LinuxRendererGLColorTranslation.h"

#include <gtest/gtest.h>

using namespace KODI::VIDEO;
using namespace KODI::VIDEO::RENDERER;

namespace
{
VideoColorRenderRequest Request(VideoSourceColorState classification,
                                DolbyVisionReshapeMode reshapeMode)
{
  VideoColorRenderRequest request;
  request.identity = {1, 2, 3};
  request.handle = {1, 4};
  request.rendererGeneration = 5;
  request.displayGeneration = 6;
  request.settingsGeneration = 7;
  request.disposition = PolicyDisposition::SUPPORTED;
  request.execution = ColorExecutionDisposition::QUALIFIED;
  request.reason = PolicyReason::NONE;
  request.scanMode = SourceScanMode::PROGRESSIVE;
  request.source = std::move(classification);
  request.processing.path = ProcessingPath::COLOR_PROCESSOR;
  request.processing.dolbyVisionReshape = reshapeMode;
  request.processing.dynamicMetadata = DynamicMetadataMode::PROCESS;
  request.processing.colorMap.mode = VideoColorMapMode::DISPLAY_PEAK_ADAPTATION;
  request.desiredOutput.encoding = OutputEncoding::PQ_BT2020;
  request.desiredOutput.mode = VideoOutputMode::HDR_PQ;
  request.desiredOutput.renderTarget.minimumLuminanceNits = 0.005F;
  request.desiredOutput.renderTarget.peakLuminanceNits = 600.0F;
  request.desiredOutput.renderTarget.luminanceSource =
      HdrOutputLuminanceSource::ACTIVE_DISPLAY;
  request.visibleCrop.bottom = 8;
  request.importedLayout = {
      2, 2, {{{1, 0, 0}, {2, 1, 1}, {}}}, {10, 16, 6, VideoSamplePacking::MSB_ALIGNED}};
  return request;
}

VideoSourceColorState DolbyVisionSource(uint8_t profile)
{
  VideoSourceColorState source;
  source.classification = profile == 5 ? VideoSourceClassification::DOLBY_VISION_PROFILE_5
                                       : VideoSourceClassification::DOLBY_VISION_PROFILE_8_1;
  source.encoding = {AVCOL_PRI_BT2020, AVCOL_TRC_SMPTE2084, AVCOL_SPC_BT2020_NCL,
                     VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};
  source.layout.kind = VideoSourceLayoutKind::HARDWARE_PLANES;
  source.layout.decodedWidth = 1920;
  source.layout.decodedHeight = 1088;
  source.layout.cropBottom = 8;
  source.layout.visibleWidth = 1920;
  source.layout.visibleHeight = 1080;
  source.layout.codedWidth = 1920;
  source.layout.codedHeight = 1088;
  source.layout.pixelFormat = AV_PIX_FMT_P010LE;
  source.layout.planeCount = 2;
  source.layout.sampleDepth = 10;
  source.layout.storageDepth = 16;
  source.layout.packing = {10, 16, 6, VideoSamplePacking::MSB_ALIGNED};
  source.dolbyVision = DolbyVisionSourceDescription{
      profile,
      9,
      static_cast<uint8_t>(profile == 8 ? 1 : 0),
      true,
      false,
      DolbyVisionResidualRequirement::NONE,
      profile == 8 ? DolbyVisionBaseLayerCompatibility::HDR10_COMPATIBLE
                   : DolbyVisionBaseLayerCompatibility::UNPROVEN};
  source.dynamicMetadata.dolbyVisionRpu = {
      DynamicMetadataStatus::VALID, DynamicMetadataRole::PRIMARY, true, {1, 2, 3}};
  auto& reshape = source.dolbyVisionReshape;
  reshape.status = DolbyVisionReshapeStatus::COMPLETE;
  reshape.baseLayerBitDepth = 10;
  reshape.enhancementLayerBitDepth = 10;
  reshape.outputBitDepth = 12;
  reshape.residualDisabled = true;
  reshape.nonlinearOffsets = {0.125, -0.25, 0.375};
  reshape.nonlinearMatrix = {1.0, 0.1, 0.2, 0.3, 1.1, 0.4, 0.5, 0.6, 1.2};
  reshape.linearMatrix = {0.9, 0.08, 0.07, 0.06, 0.8, 0.05, 0.04, 0.03, 0.7};
  for (size_t component = 0; component < reshape.components.size(); ++component)
  {
    auto& curve = reshape.components[component];
    curve.pivots = {0.0, 0.4 + 0.1 * component, 1.0};
    DolbyVisionReshapePiece polynomial;
    polynomial.polynomial.order = 2;
    polynomial.polynomial.coefficients = {0.01 + component, 0.9, 0.02};
    curve.pieces.push_back(polynomial);
    DolbyVisionReshapePiece mmr;
    mmr.method = DolbyVisionMappingMethod::MMR;
    mmr.mmr.order = 2;
    mmr.mmr.constant = 0.03 + component;
    mmr.mmr.coefficients[0] = {0.1, 0.2, 0.3, 0.4, 0.5, 0.6, 0.7};
    mmr.mmr.coefficients[1] = {0.8, 0.9, 1.0, 1.1, 1.2, 1.3, 1.4};
    curve.pieces.push_back(mmr);
  }
  source.dolbyVisionLuminance = {true, 7, 3079, 0.758F, 0.321F};
  return source;
}

VideoSourceColorState Hdr10Source()
{
  auto source = DolbyVisionSource(5);
  source.classification = VideoSourceClassification::HDR10;
  source.dolbyVision.reset();
  source.dynamicMetadata = {};
  source.dolbyVisionLuminance = {};
  source.dolbyVisionReshape = {};
  return source;
}

LinuxColorTranslationInput Input(const VideoColorRenderRequest& request)
{
  VideoColorBackendLayout backend;
  backend.kind = VideoSourceLayoutKind::HARDWARE_PLANES;
  backend.importedTextureCount = 2;
  backend.libplaceboPlaneCount = 2;
  backend.planes = {{{1920, 1088, 1}, {960, 544, 2}, {}}};
  backend.sampleDepth = 10;
  backend.storageDepth = 16;
  backend.bitShift = 6;
  return {request, backend, {}, false};
}

struct RenderObservation
{
  bool called{false};
  const pl_dovi_metadata* dovi{nullptr};
  const pl_color_map_params* colorMap{nullptr};
  const pl_peak_detect_params* peakDetection{reinterpret_cast<pl_peak_detect_params*>(1)};
  float maxPq{0.0F};
  float averagePq{0.0F};
};

RenderObservation g_observation;

bool ObserveRender(pl_renderer,
                   const pl_frame* source,
                   const pl_frame* target,
                   const pl_render_params* params)
{
  g_observation = {true,
                   source->repr.dovi,
                   params->color_map_params,
                   params->peak_detect_params,
                   source->color.hdr.max_pq_y,
                   source->color.hdr.avg_pq_y};
  return target->planes[0].texture == reinterpret_cast<pl_tex>(uintptr_t{3});
}
} // namespace

TEST(TestLinuxRendererGLColorTranslation, Profile5OwnsExactTranslationThroughRender)
{
  const auto request = Request(DolbyVisionSource(5), DolbyVisionReshapeMode::REQUIRED);
  CQualifiedLinuxColorTranslation translation;
  ASSERT_TRUE(translation.Build(Input(request)).success);
  translation.BindTargetTexture(reinterpret_cast<pl_tex>(uintptr_t{3}));

  const auto& source = translation.SourceFrame();
  ASSERT_TRUE(translation.DolbyVisionAttached());
  EXPECT_EQ(source.repr.dovi, &translation.DolbyVisionMetadata());
  EXPECT_FLOAT_EQ(translation.DolbyVisionMetadata().nonlinear_offset[0], 0.125F);
  EXPECT_FLOAT_EQ(translation.DolbyVisionMetadata().nonlinear.m[1][1], 1.1F);
  EXPECT_FLOAT_EQ(translation.DolbyVisionMetadata().linear.m[2][2], 0.7F);
  EXPECT_FLOAT_EQ(translation.DolbyVisionMetadata().comp[0].pivots[1], 0.4F);
  EXPECT_FLOAT_EQ(translation.DolbyVisionMetadata().comp[1].poly_coeffs[0][0], 1.01F);
  EXPECT_EQ(translation.DolbyVisionMetadata().comp[2].method[1], 1);
  EXPECT_EQ(translation.DolbyVisionMetadata().comp[2].mmr_order[1], 2);
  EXPECT_FLOAT_EQ(translation.DolbyVisionMetadata().comp[2].mmr_constant[1], 2.03F);
  EXPECT_FLOAT_EQ(translation.DolbyVisionMetadata().comp[2].mmr_coeffs[1][1][6], 1.4F);
  EXPECT_FLOAT_EQ(source.color.hdr.min_luma,
                  pl_hdr_rescale(PL_HDR_PQ, PL_HDR_NITS, 7.0F / 4095.0F));
  EXPECT_FLOAT_EQ(source.color.hdr.max_luma,
                  pl_hdr_rescale(PL_HDR_PQ, PL_HDR_NITS, 3079.0F / 4095.0F));
  EXPECT_FLOAT_EQ(source.color.hdr.max_pq_y, 0.758F);
  EXPECT_FLOAT_EQ(source.color.hdr.avg_pq_y, 0.321F);
  EXPECT_FLOAT_EQ(translation.TargetFrame().color.hdr.min_luma, 0.005F);
  EXPECT_FLOAT_EQ(translation.TargetFrame().color.hdr.max_luma, 600.0F);
  EXPECT_NE(source.color.hdr.max_luma, translation.TargetFrame().color.hdr.max_luma);
  EXPECT_NE(translation.ReshapeHash(), 0U);

  g_observation = {};
  EXPECT_TRUE(translation.Render(nullptr, ObserveRender));
  EXPECT_TRUE(g_observation.called);
  EXPECT_EQ(g_observation.dovi, &translation.DolbyVisionMetadata());
  EXPECT_EQ(g_observation.colorMap, &translation.ColorMapParameters());
  EXPECT_EQ(g_observation.peakDetection, nullptr);
  EXPECT_FLOAT_EQ(g_observation.maxPq, 0.758F);
  EXPECT_FLOAT_EQ(g_observation.averagePq, 0.321F);
}

TEST(TestLinuxRendererGLColorTranslation, Profile81ApplyAndSkipAttachReshapeExactlyAsRequested)
{
  auto applyRequest = Request(DolbyVisionSource(8), DolbyVisionReshapeMode::OPTIONAL_APPLY);
  CQualifiedLinuxColorTranslation apply;
  ASSERT_TRUE(apply.Build(Input(applyRequest)).success);
  EXPECT_TRUE(apply.DolbyVisionAttached());
  EXPECT_EQ(apply.SourceFrame().repr.sys, PL_COLOR_SYSTEM_DOLBYVISION);

  auto skipRequest = applyRequest;
  skipRequest.processing.dolbyVisionReshape = DolbyVisionReshapeMode::OPTIONAL_SKIP;
  CQualifiedLinuxColorTranslation skip;
  ASSERT_TRUE(skip.Build(Input(skipRequest)).success);
  EXPECT_FALSE(skip.DolbyVisionAttached());
  EXPECT_EQ(skip.SourceFrame().repr.dovi, nullptr);
  EXPECT_EQ(skip.ReshapeHash(), 0U);
}

TEST(TestLinuxRendererGLColorTranslation,
     MalformedFallbackWithRequiredDolbyVisionReshapeIsRejectedByAdmissionValidation)
{
  auto request = Request(DolbyVisionSource(5), DolbyVisionReshapeMode::REQUIRED);
  request.rendererExecutionGeneration = 8;
  ASSERT_TRUE(ValidateVideoColorRenderRequest(request, request.handle, request.identity));
  request.disposition = PolicyDisposition::SAFE_FALLBACK;
  request.execution = ColorExecutionDisposition::SAFE_FALLBACK;
  request.safeFallbackExecution = SafeFallbackExecution::QUALIFIED_PROCESSING;

  EXPECT_FALSE(ValidateVideoColorRenderRequest(request, request.handle, request.identity));
}

TEST(TestLinuxRendererGLColorTranslation, Profile84RequiredReshapeReachesLibplacebo)
{
  auto source = DolbyVisionSource(8);
  source.classification = VideoSourceClassification::DOLBY_VISION_PROFILE_8_4;
  source.encoding.transfer = AVCOL_TRC_ARIB_STD_B67;
  ASSERT_TRUE(source.dolbyVision);
  source.dolbyVision->compatibilityId = 4;
  source.dolbyVision->baseLayerCompatibility =
      DolbyVisionBaseLayerCompatibility::HLG_COMPATIBLE;
  ASSERT_TRUE(source.IsStructurallyValid());

  const auto request = Request(std::move(source), DolbyVisionReshapeMode::REQUIRED);
  CQualifiedLinuxColorTranslation translation;
  ASSERT_TRUE(translation.Build(Input(request)).success);

  EXPECT_TRUE(translation.DolbyVisionAttached());
  EXPECT_EQ(translation.SourceFrame().repr.sys, PL_COLOR_SYSTEM_DOLBYVISION);
  EXPECT_EQ(translation.SourceFrame().repr.dovi, &translation.DolbyVisionMetadata());
  EXPECT_NE(translation.ReshapeHash(), 0U);

  translation.BindTargetTexture(reinterpret_cast<pl_tex>(uintptr_t{3}));
  g_observation = {};
  EXPECT_TRUE(translation.Render(nullptr, ObserveRender));
  EXPECT_TRUE(g_observation.called);
  EXPECT_EQ(g_observation.dovi, &translation.DolbyVisionMetadata());
}

TEST(TestLinuxRendererGLColorTranslation, ColorMapAndPeakDetectionFollowQualifiedRequest)
{
  auto request = Request(DolbyVisionSource(5), DolbyVisionReshapeMode::REQUIRED);
  CQualifiedLinuxColorTranslation adaptation;
  ASSERT_TRUE(adaptation.Build(Input(request)).success);
  EXPECT_EQ(adaptation.RenderParameters().color_map_params, &adaptation.ColorMapParameters());
  EXPECT_EQ(adaptation.ColorMapParameters().tone_mapping_function, &pl_tone_map_spline);
  EXPECT_EQ(adaptation.ColorMapFunction(), ColorMapFunctionDiagnostic::SPLINE);
  EXPECT_FLOAT_EQ(adaptation.TargetFrame().color.hdr.max_luma, 600.0F);
  EXPECT_EQ(adaptation.RenderParameters().peak_detect_params, nullptr);

  auto defaultsRequest = request;
  defaultsRequest.processing.colorMap.mode = VideoColorMapMode::LIBPLACEBO_DEFAULTS;
  CQualifiedLinuxColorTranslation defaults;
  ASSERT_TRUE(defaults.Build(Input(defaultsRequest)).success);
  EXPECT_EQ(defaults.ColorMapParameters().tone_mapping_function,
            pl_color_map_default_params.tone_mapping_function);
  EXPECT_EQ(defaults.ColorMapFunction(), ColorMapFunctionDiagnostic::LIBPLACEBO_DEFAULT);
  EXPECT_EQ(defaults.RenderParameters().peak_detect_params, nullptr);

  request.desiredOutput = {};
  request.desiredOutput.encoding = OutputEncoding::SDR_BT709;
  request.desiredOutput.mode = VideoOutputMode::SDR;
  request.processing.toneMap = ToneMapMode::HDR_TO_SDR;
  request.processing.colorMap.mode = VideoColorMapMode::EXPLICIT_TONE_MAP;
  request.processing.colorMap.toneMapMethod = VideoToneMapMethod::REINHARD;
  request.processing.colorMap.toneMapParameter = 0.42;
  CQualifiedLinuxColorTranslation explicitMap;
  ASSERT_TRUE(explicitMap.Build(Input(request)).success);
  EXPECT_EQ(explicitMap.ColorMapParameters().tone_mapping_function, &pl_tone_map_reinhard);
  EXPECT_EQ(explicitMap.ColorMapFunction(), ColorMapFunctionDiagnostic::REINHARD);
  EXPECT_FLOAT_EQ(explicitMap.ColorMapParameters().tone_constants.reinhard_contrast, 0.42F);
  EXPECT_EQ(explicitMap.RenderParameters().peak_detect_params, nullptr);

  auto peakRequest = Request(Hdr10Source(), DolbyVisionReshapeMode::NONE);
  peakRequest.processing.dynamicMetadata = DynamicMetadataMode::NONE;
  peakRequest.processing.colorMap.peakDetection = VideoPeakDetectionMode::ENABLED;
  CQualifiedLinuxColorTranslation peak;
  ASSERT_TRUE(peak.Build(Input(peakRequest)).success);
  ASSERT_NE(peak.RenderParameters().peak_detect_params, nullptr);
  const auto* peakParams = peak.RenderParameters().peak_detect_params;
  EXPECT_FLOAT_EQ(peakParams->smoothing_period,
                  pl_peak_detect_default_params.smoothing_period);
  EXPECT_FLOAT_EQ(peakParams->scene_threshold_low,
                  pl_peak_detect_default_params.scene_threshold_low);
  EXPECT_FLOAT_EQ(peakParams->scene_threshold_high,
                  pl_peak_detect_default_params.scene_threshold_high);
  EXPECT_FLOAT_EQ(peakParams->percentile, pl_peak_detect_default_params.percentile);
  EXPECT_FLOAT_EQ(peakParams->black_cutoff, pl_peak_detect_default_params.black_cutoff);
  EXPECT_EQ(peakParams->allow_delayed, pl_peak_detect_default_params.allow_delayed);
}

TEST(TestLinuxRendererGLColorTranslation, SourceStaticMetadataNeverBecomesQualifiedTargetMetadata)
{
  auto source = DolbyVisionSource(5);
  source.staticMetadata.contentLight = VideoContentLightMetadata{1400, 500};
  const auto request = Request(std::move(source), DolbyVisionReshapeMode::REQUIRED);
  CQualifiedLinuxColorTranslation translation;
  ASSERT_TRUE(translation.Build(Input(request)).success);
  EXPECT_FLOAT_EQ(translation.SourceFrame().color.hdr.max_cll, 1400.0F);
  EXPECT_FLOAT_EQ(translation.SourceFrame().color.hdr.max_fall, 500.0F);
  EXPECT_FLOAT_EQ(translation.TargetFrame().color.hdr.max_luma, 600.0F);
  EXPECT_FLOAT_EQ(translation.TargetFrame().color.hdr.max_cll, 0.0F);
  EXPECT_FLOAT_EQ(translation.TargetFrame().color.hdr.max_fall, 0.0F);
}
