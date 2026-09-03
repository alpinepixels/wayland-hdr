/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/VideoPlayer/VideoColorReconfiguration.h"

#include <gtest/gtest.h>

using namespace KODI::VIDEO;

namespace
{
VideoSourceColorState Source()
{
  VideoSourceColorState source;
  source.classification = VideoSourceClassification::HDR10;
  source.layout.kind = VideoSourceLayoutKind::SOFTWARE_PLANES;
  source.layout.decodedWidth = 1920;
  source.layout.decodedHeight = 1080;
  source.layout.visibleWidth = 1920;
  source.layout.visibleHeight = 1080;
  source.layout.codedWidth = 1920;
  source.layout.codedHeight = 1088;
  source.layout.pixelFormat = AV_PIX_FMT_YUV420P10LE;
  source.layout.planeCount = 3;
  source.layout.sampleDepth = 10;
  source.layout.storageDepth = 16;
  source.encoding.primaries = AVCOL_PRI_BT2020;
  source.encoding.transfer = AVCOL_TRC_SMPTE2084;
  source.encoding.matrix = AVCOL_SPC_BT2020_NCL;
  source.encoding.range = VideoColorRange::LIMITED;
  return source;
}

VideoColorPolicyResult Policy()
{
  VideoColorPolicyResult policy;
  policy.disposition = PolicyDisposition::SUPPORTED;
  policy.reason = PolicyReason::NONE;
  policy.processing.path = ProcessingPath::DIRECT;
  policy.desiredOutput.encoding = OutputEncoding::PQ_BT2020;
  policy.desiredOutput.mode = VideoOutputMode::HDR_PQ;
  policy.desiredOutput.renderTarget.peakLuminanceNits = 1000.0F;
  policy.desiredOutput.renderTarget.luminanceSource =
      HdrOutputLuminanceSource::PLATFORM_FALLBACK;
  policy.rendererGeneration = 3;
  policy.displayGeneration = 5;
  policy.settingsGeneration = 7;
  return policy;
}

VideoColorPolicySettings Settings()
{
  VideoColorPolicySettings settings;
  settings.generation = 7;
  settings.toneMapMethod = VideoToneMapMethod::HABLE;
  settings.toneMapParameter = 1.25F;
  return settings;
}

VideoColorReconfigurationState State()
{
  const auto source = Source();
  const auto policy = Policy();
  const auto settings = Settings();
  return {MakeVideoSourceLayoutKey(source.layout, VideoSourceResourceClass::SOFTWARE_PLANES),
          MakeVideoFrameColorMetadataKey(source, SourceScanMode::PROGRESSIVE),
          MakeVideoProcessingKey(policy, settings), MakeVideoOutputContractKey(policy)};
}

void ExpectOnly(const VideoColorReconfigurationPlan& plan,
                ColorReconfigurationClass frame,
                ColorReconfigurationClass processing,
                ColorReconfigurationClass renderer,
                ColorReconfigurationClass output)
{
  EXPECT_EQ(plan.frameAction, frame);
  EXPECT_EQ(plan.processingAction, processing);
  EXPECT_EQ(plan.rendererAction, renderer);
  EXPECT_EQ(plan.outputAction, output);
}
} // namespace

TEST(TestVideoColorReconfiguration, IdenticalComparisonIsDeterministicAndSymmetric)
{
  const auto state = State();
  const auto first = ClassifyVideoColorReconfiguration(state, state);
  const auto second = ClassifyVideoColorReconfiguration(state, state);
  ExpectOnly(first, ColorReconfigurationClass::NONE, ColorReconfigurationClass::NONE,
             ColorReconfigurationClass::NONE, ColorReconfigurationClass::NONE);
  ExpectOnly(second, first.frameAction, first.processingAction, first.rendererAction,
             first.outputAction);
}

