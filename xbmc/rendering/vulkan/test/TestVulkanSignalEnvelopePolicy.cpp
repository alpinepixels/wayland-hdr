#include "cores/VideoPlayer/VideoSignalEnvelopePolicy.h"
#include "cores/VideoPlayer/DVDCodecs/Video/VideoColorStateFFmpeg.h"

#include <cmath>
#include <limits>

#include <gtest/gtest.h>

namespace KODI::VIDEO
{
namespace
{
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

VideoSourceColorState CanonicalYuvSdrSource(AVPixelFormat format)
{
  const VideoSourceColorEncoding encoding{AVCOL_PRI_BT709, AVCOL_TRC_BT709, AVCOL_SPC_BT709,
                                          VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};
  auto source = BuildUnknownVideoSourceColorState(1920, 1080, 1920, 1080, format, encoding);
  source.classification = VideoSourceClassification::SDR;
  return source;
}

VideoSourceColorState YuvSdrSource()
{
  return CanonicalYuvSdrSource(AV_PIX_FMT_YUV420P);
}

VideoColorRenderRequest QualifiedSdrRequest(const VideoSourceColorState& source)
{
  VideoColorRenderRequest request;
  request.identity = {1, 1, 1};
  request.handle = {0, 1};
  request.source = source;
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

VideoColorRenderRequest QualifiedHdr10Request(const VideoSourceColorState& source)
{
  auto request = QualifiedSdrRequest(source);
  request.execution = ColorExecutionDisposition::QUALIFIED;
  request.processing.path = ProcessingPath::COLOR_PROCESSOR;
  request.processing.colorMap.mode = VideoColorMapMode::DISPLAY_PEAK_ADAPTATION;
  request.processing.colorMap.toneMapMethod = VideoToneMapMethod::OFF;
  request.processing.colorMap.toneMapParameter = 1.0;
  request.desiredOutput.encoding = OutputEncoding::PQ_BT2020;
  request.desiredOutput.mode = VideoOutputMode::HDR_PQ;
  request.desiredOutput.renderTarget.peakLuminanceNits = 1000.0F;
  request.desiredOutput.renderTarget.luminanceSource = HdrOutputLuminanceSource::ACTIVE_DISPLAY;
  return request;
}

constexpr VideoReconstructionGainQualification GainEvidence{2.3823, 0x1234, true};

VideoSourceColorState HostShapeTenBitYuvSource()
{
  return CanonicalYuvSdrSource(AV_PIX_FMT_YUV420P10LE);
}

VideoSourceColorState HostShapeHdr10YuvSource()
{
  const VideoSourceColorEncoding encoding{AVCOL_PRI_BT2020, AVCOL_TRC_SMPTE2084,
                                          AVCOL_SPC_BT2020_NCL, VideoColorRange::LIMITED,
                                          AVCHROMA_LOC_LEFT};
  auto source = BuildUnknownVideoSourceColorState(3840, 2160, 3840, 2160,
                                                   AV_PIX_FMT_YUV420P10LE, encoding);
  source.classification = VideoSourceClassification::HDR10;
  return source;
}

double DecodeSt2084Nits(double encoded)
{
  constexpr double m1 = 2610.0 / 16384.0;
  constexpr double m2 = 2523.0 / 32.0;
  constexpr double c1 = 3424.0 / 4096.0;
  constexpr double c2 = 2413.0 / 128.0;
  constexpr double c3 = 2392.0 / 128.0;
  const double powered = std::pow(encoded, 1.0 / m2);
  const double numerator = std::max(powered - c1, 0.0);
  const double denominator = c2 - c3 * powered;
  return std::pow(numerator / denominator, 1.0 / m1) * HDR10_PQ_OUTPUT_MAX_NITS;
}
} // namespace

TEST(TestVulkanSignalEnvelopePolicy, Hdr10SourceAdvancesOnlyWithProducerContainmentEvidence)
{
  const auto source = HostShapeHdr10YuvSource();
  ASSERT_TRUE(source.IsStructurallyValid());
  EXPECT_EQ(source.classification, VideoSourceClassification::HDR10);
  EXPECT_EQ(source.layout.pixelStructure.organization, VideoSourcePixelOrganization::YUV);
  EXPECT_EQ(source.layout.pixelStructure.alpha.presence, VideoSourceAlphaPresence::ABSENT);
  EXPECT_EQ(source.layout.sampleDepth, 10);
  EXPECT_EQ(source.layout.storageDepth, 16);
  EXPECT_EQ(source.layout.packing.sampleDepth, 10);
  EXPECT_EQ(source.layout.packing.storageDepth, 16);
  EXPECT_EQ(source.layout.packing.bitShift, 0);
  EXPECT_EQ(source.layout.packing.alignment, VideoSamplePacking::LSB_ALIGNED);
  EXPECT_EQ(source.encoding.range, VideoColorRange::LIMITED);
  EXPECT_EQ(source.encoding.matrix, AVCOL_SPC_BT2020_NCL);
  EXPECT_EQ(source.encoding.primaries, AVCOL_PRI_BT2020);
  EXPECT_EQ(source.encoding.transfer, AVCOL_TRC_SMPTE2084);

  auto request = QualifiedHdr10Request(source);

  const auto uncontained =
      ResolveVideoSignalEnvelopePolicy(source, request, GainEvidence, 3840, 2160, true, 19);
  EXPECT_FALSE(uncontained.IsQualified());
  EXPECT_FALSE(uncontained.envelope.IsKnown());
  EXPECT_TRUE(uncontained.diagnostics.requestGenerationQualified);
  EXPECT_TRUE(uncontained.diagnostics.sourceSemanticValid);
  EXPECT_TRUE(uncontained.diagnostics.requestIdentityMatch);
  EXPECT_TRUE(uncontained.diagnostics.routeEligible);
  EXPECT_TRUE(uncontained.diagnostics.routeSourceHdr10);
  EXPECT_TRUE(uncontained.diagnostics.routeExecutionQualified);
  EXPECT_TRUE(uncontained.diagnostics.routeDispositionSupported);
  EXPECT_TRUE(uncontained.diagnostics.routeNoSafeFallback);
  EXPECT_TRUE(uncontained.diagnostics.routeProcessingPathColorProcessor);
  EXPECT_TRUE(uncontained.diagnostics.routeNoDolbyVisionReshape);
  EXPECT_TRUE(uncontained.diagnostics.routeToneMapNone);
  EXPECT_TRUE(uncontained.diagnostics.routeDynamicMetadataNone);
  EXPECT_TRUE(uncontained.diagnostics.routeSourceNotDolbyVision);
  EXPECT_TRUE(uncontained.diagnostics.routeNoUsableDynamicMetadata);
  EXPECT_TRUE(uncontained.diagnostics.reconstructionGainValid);
  EXPECT_TRUE(uncontained.diagnostics.matrixRangeIntervalValid);
  EXPECT_LT(uncontained.diagnostics.encodedRgb.minimum, 0.0);
  EXPECT_GT(uncontained.diagnostics.encodedRgb.maximum, 1.0);
  EXPECT_TRUE(uncontained.diagnostics.containmentEvaluated);
  EXPECT_FALSE(uncontained.diagnostics.containmentValid);
  EXPECT_EQ(uncontained.diagnostics.failure,
            VideoSignalEnvelopeQualificationFailure::CONTAINMENT_UNQUALIFIED);

  const VideoSignalContainmentQualification containment{
      {request.identity, 19, 29},
      true,
      true,
      HDR10_PQ_COMPONENT_MIN,
      HDR10_PQ_COMPONENT_MAX,
      0.0,
      static_cast<double>(
          HdrLinearWorkingScale::NitsToWorkingUnits(static_cast<float>(HDR10_PQ_OUTPUT_MAX_NITS))),
      0x9876,
      true};
  const auto decision = ResolveVideoSignalEnvelopePolicy(source, request, GainEvidence, 3840, 2160,
                                                         true, 19, containment, 29);
  ASSERT_TRUE(decision.IsQualified());
  EXPECT_EQ(decision.identity.kind,
            LinearSignalEnvelopePolicyKind::HDR10_YUV_PRE_PQ_CONTAINED);
  EXPECT_TRUE(decision.envelope.IsAssociatedWith(19));
  EXPECT_EQ(decision.envelope.domain.primaries, GuiColorPrimaries::BT2020);
  EXPECT_EQ(decision.envelope.domain.transfer, GuiColorTransfer::LINEAR);
  EXPECT_FLOAT_EQ(decision.envelope.minimumLinearComponent, 0.0F);
  EXPECT_FLOAT_EQ(decision.envelope.maximumLinearComponent,
                  HdrLinearWorkingScale::NitsToWorkingUnits(
                      static_cast<float>(HDR10_PQ_OUTPUT_MAX_NITS)));
  EXPECT_FLOAT_EQ(HdrLinearWorkingScale::ToNits(decision.envelope.maximumLinearComponent),
                  static_cast<float>(HDR10_PQ_OUTPUT_MAX_NITS));
  EXPECT_EQ(decision.identity.executionQualificationIdentity,
            CombineEnvelopeExecutionIdentities(GainEvidence.qualificationIdentity,
                                               containment.qualificationIdentity));
  EXPECT_TRUE(decision.diagnostics.transferIntervalValid);
  EXPECT_TRUE(decision.diagnostics.finalIntervalValid);
  EXPECT_EQ(decision.diagnostics.containedTransferInput.minimum,
            HDR10_PQ_COMPONENT_MIN);
  EXPECT_EQ(decision.diagnostics.containedTransferInput.maximum,
            HDR10_PQ_COMPONENT_MAX);

  auto staleOperation = containment;
  staleOperation.execution.operationGeneration++;
  const auto staleOperationDecision = ResolveVideoSignalEnvelopePolicy(
      source, request, GainEvidence, 3840, 2160, true, 19, staleOperation, 29);
  EXPECT_TRUE(staleOperationDecision.diagnostics.routeEligible);
  EXPECT_FALSE(staleOperationDecision.diagnostics.containmentExecutionIdentityMatches);
  EXPECT_FALSE(staleOperationDecision.IsQualified());
  EXPECT_EQ(staleOperationDecision.diagnostics.failure,
            VideoSignalEnvelopeQualificationFailure::CONTAINMENT_UNQUALIFIED);

  auto staleFrame = containment;
  staleFrame.execution.presentation.sequence++;
  EXPECT_FALSE(ResolveVideoSignalEnvelopePolicy(source, request, GainEvidence, 3840, 2160, true, 19,
                                                staleFrame, 29)
                   .IsQualified());

  auto staleTarget = containment;
  staleTarget.execution.targetGeneration++;
  EXPECT_FALSE(ResolveVideoSignalEnvelopePolicy(source, request, GainEvidence, 3840, 2160, true, 19,
                                                staleTarget, 29)
                   .IsQualified());

  request.source.encoding.range = VideoColorRange::FULL;
  const auto mismatched =
      ResolveVideoSignalEnvelopePolicy(source, request, GainEvidence, 3840, 2160, true, 19,
                                       containment);
  EXPECT_TRUE(mismatched.diagnostics.sourceSemanticValid);
  EXPECT_TRUE(mismatched.diagnostics.requestIdentityEvaluated);
  EXPECT_FALSE(mismatched.diagnostics.requestIdentityMatch);
  EXPECT_EQ(mismatched.diagnostics.failure,
            VideoSignalEnvelopeQualificationFailure::SOURCE_MISMATCH);
  EXPECT_FALSE(mismatched.diagnostics.routeEligibilityEvaluated);
}

TEST(TestVulkanSignalEnvelopePolicy, Hdr10NominalAndOvershootComponentsAreContained)
{
  EXPECT_DOUBLE_EQ(ContainHdr10PqComponent(0.0), 0.0);
  EXPECT_DOUBLE_EQ(ContainHdr10PqComponent(0.25), 0.25);
  EXPECT_DOUBLE_EQ(ContainHdr10PqComponent(1.0), 1.0);
  EXPECT_DOUBLE_EQ(ContainHdr10PqComponent(-0.125), 0.0);
  EXPECT_DOUBLE_EQ(ContainHdr10PqComponent(1.125), 1.0);
  EXPECT_DOUBLE_EQ(ContainHdr10PqComponent(1.99206), 1.0);
  EXPECT_DOUBLE_EQ(ContainHdr10PqComponent(2.25), 1.0);
  EXPECT_TRUE(std::isnan(ContainHdr10PqComponent(std::numeric_limits<double>::quiet_NaN())));
}

TEST(TestVulkanSignalEnvelopePolicy, ContainedSt2084DomainIsFiniteAndAtMostTenThousandNits)
{
  for (int sample = 0; sample <= 1024; ++sample)
  {
    const double encoded = static_cast<double>(sample) / 1024.0;
    const double nits = DecodeSt2084Nits(encoded);
    EXPECT_TRUE(std::isfinite(nits));
    EXPECT_GE(nits, 0.0);
    EXPECT_LE(nits, HDR10_PQ_OUTPUT_MAX_NITS + 0.01);
  }

  EXPECT_NEAR(DecodeSt2084Nits(HDR10_PQ_COMPONENT_MAX), HDR10_PQ_OUTPUT_MAX_NITS, 0.01);
  for (const double overshoot : {1.000001, 1.5, 1.99206, 2.25})
  {
    const double contained = ContainHdr10PqComponent(overshoot);
    EXPECT_DOUBLE_EQ(contained, HDR10_PQ_COMPONENT_MAX);
    const double nits = DecodeSt2084Nits(contained);
    EXPECT_TRUE(std::isfinite(nits));
    EXPECT_LE(nits, HDR10_PQ_OUTPUT_MAX_NITS + 0.01);
  }
}

TEST(TestVulkanSignalEnvelopePolicy, UnknownAndContradictorySourceClassificationsRemainInvalid)
{
  const auto canonical = HostShapeTenBitYuvSource();
  for (const auto classification :
       {VideoSourceClassification::UNKNOWN, VideoSourceClassification::CONTRADICTORY})
  {
    auto source = canonical;
    source.classification = classification;
    ASSERT_TRUE(source.IsStructurallyValid());

    const auto decision = ResolveVideoSignalEnvelopePolicy(source, QualifiedSdrRequest(source),
                                                           GainEvidence, 1920, 1080, true, 19);
    EXPECT_FALSE(decision.IsQualified());
    EXPECT_FALSE(decision.envelope.IsKnown());
    EXPECT_FALSE(decision.diagnostics.sourceSemanticValid);
    EXPECT_EQ(decision.diagnostics.failure,
              VideoSignalEnvelopeQualificationFailure::REQUEST_INVALID);
    EXPECT_FALSE(decision.diagnostics.requestIdentityEvaluated);
  }
}

TEST(TestVulkanSignalEnvelopePolicy, QualifiedDirectRgbSdrPublishesUnitEnvelope)
{
  auto source = RgbSdrSource();
  auto request = QualifiedSdrRequest(source);
  const auto decision = ResolveVideoSignalEnvelopePolicy(source, request, GainEvidence, 1920,
                                                         1080, true, 17);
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
  auto source = RgbSdrSource();
  const auto decision = ResolveVideoSignalEnvelopePolicy(source, QualifiedSdrRequest(source),
                                                         GainEvidence, 1280, 720, true, 17);
  EXPECT_FALSE(decision.IsQualified());
  EXPECT_FALSE(decision.envelope.IsKnown());
  EXPECT_TRUE(decision.envelope.IsAssociatedWith(17));
}

TEST(TestVulkanSignalEnvelopePolicy, ProcessingFailsClosedToUnknown)
{
  auto source = RgbSdrSource();
  auto request = QualifiedSdrRequest(source);
  request.execution = ColorExecutionDisposition::QUALIFIED;
  request.disposition = PolicyDisposition::SUPPORTED;
  request.processing.path = ProcessingPath::COLOR_PROCESSOR;
  const auto decision = ResolveVideoSignalEnvelopePolicy(source, request, GainEvidence, 1920,
                                                         1080, true, 17);
  EXPECT_FALSE(decision.IsQualified());
  EXPECT_FALSE(decision.envelope.IsKnown());
}

TEST(TestVulkanSignalEnvelopePolicy, PolicyGenerationChangesWithSettings)
{
  auto source = RgbSdrSource();
  auto request = QualifiedSdrRequest(source);
  request.settingsGeneration = 9;
  ASSERT_EQ(request.outputEnvironment->settingsGeneration, 4U);
  const auto decision = ResolveVideoSignalEnvelopePolicy(source, request, GainEvidence, 1920,
                                                         1080, true, 17);
  ASSERT_TRUE(decision.IsQualified());
  EXPECT_TRUE(decision.diagnostics.targetEnvironmentCurrent);
  EXPECT_EQ(decision.identity.generation, 9);
  EXPECT_EQ(decision.envelope.compositionGeneration, 17);
}

TEST(TestVulkanSignalEnvelopePolicy, LimitedRangeYuvProducesFiniteLinearEnvelope)
{
  auto source = YuvSdrSource();
  auto request = QualifiedSdrRequest(source);
  const auto decision = ResolveVideoSignalEnvelopePolicy(source, request, GainEvidence, 1920,
                                                         1080, true, 18);
  ASSERT_TRUE(decision.IsQualified());
  EXPECT_EQ(decision.identity.kind, LinearSignalEnvelopePolicyKind::SDR_DIRECT_YUV_ONE_TO_ONE);
  EXPECT_EQ(decision.identity.executionQualificationIdentity,
            GainEvidence.qualificationIdentity);
  EXPECT_TRUE(decision.envelope.IsAssociatedWith(18));
  EXPECT_FLOAT_EQ(decision.envelope.minimumLinearComponent, 0.0F);
  EXPECT_GT(decision.envelope.maximumLinearComponent, 1.0F);
  EXPECT_TRUE(std::isfinite(decision.envelope.maximumLinearComponent));
}

TEST(TestVulkanSignalEnvelopePolicy, HostShapeTenBitLsbInSixteenBitSourceQualifies)
{
  const auto source = HostShapeTenBitYuvSource();
  EXPECT_STREQ(VIDEO_SIGNAL_ENVELOPE_PACKING_POLICY_VERSION,
               "YUV_LSB_STORAGE_8_OR_16_V1");
  ASSERT_TRUE(source.IsStructurallyValid());
  ASSERT_TRUE(source.layout.packing.IsStructurallyValid());

  EXPECT_EQ(source.layout.pixelStructure.organization, VideoSourcePixelOrganization::YUV);
  EXPECT_EQ(source.layout.pixelStructure.alpha.presence, VideoSourceAlphaPresence::ABSENT);
  EXPECT_EQ(source.layout.sampleDepth, 10);
  EXPECT_EQ(source.layout.storageDepth, 16);
  EXPECT_EQ(source.layout.packing.sampleDepth, 10);
  EXPECT_EQ(source.layout.packing.storageDepth, 16);
  EXPECT_EQ(source.layout.packing.bitShift, 0);
  EXPECT_EQ(source.layout.packing.alignment, VideoSamplePacking::LSB_ALIGNED);
  EXPECT_EQ(source.encoding.matrix, AVCOL_SPC_BT709);
  EXPECT_EQ(source.encoding.range, VideoColorRange::LIMITED);
  EXPECT_EQ(source.encoding.primaries, AVCOL_PRI_BT709);
  EXPECT_EQ(source.encoding.transfer, AVCOL_TRC_BT709);

  const bool matrixBt709 = source.encoding.matrix == AVCOL_SPC_BT709;
  const bool alphaAbsent = source.layout.pixelStructure.alpha.presence ==
                           VideoSourceAlphaPresence::ABSENT;
  const bool sampleDepthSupported = source.layout.sampleDepth >= 8 &&
                                    source.layout.sampleDepth <= 16;
  const bool packingSampleDepthMatches =
      source.layout.packing.sampleDepth == source.layout.sampleDepth;
  const bool packingStorageDepthEqualsSample =
      source.layout.packing.storageDepth == source.layout.sampleDepth;
  const bool bitShiftSupported = source.layout.packing.bitShift == 0;
  const bool alignmentSupported =
      source.layout.packing.alignment == VideoSamplePacking::LSB_ALIGNED;
  const bool rangeKnown = source.encoding.range == VideoColorRange::FULL ||
                          source.encoding.range == VideoColorRange::LIMITED;

  EXPECT_TRUE(matrixBt709);
  EXPECT_TRUE(alphaAbsent);
  EXPECT_TRUE(sampleDepthSupported);
  EXPECT_TRUE(packingSampleDepthMatches);
  EXPECT_FALSE(packingStorageDepthEqualsSample);
  EXPECT_TRUE(bitShiftSupported);
  EXPECT_TRUE(alignmentSupported);
  EXPECT_TRUE(rangeKnown);

  const auto request = QualifiedSdrRequest(source);
  const auto decision = ResolveVideoSignalEnvelopePolicy(source, request, GainEvidence,
                                                         1920, 1080, true, 18);
  ASSERT_TRUE(decision.IsQualified());
  EXPECT_TRUE(decision.diagnostics.sourceComponentIntervalValid);
  EXPECT_TRUE(decision.diagnostics.sourceOrganizationYuv);
  EXPECT_TRUE(decision.diagnostics.sourceMatrixBt709);
  EXPECT_TRUE(decision.diagnostics.sourceAlphaAbsent);
  EXPECT_TRUE(decision.diagnostics.sourceSampleDepthSupported);
  EXPECT_TRUE(decision.diagnostics.sourceStorageRepresentationSupported);
  EXPECT_TRUE(decision.diagnostics.sourcePackingStructurallyValid);
  EXPECT_TRUE(decision.diagnostics.sourcePackingSampleDepthMatches);
  EXPECT_TRUE(decision.diagnostics.sourceStorageMatchesPacking);
  EXPECT_TRUE(decision.diagnostics.sourceBitShiftSupported);
  EXPECT_TRUE(decision.diagnostics.sourceAlignmentSupported);
  EXPECT_TRUE(decision.diagnostics.sourceRangeSupported);
  EXPECT_TRUE(decision.diagnostics.targetDomainGateEvaluated);
  EXPECT_TRUE(decision.diagnostics.targetOutputContractEvaluated);
  EXPECT_TRUE(decision.diagnostics.targetOutputContractValid);
  EXPECT_TRUE(decision.diagnostics.targetRenderTargetModeEvaluated);
  EXPECT_TRUE(decision.diagnostics.targetRenderTargetLinearComposition);
  EXPECT_TRUE(decision.diagnostics.targetEnvironmentPresenceEvaluated);
  EXPECT_TRUE(decision.diagnostics.targetEnvironmentPresent);
  EXPECT_TRUE(decision.diagnostics.targetEnvironmentFactsEvaluated);
  EXPECT_TRUE(decision.diagnostics.targetEnvironmentHasAuthoritativeFacts);
  EXPECT_TRUE(decision.diagnostics.targetEnvironmentCurrentEvaluated);
  EXPECT_TRUE(decision.diagnostics.targetEnvironmentCurrent);
  EXPECT_TRUE(decision.diagnostics.sourcePrimariesBt709Evaluated);
  EXPECT_TRUE(decision.diagnostics.sourcePrimariesBt709);
  EXPECT_TRUE(decision.diagnostics.sourceTransferBt709Evaluated);
  EXPECT_TRUE(decision.diagnostics.sourceTransferBt709);
  EXPECT_TRUE(decision.diagnostics.reconstructionGainEvaluated);
  EXPECT_TRUE(decision.diagnostics.reconstructionGainValid);
  EXPECT_TRUE(decision.diagnostics.sourceComponentGateEvaluated);
  EXPECT_TRUE(decision.diagnostics.sourceMatrixBt709Evaluated);
  EXPECT_TRUE(decision.diagnostics.sourceAlphaAbsentEvaluated);
  EXPECT_TRUE(decision.diagnostics.sourcePackingStructurallyValidEvaluated);
  EXPECT_TRUE(decision.diagnostics.matrixRangeIntervalValid);
  EXPECT_TRUE(decision.diagnostics.transferIntervalValid);
  EXPECT_TRUE(decision.diagnostics.targetDomainQualified);
  EXPECT_TRUE(decision.diagnostics.finalIntervalValid);
  EXPECT_EQ(decision.diagnostics.failure, VideoSignalEnvelopeQualificationFailure::NONE);
  EXPECT_TRUE(std::isfinite(decision.diagnostics.lumaCodeInterval.minimum));
  EXPECT_TRUE(std::isfinite(decision.diagnostics.lumaCodeInterval.maximum));
  EXPECT_TRUE(std::isfinite(decision.diagnostics.chromaCodeInterval.minimum));
  EXPECT_TRUE(std::isfinite(decision.diagnostics.chromaCodeInterval.maximum));
  EXPECT_TRUE(std::isfinite(decision.diagnostics.encodedRgb.minimum));
  EXPECT_TRUE(std::isfinite(decision.diagnostics.encodedRgb.maximum));
  EXPECT_TRUE(std::isfinite(decision.envelope.minimumLinearComponent));
  EXPECT_TRUE(std::isfinite(decision.envelope.maximumLinearComponent));
  EXPECT_EQ(decision.diagnostics.lumaCodeInterval.minimum, 64.0);
  EXPECT_EQ(decision.diagnostics.lumaCodeInterval.maximum, 940.0);
  EXPECT_EQ(decision.diagnostics.chromaCodeInterval.minimum, 64.0);
  EXPECT_EQ(decision.diagnostics.chromaCodeInterval.maximum, 960.0);
}

TEST(TestVulkanSignalEnvelopePolicy, CanonicalTwelveBitLsbInSixteenBitSourceQualifies)
{
  const auto source = CanonicalYuvSdrSource(AV_PIX_FMT_YUV420P12LE);
  ASSERT_TRUE(source.IsStructurallyValid());
  EXPECT_EQ(source.layout.sampleDepth, 12);
  EXPECT_EQ(source.layout.storageDepth, 16);
  EXPECT_EQ(source.layout.packing.sampleDepth, 12);
  EXPECT_EQ(source.layout.packing.storageDepth, 16);
  EXPECT_EQ(source.layout.packing.bitShift, 0);
  EXPECT_EQ(source.layout.packing.alignment, VideoSamplePacking::LSB_ALIGNED);

  const auto decision = ResolveVideoSignalEnvelopePolicy(
      source, QualifiedSdrRequest(source), GainEvidence, 1920, 1080, true, 18);
  ASSERT_TRUE(decision.IsQualified());
  EXPECT_TRUE(decision.envelope.IsKnown());
  EXPECT_TRUE(std::isfinite(decision.envelope.maximumLinearComponent));
}

TEST(TestVulkanSignalEnvelopePolicy, TargetModeFailureLeavesSourceGateUnevaluated)
{
  const auto source = HostShapeTenBitYuvSource();
  auto request = QualifiedSdrRequest(source);
  // The production default is legacy encoded output. The policy requires the
  // caller to explicitly select the linear composition target.
  EXPECT_EQ(request.desiredOutput.renderTarget.mode,
            VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT);
  request.desiredOutput.renderTarget.mode =
      VideoRenderTargetColorState::TargetMode::LEGACY_ENCODED_OUTPUT;

  const auto decision = ResolveVideoSignalEnvelopePolicy(source, request, GainEvidence, 1920,
                                                         1080, true, 18);
  EXPECT_FALSE(decision.IsQualified());
  EXPECT_EQ(decision.diagnostics.failure,
            VideoSignalEnvelopeQualificationFailure::TARGET_DOMAIN_INVALID);
  EXPECT_TRUE(decision.diagnostics.targetDomainGateEvaluated);
  EXPECT_TRUE(decision.diagnostics.targetOutputEncodingSdrBt709);
  EXPECT_TRUE(decision.diagnostics.targetOutputModeSdr);
  EXPECT_TRUE(decision.diagnostics.targetRenderTargetModeEvaluated);
  EXPECT_FALSE(decision.diagnostics.targetRenderTargetLinearComposition);
  EXPECT_FALSE(decision.diagnostics.targetOutputContractValid);
  EXPECT_FALSE(decision.diagnostics.targetEnvironmentPresenceEvaluated);
  EXPECT_FALSE(decision.diagnostics.sourcePrimariesBt709Evaluated);
  EXPECT_FALSE(decision.diagnostics.sourceTransferBt709Evaluated);
  EXPECT_FALSE(decision.diagnostics.reconstructionGainEvaluated);
  EXPECT_FALSE(decision.diagnostics.sourceComponentGateEvaluated);
  EXPECT_FALSE(decision.diagnostics.sourceOrganizationYuvEvaluated);
  EXPECT_FALSE(decision.diagnostics.sourceMatrixBt709Evaluated);
  EXPECT_FALSE(decision.diagnostics.sourceAlphaAbsentEvaluated);
  EXPECT_FALSE(decision.diagnostics.matrixRangeIntervalEvaluated);
  EXPECT_FALSE(decision.diagnostics.transferIntervalEvaluated);
  EXPECT_FALSE(decision.diagnostics.finalIntervalEvaluated);
}

TEST(TestVulkanSignalEnvelopePolicy, UnsupportedCanonicalPackingAndSourceFactsFailClosed)
{
  const auto canonical = HostShapeTenBitYuvSource();
  struct RejectedCase
  {
    const char* name;
    void (*mutate)(VideoSourceColorState&);
  };
  const RejectedCase cases[]{
      {"storage-smaller-than-logical", [](VideoSourceColorState& source) {
         source.layout.storageDepth = 8;
         source.layout.packing = {10, 8, 0, VideoSamplePacking::LSB_ALIGNED};
       }},
      {"packing-logical-depth-mismatch", [](VideoSourceColorState& source) {
         source.layout.packing.sampleDepth = 9;
       }},
      {"packing-storage-depth-mismatch", [](VideoSourceColorState& source) {
         source.layout.packing.storageDepth = 15;
       }},
      {"unknown-packing", [](VideoSourceColorState& source) {
         source.layout.packing = {};
       }},
      {"unsupported-shift", [](VideoSourceColorState& source) {
         source.layout.packing.bitShift = 1;
       }},
      {"unknown-alignment", [](VideoSourceColorState& source) {
         source.layout.packing.alignment = VideoSamplePacking::UNKNOWN;
       }},
      {"unknown-range", [](VideoSourceColorState& source) {
         source.encoding.range = VideoColorRange::UNKNOWN;
       }},
      {"unsupported-matrix", [](VideoSourceColorState& source) {
         source.encoding.matrix = AVCOL_SPC_SMPTE170M;
       }},
      {"alpha-present", [](VideoSourceColorState& source) {
         source.layout.pixelStructure.alpha.presence = VideoSourceAlphaPresence::PRESENT;
       }},
      {"alpha-unknown", [](VideoSourceColorState& source) {
         source.layout.pixelStructure.alpha.presence = VideoSourceAlphaPresence::UNKNOWN;
       }},
  };

  for (const auto& test : cases)
  {
    auto source = canonical;
    test.mutate(source);
    const auto decision = ResolveVideoSignalEnvelopePolicy(
        source, QualifiedSdrRequest(source), GainEvidence, 1920, 1080, true, 18);
    EXPECT_FALSE(decision.IsQualified()) << test.name;
    EXPECT_FALSE(decision.envelope.IsKnown()) << test.name;
  }
}

TEST(TestVulkanSignalEnvelopePolicy, MsbAlignedCanonicalYuvRemainsUnqualified)
{
  const auto encoding = VideoSourceColorEncoding{AVCOL_PRI_BT709, AVCOL_TRC_BT709,
                                                  AVCOL_SPC_BT709, VideoColorRange::LIMITED,
                                                  AVCHROMA_LOC_LEFT};
  auto source = BuildUnknownVideoSourceColorState(1920, 1080, 1920, 1080,
                                                   AV_PIX_FMT_P010LE, encoding);
  source.classification = VideoSourceClassification::SDR;
  ASSERT_TRUE(source.IsStructurallyValid());
  ASSERT_EQ(source.layout.packing.alignment, VideoSamplePacking::MSB_ALIGNED);
  EXPECT_FALSE(ResolveVideoSignalEnvelopePolicy(source, QualifiedSdrRequest(source), GainEvidence,
                                                1920, 1080, true, 18)
                   .envelope.IsKnown());
}

TEST(TestVulkanSignalEnvelopePolicy, MissingOrInvalidExecutionEvidenceFailsClosed)
{
  auto source = YuvSdrSource();
  auto request = QualifiedSdrRequest(source);
  EXPECT_FALSE(ResolveVideoSignalEnvelopePolicy(source, request, {}, 1920, 1080, true, 18)
                   .envelope.IsKnown());
  auto stale = GainEvidence;
  stale.qualificationIdentity = 0;
  EXPECT_FALSE(ResolveVideoSignalEnvelopePolicy(source, request, stale, 1920, 1080, true, 18)
                   .envelope.IsKnown());
}

TEST(TestVulkanSignalEnvelopePolicy, UnsupportedYuvMatrixFailsClosed)
{
  auto source = YuvSdrSource();
  source.encoding.matrix = AVCOL_SPC_SMPTE170M;
  auto request = QualifiedSdrRequest(source);
  const auto decision = ResolveVideoSignalEnvelopePolicy(source, request, GainEvidence, 1920,
                                                         1080, true, 18);
  EXPECT_FALSE(decision.IsQualified());
  EXPECT_FALSE(decision.envelope.IsKnown());
}
} // namespace KODI::VIDEO
