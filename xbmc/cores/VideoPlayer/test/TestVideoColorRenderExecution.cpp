/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/VideoColorRenderExecution.h"
#include "cores/VideoPlayer/VideoRenderers/VideoColorRenderDiagnostics.h"

#include <gtest/gtest.h>

using namespace KODI::VIDEO;

namespace
{
VideoColorRenderRequest MakeRequest()
{
  VideoColorRenderRequest request;
  request.identity = {2, 3, 4};
  request.handle = {1, 5};
  request.rendererGeneration = 6;
  request.displayGeneration = 7;
  request.settingsGeneration = 8;
  request.disposition = PolicyDisposition::SUPPORTED;
  request.reason = PolicyReason::NONE;
  request.scanMode = SourceScanMode::PROGRESSIVE;
  request.source.classification = VideoSourceClassification::HDR10;
  request.source.encoding = {AVCOL_PRI_BT2020, AVCOL_TRC_SMPTE2084, AVCOL_SPC_BT2020_NCL,
                             VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};
  request.source.layout.kind = VideoSourceLayoutKind::SOFTWARE_PLANES;
  request.source.layout.decodedWidth = 1920;
  request.source.layout.decodedHeight = 1088;
  request.source.layout.cropBottom = 8;
  request.source.layout.visibleWidth = 1920;
  request.source.layout.visibleHeight = 1080;
  request.source.layout.codedWidth = 1920;
  request.source.layout.codedHeight = 1088;
  request.source.layout.pixelFormat = AV_PIX_FMT_P010LE;
  request.source.layout.planeCount = 2;
  request.source.layout.sampleDepth = 10;
  request.source.layout.storageDepth = 16;
  request.source.layout.packing = {10, 16, 6, VideoSamplePacking::MSB_ALIGNED};
  request.visibleCrop.bottom = 8;
  request.processing.path = ProcessingPath::COLOR_PROCESSOR;
  request.processing.toneMap = ToneMapMode::HDR_TO_SDR;
  request.processing.toneMapMethod = VideoToneMapMethod::HABLE;
  request.processing.toneMapParameter = 1.25;
  request.desiredOutput.encoding = OutputEncoding::SDR_BT709;
  return request;
}

VideoColorBackendLayout MakeBackend()
{
  return {VideoSourceLayoutKind::SOFTWARE_PLANES, 2048, 1088, 2, 10, 16, 6};
}

VideoColorTargetCacheKey MakeKey(const VideoColorRenderRequest& request)
{
  return {request.handle,
          request.identity,
          request.source.layout,
          request.visibleCrop,
          request.processing,
          request.desiredOutput,
          request.rendererGeneration,
          request.displayGeneration,
          request.settingsGeneration,
          9,
          1920,
          1080,
          0x881A};
}
} // namespace

TEST(TestVideoColorRenderExecution, ValidatesExactQualifiedProgressiveRequest)
{
  auto request = MakeRequest();
  EXPECT_TRUE(ValidateVideoColorRenderRequest(request, request.handle, request.identity));

  auto staleHandle = request.handle;
  ++staleHandle.generation;
  EXPECT_FALSE(ValidateVideoColorRenderRequest(request, staleHandle, request.identity));
  auto staleIdentity = request.identity;
  ++staleIdentity.sequence;
  EXPECT_FALSE(ValidateVideoColorRenderRequest(request, request.handle, staleIdentity));
  request.scanMode = SourceScanMode::INTERLACED;
  EXPECT_FALSE(ValidateVideoColorRenderRequest(request, request.handle, request.identity));
}