TEST(TestVideoColorReconfiguration, AxesAreIndependent)
{
  const auto current = State();

  auto frame = current;
  frame.frameMetadata.staticMetadata.contentLight = VideoContentLightMetadata{1000, 400};
  ExpectOnly(ClassifyVideoColorReconfiguration(current, frame),
             ColorReconfigurationClass::FRAME_METADATA_UPDATE, ColorReconfigurationClass::NONE,
             ColorReconfigurationClass::NONE, ColorReconfigurationClass::NONE);

  auto processing = current;
  processing.processing.state.colorMap.toneMapParameter = 2.0;
  ExpectOnly(ClassifyVideoColorReconfiguration(current, processing),
             ColorReconfigurationClass::NONE,
             ColorReconfigurationClass::PROCESSING_PARAMETER_UPDATE,
             ColorReconfigurationClass::NONE, ColorReconfigurationClass::NONE);

  processing = current;
  processing.processing.state.colorMap.mode = VideoColorMapMode::DISPLAY_PEAK_ADAPTATION;
  ExpectOnly(ClassifyVideoColorReconfiguration(current, processing),
             ColorReconfigurationClass::NONE,
             ColorReconfigurationClass::PROCESSING_PARAMETER_UPDATE,
             ColorReconfigurationClass::NONE, ColorReconfigurationClass::NONE);

  auto layout = current;
  ++layout.sourceLayout.allocationWidth;
  ExpectOnly(ClassifyVideoColorReconfiguration(current, layout), ColorReconfigurationClass::NONE,
             ColorReconfigurationClass::NONE, ColorReconfigurationClass::RENDERER_RECONFIGURE,
             ColorReconfigurationClass::NONE);

  auto output = current;
  output.output.state.renderTarget.peakLuminanceNits = 500.0F;
  ExpectOnly(ClassifyVideoColorReconfiguration(current, output), ColorReconfigurationClass::NONE,
             ColorReconfigurationClass::NONE, ColorReconfigurationClass::NONE,
             ColorReconfigurationClass::OUTPUT_CONTRACT_CHANGE);
}

TEST(TestVideoColorReconfiguration, MetadataKindsNeverChangeResourceLayout)
{
  const auto current = State();
  auto proposed = current;
  proposed.frameMetadata.staticMetadata.contentLight = VideoContentLightMetadata{900, 300};
  proposed.frameMetadata.dynamicMetadata.hdr10Plus = {
      DynamicMetadataStatus::VALID, DynamicMetadataRole::PRIMARY, true, {1, 2, 3}};
  proposed.frameMetadata.dynamicMetadata.dolbyVisionRpu = {
      DynamicMetadataStatus::VALID, DynamicMetadataRole::PRIMARY, true, {4, 5, 6}};
  proposed.frameMetadata.classification = VideoSourceClassification::DOLBY_VISION_PROFILE_8_1;
  proposed.frameMetadata.dolbyVision = DolbyVisionSourceDescription{};

  const auto forward = ClassifyVideoColorReconfiguration(current, proposed);
  const auto reverse = ClassifyVideoColorReconfiguration(proposed, current);
  EXPECT_EQ(forward.frameAction, ColorReconfigurationClass::FRAME_METADATA_UPDATE);
  EXPECT_EQ(forward.rendererAction, ColorReconfigurationClass::NONE);
  EXPECT_EQ(reverse.frameAction, ColorReconfigurationClass::FRAME_METADATA_UPDATE);
  EXPECT_EQ(reverse.rendererAction, ColorReconfigurationClass::NONE);
}

TEST(TestVideoColorReconfiguration, Hdr10PlusPayloadChangeIsFrameMetadataOnly)
{
  auto current = State();
  current.frameMetadata.classification = VideoSourceClassification::HDR10_PLUS;
  current.frameMetadata.dynamicMetadata.hdr10Plus = {
      DynamicMetadataStatus::VALID, DynamicMetadataRole::PRIMARY, true, {1, 2, 3}};
  current.processing.state.dynamicMetadata = DynamicMetadataMode::PROCESS;
  auto proposed = current;
  proposed.frameMetadata.dynamicMetadata.hdr10Plus.payload = {4, 5, 6, 7};

  ExpectOnly(ClassifyVideoColorReconfiguration(current, proposed),
             ColorReconfigurationClass::FRAME_METADATA_UPDATE, ColorReconfigurationClass::NONE,
             ColorReconfigurationClass::NONE, ColorReconfigurationClass::NONE);
}

