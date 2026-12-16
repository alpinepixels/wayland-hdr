#include "cores/VideoPlayer/VideoSignalEnvelopePolicy.h"
#include "cores/VideoPlayer/DVDCodecs/Video/VideoColorStateFFmpeg.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboImportedResource.h"
#include "rendering/vulkan/VulkanOutputNumericalPolicy.h"

#include <cmath>
#include <limits>
#include <utility>

#include <gtest/gtest.h>

namespace KODI::VIDEO
{
namespace
{
KODI::RENDERING::VULKAN::VulkanOutputTransformContract PqOutputContract()
{
  using namespace KODI::VIDEO;
  using namespace KODI::RENDERING::VULKAN;
  VulkanOutputTransformContract contract;
  const KODI::RENDERING::GraphicsExecutionContextIdentity context{
      KODI::RENDERING::GraphicsBackendType::VULKAN,
      KODI::RENDERING::GraphicsPhysicalDeviceIdentity{7}, 19};
  contract.inputTarget = {1, 2, 3, 4, 5, context};
  contract.inputExecutionContext = context;
  contract.inputExtent = {1920, 1080};
  contract.inputFormat = VK_FORMAT_R16G16B16A16_SFLOAT;
  contract.inputLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  contract.inputMode = VulkanCompositionWorkingMode::HDR_LINEAR_BT2020;
  contract.inputReferenceWhiteIsSdr = true;
  contract.inputPremultipliedAlpha = true;
  contract.surfaceEncoding = OutputSurfaceEncoding::PQ;
  contract.primaries = OutputColorPrimaries::BT2020;
  contract.transfer = OutputColorTransfer::PQ;
  contract.range = OutputColorRange::LIMITED;
  contract.channelDepth = 10;
  contract.encoding = OutputEncoding::PQ_BT2020;
  contract.outputWidth = 1920;
  contract.outputHeight = 1080;
  contract.targetFormat = VideoRenderTargetFormat::RGBA16_FLOAT_OR_BETTER;
  contract.minimumLuminanceNits = 0.1F;
  contract.peakLuminanceNits = 1000.0F;
  contract.luminanceSource = HdrOutputLuminanceSource::ACTIVE_DISPLAY;
  contract.sdrReferenceWhiteNits = 203.0F;
  return contract;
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

VideoColorImportedLayout ImportedLayoutForSource(const VideoSourceColorState& source)
{
  VideoColorImportedLayout imported;
  const auto& structure = source.layout.pixelStructure;
  imported.importedTextureCount = structure.planeCount;
  imported.libplaceboPlaneCount = structure.planeCount;
  imported.packing = source.layout.packing;
  for (uint8_t index = 0; index < structure.planeCount && index < imported.planes.size(); ++index)
  {
    const auto& plane = structure.planes[index];
    imported.planes[index] = {plane.componentCount, plane.widthShift, plane.heightShift};
  }
  return imported;
}

VideoColorRenderRequest QualifiedSdrRequest(const VideoSourceColorState& source)
{
  VideoColorRenderRequest request;
  request.identity = {1, 1, 1};
  request.handle = {0, 1};
  request.source = source;
  if (source.layout.pixelStructure.IsStructurallyValid())
    request.importedLayout = ImportedLayoutForSource(source);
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

VideoColorRenderRequest QualifiedSdrToPqRequest(const VideoSourceColorState& source)
{
  auto request = QualifiedSdrRequest(source);
  request.identity = {1, 2, 1};
  request.execution = ColorExecutionDisposition::QUALIFIED;
  request.processing.path = ProcessingPath::COLOR_PROCESSOR;
  request.processing.colorMap.mode = VideoColorMapMode::SDR_TO_PQ_REFERENCE_WHITE;
  request.desiredOutput.encoding = OutputEncoding::PQ_BT2020;
  request.desiredOutput.mode = VideoOutputMode::HDR_PQ;
  request.desiredOutput.renderTarget.peakLuminanceNits = 1000.0F;
  request.desiredOutput.renderTarget.luminanceSource = HdrOutputLuminanceSource::ACTIVE_DISPLAY;
  request.desiredOutput.outputSignal.decision = OutputStaticMetadataDecision::OMIT;
  request.outputEnvironment->guiReferenceWhiteNits = 250.0F;
  request.outputEnvironment->guiReferenceWhiteProvenance =
      GuiReferenceWhiteProvenance::USER_POLICY;

  VideoOutputProcessingIntent intent;
  intent.applicationRequest = {9, KODI::WINDOWING::RuntimeOutputDomain::HDR,
                               KODI::WINDOWING::RuntimeOutputParticipants::VIDEO_GUI};
  intent.sourceRequirement = {KODI::WINDOWING::RuntimeContentRequirement::SDR,
                              7,
                              request.identity.epoch,
                              1,
                              request.identity.timelineGeneration,
                              11,
                              request.rendererExecutionGeneration,
                              request.rendererGeneration,
                              request.displayGeneration,
                              request.settingsGeneration};
  intent.outputEnvironment = request.outputEnvironment->Identity();
  intent.outputRange = *request.outputEnvironment->range;
  intent.guiReferenceWhiteNits = *request.outputEnvironment->guiReferenceWhiteNits;
  intent.guiReferenceWhiteProvenance =
      request.outputEnvironment->guiReferenceWhiteProvenance;
  intent.preparationIntentGeneration = 13;
  request.outputProcessingIntent = intent;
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

VideoColorImportedLayout HardwareP010ImportedLayout(const VideoSourceColorState& source)
{
  return ImportedLayoutForSource(source);
}

VideoSourceColorState HardwareP010SdrSource(VideoColorRange range)
{
  const VideoSourceColorEncoding encoding{AVCOL_PRI_BT709, AVCOL_TRC_BT709, AVCOL_SPC_BT709,
                                          range, AVCHROMA_LOC_LEFT};
  auto source = BuildUnknownVideoSourceColorState(1920, 1080, 1920, 1080, AV_PIX_FMT_P010LE,
                                                   encoding);
  source.classification = VideoSourceClassification::SDR;
  source.layout.kind = VideoSourceLayoutKind::HARDWARE_PLANES;
  return source;
}

VideoSourceColorState HardwareNv12SdrSource(uint32_t width = 7680, uint32_t height = 4320)
{
  const VideoSourceColorEncoding encoding{AVCOL_PRI_BT709, AVCOL_TRC_BT709, AVCOL_SPC_BT709,
                                          VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};
  auto source = BuildUnknownVideoSourceColorState(width, height, width, height, AV_PIX_FMT_NV12,
                                                  encoding);
  source.classification = VideoSourceClassification::SDR;
  source.layout.kind = VideoSourceLayoutKind::HARDWARE_PLANES;
  return source;
}

VideoSignalContainmentQualification Hdr10ContainmentEvidence(const VideoColorRenderRequest& request,
                                                             uint64_t targetGeneration,
                                                             uint64_t operationGeneration)
{
  return {{request.identity, targetGeneration, operationGeneration},
          true,
          true,
          HDR10_PQ_COMPONENT_MIN,
          HDR10_PQ_COMPONENT_MAX,
          0.0,
          static_cast<double>(HdrLinearWorkingScale::NitsToWorkingUnits(
              static_cast<float>(HDR10_PQ_OUTPUT_MAX_NITS))),
          0x9876,
          true};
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

VideoSourceColorState CompatibleDv81BaseSource()
{
  auto source = HostShapeHdr10YuvSource();
  source.classification = VideoSourceClassification::DOLBY_VISION_PROFILE_8_1;
  source.dolbyVision = {8, 6, 1, true, false, DolbyVisionResidualRequirement::NONE,
                        DolbyVisionBaseLayerCompatibility::HDR10_COMPATIBLE};
  source.dynamicMetadata.dolbyVisionRpu = {DynamicMetadataStatus::VALID,
                                           DynamicMetadataRole::PRIMARY, true,
                                           {0x81, 0x01, 0x08}};
  return source;
}

VideoColorRenderRequest CompatibleDv81BaseRequest(const VideoSourceColorState& source)
{
  auto request = QualifiedHdr10Request(source);
  request.disposition = PolicyDisposition::SAFE_FALLBACK;
  request.execution = ColorExecutionDisposition::SAFE_FALLBACK;
  request.safeFallbackExecution = SafeFallbackExecution::DIRECT_PRESENTATION;
  request.processing.path = ProcessingPath::DIRECT;
  request.processing.dolbyVisionReshape = DolbyVisionReshapeMode::OPTIONAL_SKIP;
  request.processing.dynamicMetadata = DynamicMetadataMode::NONE;
  request.processing.colorMap.mode = VideoColorMapMode::LIBPLACEBO_DEFAULTS;
  request.processing.colorMap.peakDetection = VideoPeakDetectionMode::DISABLED;
  request.importedLayout = ImportedLayoutForSource(source);
  return request;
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

  const auto containment = Hdr10ContainmentEvidence(request, 19, 29);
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

TEST(TestVulkanSignalEnvelopePolicy,
     P81CompatibleBaseDirectPqGetsItsOwnEnvelopeWithoutApplyingOwnedRpu)
{
  const auto source = CompatibleDv81BaseSource();
  ASSERT_TRUE(source.IsStructurallyValid());
  ASSERT_EQ(source.classification, VideoSourceClassification::DOLBY_VISION_PROFILE_8_1);
  ASSERT_TRUE(source.dynamicMetadata.dolbyVisionRpu.HasUsableDynamicMetadata());
  const auto request = CompatibleDv81BaseRequest(source);
  ASSERT_TRUE(request.IsGenerationQualified());
  ASSERT_EQ(request.safeFallbackExecution, SafeFallbackExecution::DIRECT_PRESENTATION);
  ASSERT_EQ(request.processing.dolbyVisionReshape, DolbyVisionReshapeMode::OPTIONAL_SKIP);
  ASSERT_EQ(request.processing.dynamicMetadata, DynamicMetadataMode::NONE);

  // Establish the original exclusion: the HDR10-only route correctly refuses a Dolby Vision
  // source, even when its base is compatible. The resolver below admits only the separate,
  // exact P8.1 direct-base contract.
  VideoSignalEnvelopePolicyDecision originalHdr10Decision{
      LinearSignalEnvelope::Unknown({}, 19), {}, {}};
  originalHdr10Decision = ResolveHdr10SignalEnvelopePolicy(
      source, request, GainEvidence, {}, 0, 3840, 2160, true, 19,
      std::move(originalHdr10Decision));
  EXPECT_FALSE(originalHdr10Decision.IsQualified());
  EXPECT_EQ(originalHdr10Decision.diagnostics.failure,
            VideoSignalEnvelopeQualificationFailure::ROUTE_UNSUPPORTED);

  const auto decision = ResolveVideoSignalEnvelopePolicy(
      source, request, GainEvidence, 3840, 2160, true, 19);
  ASSERT_TRUE(decision.IsQualified())
      << VideoSignalEnvelopeQualificationFailureName(decision.diagnostics.failure);
  EXPECT_EQ(decision.identity.kind,
            LinearSignalEnvelopePolicyKind::DOLBY_VISION_COMPATIBLE_BASE_PQ_DIRECT);
  EXPECT_EQ(decision.identity.generation, request.settingsGeneration);
  EXPECT_TRUE(decision.envelope.IsKnown());
  EXPECT_EQ(decision.envelope.domain,
            (GuiCompositionColorDomain{GuiColorModel::RGB, GuiColorPrimaries::BT2020,
                                       GuiColorTransfer::LINEAR,
                                       GuiColorDomainQualification::QUALIFIED}));
  EXPECT_FLOAT_EQ(decision.envelope.minimumLinearComponent, 0.0F);
  EXPECT_FLOAT_EQ(decision.envelope.maximumLinearComponent,
                  HdrLinearWorkingScale::NitsToWorkingUnits(
                      static_cast<float>(HDR10_PQ_OUTPUT_MAX_NITS)));
  EXPECT_TRUE(decision.diagnostics.routeDolbyVisionCompatibleBase);
  EXPECT_TRUE(decision.diagnostics.routeDirectSafeFallback);
  EXPECT_TRUE(decision.diagnostics.routeOptionalReshapeSkipped);
  EXPECT_TRUE(decision.diagnostics.routeNoAppliedDynamicMetadata);
  EXPECT_TRUE(decision.diagnostics.compatibleBaseSourceLayoutValid);
  EXPECT_TRUE(source.dynamicMetadata.dolbyVisionRpu.HasUsableDynamicMetadata())
      << "the RPU remains owned by the source while OPTIONAL_SKIP prevents applying it";

  const auto pq = KODI::RENDERING::VULKAN::QualifyVulkanPqInputEnvelope(
      PqOutputContract(), decision.envelope, 19, 23);
  EXPECT_TRUE(pq.IsValid());
  EXPECT_EQ(pq.status,
            KODI::RENDERING::VULKAN::VulkanPqEnvelopeQualificationStatus::VALID);
}

TEST(TestVulkanSignalEnvelopePolicy, P10Hdr10CompatibleBaseWithoutRpuGetsExactPqEnvelope)
{
  auto source = CompatibleDv81BaseSource();
  source.classification = VideoSourceClassification::DOLBY_VISION_PROFILE_10;
  source.dolbyVision->profile = 10;
  source.dolbyVision->level = 8;
  source.dynamicMetadata.dolbyVisionRpu = {};
  ASSERT_TRUE(source.IsStructurallyValid());
  ASSERT_FALSE(source.dynamicMetadata.dolbyVisionRpu.HasUsableDynamicMetadata());
  auto request = CompatibleDv81BaseRequest(source);
  // Profile 10 compatibility ID 1 selects NONE, not the P8.1 OPTIONAL_SKIP route.
  request.processing.dolbyVisionReshape = DolbyVisionReshapeMode::NONE;
  ASSERT_TRUE(request.IsGenerationQualified());
  const auto resolve = [](const VideoSourceColorState& candidate,
                          const VideoColorRenderRequest& route) {
    return ResolveVideoSignalEnvelopePolicy(candidate, route, GainEvidence, 3840, 2160,
                                            true, 19);
  };
  const auto decision = resolve(source, request);
  ASSERT_TRUE(decision.IsQualified())
      << "P10_COMPATIBLE_BASE_ENVELOPE: "
      << VideoSignalEnvelopeQualificationFailureName(decision.diagnostics.failure);
  EXPECT_EQ(decision.identity.kind,
            LinearSignalEnvelopePolicyKind::DOLBY_VISION_COMPATIBLE_BASE_PQ_DIRECT);
  EXPECT_TRUE(decision.envelope.IsAssociatedWith(19));
  EXPECT_FLOAT_EQ(decision.envelope.minimumLinearComponent, 0.0F);
  EXPECT_FLOAT_EQ(decision.envelope.maximumLinearComponent,
                  HdrLinearWorkingScale::NitsToWorkingUnits(
                      static_cast<float>(HDR10_PQ_OUTPUT_MAX_NITS)));
  EXPECT_TRUE(KODI::RENDERING::VULKAN::QualifyVulkanPqInputEnvelope(
                  PqOutputContract(), decision.envelope, 19, 23).IsValid());

  auto wrong = request;
  wrong.processing.dolbyVisionReshape = DolbyVisionReshapeMode::REQUIRED;
  EXPECT_FALSE(resolve(source, wrong).IsQualified());
  wrong = request;
  wrong.processing.dynamicMetadata = DynamicMetadataMode::PROCESS;
  EXPECT_FALSE(resolve(source, wrong).IsQualified());
  wrong = request;
  wrong.desiredOutput.encoding = OutputEncoding::SDR_BT709;
  EXPECT_FALSE(resolve(source, wrong).IsQualified());
  for (const auto id : {0, 4, 9})
  {
    auto incompatible = source;
    incompatible.dolbyVision->compatibilityId = id;
    incompatible.dolbyVision->baseLayerCompatibility =
        DolbyVisionBaseLayerCompatibility::UNPROVEN;
    wrong = request;
    wrong.source = incompatible;
    EXPECT_FALSE(resolve(incompatible, wrong).IsQualified());
  }
  auto incompatible = source;
  incompatible.dolbyVision->enhancementLayerPresent = true;
  wrong = request;
  wrong.source = incompatible;
  EXPECT_FALSE(resolve(incompatible, wrong).IsQualified());
  incompatible = source;
  incompatible.dolbyVision->residualRequirement = DolbyVisionResidualRequirement::REQUIRED;
  wrong = request;
  wrong.source = incompatible;
  EXPECT_FALSE(resolve(incompatible, wrong).IsQualified());
  incompatible = source;
  incompatible.dolbyVision->baseLayerPresent = false;
  wrong = request;
  wrong.source = incompatible;
  EXPECT_FALSE(resolve(incompatible, wrong).IsQualified());
  EXPECT_FALSE(resolve(source, wrong).IsQualified());
}

TEST(TestVulkanSignalEnvelopePolicy, EquivalentHdr10AndP81BaseIntervalsUseTheSamePqLinearEnvelope)
{
  const auto hdr10Source = HostShapeHdr10YuvSource();
  const auto hdr10Request = QualifiedHdr10Request(hdr10Source);
  const auto containment = Hdr10ContainmentEvidence(hdr10Request, 19, 29);
  const auto hdr10 = ResolveVideoSignalEnvelopePolicy(hdr10Source, hdr10Request, GainEvidence, 3840,
                                                      2160, true, 19, containment, 29);
  ASSERT_TRUE(hdr10.IsQualified())
      << VideoSignalEnvelopeQualificationFailureName(hdr10.diagnostics.failure);

  const auto p81Source = CompatibleDv81BaseSource();
  const auto p81Request = CompatibleDv81BaseRequest(p81Source);
  const auto p81 =
      ResolveVideoSignalEnvelopePolicy(p81Source, p81Request, GainEvidence, 3840, 2160, true, 19);
  ASSERT_TRUE(p81.IsQualified()) << VideoSignalEnvelopeQualificationFailureName(
      p81.diagnostics.failure);

  // Route identity remains distinct: HDR10 is processed with qualified containment while P8.1
  // explicitly skips reshape and presents only its proven compatible base. Their resulting
  // numerical interval is nevertheless identical after each route's own authority checks.
  EXPECT_NE(hdr10.identity.kind, p81.identity.kind);
  EXPECT_EQ(hdr10.envelope, p81.envelope);
  EXPECT_FLOAT_EQ(hdr10.envelope.sdrReferenceWhiteNits, 203.0F);
  EXPECT_FLOAT_EQ(HdrLinearWorkingScale::ToNits(hdr10.envelope.maximumLinearComponent),
                  static_cast<float>(HDR10_PQ_OUTPUT_MAX_NITS));
}


TEST(TestVulkanSignalEnvelopePolicy,
     CompatibleBaseUsesIndependentSettingsGenerationDomains)
{
  const auto source = CompatibleDv81BaseSource();
  auto request = CompatibleDv81BaseRequest(source);
  ASSERT_TRUE(request.outputEnvironment);

  ++request.settingsGeneration;
  ASSERT_NE(request.settingsGeneration,
            request.outputEnvironment->settingsGeneration);

  const auto qualified = ResolveVideoSignalEnvelopePolicy(
      source, request, GainEvidence, 3840, 2160, true, 19);

  ASSERT_TRUE(qualified.IsQualified())
      << VideoSignalEnvelopeQualificationFailureName(
          qualified.diagnostics.failure);

  EXPECT_TRUE(qualified.envelope.IsKnown());
  EXPECT_TRUE(qualified.envelope.IsAssociatedWith(19));
  EXPECT_EQ(qualified.identity.generation, request.settingsGeneration);

  auto invalidDisplay = request;
  ++invalidDisplay.outputEnvironment->displayGeneration;

  const auto stale = ResolveVideoSignalEnvelopePolicy(
      source, invalidDisplay, GainEvidence, 3840, 2160, true, 19);

  EXPECT_FALSE(stale.IsQualified());
  EXPECT_FALSE(stale.envelope.IsKnown());
  EXPECT_EQ(stale.diagnostics.failure,
            VideoSignalEnvelopeQualificationFailure::GENERATION_MISMATCH);

  auto invalidEnvironment = request;
  invalidEnvironment.outputEnvironment->settingsGeneration = 0;

  const auto unqualified = ResolveVideoSignalEnvelopePolicy(
      source, invalidEnvironment, GainEvidence, 3840, 2160, true, 19);

  EXPECT_FALSE(unqualified.IsQualified());
  EXPECT_FALSE(unqualified.envelope.IsKnown());
  EXPECT_EQ(unqualified.diagnostics.failure,
            VideoSignalEnvelopeQualificationFailure::GENERATION_MISMATCH);
}

TEST(TestVulkanSignalEnvelopePolicy, SharedPqLinearEnvelopeQualificationRejectsInvalidBounds)
{
  const double maximumPqWorking = static_cast<double>(
      HdrLinearWorkingScale::NitsToWorkingUnits(static_cast<float>(HDR10_PQ_OUTPUT_MAX_NITS)));

  EXPECT_TRUE(BuildQualifiedPqLinearEnvelope({0.0, maximumPqWorking}, 19).has_value());
  EXPECT_FALSE(BuildQualifiedPqLinearEnvelope({-0.001, 1.0}, 19).has_value());
  EXPECT_FALSE(BuildQualifiedPqLinearEnvelope({2.0, 1.0}, 19).has_value());
  EXPECT_FALSE(
      BuildQualifiedPqLinearEnvelope(
          {0.0, std::nextafter(maximumPqWorking, std::numeric_limits<double>::infinity())}, 19)
          .has_value());
  EXPECT_FALSE(BuildQualifiedPqLinearEnvelope({0.0, std::numeric_limits<double>::infinity()}, 19)
                   .has_value());
  EXPECT_FALSE(BuildQualifiedPqLinearEnvelope({std::numeric_limits<double>::quiet_NaN(), 1.0}, 19)
                   .has_value());
  EXPECT_FALSE(BuildQualifiedPqLinearEnvelope({0.0, maximumPqWorking}, 0).has_value());
}

TEST(TestVulkanSignalEnvelopePolicy,
     P81DirectBaseAcceptsExactVulkanVideoP010ImportWithObservedFullRangeFacts)
{
  // Match the physical flight's source contract and actual decoded extent:
  // Vulkan Video's AV_PIX_FMT_VULKAN carrier normalized to a P010 hardware
  // source, 3832x1600, full-range PQ/BT.2020 NCL, P8.1 profile 8 / compatibility
  // ID 1, proven HDR10 base, no enhancement/residual dependency, and an owned
  // RPU explicitly skipped.
  const VideoSourceColorEncoding encoding{AVCOL_PRI_BT2020, AVCOL_TRC_SMPTE2084,
                                          AVCOL_SPC_BT2020_NCL, VideoColorRange::FULL,
                                          AVCHROMA_LOC_LEFT};
  constexpr uint32_t width = 3832;
  constexpr uint32_t height = 1600;
  auto source = BuildUnknownVideoSourceColorState(width, height, width, height,
                                                  AV_PIX_FMT_P010LE, encoding);
  source.classification = VideoSourceClassification::DOLBY_VISION_PROFILE_8_1;
  source.layout.kind = VideoSourceLayoutKind::HARDWARE_PLANES;
  source.dolbyVision = {8, 6, 1, true, false, DolbyVisionResidualRequirement::NONE,
                        DolbyVisionBaseLayerCompatibility::HDR10_COMPATIBLE};
  source.dynamicMetadata.dolbyVisionRpu = {DynamicMetadataStatus::VALID,
                                           DynamicMetadataRole::PRIMARY, true,
                                           {0x81, 0x01, 0x08}};
  ASSERT_TRUE(source.IsStructurallyValid());
  ASSERT_EQ(source.layout.sampleDepth, 10);
  ASSERT_EQ(source.layout.storageDepth, 16);
  ASSERT_EQ(source.layout.packing.bitShift, 6);
  ASSERT_EQ(source.layout.packing.alignment, VideoSamplePacking::MSB_ALIGNED);

  auto request = CompatibleDv81BaseRequest(source);

  // Model the imported resource contract produced by the Vulkan libplacebo
  // mapper, including its physical extents before they are projected into the
  // request's shift/topology representation.
  KODI::VIDEO::LIBPLACEBO::LibplaceboImportedResourceLayout mapped;
  mapped.sourceLayoutKind = VideoSourceLayoutKind::HARDWARE_PLANES;
  mapped.decodedWidth = width;
  mapped.decodedHeight = height;
  mapped.sampleDepth = 10;
  mapped.storageDepth = 16;
  mapped.bitShift = 6;
  mapped.planes = {{0, width, height, 1, {}}, {1, width / 2, height / 2, 2, {}}};
  const auto qualifiedImport = KODI::VIDEO::LIBPLACEBO::ToQualifiedImportedLayout(mapped);
  ASSERT_TRUE(qualifiedImport);
  request.importedLayout = *qualifiedImport;
  ASSERT_TRUE(request.importedLayout.IsStructurallyValid());
  ASSERT_TRUE(IsExactHardwareTenInSixteenP010Representation(source, request.importedLayout));
  EXPECT_FALSE(IsExactHardwareTenInSixteenP010Import(source, request.importedLayout))
      << "the ordinary HDR10 wrapper is intentionally classification-restricted";

  const auto decision = ResolveVideoSignalEnvelopePolicy(
      source, request, GainEvidence, width, height, true, 19);
  ASSERT_TRUE(decision.IsQualified())
      << VideoSignalEnvelopeQualificationFailureName(decision.diagnostics.failure);
  EXPECT_TRUE(decision.diagnostics.sourceHardwareImportLayoutEvaluated);
  EXPECT_TRUE(decision.diagnostics.sourceHardwareImportLayoutValid);
  EXPECT_TRUE(decision.diagnostics.compatibleBaseSourceLayoutValid);
  EXPECT_TRUE(decision.envelope.IsKnown());
  EXPECT_TRUE(source.dynamicMetadata.dolbyVisionRpu.HasUsableDynamicMetadata());

  auto mismatchedImport = request;
  mismatchedImport.importedLayout.packing.bitShift = 5;
  const auto rejected = ResolveVideoSignalEnvelopePolicy(
      source, mismatchedImport, GainEvidence, width, height, true, 19);
  EXPECT_FALSE(rejected.IsQualified());
  EXPECT_EQ(rejected.diagnostics.failure,
            VideoSignalEnvelopeQualificationFailure::SOURCE_INTERVAL_INVALID);
  EXPECT_FALSE(rejected.diagnostics.sourceHardwareImportLayoutValid);

  auto malformedMapped = mapped;
  malformedMapped.planes[1].width -= 1;
  EXPECT_FALSE(KODI::VIDEO::LIBPLACEBO::ToQualifiedImportedLayout(malformedMapped))
      << "an imported chroma plane whose extent is not covered by the source allocation is rejected";
}

TEST(TestVulkanSignalEnvelopePolicy, P81CompatibleBaseRejectsUnprovenOrIncompatibleFacts)
{
  const auto canonical = CompatibleDv81BaseSource();
  const auto request = CompatibleDv81BaseRequest(canonical);
  const auto reject = [&](VideoSourceColorState source,
                          VideoColorRenderRequest candidate = VideoColorRenderRequest{}) {
    if (!candidate.IsGenerationQualified())
    {
      candidate = request;
      candidate.source = source;
    }
    return ResolveVideoSignalEnvelopePolicy(source, candidate, GainEvidence, 3840, 2160, true,
                                            19);
  };

  auto source = canonical;
  source.dolbyVision->baseLayerCompatibility = DolbyVisionBaseLayerCompatibility::UNPROVEN;
  auto decision = reject(source);
  EXPECT_FALSE(decision.IsQualified());
  EXPECT_EQ(decision.diagnostics.failure, VideoSignalEnvelopeQualificationFailure::ROUTE_UNSUPPORTED);

  source = canonical;
  source.dolbyVision->enhancementLayerPresent = true;
  decision = reject(source);
  EXPECT_FALSE(decision.IsQualified());

  source = canonical;
  source.dolbyVision->residualRequirement = DolbyVisionResidualRequirement::REQUIRED;
  decision = reject(source);
  EXPECT_FALSE(decision.IsQualified());

  source = canonical;
  source.encoding.transfer = AVCOL_TRC_BT709;
  decision = reject(source);
  EXPECT_FALSE(decision.IsQualified());
  EXPECT_EQ(decision.diagnostics.failure,
            VideoSignalEnvelopeQualificationFailure::REQUEST_INVALID);

  source = canonical;
  source.classification = VideoSourceClassification::DOLBY_VISION_PROFILE_5;
  source.dolbyVision->profile = 5;
  decision = reject(source);
  EXPECT_FALSE(decision.IsQualified());
  EXPECT_FALSE(decision.envelope.IsKnown())
      << "DV5 must not enter the compatible-base direct route";
}

TEST(TestVulkanSignalEnvelopePolicy, P81RpuProcessingDoesNotBorrowCompatibleBaseEnvelope)
{
  const auto source = CompatibleDv81BaseSource();
  auto request = CompatibleDv81BaseRequest(source);
  request.disposition = PolicyDisposition::SUPPORTED;
  request.execution = ColorExecutionDisposition::QUALIFIED;
  request.safeFallbackExecution = SafeFallbackExecution::NONE;
  request.processing.path = ProcessingPath::COLOR_PROCESSOR;
  request.processing.dolbyVisionReshape = DolbyVisionReshapeMode::OPTIONAL_APPLY;
  request.processing.dynamicMetadata = DynamicMetadataMode::PROCESS;

  const auto decision = ResolveVideoSignalEnvelopePolicy(
      source, request, GainEvidence, 3840, 2160, true, 19);
  EXPECT_FALSE(decision.IsQualified());
  EXPECT_FALSE(decision.envelope.IsKnown());
  EXPECT_EQ(decision.diagnostics.failure, VideoSignalEnvelopeQualificationFailure::ROUTE_UNSUPPORTED);
}

TEST(TestVulkanSignalEnvelopePolicy, HardwareP010Hdr10RemainsUnqualifiedWithoutImportBound)
{
  const VideoSourceColorEncoding encoding{AVCOL_PRI_BT2020, AVCOL_TRC_SMPTE2084,
                                          AVCOL_SPC_BT2020_NCL, VideoColorRange::LIMITED,
                                          AVCHROMA_LOC_LEFT};
  auto source =
      BuildUnknownVideoSourceColorState(1920, 1080, 1920, 1080, AV_PIX_FMT_P010LE, encoding);
  source.classification = VideoSourceClassification::HDR10;
  source.layout.kind = VideoSourceLayoutKind::HARDWARE_PLANES;
  ASSERT_TRUE(source.IsStructurallyValid());
  ASSERT_EQ(source.layout.sampleDepth, 10);
  ASSERT_EQ(source.layout.storageDepth, 16);
  ASSERT_EQ(source.layout.packing.bitShift, 6);
  ASSERT_EQ(source.layout.packing.alignment, VideoSamplePacking::MSB_ALIGNED);

  auto request = QualifiedHdr10Request(source);
  request.importedLayout = {};
  const auto decision = ResolveVideoSignalEnvelopePolicy(source, request, GainEvidence, 1920,
                                                         1080, true, 19);
  EXPECT_FALSE(decision.IsQualified());
  EXPECT_FALSE(decision.envelope.IsKnown());
  EXPECT_TRUE(decision.diagnostics.sourceSemanticValid);
  EXPECT_TRUE(decision.diagnostics.requestGenerationQualified);
  EXPECT_TRUE(decision.diagnostics.requestIdentityMatch);
  EXPECT_TRUE(decision.diagnostics.routeEligible);
  EXPECT_TRUE(decision.diagnostics.sourceComponentGateEvaluated);
  EXPECT_FALSE(decision.diagnostics.sourceComponentIntervalValid);
  EXPECT_FALSE(decision.diagnostics.sourceBitShiftSupported);
  EXPECT_FALSE(decision.diagnostics.sourceAlignmentSupported);
  EXPECT_TRUE(decision.diagnostics.sourceHardwareImportLayoutEvaluated);
  EXPECT_FALSE(decision.diagnostics.sourceHardwareImportLayoutValid);
  EXPECT_EQ(decision.diagnostics.failure,
            VideoSignalEnvelopeQualificationFailure::SOURCE_INTERVAL_INVALID);
}

TEST(TestVulkanSignalEnvelopePolicy, ExactImportedHardwareP010Hdr10HasFiniteContainedEnvelope)
{
  const VideoSourceColorEncoding encoding{AVCOL_PRI_BT2020, AVCOL_TRC_SMPTE2084,
                                          AVCOL_SPC_BT2020_NCL, VideoColorRange::LIMITED,
                                          AVCHROMA_LOC_LEFT};
  auto source =
      BuildUnknownVideoSourceColorState(1920, 1080, 1920, 1080, AV_PIX_FMT_P010LE, encoding);
  source.classification = VideoSourceClassification::HDR10;
  source.layout.kind = VideoSourceLayoutKind::HARDWARE_PLANES;
  ASSERT_TRUE(source.IsStructurallyValid());
  auto request = QualifiedHdr10Request(source);
  request.importedLayout = HardwareP010ImportedLayout(source);
  ASSERT_TRUE(request.importedLayout.IsStructurallyValid());

  const auto containment = Hdr10ContainmentEvidence(request, 19, 29);
  const auto decision = ResolveVideoSignalEnvelopePolicy(source, request, GainEvidence, 1920, 1080,
                                                         true, 19, containment, 29);
  ASSERT_TRUE(decision.IsQualified())
      << VideoSignalEnvelopeQualificationFailureName(decision.diagnostics.failure);
  EXPECT_TRUE(decision.diagnostics.sourceHardwareImportLayoutEvaluated);
  EXPECT_TRUE(decision.diagnostics.sourceHardwareImportLayoutValid);
  EXPECT_TRUE(decision.diagnostics.sourceBitShiftSupported);
  EXPECT_TRUE(decision.diagnostics.sourceAlignmentSupported);
  EXPECT_TRUE(decision.diagnostics.sourceComponentIntervalValid);
  EXPECT_TRUE(decision.envelope.IsKnown());
  EXPECT_EQ(decision.identity.kind, LinearSignalEnvelopePolicyKind::HDR10_YUV_PRE_PQ_CONTAINED);
  EXPECT_FLOAT_EQ(
      decision.envelope.maximumLinearComponent,
      HdrLinearWorkingScale::NitsToWorkingUnits(static_cast<float>(HDR10_PQ_OUTPUT_MAX_NITS)));
}

TEST(TestVulkanSignalEnvelopePolicy, HardwareP010Hdr10RejectsMismatchedImportedTopology)
{
  const VideoSourceColorEncoding encoding{AVCOL_PRI_BT2020, AVCOL_TRC_SMPTE2084,
                                          AVCOL_SPC_BT2020_NCL, VideoColorRange::LIMITED,
                                          AVCHROMA_LOC_LEFT};
  auto source =
      BuildUnknownVideoSourceColorState(1920, 1080, 1920, 1080, AV_PIX_FMT_P010LE, encoding);
  source.classification = VideoSourceClassification::HDR10;
  source.layout.kind = VideoSourceLayoutKind::HARDWARE_PLANES;
  ASSERT_TRUE(source.IsStructurallyValid());
  const auto containment = Hdr10ContainmentEvidence(QualifiedHdr10Request(source), 19, 29);

  auto request = QualifiedHdr10Request(source);
  request.importedLayout = HardwareP010ImportedLayout(source);
  request.importedLayout.planes[1].componentCount = 1;
  const auto decision = ResolveVideoSignalEnvelopePolicy(source, request, GainEvidence, 1920, 1080,
                                                         true, 19, containment, 29);
  EXPECT_FALSE(decision.IsQualified());
  EXPECT_FALSE(decision.envelope.IsKnown());
  EXPECT_FALSE(decision.diagnostics.sourceHardwareImportLayoutValid);
  EXPECT_EQ(decision.diagnostics.failure,
            VideoSignalEnvelopeQualificationFailure::SOURCE_INTERVAL_INVALID);
}

TEST(TestVulkanSignalEnvelopePolicy, HardwareP010Hdr10RejectsPackingAndPlaneIdentityDrift)
{
  const VideoSourceColorEncoding encoding{AVCOL_PRI_BT2020, AVCOL_TRC_SMPTE2084,
                                          AVCOL_SPC_BT2020_NCL, VideoColorRange::LIMITED,
                                          AVCHROMA_LOC_LEFT};
  auto source =
      BuildUnknownVideoSourceColorState(1920, 1080, 1920, 1080, AV_PIX_FMT_P010LE, encoding);
  source.classification = VideoSourceClassification::HDR10;
  source.layout.kind = VideoSourceLayoutKind::HARDWARE_PLANES;
  ASSERT_TRUE(source.IsStructurallyValid());
  const auto request = QualifiedHdr10Request(source);
  const auto containment = Hdr10ContainmentEvidence(request, 19, 29);

  for (const auto mutation : {0, 1, 2, 3, 4, 5, 6})
  {
    auto mismatched = request;
    mismatched.importedLayout = HardwareP010ImportedLayout(source);
    switch (mutation)
    {
      case 0:
        mismatched.importedLayout.packing.bitShift = 5;
        break;
      case 1:
        mismatched.importedLayout.packing.sampleDepth = 9;
        break;
      case 2:
        mismatched.importedLayout.packing.storageDepth = 15;
        break;
      case 3:
        mismatched.importedLayout.packing.alignment = VideoSamplePacking::LSB_ALIGNED;
        mismatched.importedLayout.packing.bitShift = 0;
        break;
      case 4:
        mismatched.importedLayout.importedTextureCount = 1;
        mismatched.importedLayout.libplaceboPlaneCount = 1;
        break;
      case 5:
        mismatched.importedLayout.planes[1].widthShift = 0;
        break;
      case 6:
        mismatched.importedLayout.planes[1].componentCount = 1;
        break;
    }
    const auto decision = ResolveVideoSignalEnvelopePolicy(source, mismatched, GainEvidence, 1920,
                                                           1080, true, 19, containment, 29);
    EXPECT_FALSE(decision.IsQualified()) << mutation;
    EXPECT_FALSE(decision.envelope.IsKnown()) << mutation;
    EXPECT_FALSE(decision.diagnostics.sourceHardwareImportLayoutValid) << mutation;
    EXPECT_EQ(decision.diagnostics.failure,
              VideoSignalEnvelopeQualificationFailure::SOURCE_INTERVAL_INVALID)
        << mutation;
  }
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

TEST(TestVulkanSignalEnvelopePolicy, QualifiedSdrToPqUsesDistinctReferenceWhiteEnvelope)
{
  const auto source = YuvSdrSource();
  auto request = QualifiedSdrToPqRequest(source);
  ASSERT_TRUE(IsSdrToPqReferenceWhiteProcessingQualified(request));
  ASSERT_TRUE(IsVideoColorOutputStateValid(request.desiredOutput));

  const auto decision = ResolveVideoSignalEnvelopePolicy(source, request, GainEvidence, 1920,
                                                         1080, true, 23);
  ASSERT_TRUE(decision.IsQualified())
      << VideoSignalEnvelopeQualificationFailureName(decision.diagnostics.failure);
  EXPECT_EQ(decision.identity.kind,
            LinearSignalEnvelopePolicyKind::SDR_TO_PQ_REFERENCE_WHITE);
  EXPECT_EQ(decision.identity.generation, 9U);
  EXPECT_EQ(decision.identity.executionQualificationIdentity,
            CombineEnvelopeExecutionIdentities(
                GainEvidence.qualificationIdentity,
                CombineEnvelopeExecutionIdentities(13, 7)));
  EXPECT_TRUE(decision.diagnostics.routeSdrToPqReferenceWhite);
  EXPECT_TRUE(decision.diagnostics.referenceWhiteScaleEvaluated);
  EXPECT_DOUBLE_EQ(decision.diagnostics.referenceWhiteScale,
                   static_cast<double>(250.0F / HdrLinearWorkingScale::NITS_PER_UNIT));
  ASSERT_TRUE(request.outputEnvironment);
  EXPECT_FLOAT_EQ(*request.outputEnvironment->guiReferenceWhiteNits, 250.0F);
  EXPECT_EQ(decision.envelope.domain.primaries, GuiColorPrimaries::BT2020);
  EXPECT_EQ(decision.envelope.domain.transfer, GuiColorTransfer::LINEAR);
  EXPECT_FLOAT_EQ(decision.envelope.sdrReferenceWhiteNits,
                  HdrLinearWorkingScale::NITS_PER_UNIT);
  EXPECT_FLOAT_EQ(decision.envelope.minimumLinearComponent, 0.0F);
  EXPECT_GT(decision.envelope.maximumLinearComponent, 250.0F / 203.0F);
  EXPECT_TRUE(decision.envelope.IsAssociatedWith(23));

  auto directPq = request;
  directPq.outputProcessingIntent.reset();
  directPq.execution = ColorExecutionDisposition::DIRECT;
  directPq.processing.path = ProcessingPath::DIRECT;
  directPq.processing.colorMap.mode = VideoColorMapMode::LIBPLACEBO_DEFAULTS;
  const auto rejected = ResolveVideoSignalEnvelopePolicy(source, directPq, GainEvidence, 1920,
                                                         1080, true, 23);
  EXPECT_FALSE(rejected.IsQualified());
  EXPECT_FALSE(rejected.envelope.IsKnown());
  EXPECT_EQ(rejected.diagnostics.failure,
            VideoSignalEnvelopeQualificationFailure::ROUTE_UNSUPPORTED);
}

TEST(TestVulkanSignalEnvelopePolicy, HardwareP010SdrToPqQualifiesBeforeAndAfterImport)
{
  for (const auto range : {VideoColorRange::LIMITED, VideoColorRange::FULL})
  {
    const auto source = HardwareP010SdrSource(range);
    const auto request = QualifiedSdrToPqRequest(source);
    ASSERT_TRUE(IsExactHardwareTenInSixteenP010Source(source));
    ASSERT_TRUE(IsExactHardwareTenInSixteenP010Representation(source, request.importedLayout));
    auto preImport = request;
    preImport.importedLayout = {};
    EXPECT_TRUE(IsSdrToPqReferenceWhiteProcessingQualified(preImport));
    EXPECT_TRUE(ValidateVideoColorRenderRequestTransportFieldAware(
        preImport, preImport.handle, preImport.identity));
    EXPECT_FALSE(ResolveVideoSignalEnvelopePolicy(source, preImport, GainEvidence, 1920,
                                                   1080, true, 23).IsQualified());
    ASSERT_TRUE(IsSdrToPqReferenceWhiteProcessingQualified(request));
    const auto decision = ResolveVideoSignalEnvelopePolicy(source, request, GainEvidence, 1920,
                                                           1080, true, 23);
    ASSERT_TRUE(decision.IsQualified())
        << VideoSignalEnvelopeQualificationFailureName(decision.diagnostics.failure);
    EXPECT_EQ(decision.identity.kind, LinearSignalEnvelopePolicyKind::SDR_TO_PQ_REFERENCE_WHITE);
    EXPECT_TRUE(decision.diagnostics.sourceHardwareImportLayoutValid);
    EXPECT_TRUE(decision.diagnostics.referenceWhiteScaleEvaluated);

    auto wrongPacking = request;
    wrongPacking.importedLayout.packing.bitShift = 0;
    EXPECT_FALSE(IsSdrToPqReferenceWhiteProcessingQualified(wrongPacking));
    auto wrongTopology = request;
    wrongTopology.importedLayout.planes[1].componentCount = 1;
    EXPECT_FALSE(IsSdrToPqReferenceWhiteProcessingQualified(wrongTopology));
    auto wrongSource = preImport;
    wrongSource.source.layout.kind = VideoSourceLayoutKind::SOFTWARE_PLANES;
    EXPECT_FALSE(IsSdrToPqReferenceWhiteProcessingQualified(wrongSource));
    auto staleIntent = preImport;
    ++staleIntent.rendererExecutionGeneration;
    EXPECT_FALSE(IsSdrToPqReferenceWhiteProcessingQualified(staleIntent));
  }
}

TEST(TestVulkanSignalEnvelopePolicy, SdrToPqEnvelopeFoldsThePictureAdjustment)
{
  const auto source = YuvSdrSource();
  const auto request = QualifiedSdrToPqRequest(source);
  const auto neutral = ResolveVideoSignalEnvelopePolicy(source, request, GainEvidence, 1920,
                                                        1080, true, 23);
  ASSERT_TRUE(neutral.IsQualified());

  // libplacebo applies rgb' = contrast * rgb + brightness to the encoded RGB.
  auto brighter = request;
  brighter.processing.pictureAdjustment = {0.1F, 1.2F};
  const auto raised = ResolveVideoSignalEnvelopePolicy(source, brighter, GainEvidence, 1920,
                                                       1080, true, 23);
  ASSERT_TRUE(raised.IsQualified())
      << VideoSignalEnvelopeQualificationFailureName(raised.diagnostics.failure);
  EXPECT_NEAR(raised.diagnostics.encodedRgb.maximum,
              1.2 * neutral.diagnostics.encodedRgb.maximum + static_cast<double>(0.1F), 1e-6);
  EXPECT_GE(raised.envelope.maximumLinearComponent, neutral.envelope.maximumLinearComponent);

  auto darker = request;
  darker.processing.pictureAdjustment = {-0.2F, 0.5F};
  const auto lowered = ResolveVideoSignalEnvelopePolicy(source, darker, GainEvidence, 1920,
                                                        1080, true, 23);
  ASSERT_TRUE(lowered.IsQualified());
  EXPECT_LT(lowered.diagnostics.encodedRgb.maximum, neutral.diagnostics.encodedRgb.maximum);
  EXPECT_LE(lowered.envelope.maximumLinearComponent, neutral.envelope.maximumLinearComponent);
}

TEST(TestVulkanSignalEnvelopePolicy, PictureAdjustmentOnADirectRouteHasNoEnvelope)
{
  const auto source = RgbSdrSource();
  auto request = QualifiedSdrRequest(source);
  request.processing.pictureAdjustment = {0.1F, 1.0F};
  const auto decision = ResolveVideoSignalEnvelopePolicy(source, request, GainEvidence, 1920,
                                                         1080, true, 17);
  EXPECT_FALSE(decision.IsQualified());
  EXPECT_FALSE(decision.envelope.IsKnown());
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
  ASSERT_TRUE(decision.IsQualified())
      << VideoSignalEnvelopeQualificationFailureName(decision.diagnostics.failure);
  EXPECT_EQ(decision.identity.kind, LinearSignalEnvelopePolicyKind::SDR_DIRECT_YUV_ONE_TO_ONE);
  EXPECT_EQ(decision.identity.executionQualificationIdentity,
            GainEvidence.qualificationIdentity);
  EXPECT_TRUE(decision.envelope.IsAssociatedWith(18));
  EXPECT_FLOAT_EQ(decision.envelope.minimumLinearComponent, 0.0F);
  EXPECT_GT(decision.envelope.maximumLinearComponent, 1.0F);
  EXPECT_TRUE(std::isfinite(decision.envelope.maximumLinearComponent));
}

namespace
{
constexpr VideoReconstructionGainQualification BobGainEvidence{
    2.3823, 0x5678, true, VideoReconstructionFieldOperation::BOB_LINE_AVERAGE};

VideoColorRenderRequest BobSdrRequest(const VideoSourceColorState& source,
                                      VideoScanDeinterlaceIntent intent)
{
  auto request = QualifiedSdrRequest(source);
  request.scanMode = SourceScanMode::INTERLACED;
  const auto sourceScan = MakeVideoSourceScanStateFromFrame(true, true);
  request.fieldRequirement = MakeVideoFieldProcessingRequirement(
      sourceScan, MakeVideoExecutionScanStateFromSource(sourceScan),
      MakeVideoSourceTemporalState(25, 1, false, false, 0), intent, request.identity,
      2'000'000);
  return request;
}
} // namespace

TEST(TestVulkanSignalEnvelopePolicy, AuthorizedBobFieldPassKeepsTheSdrDirectYuvEnvelope)
{
  const auto source = YuvSdrSource();
  const auto progressive = ResolveVideoSignalEnvelopePolicy(
      source, QualifiedSdrRequest(source), GainEvidence, 1920, 1080, true, 18);
  ASSERT_TRUE(progressive.IsQualified());

  const auto request = BobSdrRequest(source, VideoScanDeinterlaceIntent::RENDER_BOB);
  ASSERT_TRUE(request.IsGenerationQualified());
  // A Bob field pass is never a FULL/FRAME realisation; the producer passes
  // fullFrame=false and the operation evidence carries the qualification.
  const auto decision =
      ResolveVideoSignalEnvelopePolicy(source, request, BobGainEvidence, 1920, 1080, false, 21);
  ASSERT_TRUE(decision.IsQualified())
      << VideoSignalEnvelopeQualificationFailureName(decision.diagnostics.failure);
  EXPECT_TRUE(decision.diagnostics.fieldOperationBobLineAverage);
  EXPECT_TRUE(decision.diagnostics.fieldOperationAuthorized);
  EXPECT_EQ(decision.identity.kind,
            LinearSignalEnvelopePolicyKind::SDR_DIRECT_YUV_BOB_LINE_AVERAGE);
  EXPECT_EQ(decision.identity.executionQualificationIdentity,
            BobGainEvidence.qualificationIdentity);
  EXPECT_TRUE(decision.envelope.IsAssociatedWith(21));
  EXPECT_FALSE(decision.envelope.IsAssociatedWith(18));
  // Convex line averaging keeps the per-plane code intervals, so the proven
  // range is exactly the progressive one: same bounds, units and white.
  EXPECT_FLOAT_EQ(decision.envelope.minimumLinearComponent,
                  progressive.envelope.minimumLinearComponent);
  EXPECT_FLOAT_EQ(decision.envelope.maximumLinearComponent,
                  progressive.envelope.maximumLinearComponent);
  EXPECT_FLOAT_EQ(decision.envelope.sdrReferenceWhiteNits,
                  progressive.envelope.sdrReferenceWhiteNits);
  EXPECT_EQ(decision.envelope.domain.primaries, progressive.envelope.domain.primaries);
  EXPECT_EQ(decision.envelope.domain.transfer, progressive.envelope.domain.transfer);
}

TEST(TestVulkanSignalEnvelopePolicy, InterlacedInputWithoutBobEvidenceStaysUnknown)
{
  const auto source = YuvSdrSource();
  const auto request = BobSdrRequest(source, VideoScanDeinterlaceIntent::RENDER_BOB);
  // Scan category alone never qualifies: whole-frame evidence for interlaced
  // input (weave, or an unattested operation) is rejected.
  for (const bool fullFrame : {true, false})
  {
    const auto decision = ResolveVideoSignalEnvelopePolicy(source, request, GainEvidence, 1920,
                                                           1080, fullFrame, 21);
    EXPECT_FALSE(decision.IsQualified());
    EXPECT_FALSE(decision.envelope.IsKnown());
    EXPECT_EQ(decision.diagnostics.failure,
              VideoSignalEnvelopeQualificationFailure::SCAN_UNSUPPORTED);
  }
}

TEST(TestVulkanSignalEnvelopePolicy, BobEvidenceRequiresRenderManagerBobAuthorization)
{
  const auto source = YuvSdrSource();

  // Progressive request: Bob evidence contradicts the authorised operation.
  const auto progressive = ResolveVideoSignalEnvelopePolicy(
      source, QualifiedSdrRequest(source), BobGainEvidence, 1920, 1080, false, 21);
  EXPECT_FALSE(progressive.IsQualified());
  EXPECT_EQ(progressive.diagnostics.failure,
            VideoSignalEnvelopeQualificationFailure::SCAN_UNSUPPORTED);

  // Interlaced, but RenderManager authorised a different method.
  for (const auto intent :
       {VideoScanDeinterlaceIntent::RENDER_BLEND, VideoScanDeinterlaceIntent::OTHER})
  {
    const auto request = BobSdrRequest(source, intent);
    const auto decision =
        ResolveVideoSignalEnvelopePolicy(source, request, BobGainEvidence, 1920, 1080, false, 21);
    // Whether the request is rejected structurally or at the operation gate,
    // Bob evidence must not produce a known envelope for another method.
    EXPECT_FALSE(decision.IsQualified());
    EXPECT_FALSE(decision.envelope.IsKnown());
    EXPECT_FALSE(decision.diagnostics.fieldOperationAuthorized);
  }

  // Interlaced without a supplied field requirement.
  auto unsupplied = QualifiedSdrRequest(source);
  unsupplied.scanMode = SourceScanMode::INTERLACED;
  const auto noRequirement = ResolveVideoSignalEnvelopePolicy(
      source, unsupplied, BobGainEvidence, 1920, 1080, false, 21);
  EXPECT_FALSE(noRequirement.IsQualified());
  EXPECT_FALSE(noRequirement.envelope.IsKnown());
}

TEST(TestVulkanSignalEnvelopePolicy, BobEnvelopeKeepsGeometryAndRouteRequirements)
{
  const auto source = YuvSdrSource();
  const auto request = BobSdrRequest(source, VideoScanDeinterlaceIntent::RENDER_BOB);

  const auto scaled =
      ResolveVideoSignalEnvelopePolicy(source, request, BobGainEvidence, 1280, 720, false, 21);
  EXPECT_FALSE(scaled.IsQualified());
  EXPECT_EQ(scaled.diagnostics.failure,
            VideoSignalEnvelopeQualificationFailure::GEOMETRY_UNSUPPORTED);

  auto cropped = source;
  cropped.layout.cropTop = 2;
  auto croppedRequest = BobSdrRequest(cropped, VideoScanDeinterlaceIntent::RENDER_BOB);
  const auto croppedDecision = ResolveVideoSignalEnvelopePolicy(
      cropped, croppedRequest, BobGainEvidence, 1920, 1080, false, 21);
  EXPECT_FALSE(croppedDecision.IsQualified());

  // SDR->PQ keeps its progressive-only contract.
  auto toPq = QualifiedSdrToPqRequest(source);
  toPq.scanMode = SourceScanMode::INTERLACED;
  toPq.fieldRequirement = request.fieldRequirement;
  const auto pq =
      ResolveVideoSignalEnvelopePolicy(source, toPq, BobGainEvidence, 1920, 1080, false, 21);
  EXPECT_FALSE(pq.IsQualified());
  EXPECT_FALSE(pq.envelope.IsKnown());

  // RGB has no qualified Bob kind.
  const auto rgb = RgbSdrSource();
  const auto rgbDecision = ResolveVideoSignalEnvelopePolicy(
      rgb, BobSdrRequest(rgb, VideoScanDeinterlaceIntent::RENDER_BOB), BobGainEvidence, 1920,
      1080, false, 21);
  EXPECT_FALSE(rgbDecision.IsQualified());
}

TEST(TestVulkanSignalEnvelopePolicy, HostShapeTenBitLsbInSixteenBitSourceQualifies)
{
  const auto source = HostShapeTenBitYuvSource();
  EXPECT_STREQ(VIDEO_SIGNAL_ENVELOPE_PACKING_POLICY_VERSION,
               "YUV_IMPORTED_PACKING_EXACT_SOFTWARE_LSB_HARDWARE_NV12_P010_V3");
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
  EXPECT_TRUE(decision.diagnostics.sourceMatrixQualified);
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
  EXPECT_TRUE(decision.diagnostics.sourcePrimariesQualifiedEvaluated);
  EXPECT_TRUE(decision.diagnostics.sourcePrimariesQualified);
  EXPECT_TRUE(decision.diagnostics.sourceTransferQualifiedEvaluated);
  EXPECT_TRUE(decision.diagnostics.sourceTransferQualified);
  EXPECT_TRUE(decision.diagnostics.reconstructionGainEvaluated);
  EXPECT_TRUE(decision.diagnostics.reconstructionGainValid);
  EXPECT_TRUE(decision.diagnostics.sourceComponentGateEvaluated);
  EXPECT_TRUE(decision.diagnostics.sourceMatrixQualifiedEvaluated);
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
  EXPECT_FALSE(decision.diagnostics.sourcePrimariesQualifiedEvaluated);
  EXPECT_FALSE(decision.diagnostics.sourceTransferQualifiedEvaluated);
  EXPECT_FALSE(decision.diagnostics.reconstructionGainEvaluated);
  EXPECT_FALSE(decision.diagnostics.sourceComponentGateEvaluated);
  EXPECT_FALSE(decision.diagnostics.sourceOrganizationYuvEvaluated);
  EXPECT_FALSE(decision.diagnostics.sourceMatrixQualifiedEvaluated);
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
         source.encoding.matrix = AVCOL_SPC_BT2020_NCL;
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

TEST(TestVulkanSignalEnvelopePolicy, ExactHardwareP010SdrPackingQualifies)
{
  const auto source = HardwareP010SdrSource(VideoColorRange::LIMITED);
  ASSERT_TRUE(source.IsStructurallyValid());
  ASSERT_EQ(source.layout.sampleDepth, 10);
  ASSERT_EQ(source.layout.storageDepth, 16);
  ASSERT_EQ(source.layout.packing.bitShift, 6);
  ASSERT_EQ(source.layout.packing.alignment, VideoSamplePacking::MSB_ALIGNED);
  const auto request = QualifiedSdrRequest(source);
  ASSERT_TRUE(IsExactHardwareTenInSixteenP010Representation(source, request.importedLayout));
  const auto decision = ResolveVideoSignalEnvelopePolicy(source, request, GainEvidence, 1920,
                                                         1080, true, 18);
  ASSERT_TRUE(decision.IsQualified())
      << VideoSignalEnvelopeQualificationFailureName(decision.diagnostics.failure)
      << " yuv=" << decision.diagnostics.sourceOrganizationYuv
      << " matrix=" << decision.diagnostics.sourceMatrixQualified
      << " alphaAbsent=" << decision.diagnostics.sourceAlphaAbsent
      << " sample=" << decision.diagnostics.sourceSampleDepthSupported
      << " storage=" << decision.diagnostics.sourceStorageRepresentationSupported
      << " packing=" << decision.diagnostics.sourcePackingStructurallyValid
      << " packingDepth=" << decision.diagnostics.sourcePackingSampleDepthMatches
      << " storagePacking=" << decision.diagnostics.sourceStorageMatchesPacking
      << " shift=" << decision.diagnostics.sourceBitShiftSupported
      << " alignment=" << decision.diagnostics.sourceAlignmentSupported
      << " range=" << decision.diagnostics.sourceRangeSupported;
  EXPECT_TRUE(decision.diagnostics.sourceComponentIntervalValid);
  EXPECT_TRUE(decision.diagnostics.sourceBitShiftSupported);
  EXPECT_TRUE(decision.diagnostics.sourceAlignmentSupported);
  EXPECT_TRUE(decision.envelope.IsKnown());
  EXPECT_EQ(decision.diagnostics.lumaCodeInterval.minimum, 64.0);
  EXPECT_EQ(decision.diagnostics.lumaCodeInterval.maximum, 940.0);
  EXPECT_EQ(decision.diagnostics.chromaCodeInterval.minimum, 64.0);
  EXPECT_EQ(decision.diagnostics.chromaCodeInterval.maximum, 960.0);
}

TEST(TestVulkanSignalEnvelopePolicy, ExactEightKHardwareNv12SdrPackingQualifies)
{
  const auto source = HardwareNv12SdrSource();
  ASSERT_TRUE(source.IsStructurallyValid());
  ASSERT_TRUE(source.layout.packing.IsStructurallyValid());
  ASSERT_TRUE(source.layout.pixelStructure.IsStructurallyValid());
  EXPECT_EQ(source.layout.pixelFormat, AV_PIX_FMT_NV12);
  EXPECT_EQ(source.layout.decodedWidth, 7680U);
  EXPECT_EQ(source.layout.decodedHeight, 4320U);
  EXPECT_EQ(source.layout.pixelStructure.organization, VideoSourcePixelOrganization::YUV);
  EXPECT_TRUE(source.layout.pixelStructure.chromaSubsampling.applicable);
  EXPECT_EQ(source.layout.pixelStructure.chromaSubsampling.widthShift, 1);
  EXPECT_EQ(source.layout.pixelStructure.chromaSubsampling.heightShift, 1);
  EXPECT_EQ(source.layout.pixelStructure.alpha.presence, VideoSourceAlphaPresence::ABSENT);
  EXPECT_EQ(source.layout.sampleDepth, 8);
  EXPECT_EQ(source.layout.storageDepth, 8);
  EXPECT_EQ(source.layout.packing.sampleDepth, 8);
  EXPECT_EQ(source.layout.packing.storageDepth, 8);
  EXPECT_EQ(source.layout.packing.bitShift, 0);
  EXPECT_EQ(source.layout.packing.alignment, VideoSamplePacking::LSB_ALIGNED);

  const auto request = QualifiedSdrRequest(source);
  ASSERT_TRUE(IsExactHardwareEightInEightNV12Representation(source, request.importedLayout));
  ASSERT_EQ(request.importedLayout.importedTextureCount, 2);
  EXPECT_EQ(request.importedLayout.planes[0].componentCount, 1);
  EXPECT_EQ(request.importedLayout.planes[0].widthShift, 0);
  EXPECT_EQ(request.importedLayout.planes[0].heightShift, 0);
  EXPECT_EQ(request.importedLayout.planes[1].componentCount, 2);
  EXPECT_EQ(request.importedLayout.planes[1].widthShift, 1);
  EXPECT_EQ(request.importedLayout.planes[1].heightShift, 1);

  const auto decision = ResolveVideoSignalEnvelopePolicy(source, request, GainEvidence, 7680, 4320,
                                                         true, 18);
  ASSERT_TRUE(decision.IsQualified())
      << VideoSignalEnvelopeQualificationFailureName(decision.diagnostics.failure)
      << " hardwareLayout=" << decision.diagnostics.sourceHardwareImportLayoutValid
      << " shift=" << decision.diagnostics.sourceBitShiftSupported
      << " alignment=" << decision.diagnostics.sourceAlignmentSupported;
  EXPECT_TRUE(decision.diagnostics.sourceHardwareImportLayoutValid);
  EXPECT_TRUE(decision.diagnostics.sourceComponentIntervalValid);
  EXPECT_TRUE(decision.diagnostics.sourceBitShiftSupported);
  EXPECT_TRUE(decision.diagnostics.sourceAlignmentSupported);
  EXPECT_TRUE(decision.diagnostics.sourceRangeSupported);
  EXPECT_TRUE(decision.envelope.IsKnown());
  EXPECT_EQ(decision.diagnostics.lumaCodeInterval.minimum, 16.0);
  EXPECT_EQ(decision.diagnostics.lumaCodeInterval.maximum, 235.0);
  EXPECT_EQ(decision.diagnostics.chromaCodeInterval.minimum, 16.0);
  EXPECT_EQ(decision.diagnostics.chromaCodeInterval.maximum, 240.0);
}

TEST(TestVulkanSignalEnvelopePolicy, HardwareNv12NearMissLayoutsAndSourceFactsFailClosed)
{
  const auto canonical = HardwareNv12SdrSource();
  const auto assertRejected = [](VideoSourceColorState source, const char* label,
                                 bool representationMustReject = true)
  {
    auto request = QualifiedSdrRequest(source);
    const auto decision = ResolveVideoSignalEnvelopePolicy(
        source, request, GainEvidence, source.layout.visibleWidth, source.layout.visibleHeight,
        true, 18);
    if (representationMustReject)
    {
      EXPECT_FALSE(IsExactHardwareEightInEightNV12Representation(source, request.importedLayout))
          << label;
    }
    EXPECT_FALSE(decision.IsQualified()) << label;
    EXPECT_FALSE(decision.envelope.IsKnown()) << label;
  };

  auto wrongFormat = canonical;
  wrongFormat.layout.pixelFormat = AV_PIX_FMT_YUV420P;
  assertRejected(wrongFormat, "wrong-source-format");

  auto wrongChroma = canonical;
  wrongChroma.layout.pixelStructure.chromaSubsampling.widthShift = 0;
  assertRejected(wrongChroma, "wrong-source-chroma-subsampling");

  auto wrongComponentPlane = canonical;
  wrongComponentPlane.layout.pixelStructure.components[1].planeIndex = 0;
  assertRejected(wrongComponentPlane, "wrong-component-plane");

  auto wrongDepth = canonical;
  wrongDepth.layout.sampleDepth = 10;
  wrongDepth.layout.storageDepth = 16;
  wrongDepth.layout.packing = {10, 16, 6, VideoSamplePacking::MSB_ALIGNED};
  assertRejected(wrongDepth, "unsupported-depth-and-storage");

  auto nonzeroShift = canonical;
  nonzeroShift.layout.packing.bitShift = 1;
  assertRejected(nonzeroShift, "nonzero-shift");

  auto wrongAlignment = canonical;
  wrongAlignment.layout.packing.alignment = VideoSamplePacking::MSB_ALIGNED;
  assertRejected(wrongAlignment, "unsupported-alignment");

  auto wrongRange = canonical;
  wrongRange.encoding.range = VideoColorRange::UNKNOWN;
  assertRejected(wrongRange, "unknown-range", false);

  auto wrongPrimaries = canonical;
  wrongPrimaries.encoding.primaries = AVCOL_PRI_BT2020;
  assertRejected(wrongPrimaries, "wrong-primaries", false);

  auto wrongTransfer = canonical;
  wrongTransfer.encoding.transfer = AVCOL_TRC_SMPTE2084;
  assertRejected(wrongTransfer, "wrong-transfer", false);

  auto wrongMatrix = canonical;
  wrongMatrix.encoding.matrix = AVCOL_SPC_BT2020_NCL;
  assertRejected(wrongMatrix, "wrong-matrix", false);

  auto unexpectedAlpha = canonical;
  unexpectedAlpha.layout.pixelStructure.alpha = {VideoSourceAlphaPresence::PRESENT,
                                                 VideoSourceAlphaAssociation::STRAIGHT};
  assertRejected(unexpectedAlpha, "unexpected-alpha");

  auto wrongSourcePlaneCount = canonical;
  wrongSourcePlaneCount.layout.planeCount = 1;
  assertRejected(wrongSourcePlaneCount, "wrong-source-plane-count");
}

TEST(TestVulkanSignalEnvelopePolicy, HardwareNv12RejectsImportedTopologyAndIdentityDrift)
{
  const auto source = HardwareNv12SdrSource();
  auto request = QualifiedSdrRequest(source);
  auto reject = [&]
  {
    const auto decision = ResolveVideoSignalEnvelopePolicy(source, request, GainEvidence, 7680,
                                                           4320, true, 18);
    EXPECT_FALSE(decision.IsQualified());
    EXPECT_FALSE(decision.envelope.IsKnown());
    EXPECT_EQ(decision.diagnostics.failure,
              VideoSignalEnvelopeQualificationFailure::SOURCE_INTERVAL_INVALID);
  };

  request.importedLayout.importedTextureCount = 1;
  request.importedLayout.libplaceboPlaneCount = 1;
  reject();

  request = QualifiedSdrRequest(source);
  request.importedLayout.planes[1].componentCount = 1;
  reject();

  request = QualifiedSdrRequest(source);
  request.importedLayout.planes[1].widthShift = 0;
  reject();

  request = QualifiedSdrRequest(source);
  request.importedLayout.packing.storageDepth = 16;
  reject();

  request = QualifiedSdrRequest(source);
  request.identity.sequence = 0;
  const auto invalidIdentity = ResolveVideoSignalEnvelopePolicy(source, request, GainEvidence, 7680,
                                                                4320, true, 18);
  EXPECT_FALSE(invalidIdentity.IsQualified());
  EXPECT_EQ(invalidIdentity.diagnostics.failure,
            VideoSignalEnvelopeQualificationFailure::REQUEST_INVALID);

  request = QualifiedSdrRequest(source);
  request.outputEnvironment->displayGeneration++;
  const auto staleEnvironment = ResolveVideoSignalEnvelopePolicy(source, request, GainEvidence,
                                                                 7680, 4320, true, 18);
  EXPECT_FALSE(staleEnvironment.IsQualified());
  EXPECT_EQ(staleEnvironment.diagnostics.failure,
            VideoSignalEnvelopeQualificationFailure::GENERATION_MISMATCH);
}

TEST(TestVulkanSignalEnvelopePolicy, HardwareP010SdrRejectsMismatchedImporterPacking)
{
  const auto source = HardwareP010SdrSource(VideoColorRange::LIMITED);
  auto request = QualifiedSdrRequest(source);
  ASSERT_TRUE(request.importedLayout.IsStructurallyValid());

  request.importedLayout.packing.bitShift = 5;
  auto decision = ResolveVideoSignalEnvelopePolicy(source, request, GainEvidence, 1920, 1080, true,
                                                  18);
  EXPECT_FALSE(decision.IsQualified());
  EXPECT_FALSE(decision.envelope.IsKnown());
  EXPECT_FALSE(decision.diagnostics.sourceComponentIntervalValid);
  EXPECT_FALSE(decision.diagnostics.sourceBitShiftSupported);
  EXPECT_FALSE(decision.diagnostics.sourceAlignmentSupported);
  EXPECT_EQ(decision.diagnostics.failure,
            VideoSignalEnvelopeQualificationFailure::SOURCE_INTERVAL_INVALID);

  request = QualifiedSdrRequest(source);
  request.importedLayout.packing.alignment = VideoSamplePacking::LSB_ALIGNED;
  decision = ResolveVideoSignalEnvelopePolicy(source, request, GainEvidence, 1920, 1080, true, 18);
  EXPECT_FALSE(decision.IsQualified());
  EXPECT_FALSE(decision.envelope.IsKnown());
  EXPECT_FALSE(decision.diagnostics.sourceComponentIntervalValid);
}

TEST(TestVulkanSignalEnvelopePolicy, HardwareP010SdrRejectsMalformedSourcePacking)
{
  auto source = HardwareP010SdrSource(VideoColorRange::LIMITED);
  source.layout.packing.bitShift = 5;
  auto decision = ResolveVideoSignalEnvelopePolicy(source, QualifiedSdrRequest(source), GainEvidence,
                                                   1920, 1080, true, 18);
  EXPECT_FALSE(decision.IsQualified());
  EXPECT_FALSE(decision.envelope.IsKnown());

  source = HardwareP010SdrSource(VideoColorRange::LIMITED);
  source.layout.packing.alignment = VideoSamplePacking::LSB_ALIGNED;
  decision = ResolveVideoSignalEnvelopePolicy(source, QualifiedSdrRequest(source), GainEvidence,
                                              1920, 1080, true, 18);
  EXPECT_FALSE(decision.IsQualified());
  EXPECT_FALSE(decision.envelope.IsKnown());
}

TEST(TestVulkanSignalEnvelopePolicy, HardwareP010SdrFullRangeUsesTenBitCodeDomain)
{
  const auto source = HardwareP010SdrSource(VideoColorRange::FULL);
  const auto decision = ResolveVideoSignalEnvelopePolicy(
      source, QualifiedSdrRequest(source), GainEvidence, 1920, 1080, true, 18);
  ASSERT_TRUE(decision.IsQualified())
      << VideoSignalEnvelopeQualificationFailureName(decision.diagnostics.failure);
  EXPECT_EQ(decision.diagnostics.lumaCodeInterval.minimum, 0.0);
  EXPECT_EQ(decision.diagnostics.lumaCodeInterval.maximum, 1023.0);
  EXPECT_EQ(decision.diagnostics.chromaCodeInterval.minimum, 0.0);
  EXPECT_EQ(decision.diagnostics.chromaCodeInterval.maximum, 1023.0);
  EXPECT_TRUE(decision.envelope.IsKnown());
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
  source.encoding.matrix = AVCOL_SPC_BT2020_NCL;
  auto request = QualifiedSdrRequest(source);
  const auto decision = ResolveVideoSignalEnvelopePolicy(source, request, GainEvidence, 1920,
                                                         1080, true, 18);
  EXPECT_FALSE(decision.IsQualified());
  EXPECT_FALSE(decision.envelope.IsKnown());
}

namespace
{
VideoSourceColorState Bt601YuvSdrSource(AVColorPrimaries primaries, AVColorSpace matrix)
{
  auto source = YuvSdrSource();
  source.encoding.primaries = primaries;
  source.encoding.transfer = AVCOL_TRC_SMPTE170M;
  source.encoding.matrix = matrix;
  return source;
}
} // namespace

TEST(TestVulkanSignalEnvelopePolicy, LinearSdrRouteColorimetryAdmitsBt709AndBt601Only)
{
  EXPECT_TRUE(HasLinearSdrRouteColorimetry(YuvSdrSource()));
  EXPECT_TRUE(HasLinearSdrRouteColorimetry(RgbSdrSource()));
  EXPECT_TRUE(HasLinearSdrRouteColorimetry(
      Bt601YuvSdrSource(AVCOL_PRI_SMPTE170M, AVCOL_SPC_SMPTE170M)));
  EXPECT_TRUE(HasLinearSdrRouteColorimetry(
      Bt601YuvSdrSource(AVCOL_PRI_BT470BG, AVCOL_SPC_BT470BG)));

  auto source = YuvSdrSource();
  source.encoding.primaries = AVCOL_PRI_BT2020;
  EXPECT_FALSE(HasLinearSdrRouteColorimetry(source));
  source = YuvSdrSource();
  source.encoding.transfer = AVCOL_TRC_GAMMA28;
  EXPECT_FALSE(HasLinearSdrRouteColorimetry(source));
  source = YuvSdrSource();
  source.encoding.matrix = AVCOL_SPC_RGB;
  EXPECT_FALSE(HasLinearSdrRouteColorimetry(source));
  auto rgb = RgbSdrSource();
  rgb.encoding.matrix = AVCOL_SPC_SMPTE170M;
  EXPECT_FALSE(HasLinearSdrRouteColorimetry(rgb));
}

TEST(TestVulkanSignalEnvelopePolicy, LinearGamutConversionGainBoundsEveryRouteTarget)
{
  const auto identity = ResolveLinearGamutConversionGain(AVCOL_PRI_BT709, AVCOL_PRI_BT709);
  ASSERT_TRUE(identity);
  EXPECT_EQ(identity->minimum, 0.0);
  EXPECT_EQ(identity->maximum, 1.0);

  // SMPTE 170M (SMPTE C) reaches slightly outside BT.709 blue-ward; BT.470BG green does
  // further. Both sit inside BT.2020, so the PQ route needs no negative allowance.
  const auto ntscTo709 = ResolveLinearGamutConversionGain(AVCOL_PRI_SMPTE170M, AVCOL_PRI_BT709);
  ASSERT_TRUE(ntscTo709);
  EXPECT_NEAR(ntscTo709->minimum, -0.005991, 1e-5);
  EXPECT_NEAR(ntscTo709->maximum, 1.005991, 1e-5);
  const auto palTo709 = ResolveLinearGamutConversionGain(AVCOL_PRI_BT470BG, AVCOL_PRI_BT709);
  ASSERT_TRUE(palTo709);
  EXPECT_NEAR(palTo709->minimum, -0.044043, 1e-5);
  EXPECT_NEAR(palTo709->maximum, 1.044043, 1e-5);
  for (const auto primaries : {AVCOL_PRI_SMPTE170M, AVCOL_PRI_BT470BG})
  {
    const auto to2020 = ResolveLinearGamutConversionGain(primaries, AVCOL_PRI_BT2020);
    ASSERT_TRUE(to2020);
    EXPECT_EQ(to2020->minimum, 0.0);
    EXPECT_NEAR(to2020->maximum, 1.0, 1e-9);
  }
  EXPECT_FALSE(ResolveLinearGamutConversionGain(AVCOL_PRI_BT470M, AVCOL_PRI_BT709));
}

TEST(TestVulkanSignalEnvelopePolicy, Bt601SdrDirectYuvUsesBt601MatrixAndGamutBound)
{
  const auto bt709 = YuvSdrSource();
  const auto bt709Decision = ResolveVideoSignalEnvelopePolicy(
      bt709, QualifiedSdrRequest(bt709), GainEvidence, 1920, 1080, true, 18);
  ASSERT_TRUE(bt709Decision.IsQualified());

  // BT.601 matrix with BT.709 primaries: only the Y'CbCr coefficients change. The BT.601
  // chroma coefficients are smaller, so the encoded RGB excursion shrinks.
  auto matrixOnly = bt709;
  matrixOnly.encoding.matrix = AVCOL_SPC_SMPTE170M;
  const auto matrixDecision = ResolveVideoSignalEnvelopePolicy(
      matrixOnly, QualifiedSdrRequest(matrixOnly), GainEvidence, 1920, 1080, true, 18);
  ASSERT_TRUE(matrixDecision.IsQualified())
      << VideoSignalEnvelopeQualificationFailureName(matrixDecision.diagnostics.failure);
  EXPECT_TRUE(matrixDecision.diagnostics.sourceMatrixQualified);
  EXPECT_LT(matrixDecision.diagnostics.encodedRgb.maximum,
            bt709Decision.diagnostics.encodedRgb.maximum);
  EXPECT_EQ(matrixDecision.diagnostics.sourceGamutConversionGain.minimum, 0.0);
  EXPECT_EQ(matrixDecision.diagnostics.sourceGamutConversionGain.maximum, 1.0);
  EXPECT_FLOAT_EQ(matrixDecision.envelope.minimumLinearComponent, 0.0F);

  for (const auto [primaries, matrix] :
       {std::pair{AVCOL_PRI_SMPTE170M, AVCOL_SPC_SMPTE170M},
        std::pair{AVCOL_PRI_BT470BG, AVCOL_SPC_BT470BG}})
  {
    const auto source = Bt601YuvSdrSource(primaries, matrix);
    const auto decision = ResolveVideoSignalEnvelopePolicy(
        source, QualifiedSdrRequest(source), GainEvidence, 1920, 1080, true, 18);
    ASSERT_TRUE(decision.IsQualified())
        << VideoSignalEnvelopeQualificationFailureName(decision.diagnostics.failure);
    EXPECT_EQ(decision.identity.kind, LinearSignalEnvelopePolicyKind::SDR_DIRECT_YUV_ONE_TO_ONE);
    EXPECT_TRUE(decision.diagnostics.sourcePrimariesQualified);
    EXPECT_TRUE(decision.diagnostics.sourceTransferQualified);
    EXPECT_TRUE(decision.diagnostics.sourceGamutConversionEvaluated);
    EXPECT_TRUE(decision.diagnostics.sourceGamutConversionValid);
    EXPECT_EQ(decision.envelope.domain.primaries, GuiColorPrimaries::BT709);

    const double encodedLinear =
        std::pow(matrixDecision.diagnostics.encodedRgb.maximum, 2.4);
    const auto gain = *ResolveLinearGamutConversionGain(primaries, AVCOL_PRI_BT709);
    EXPECT_DOUBLE_EQ(decision.diagnostics.encodedRgb.maximum,
                     matrixDecision.diagnostics.encodedRgb.maximum);
    EXPECT_LT(decision.envelope.minimumLinearComponent, 0.0F);
    EXPECT_FLOAT_EQ(decision.envelope.minimumLinearComponent,
                    static_cast<float>(encodedLinear * gain.minimum));
    EXPECT_FLOAT_EQ(decision.envelope.maximumLinearComponent,
                    static_cast<float>(encodedLinear * gain.maximum));
    EXPECT_TRUE(decision.envelope.IsAssociatedWith(18));
  }
}

TEST(TestVulkanSignalEnvelopePolicy, Bt601SdrToPqQualifiesInsideBt2020)
{
  for (const auto [primaries, matrix] :
       {std::pair{AVCOL_PRI_SMPTE170M, AVCOL_SPC_SMPTE170M},
        std::pair{AVCOL_PRI_BT470BG, AVCOL_SPC_BT470BG}})
  {
    const auto source = Bt601YuvSdrSource(primaries, matrix);
    auto request = QualifiedSdrToPqRequest(source);
    ASSERT_TRUE(IsSdrToPqReferenceWhiteProcessingQualified(request));
    const auto decision = ResolveVideoSignalEnvelopePolicy(source, request, GainEvidence, 1920,
                                                           1080, true, 23);
    ASSERT_TRUE(decision.IsQualified())
        << VideoSignalEnvelopeQualificationFailureName(decision.diagnostics.failure);
    EXPECT_EQ(decision.identity.kind, LinearSignalEnvelopePolicyKind::SDR_TO_PQ_REFERENCE_WHITE);
    EXPECT_EQ(decision.envelope.domain.primaries, GuiColorPrimaries::BT2020);
    EXPECT_EQ(decision.diagnostics.sourceGamutConversionGain.minimum, 0.0);
    EXPECT_FLOAT_EQ(decision.envelope.minimumLinearComponent, 0.0F);
    EXPECT_GT(decision.envelope.maximumLinearComponent, 250.0F / 203.0F);
  }
}

TEST(TestVulkanSignalEnvelopePolicy, UnadmittedSdrColorimetryStillFailsClosed)
{
  auto wideGamut = YuvSdrSource();
  wideGamut.encoding.primaries = AVCOL_PRI_BT2020;
  auto decision = ResolveVideoSignalEnvelopePolicy(wideGamut, QualifiedSdrRequest(wideGamut),
                                                   GainEvidence, 1920, 1080, true, 18);
  EXPECT_FALSE(decision.IsQualified());
  EXPECT_FALSE(decision.diagnostics.sourcePrimariesQualified);
  EXPECT_EQ(decision.diagnostics.failure,
            VideoSignalEnvelopeQualificationFailure::SOURCE_INTERVAL_INVALID);

  auto gamma28 = Bt601YuvSdrSource(AVCOL_PRI_BT470BG, AVCOL_SPC_BT470BG);
  gamma28.encoding.transfer = AVCOL_TRC_GAMMA28;
  decision = ResolveVideoSignalEnvelopePolicy(gamma28, QualifiedSdrRequest(gamma28),
                                              GainEvidence, 1920, 1080, true, 18);
  EXPECT_FALSE(decision.IsQualified());
  EXPECT_FALSE(decision.diagnostics.sourceTransferQualified);
}
} // namespace KODI::VIDEO