TEST(TestVideoColorRenderExecution, CropExcludesPaddedAllocationAndValidatesPacking)
{
  const auto request = MakeRequest();
  auto backend = MakeBackend();
  VideoColorCropRectangle crop;
  ASSERT_TRUE(ResolveVideoColorCrop(request, backend, crop));
  EXPECT_EQ(crop.x0, 0U);
  EXPECT_EQ(crop.y0, 0U);
  EXPECT_EQ(crop.x1, 1920U);
  EXPECT_EQ(crop.y1, 1080U);

  backend.bitShift = 0;
  EXPECT_FALSE(ResolveVideoColorCrop(request, backend, crop));
  backend = MakeBackend();
  backend.planeCount = 3;
  EXPECT_FALSE(ResolveVideoColorCrop(request, backend, crop));
  backend = MakeBackend();
  backend.lumaHeight = 1079;
  EXPECT_FALSE(ResolveVideoColorCrop(request, backend, crop));
}

TEST(TestVideoColorRenderExecution, FallbackIsExactAndTriggerQualified)
{
  auto request = MakeRequest();
  EXPECT_FALSE(IsVideoColorFallbackAllowed(request, VideoColorRenderStatus::RENDER_FAILURE));
  request.processing.fallback = {VideoColorFallbackMode::STATIC_HDR10,
                                 VideoColorFallbackTrigger::METADATA_MAPPING_FAILURE};
  EXPECT_TRUE(
      IsVideoColorFallbackAllowed(request, VideoColorRenderStatus::METADATA_MAPPING_FAILURE));
  EXPECT_FALSE(IsVideoColorFallbackAllowed(request, VideoColorRenderStatus::RENDER_FAILURE));
  EXPECT_FALSE(IsVideoColorFallbackAllowed(request, VideoColorRenderStatus::STALE_PRESENTATION));
  EXPECT_FALSE(IsVideoColorFallbackAllowed(
      request, VideoColorRenderStatus::UNSUPPORTED_MANDATORY_PROCESSING));
}

TEST(TestVideoColorRenderExecution, CacheKeyTracksExecutionButIgnoresFrameMetadata)
{
  auto request = MakeRequest();
  const auto original = MakeKey(request);
  auto changed = original;
  changed.layout = request.source.layout;
  EXPECT_TRUE(HasSameVideoColorTargetCacheKey(original, changed));

  changed.output.staticMetadata.contentLight = VideoContentLightMetadata{1000, 400};
  EXPECT_TRUE(HasSameVideoColorTargetCacheKey(original, changed));
  changed = original;
  ++changed.contextGeneration;
  EXPECT_FALSE(HasSameVideoColorTargetCacheKey(original, changed));
  changed = original;
  changed.processing.toneMapParameter = 2.0;
  EXPECT_FALSE(HasSameVideoColorTargetCacheKey(original, changed));
  changed = original;
  ++changed.handle.generation;
  EXPECT_FALSE(HasSameVideoColorTargetCacheKey(original, changed));
  EXPECT_EQ(GetVideoColorTargetCacheMismatch(original, changed),
            VideoColorTargetCacheMismatch::HANDLE);
  EXPECT_STREQ(ToString(GetVideoColorTargetCacheMismatch(original, changed)), "handle");
}

TEST(TestVideoColorRenderExecution, ResultCopiesExactQualification)
{
  const auto request = MakeRequest();
  const auto result = MakeVideoColorRenderResult(request, VideoColorRenderStatus::RENDER_FAILURE);
  EXPECT_EQ(result.status, VideoColorRenderStatus::RENDER_FAILURE);
  EXPECT_EQ(result.handle, request.handle);
  EXPECT_EQ(result.identity.sequence, request.identity.sequence);
  EXPECT_EQ(result.rendererGeneration, request.rendererGeneration);
  EXPECT_EQ(result.displayGeneration, request.displayGeneration);
  EXPECT_EQ(result.settingsGeneration, request.settingsGeneration);
}

