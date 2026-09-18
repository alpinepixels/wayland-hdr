#include "cores/VideoPlayer/VideoSignalEnvelopePolicy.h"

#include <gtest/gtest.h>

namespace KODI::VIDEO
{
namespace
{
VideoColorRenderRequest QualifiedSdrRequest()
{
  VideoColorRenderRequest request;
  request.identity = {1, 1, 1};
  request.handle = {0, 1};
  request.disposition = PolicyDisposition::SUPPORTED;
  request.execution = ColorExecutionDisposition::DIRECT;
  request.rendererGeneration = 1;
  request.rendererExecutionGeneration = 1;
  request.displayGeneration = 3;
  request.settingsGeneration = 4;
  request.scanMode = SourceScanMode::PROGRESSIVE;
  request.processing.path = ProcessingPath::DIRECT;
  request.desiredOutput.encoding = OutputEncoding::SDR_BT709;
  request.desiredOutput.mode = VideoOutputMode::SDR;
  request.desiredOutput.renderTarget.mode =
      VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT;
  OutputEnvironmentSnapshot environment;
  environment.rangeStatus = OutputEnvironmentFactStatus::AVAILABLE;
  environment.range = OutputColorRange::FULL;
  environment.guiReferenceWhiteStatus = OutputEnvironmentFactStatus::AVAILABLE;
  environment.guiReferenceWhiteNits = 203.0F;
  environment.guiReferenceWhiteProvenance = GuiReferenceWhiteProvenance::POLICY_FALLBACK;
  environment.displayGeneration = 3;
  environment.settingsGeneration = 4;
  request.outputEnvironment = environment;
  return request;
}

VideoSourceColorState RgbSdrSource()
{
  VideoSourceColorState source;
  source.classification = VideoSourceClassification::SDR;
  source.layout.kind = VideoSourceLayoutKind::SOFTWARE_PLANES;
  source.layout.decodedWidth = 1920;
  source.layout.decodedHeight = 1080;
  source.layout.visibleWidth = 1920;
  source.layout.visibleHeight = 1080;
  source.layout.codedWidth = 1920;
  source.layout.codedHeight = 1080;
  source.layout.pixelFormat = AV_PIX_FMT_RGB24;
  source.layout.planeCount = 1;
  source.layout.sampleDepth = 8;
  source.layout.storageDepth = 8;
  source.layout.packing = {8, 8, 0, VideoSamplePacking::LSB_ALIGNED};
  source.layout.pixelStructure = *DescribeVideoSourcePixelStructure(AV_PIX_FMT_RGB24);
  source.encoding.primaries = AVCOL_PRI_BT709;
  source.encoding.transfer = AVCOL_TRC_BT709;
  source.encoding.matrix = AVCOL_SPC_RGB;
  source.encoding.range = VideoColorRange::FULL;
  return source;
}
} // namespace

TEST(TestVulkanSignalEnvelopePolicy, QualifiedDirectRgbSdrPublishesUnitEnvelope)
{
  auto request = QualifiedSdrRequest();
  const auto decision = ResolveVideoSignalEnvelopePolicy(RgbSdrSource(), request, 1920, 1080,
                                                         true, 17);
  ASSERT_TRUE(decision.IsQualified());
  EXPECT_EQ(decision.identity.kind, LinearSignalEnvelopePolicyKind::SDR_DIRECT_RGB_ONE_TO_ONE);
  EXPECT_EQ(decision.identity.generation, 4);
  EXPECT_TRUE(decision.envelope.IsAssociatedWith(17));
  EXPECT_FLOAT_EQ(decision.envelope.minimumLinearComponent, 0.0F);
  EXPECT_FLOAT_EQ(decision.envelope.maximumLinearComponent, 1.0F);
  EXPECT_FLOAT_EQ(decision.envelope.sdrReferenceWhiteNits, 203.0F);
}

TEST(TestVulkanSignalEnvelopePolicy, ScalingFailsClosedToUnknown)
{
  const auto decision = ResolveVideoSignalEnvelopePolicy(RgbSdrSource(), QualifiedSdrRequest(),
                                                         1280, 720, true, 17);
  EXPECT_FALSE(decision.IsQualified());
  EXPECT_FALSE(decision.envelope.IsKnown());
  EXPECT_TRUE(decision.envelope.IsAssociatedWith(17));
}

TEST(TestVulkanSignalEnvelopePolicy, ProcessingFailsClosedToUnknown)
{
  auto request = QualifiedSdrRequest();
  request.execution = ColorExecutionDisposition::QUALIFIED;
  request.disposition = PolicyDisposition::SUPPORTED;
  request.processing.path = ProcessingPath::COLOR_PROCESSOR;
  const auto decision = ResolveVideoSignalEnvelopePolicy(RgbSdrSource(), request, 1920, 1080,
                                                         true, 17);
  EXPECT_FALSE(decision.IsQualified());
  EXPECT_FALSE(decision.envelope.IsKnown());
}

TEST(TestVulkanSignalEnvelopePolicy, PolicyGenerationChangesWithSettings)
{
  auto request = QualifiedSdrRequest();
  request.settingsGeneration = 9;
  request.outputEnvironment->settingsGeneration = 9;
  const auto decision = ResolveVideoSignalEnvelopePolicy(RgbSdrSource(), request, 1920, 1080,
                                                         true, 17);
  ASSERT_TRUE(decision.IsQualified());
  EXPECT_EQ(decision.identity.generation, 9);
  EXPECT_EQ(decision.envelope.compositionGeneration, 17);
}
} // namespace KODI::VIDEO
