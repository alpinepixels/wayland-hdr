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
  request.rendererExecutionGeneration = 7;
  request.displayGeneration = 7;
  request.settingsGeneration = 8;
  request.disposition = PolicyDisposition::SUPPORTED;
  request.execution = ColorExecutionDisposition::QUALIFIED;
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
  request.importedLayout = {
      2, 2, {{{1, 0, 0}, {2, 1, 1}, {}}}, {10, 16, 6, VideoSamplePacking::MSB_ALIGNED}};
  request.processing.path = ProcessingPath::COLOR_PROCESSOR;
  request.processing.toneMap = ToneMapMode::HDR_TO_SDR;
  request.processing.colorMap.mode = VideoColorMapMode::EXPLICIT_TONE_MAP;
  request.processing.colorMap.toneMapMethod = VideoToneMapMethod::HABLE;
  request.processing.colorMap.toneMapParameter = 1.0;
  request.desiredOutput.encoding = OutputEncoding::SDR_BT709;
  request.desiredOutput.mode = VideoOutputMode::SDR;
  return request;
}

VideoColorBackendLayout MakeBackend()
{
  VideoColorBackendLayout backend;
  backend.kind = VideoSourceLayoutKind::SOFTWARE_PLANES;
  backend.importedTextureCount = 2;
  backend.libplaceboPlaneCount = 2;
  backend.planes = {{{2048, 1088, 1}, {1024, 544, 2}, {}}};
  backend.sampleDepth = 10;
  backend.storageDepth = 16;
  backend.bitShift = 6;
  return backend;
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
          request.rendererExecutionGeneration,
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


TEST(TestVideoColorRenderExecution,
     FieldAwareTransportAcceptsInterlacedWhileGenericTransportRemainsProgressive)
{
  auto request = MakeRequest();
  request.scanMode = SourceScanMode::INTERLACED;
  const auto scan = MakeVideoSourceScanStateFromFrame(true, true);
  request.fieldRequirement = MakeVideoFieldProcessingRequirement(
      scan, MakeVideoExecutionScanStateFromSource(scan),
      MakeVideoSourceTemporalState(25, 1, false, false, 0),
      VideoScanDeinterlaceIntent::RENDER_BOB);

  EXPECT_FALSE(
      ValidateVideoColorRenderRequestTransport(
          request, request.handle, request.identity));

  EXPECT_TRUE(
      ValidateVideoColorRenderRequestTransportFieldAware(
          request, request.handle, request.identity));

  request.scanMode = static_cast<SourceScanMode>(99);

  EXPECT_FALSE(
      ValidateVideoColorRenderRequestTransportFieldAware(
          request, request.handle, request.identity));
}

TEST(TestVideoColorRenderExecution, RejectsNonExecutableDispositionsAndDirectProcessing)
{
  auto request = MakeRequest();
  EXPECT_TRUE(ValidateVideoColorRenderRequestTransport(
      request, request.handle, request.identity));

  request.execution = ColorExecutionDisposition::DIRECT;
  EXPECT_FALSE(ValidateVideoColorRenderRequestTransport(
      request, request.handle, request.identity));

  request.execution = ColorExecutionDisposition::REJECT;
  request.disposition = PolicyDisposition::UNSUPPORTED;
  EXPECT_FALSE(ValidateVideoColorRenderRequestTransport(
      request, request.handle, request.identity));

  request.execution = ColorExecutionDisposition::QUALIFIED;
  request.disposition = PolicyDisposition::SUPPORTED;
  request.processing.path = ProcessingPath::DIRECT;
  EXPECT_FALSE(ValidateVideoColorRenderRequestTransport(
      request, request.handle, request.identity));
}

TEST(TestVideoColorRenderExecution, AcceptsOnlyDefinedQualifiedSafeFallback)
{
  auto request = MakeRequest();
  request.execution = ColorExecutionDisposition::SAFE_FALLBACK;
  request.disposition = PolicyDisposition::SAFE_FALLBACK;
  request.safeFallbackExecution = SafeFallbackExecution::QUALIFIED_PROCESSING;
  EXPECT_TRUE(ValidateVideoColorRenderRequestTransport(
      request, request.handle, request.identity));

  request.safeFallbackExecution = SafeFallbackExecution::DIRECT_PRESENTATION;
  EXPECT_FALSE(ValidateVideoColorRenderRequestTransport(
      request, request.handle, request.identity));
}

TEST(TestVideoColorRenderExecution, QualifiedPqOutputRequiresOwnedTargetLuminance)
{
  auto request = MakeRequest();
  request.desiredOutput.encoding = OutputEncoding::PQ_BT2020;
  request.desiredOutput.mode = VideoOutputMode::HDR_PQ;
  request.processing.toneMap = ToneMapMode::NONE;
  request.processing.colorMap = {VideoColorMapMode::DISPLAY_PEAK_ADAPTATION};
  request.desiredOutput.renderTarget.peakLuminanceNits = 1000.0F;
  request.desiredOutput.renderTarget.minimumLuminanceNits = 0.001F;
  request.desiredOutput.renderTarget.luminanceSource =
      HdrOutputLuminanceSource::PLATFORM_FALLBACK;
  EXPECT_TRUE(ValidateVideoColorRenderRequest(request, request.handle, request.identity));

  request.desiredOutput.renderTarget.peakLuminanceNits.reset();
  EXPECT_FALSE(ValidateVideoColorRenderRequest(request, request.handle, request.identity));
}

TEST(TestVideoColorRenderExecution, SdrOutputRejectsStaticHdrMetadata)
{
  auto request = MakeRequest();
  request.desiredOutput.outputSignal.staticMetadata.contentLight =
      VideoContentLightMetadata{1000, 400};
  request.desiredOutput.outputSignal.decision =
      OutputStaticMetadataDecision::PRESERVE_EQUIVALENT_SOURCE;
  request.desiredOutput.outputSignal.equivalence = OutputMetadataEquivalence::PROVEN_SOURCE;
  EXPECT_FALSE(IsVideoColorOutputStateValid(request.desiredOutput));

  request.desiredOutput.outputSignal = {};
  VideoMasteringDisplayMetadata mastering;
  mastering.luminance = VideoMasteringDisplayLuminance{{0, 1}, {1000, 1}};
  request.desiredOutput.outputSignal.staticMetadata.masteringDisplay = mastering;
  request.desiredOutput.outputSignal.decision =
      OutputStaticMetadataDecision::PRESERVE_EQUIVALENT_SOURCE;
  request.desiredOutput.outputSignal.equivalence = OutputMetadataEquivalence::PROVEN_SOURCE;
  EXPECT_FALSE(IsVideoColorOutputStateValid(request.desiredOutput));
}

TEST(TestVideoColorRenderExecution, StableOutputLuminanceDoesNotChangeTargetCacheKey)
{
  auto request = MakeRequest();
  request.desiredOutput.encoding = OutputEncoding::PQ_BT2020;
  request.desiredOutput.mode = VideoOutputMode::HDR_PQ;
  request.desiredOutput.renderTarget.peakLuminanceNits = 1000.0F;
  request.desiredOutput.renderTarget.luminanceSource =
      HdrOutputLuminanceSource::PLATFORM_FALLBACK;
  const auto first = MakeKey(request);
  const auto repeated = MakeKey(request);
  EXPECT_TRUE(HasSameVideoColorTargetCacheKey(first, repeated));

  auto changed = repeated;
  ++changed.displayGeneration;
  EXPECT_FALSE(HasSameVideoColorTargetCacheKey(first, changed));
  EXPECT_EQ(GetVideoColorTargetCacheMismatch(first, changed),
            VideoColorTargetCacheMismatch::DISPLAY_GENERATION);
}

TEST(TestVideoColorRenderExecution, DirectHdr10ProcessingCannotFormExecutableRequest)
{
  auto request = MakeRequest();
  request.processing = {ProcessingPath::DIRECT};
  request.processing.colorMap.mode = VideoColorMapMode::DISPLAY_PEAK_ADAPTATION;
  request.processing.fallback = {VideoColorFallbackMode::LEGACY_DIRECT,
                                 VideoColorFallbackTrigger::RENDER_FAILURE};
  request.desiredOutput.encoding = OutputEncoding::PQ_BT2020;
  request.desiredOutput.mode = VideoOutputMode::HDR_PQ;
  request.desiredOutput.renderTarget.peakLuminanceNits = 1000.0F;
  request.desiredOutput.renderTarget.luminanceSource =
      HdrOutputLuminanceSource::PLATFORM_FALLBACK;
  EXPECT_EQ(GetVideoColorProcessingInvalidReason(request.processing),
            VideoColorProcessingInvalidReason::NONE);
  EXPECT_FALSE(ValidateVideoColorRenderRequest(request, request.handle, request.identity));
}

TEST(TestVideoColorRenderExecution, RejectsContradictoryColorMapStates)
{
  auto request = MakeRequest();
  request.processing.colorMap.mode = VideoColorMapMode::LIBPLACEBO_DEFAULTS;
  EXPECT_FALSE(IsVideoColorProcessingStateValid(request.processing));

  request.processing.colorMap.mode = VideoColorMapMode::EXPLICIT_TONE_MAP;
  request.processing.colorMap.toneMapMethod = VideoToneMapMethod::OFF;
  EXPECT_FALSE(IsVideoColorProcessingStateValid(request.processing));

  request.processing.colorMap.toneMapMethod = VideoToneMapMethod::HABLE;
  request.processing.colorMap.peakDetection = VideoPeakDetectionMode::ENABLED;
  EXPECT_TRUE(IsVideoColorProcessingStateValid(request.processing));

  request.processing.colorMap.peakDetection = static_cast<VideoPeakDetectionMode>(99);
  EXPECT_EQ(GetVideoColorProcessingInvalidReason(request.processing),
            VideoColorProcessingInvalidReason::INVALID_PEAK_DETECTION_MODE);

  request.processing.colorMap.peakDetection = VideoPeakDetectionMode::DISABLED;
  request.processing.colorMap.toneMapMethod = static_cast<VideoToneMapMethod>(99);
  EXPECT_EQ(GetVideoColorProcessingInvalidReason(request.processing),
            VideoColorProcessingInvalidReason::INVALID_TONE_MAP_METHOD);
}

TEST(TestVideoColorRenderExecution, RejectsUnsupportedExplicitToneMapParameters)
{
  auto request = MakeRequest();
  request.processing.colorMap.toneMapMethod = VideoToneMapMethod::REINHARD;
  for (const double parameter : {VIDEO_REINHARD_CONTRAST_MIN,
                                 VIDEO_REINHARD_CONTRAST_DEFAULT,
                                 VIDEO_REINHARD_CONTRAST_MAX})
  {
    request.processing.colorMap.toneMapParameter = parameter;
    EXPECT_EQ(GetVideoColorProcessingInvalidReason(request.processing),
              VideoColorProcessingInvalidReason::NONE);
  }

  for (const double parameter : {0.0009, 0.991, 1.0})
  {
    request.processing.colorMap.toneMapParameter = parameter;
    EXPECT_EQ(GetVideoColorProcessingInvalidReason(request.processing),
              VideoColorProcessingInvalidReason::UNSUPPORTED_TONE_MAP_PARAMETER);
    EXPECT_FALSE(ValidateVideoColorRenderRequest(request, request.handle, request.identity));
  }

  request.processing.colorMap.toneMapMethod = VideoToneMapMethod::HABLE;
  request.processing.colorMap.toneMapParameter = 0.5;
  EXPECT_EQ(GetVideoColorProcessingInvalidReason(request.processing),
            VideoColorProcessingInvalidReason::UNSUPPORTED_TONE_MAP_PARAMETER);
  request.processing.colorMap.toneMapParameter = 1.0;
  EXPECT_EQ(GetVideoColorProcessingInvalidReason(request.processing),
            VideoColorProcessingInvalidReason::NONE);
}

TEST(TestVideoColorRenderExecution, DefaultProcessingReportsUnspecifiedPath)
{
  const VideoProcessingColorState processing;
  EXPECT_EQ(GetVideoColorProcessingInvalidReason(processing),
            VideoColorProcessingInvalidReason::PROCESSING_PATH_UNSPECIFIED);
  EXPECT_FALSE(IsVideoColorProcessingStateValid(processing));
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
  backend.importedTextureCount = 3;
  EXPECT_FALSE(ResolveVideoColorCrop(request, backend, crop));
  backend = MakeBackend();
  backend.planes[0].height = 1079;
  EXPECT_FALSE(ResolveVideoColorCrop(request, backend, crop));
}

TEST(TestVideoColorRenderExecution, ImportedPlaneTopologyIsDistinctFromSemanticPlanes)
{
  auto request = MakeRequest();
  auto backend = MakeBackend();
  VideoColorCropRectangle crop;

  request.source.layout.pixelFormat = AV_PIX_FMT_NV12;
  request.source.layout.sampleDepth = 8;
  request.source.layout.storageDepth = 8;
  request.source.layout.packing = {8, 8, 0, VideoSamplePacking::LSB_ALIGNED};
  request.importedLayout.packing = request.source.layout.packing;
  backend.sampleDepth = 8;
  backend.storageDepth = 8;
  backend.bitShift = 0;
  EXPECT_TRUE(ResolveVideoColorCrop(request, backend, crop));

  request.source.layout.pixelFormat = AV_PIX_FMT_P010LE;
  request.source.layout.sampleDepth = 10;
  request.source.layout.storageDepth = 16;
  request.source.layout.packing = {10, 16, 6, VideoSamplePacking::MSB_ALIGNED};
  request.importedLayout.packing = request.source.layout.packing;
  backend.sampleDepth = 10;
  backend.storageDepth = 16;
  backend.bitShift = 6;
  EXPECT_TRUE(ResolveVideoColorCrop(request, backend, crop));
  EXPECT_EQ(request.importedLayout.importedTextureCount, 2);
  EXPECT_EQ(request.importedLayout.planes[1].componentCount, 2);

  request.source.layout.pixelFormat = AV_PIX_FMT_YUV420P10LE;
  request.source.layout.planeCount = 3;
  request.importedLayout = {
      3, 3, {{{1, 0, 0}, {1, 1, 1}, {1, 1, 1}}}, {10, 16, 6, VideoSamplePacking::MSB_ALIGNED}};
  backend.importedTextureCount = 3;
  backend.libplaceboPlaneCount = 3;
  backend.planes[1].componentCount = 1;
  backend.planes[2] = {1024, 544, 1};
  EXPECT_TRUE(ResolveVideoColorCrop(request, backend, crop));

  request.source.layout.pixelFormat = AV_PIX_FMT_RGBA;
  request.source.layout.planeCount = 1;
  request.source.layout.sampleDepth = 8;
  request.source.layout.storageDepth = 8;
  request.source.layout.packing = {8, 8, 0, VideoSamplePacking::LSB_ALIGNED};
  request.importedLayout = {
      1, 1, {{{4, 0, 0}, {}, {}}}, {8, 8, 0, VideoSamplePacking::LSB_ALIGNED}};
  backend.importedTextureCount = 1;
  backend.libplaceboPlaneCount = 1;
  backend.planes = {{{2048, 1088, 4}, {}, {}}};
  backend.sampleDepth = 8;
  backend.storageDepth = 8;
  backend.bitShift = 0;
  EXPECT_TRUE(ResolveVideoColorCrop(request, backend, crop));
}

TEST(TestVideoColorRenderExecution, ChromaCropUsesRoundedSubsampledAllocation)
{
  auto request = MakeRequest();
  auto backend = MakeBackend();
  request.source.layout.decodedWidth = 1919;
  request.source.layout.decodedHeight = 1081;
  request.source.layout.visibleWidth = 1919;
  request.source.layout.visibleHeight = 1081;
  request.source.layout.cropBottom = 0;
  request.visibleCrop.bottom = 0;
  backend.planes[1] = {960, 541, 2};
  VideoColorCropRectangle crop;
  EXPECT_TRUE(ResolveVideoColorCrop(request, backend, crop));
  backend.planes[1].width = 959;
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

  changed.output.outputSignal = {
      OutputStaticMetadataDecision::PRESERVE_EQUIVALENT_SOURCE,
      OutputMetadataEquivalence::PROVEN_SOURCE,
      {{}, VideoContentLightMetadata{1000, 400}}};
  EXPECT_TRUE(HasSameVideoColorTargetCacheKey(original, changed));
  request.source.dolbyVisionLuminance = {true, 7, 3079, 0.75F, std::nullopt};
  EXPECT_TRUE(HasSameVideoColorTargetCacheKey(original, MakeKey(request)));
  changed = original;
  ++changed.contextGeneration;
  EXPECT_FALSE(HasSameVideoColorTargetCacheKey(original, changed));
  changed = original;
  changed.processing.colorMap.toneMapParameter = 2.0;
  EXPECT_FALSE(HasSameVideoColorTargetCacheKey(original, changed));
  changed = original;
  ++changed.handle.generation;
  EXPECT_FALSE(HasSameVideoColorTargetCacheKey(original, changed));
  EXPECT_EQ(GetVideoColorTargetCacheMismatch(original, changed),
            VideoColorTargetCacheMismatch::HANDLE);
  EXPECT_STREQ(ToString(GetVideoColorTargetCacheMismatch(original, changed)), "handle");

  changed = original;
  ++changed.rendererExecutionGeneration;
  EXPECT_FALSE(HasSameVideoColorTargetCacheKey(original, changed));
  EXPECT_EQ(GetVideoColorTargetCacheMismatch(original, changed),
            VideoColorTargetCacheMismatch::RENDERER_EXECUTION_GENERATION);
  EXPECT_STREQ(ToString(GetVideoColorTargetCacheMismatch(original, changed)),
               "renderer-execution-generation");
}

TEST(TestVideoColorRenderExecution, ResultCopiesExactQualification)
{
  const auto request = MakeRequest();
  const auto result = MakeVideoColorRenderResult(request, VideoColorRenderStatus::RENDER_FAILURE);
  EXPECT_EQ(result.status, VideoColorRenderStatus::RENDER_FAILURE);
  EXPECT_EQ(result.handle, request.handle);
  EXPECT_EQ(result.identity.sequence, request.identity.sequence);
  EXPECT_EQ(result.rendererGeneration, request.rendererGeneration);
  EXPECT_EQ(result.rendererExecutionGeneration, request.rendererExecutionGeneration);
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

TEST(TestVideoColorRenderExecution, IdenticalFailuresRateLimitAcrossFrameIdentities)
{
  auto request = MakeRequest();
  RENDERER::ColorExecutionRateState state;
  const RENDERER::ColorExecutionDiagnostic failure{
      VideoColorRenderStatus::INVALID_REQUEST,
      RENDERER::ColorExecutionReason::INVALID_PROCESSING_STATE,
      RENDERER::ColorExecutionStage::REQUEST_VALIDATION};

  EXPECT_EQ(RENDERER::ObserveColorExecution(state, request, failure, 3).decision,
            RENDERER::ColorExecutionLogDecision::FIRST);
  ++request.identity.sequence;
  ++request.handle.generation;
  EXPECT_EQ(RENDERER::ObserveColorExecution(state, request, failure, 3).decision,
            RENDERER::ColorExecutionLogDecision::SUPPRESS);
  ++request.identity.sequence;
  ++request.handle.generation;
  EXPECT_EQ(RENDERER::ObserveColorExecution(state, request, failure, 3).decision,
            RENDERER::ColorExecutionLogDecision::SUPPRESS);
  ++request.identity.sequence;
  ++request.handle.generation;
  const auto periodic = RENDERER::ObserveColorExecution(state, request, failure, 3);
  EXPECT_EQ(periodic.decision, RENDERER::ColorExecutionLogDecision::PERIODIC);
  EXPECT_EQ(periodic.suppressed, 3U);
  EXPECT_EQ(periodic.firstIdentity.sequence, 3U);
  EXPECT_EQ(periodic.firstHandle.generation, 5U);

  const RENDERER::ColorExecutionDiagnostic success{
      VideoColorRenderStatus::SUCCESS, RENDERER::ColorExecutionReason::NONE,
      RENDERER::ColorExecutionStage::LIBPLACEBO_RENDER};
  EXPECT_EQ(RENDERER::ObserveColorExecution(state, request, success, 3).decision,
            RENDERER::ColorExecutionLogDecision::RECOVERY);
}

TEST(TestVideoColorRenderExecution, FailureAndFallbackDiagnosticsAreRateLimitedIndependently)
{
  const auto request = MakeRequest();
  RENDERER::ColorExecutionRateState rateState;
  RENDERER::ColorRenderDiagnosticState slotState;
  ASSERT_TRUE(RENDERER::BeginColorRequestDiagnostics(slotState, request));
  const RENDERER::ColorExecutionDiagnostic failure{
      VideoColorRenderStatus::SOURCE_IMPORT_FAILURE,
      RENDERER::ColorExecutionReason::PLANE_COUNT_MISMATCH,
      RENDERER::ColorExecutionStage::CROP_VALIDATION};
  const RENDERER::ColorExecutionDiagnostic fallback{
      VideoColorRenderStatus::SAFE_FALLBACK_USED, RENDERER::ColorExecutionReason::NONE,
      RENDERER::ColorExecutionStage::FALLBACK_EXECUTION};

  EXPECT_TRUE(RENDERER::RecordColorExecutionDiagnostic(slotState, request, failure));
  EXPECT_EQ(RENDERER::ObserveColorExecution(rateState, request, failure).decision,
            RENDERER::ColorExecutionLogDecision::FIRST);
  EXPECT_TRUE(RENDERER::RecordColorExecutionDiagnostic(slotState, request, fallback));
  EXPECT_EQ(RENDERER::ObserveColorExecution(rateState, request, fallback).decision,
            RENDERER::ColorExecutionLogDecision::FIRST);
  EXPECT_FALSE(RENDERER::RecordColorExecutionDiagnostic(slotState, request, failure));
  EXPECT_FALSE(RENDERER::RecordColorExecutionDiagnostic(slotState, request, fallback));

  auto next = request;
  ++next.identity.sequence;
  ++next.handle.generation;
  EXPECT_EQ(RENDERER::ObserveColorExecution(rateState, next, failure).decision,
            RENDERER::ColorExecutionLogDecision::SUPPRESS);
  EXPECT_EQ(RENDERER::ObserveColorExecution(rateState, next, fallback).decision,
            RENDERER::ColorExecutionLogDecision::SUPPRESS);

  const RENDERER::ColorExecutionDiagnostic success{
      VideoColorRenderStatus::SUCCESS, RENDERER::ColorExecutionReason::NONE,
      RENDERER::ColorExecutionStage::LIBPLACEBO_RENDER};
  EXPECT_EQ(RENDERER::ObserveColorExecution(rateState, next, success).decision,
            RENDERER::ColorExecutionLogDecision::RECOVERY);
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

TEST(TestVideoColorRenderExecution, ColorSpaceContractLogsOnlySemanticChanges)
{
  RENDERER::ColorSpaceContractDiagnostic first;
  first.sourceClassification = VideoSourceClassification::DOLBY_VISION_PROFILE_5;
  first.dolbyVisionProfile = 5;
  first.sourceSystem = 9;
  first.sourceMinLuma = 0.0001F;
  first.sourceMaxLuma = 1000.0F;
  first.ownedSourceMinimumPq = 64;
  first.ownedSourceMaximumPq = 3079;
  first.ownedMaximumPqY = 0.75F;
  first.sourceAveragePqY = 0.25F;
  first.ownedAveragePqY = 0.25F;
  first.desiredOutput = OutputEncoding::PQ_BT2020;
  first.outputMode = VideoOutputMode::HDR_PQ;
  first.targetMaxLuma = 750.0F;
  first.desiredTargetPeakLuminanceNits = 750.0F;
  first.displayPeakLuminanceNits = 750.0F;
  first.targetPeakSource = RENDERER::ColorTargetPeakSource::ACTIVE_DISPLAY;

  std::optional<RENDERER::ColorSpaceContractDiagnostic> recorded;
  EXPECT_TRUE(RENDERER::RecordColorSpaceContractDiagnostic(recorded, first));
  EXPECT_FALSE(RENDERER::RecordColorSpaceContractDiagnostic(recorded, first));

  auto changed = first;
  changed.sourceMaxPqY = 0.8F;
  EXPECT_TRUE(RENDERER::RecordColorSpaceContractDiagnostic(recorded, changed));
  EXPECT_FALSE(RENDERER::RecordColorSpaceContractDiagnostic(recorded, changed));

  changed.sourceAveragePqY = 0.2F;
  changed.ownedAveragePqY = 0.2F;
  EXPECT_TRUE(RENDERER::RecordColorSpaceContractDiagnostic(recorded, changed));
  EXPECT_FALSE(RENDERER::RecordColorSpaceContractDiagnostic(recorded, changed));

  changed.targetMaxLuma = 1000.0F;
  changed.targetPeakSource = RENDERER::ColorTargetPeakSource::PLATFORM_FALLBACK;
  EXPECT_TRUE(RENDERER::RecordColorSpaceContractDiagnostic(recorded, changed));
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