TEST(TestVideoColorRenderExecution, DiagnosticsAreTransitionOnlyAndGenerationQualified)
{
  auto request = MakeRequest();
  RENDERER::ColorRenderDiagnosticState state;
  EXPECT_TRUE(RENDERER::BeginColorRequestDiagnostics(state, request));
  EXPECT_FALSE(RENDERER::BeginColorRequestDiagnostics(state, request));

  const RENDERER::ColorExecutionDiagnostic success{VideoColorRenderStatus::SUCCESS,
                                                   RENDERER::ColorExecutionReason::NONE,
                                                   RENDERER::ColorExecutionStage::TARGET_DRAW};
  EXPECT_TRUE(RENDERER::RecordColorExecutionDiagnostic(state, request, success));
  EXPECT_FALSE(RENDERER::RecordColorExecutionDiagnostic(state, request, success));

  auto stale = request;
  ++stale.handle.generation;
  EXPECT_FALSE(RENDERER::RecordColorExecutionDiagnostic(
      state, stale,
      {VideoColorRenderStatus::RENDER_FAILURE,
       RENDERER::ColorExecutionReason::PL_RENDER_IMAGE_FAILED,
       RENDERER::ColorExecutionStage::LIBPLACEBO_RENDER}));
  EXPECT_EQ(state.execution, success);
}

TEST(TestVideoColorRenderExecution, DiagnosticsDistinguishCacheAndFinalDrawStages)
{
  const auto request = MakeRequest();
  RENDERER::ColorRenderDiagnosticState state;
  ASSERT_TRUE(RENDERER::BeginColorRequestDiagnostics(state, request));
  EXPECT_TRUE(
      RENDERER::RecordColorCacheDiagnostic(state, request, RENDERER::ColorCacheEvent::CREATE));
  EXPECT_TRUE(
      RENDERER::RecordColorCacheDiagnostic(state, request, RENDERER::ColorCacheEvent::REUSE_FIRST));
  EXPECT_FALSE(
      RENDERER::RecordColorCacheDiagnostic(state, request, RENDERER::ColorCacheEvent::REUSE_FIRST));
  EXPECT_TRUE(RENDERER::RecordColorCompositeDiagnostic(
      state, request, RENDERER::ColorCompositeStage::TARGET_SELECTED));
  EXPECT_TRUE(RENDERER::RecordColorCompositeDiagnostic(
      state, request, RENDERER::ColorCompositeStage::TARGET_BOUND));
  EXPECT_TRUE(RENDERER::RecordColorCompositeDiagnostic(
      state, request, RENDERER::ColorCompositeStage::QUAD_DRAW_EXECUTED));
  EXPECT_TRUE(RENDERER::RecordColorCompositeDiagnostic(
      state, request, RENDERER::ColorCompositeStage::TARGET_DRAW_SUCCEEDED));
  EXPECT_TRUE(RENDERER::RecordColorCompositeDiagnostic(
      state, request, RENDERER::ColorCompositeStage::RENDER_UPDATE_COMPLETE));
  EXPECT_FALSE(RENDERER::RecordColorCompositeDiagnostic(
      state, request, RENDERER::ColorCompositeStage::RENDER_UPDATE_COMPLETE));
}

TEST(TestVideoColorRenderExecution, MandatoryP5HasNoFallbackAttempt)
{
  auto request = MakeRequest();
  request.source.classification = VideoSourceClassification::DOLBY_VISION_PROFILE_5;
  request.processing.dolbyVisionReshape = DolbyVisionReshapeMode::REQUIRED;
  request.processing.fallback = {};
  EXPECT_FALSE(IsVideoColorFallbackAllowed(request, VideoColorRenderStatus::SOURCE_IMPORT_FAILURE));
  EXPECT_FALSE(
      IsVideoColorFallbackAllowed(request, VideoColorRenderStatus::METADATA_MAPPING_FAILURE));
  EXPECT_FALSE(IsVideoColorFallbackAllowed(request, VideoColorRenderStatus::RENDER_FAILURE));
  EXPECT_FALSE(
      IsVideoColorFallbackAllowed(request, VideoColorRenderStatus::TARGET_RESOURCE_FAILURE));
}