TEST(TestVideoColorReconfiguration, Hdr10PlusHandlingModeIsProcessingPolicy)
{
  auto current = State();
  current.frameMetadata.classification = VideoSourceClassification::HDR10_PLUS;
  current.frameMetadata.dynamicMetadata.hdr10Plus = {
      DynamicMetadataStatus::VALID, DynamicMetadataRole::PRIMARY, true, {1, 2, 3}};
  current.processing.state.dynamicMetadata = DynamicMetadataMode::RETAIN_ONLY;
  auto proposed = current;
  proposed.processing.state.dynamicMetadata = DynamicMetadataMode::PROCESS;

  ExpectOnly(ClassifyVideoColorReconfiguration(current, proposed), ColorReconfigurationClass::NONE,
             ColorReconfigurationClass::PROCESSING_PARAMETER_UPDATE,
             ColorReconfigurationClass::NONE, ColorReconfigurationClass::NONE);

  proposed.processing.state.dynamicMetadata = DynamicMetadataMode::NATIVE_OUTPUT;
  proposed.output.outputDynamicMetadata = DynamicMetadataMode::NATIVE_OUTPUT;
  ExpectOnly(ClassifyVideoColorReconfiguration(current, proposed), ColorReconfigurationClass::NONE,
             ColorReconfigurationClass::PROCESSING_PARAMETER_UPDATE,
             ColorReconfigurationClass::NONE, ColorReconfigurationClass::OUTPUT_CONTRACT_CHANGE);
}

TEST(TestVideoColorReconfiguration, DolbyVisionRpuIsFrameMetadataAndReshapeIsProcessing)
{
  auto current = State();
  current.frameMetadata.dynamicMetadata.dolbyVisionRpu = {
      DynamicMetadataStatus::VALID, DynamicMetadataRole::PRIMARY, true, {8, 9, 10}};
  auto proposed = current;
  proposed.frameMetadata.dynamicMetadata.dolbyVisionRpu.payload = {11, 12, 13};
  ExpectOnly(ClassifyVideoColorReconfiguration(current, proposed),
             ColorReconfigurationClass::FRAME_METADATA_UPDATE, ColorReconfigurationClass::NONE,
             ColorReconfigurationClass::NONE, ColorReconfigurationClass::NONE);

  proposed = current;
  proposed.processing.state.path = ProcessingPath::COLOR_PROCESSOR;
  proposed.processing.state.dolbyVisionReshape = DolbyVisionReshapeMode::OPTIONAL_APPLY;
  ExpectOnly(ClassifyVideoColorReconfiguration(current, proposed), ColorReconfigurationClass::NONE,
             ColorReconfigurationClass::PROCESSING_PARAMETER_UPDATE,
             ColorReconfigurationClass::NONE, ColorReconfigurationClass::NONE);
}

TEST(TestVideoColorReconfiguration, FallbackAuthorityIsProcessingPolicy)
{
  const auto current = State();
  auto proposed = current;
  proposed.processing.state.fallback = {VideoColorFallbackMode::STATIC_HDR10,
                                        VideoColorFallbackTrigger::RENDER_FAILURE};
  const auto plan = ClassifyVideoColorReconfiguration(current, proposed);
  EXPECT_EQ(plan.frameAction, ColorReconfigurationClass::NONE);
  EXPECT_EQ(plan.processingAction, ColorReconfigurationClass::PROCESSING_PARAMETER_UPDATE);
  EXPECT_EQ(plan.rendererAction, ColorReconfigurationClass::NONE);
  EXPECT_EQ(plan.outputAction, ColorReconfigurationClass::NONE);
}

TEST(TestVideoColorReconfiguration, ReshapePayloadIsFrameMetadataNotProcessingPolicy)
{
  auto current = State();
  current.frameMetadata.dolbyVisionReshape.status = DolbyVisionReshapeStatus::INVALID;
  auto proposed = current;
  proposed.frameMetadata.dolbyVisionReshape.baseLayerBitDepth = 10;
  const auto plan = ClassifyVideoColorReconfiguration(current, proposed);
  EXPECT_EQ(plan.frameAction, ColorReconfigurationClass::FRAME_METADATA_UPDATE);
  EXPECT_EQ(plan.processingAction, ColorReconfigurationClass::NONE);
  EXPECT_EQ(plan.rendererAction, ColorReconfigurationClass::NONE);
}

TEST(TestVideoColorReconfiguration, DolbyVisionMaximumPqIsFrameMetadataOnly)
{
  auto current = State();
  current.frameMetadata.dolbyVisionLuminance = {true, 7, 3079, 0.5F, std::nullopt};
  auto proposed = current;
  proposed.frameMetadata.dolbyVisionLuminance.maximumPqY = 0.75F;

  ExpectOnly(ClassifyVideoColorReconfiguration(current, proposed),
             ColorReconfigurationClass::FRAME_METADATA_UPDATE, ColorReconfigurationClass::NONE,
             ColorReconfigurationClass::NONE, ColorReconfigurationClass::NONE);
}

TEST(TestVideoColorReconfiguration, DolbyVisionAveragePqIsFrameMetadataOnly)
{
  auto current = State();
  current.frameMetadata.dolbyVisionLuminance = {true, 7, 3079, 0.75F, 0.2F};
  auto proposed = current;
  proposed.frameMetadata.dolbyVisionLuminance.averagePqY = 0.25F;

  ExpectOnly(ClassifyVideoColorReconfiguration(current, proposed),
             ColorReconfigurationClass::FRAME_METADATA_UPDATE, ColorReconfigurationClass::NONE,
             ColorReconfigurationClass::NONE, ColorReconfigurationClass::NONE);
}

TEST(TestVideoColorReconfiguration, DolbyVisionSignalMetadataIsFrameMetadataOnly)
{
  auto current = State();
  current.frameMetadata.dolbyVisionSignal = {DolbyVisionSignalStatus::COMPLETE};
  auto proposed = current;
  proposed.frameMetadata.dolbyVisionSignal.signalEotf = 2084;

  ExpectOnly(ClassifyVideoColorReconfiguration(current, proposed),
             ColorReconfigurationClass::FRAME_METADATA_UPDATE, ColorReconfigurationClass::NONE,
             ColorReconfigurationClass::NONE, ColorReconfigurationClass::NONE);
}

TEST(TestVideoColorReconfiguration, ColorEncodingAndScanModeAreFrameAndProcessingFacts)
{
  const auto current = State();
  auto proposed = current;
  proposed.frameMetadata.classification = VideoSourceClassification::SDR;
  proposed.frameMetadata.encoding.transfer = AVCOL_TRC_BT709;
  proposed.frameMetadata.encoding.primaries = AVCOL_PRI_BT709;
  proposed.frameMetadata.scanMode = SourceScanMode::INTERLACED;
  proposed.processing.state.path = ProcessingPath::COLOR_PROCESSOR;
  proposed.processing.state.toneMap = ToneMapMode::HDR_TO_SDR;
  proposed.output.state.encoding = OutputEncoding::SDR_BT709;
  proposed.output.state.mode = VideoOutputMode::SDR;
  proposed.output.state.renderTarget.peakLuminanceNits.reset();
  proposed.output.state.renderTarget.luminanceSource = HdrOutputLuminanceSource::NONE;

  ExpectOnly(ClassifyVideoColorReconfiguration(current, proposed),
             ColorReconfigurationClass::FRAME_METADATA_UPDATE,
             ColorReconfigurationClass::PROCESSING_PARAMETER_UPDATE,
             ColorReconfigurationClass::NONE, ColorReconfigurationClass::OUTPUT_CONTRACT_CHANGE);
}

TEST(TestVideoColorReconfiguration, CropAndDisplayGeometryDoNotEnterResourceKey)
{
  auto source = Source();
  const auto key =
      MakeVideoSourceLayoutKey(source.layout, VideoSourceResourceClass::SOFTWARE_PLANES);
  source.layout.cropLeft = 8;
  source.layout.cropBottom = 12;
  source.layout.visibleWidth = 1912;
  source.layout.visibleHeight = 1068;
  const auto changed =
      MakeVideoSourceLayoutKey(source.layout, VideoSourceResourceClass::SOFTWARE_PLANES);
  EXPECT_TRUE(HasSameVideoSourceLayoutKey(key, changed));
}

TEST(TestVideoColorReconfiguration, PhysicalLayoutDifferencesReconfigure)
{
  const auto current = State();
  const auto expectReconfigure = [&current](const VideoSourceLayoutKey& layout)
  {
    auto proposed = current;
    proposed.sourceLayout = layout;
    EXPECT_EQ(ClassifyVideoColorReconfiguration(current, proposed).rendererAction,
              ColorReconfigurationClass::RENDERER_RECONFIGURE);
  };

  auto layout = current.sourceLayout;
  ++layout.allocationWidth;
  expectReconfigure(layout);
  layout = current.sourceLayout;
  layout.pixelFormat = AV_PIX_FMT_NV12;
  expectReconfigure(layout);
  layout = current.sourceLayout;
  layout.planeCount = 2;
  expectReconfigure(layout);
  layout = current.sourceLayout;
  layout.storageDepth = 10;
  expectReconfigure(layout);
  layout = current.sourceLayout;
  ++layout.bitShift;
  expectReconfigure(layout);
  layout = current.sourceLayout;
  layout.alignment = VideoSamplePacking::MSB_ALIGNED;
  expectReconfigure(layout);
}

TEST(TestVideoColorReconfiguration, SampleDepthRequiresExplicitResourceSensitivity)
{
  auto source = Source();
  const auto ignored =
      MakeVideoSourceLayoutKey(source.layout, VideoSourceResourceClass::SOFTWARE_PLANES);
  ++source.layout.sampleDepth;
  const auto stillIgnored =
      MakeVideoSourceLayoutKey(source.layout, VideoSourceResourceClass::SOFTWARE_PLANES);
  EXPECT_TRUE(HasSameVideoSourceLayoutKey(ignored, stillIgnored));

  source.layout.sampleDepth = 10;
  const auto physical =
      MakeVideoSourceLayoutKey(source.layout, VideoSourceResourceClass::SOFTWARE_PLANES,
                               SampleDepthResourceSensitivity::PHYSICAL_REPRESENTATION);
  ++source.layout.sampleDepth;
  const auto changed =
      MakeVideoSourceLayoutKey(source.layout, VideoSourceResourceClass::SOFTWARE_PLANES,
                               SampleDepthResourceSensitivity::PHYSICAL_REPRESENTATION);
  EXPECT_FALSE(HasSameVideoSourceLayoutKey(physical, changed));
}

TEST(TestVideoColorReconfiguration, RenderTargetChangeIsReportedSeparately)
{
  const auto current = State();
  auto proposed = current;
  proposed.processing.renderTarget = RenderTargetResourceClass::HIGH_PRECISION;
  const auto plan = ClassifyVideoColorReconfiguration(current, proposed);
  EXPECT_EQ(plan.processingAction, ColorReconfigurationClass::PROCESSING_PARAMETER_UPDATE);
  EXPECT_EQ(plan.rendererAction, ColorReconfigurationClass::RENDER_TARGET_REBUILD);
}

TEST(TestVideoColorReconfiguration, InvalidAndStaleGenerationsRejectEveryAxis)
{
  const auto current = State();
  auto invalid = current;
  invalid.processing.rendererGeneration = 0;
  auto plan = ClassifyVideoColorReconfiguration(current, invalid);
  ExpectOnly(plan, ColorReconfigurationClass::INVALID_INPUT,
             ColorReconfigurationClass::INVALID_INPUT, ColorReconfigurationClass::INVALID_INPUT,
             ColorReconfigurationClass::INVALID_INPUT);

  auto stale = current;
  --stale.processing.displayGeneration;
  stale.output.displayGeneration = stale.processing.displayGeneration;
  plan = ClassifyVideoColorReconfiguration(current, stale);
  ExpectOnly(plan, ColorReconfigurationClass::STALE_INPUT, ColorReconfigurationClass::STALE_INPUT,
             ColorReconfigurationClass::STALE_INPUT, ColorReconfigurationClass::STALE_INPUT);
}

TEST(TestVideoColorReconfiguration, GenerationChangesAreCopiedAndClassified)
{
  const auto current = State();
  auto proposed = current;
  ++proposed.processing.rendererGeneration;
  ++proposed.processing.displayGeneration;
  ++proposed.processing.settingsGeneration;
  proposed.output.displayGeneration = proposed.processing.displayGeneration;
  proposed.output.settingsGeneration = proposed.processing.settingsGeneration;
  const auto plan = ClassifyVideoColorReconfiguration(current, proposed);
  EXPECT_EQ(plan.processingAction, ColorReconfigurationClass::PROCESSING_PARAMETER_UPDATE);
  EXPECT_EQ(plan.outputAction, ColorReconfigurationClass::OUTPUT_CONTRACT_CHANGE);
  EXPECT_EQ(plan.rendererAction, ColorReconfigurationClass::NONE);
  EXPECT_EQ(plan.rendererGeneration, proposed.processing.rendererGeneration);
  EXPECT_EQ(plan.displayGeneration, proposed.processing.displayGeneration);
  EXPECT_EQ(plan.settingsGeneration, proposed.processing.settingsGeneration);
}
