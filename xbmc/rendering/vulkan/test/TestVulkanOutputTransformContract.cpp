#include "rendering/vulkan/VulkanOutputTransformContract.h"
#include "rendering/vulkan/VulkanFusedOutputPrimitive.h"
#include "rendering/vulkan/VulkanWaylandFrameLifecycle.h"

#include <gtest/gtest.h>

#include <limits>

using namespace KODI::RENDERING;
using namespace KODI::RENDERING::VULKAN;
using namespace KODI::VIDEO;

namespace
{
GraphicsExecutionContextIdentity Context()
{
  return {GraphicsBackendType::VULKAN, GraphicsPhysicalDeviceIdentity{7}, 19};
}

VulkanOutputTransformInput Input(VulkanCompositionWorkingMode mode)
{
  return {{1, 2, 3, 4, 5, Context()}, Context(), {1920, 1080},
          VK_FORMAT_R16G16B16A16_SFLOAT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, mode, true,
          true};
}

VideoOutputContractBuildResult Output(OutputSurfaceEncoding encoding)
{
  VideoOutputContractBuildResult result;
  result.status = VideoOutputContractBuildStatus::VALID;
  auto& contracts = result.contracts;
  contracts.surface = {encoding, static_cast<uint8_t>(encoding == OutputSurfaceEncoding::SDR ? 8 : 10),
                       OutputColorRange::LIMITED};
  contracts.metadata = {encoding,
                        encoding == OutputSurfaceEncoding::SDR ? OutputColorPrimaries::BT709
                                                               : OutputColorPrimaries::BT2020,
                        encoding == OutputSurfaceEncoding::SDR
                            ? OutputColorTransfer::SDR
                            : encoding == OutputSurfaceEncoding::PQ ? OutputColorTransfer::PQ
                                                                     : OutputColorTransfer::HLG,
                        OutputColorRange::LIMITED, {}};
  contracts.target = {encoding == OutputSurfaceEncoding::SDR
                          ? OutputEncoding::SDR_BT709
                          : encoding == OutputSurfaceEncoding::PQ ? OutputEncoding::PQ_BT2020
                                                                  : OutputEncoding::HLG_BT2020,
                      contracts.metadata.primaries,
                      contracts.metadata.transfer,
                      OutputColorRange::LIMITED,
                      0.1F,
                      1000.0F,
                      HdrOutputLuminanceSource::ACTIVE_DISPLAY,
                      1920,
                      1080,
                      VideoRenderTargetFormat::RGBA16_FLOAT_OR_BETTER,
                      19};
  contracts.gui = {encoding == OutputSurfaceEncoding::SDR ? GuiCompositeEncoding::SDR_DIRECT
                                                          : encoding == OutputSurfaceEncoding::PQ
                                                                ? GuiCompositeEncoding::SDR_IN_PQ
                                                                : GuiCompositeEncoding::SDR_IN_HLG,
                   203.0F, OutputColorRange::LIMITED};
  result.generations = {1, 2, 3, 4, 5, 6, 7, 19, 8, 9};
  return result;
}

VideoOutputContractBuildResult NativeSdrOutputFromBuilder()
{
  VideoOutputPolicyContract policy;
  policy.desiredOutput.encoding = OutputEncoding::SDR_BT709;
  policy.desiredOutput.mode = VideoOutputMode::SDR;
  policy.rendererGeneration = 1;
  policy.displayGeneration = 2;
  policy.settingsGeneration = 3;

  VideoOutputAdapterPreparation preparation;
  preparation.surface = {4, OutputSurfaceEncoding::SDR, 8, OutputColorRange::FULL,
                         OutputPreparationSupport::UNSUPPORTED};
  preparation.metadata = {5,
                          OutputSurfaceEncoding::SDR,
                          OutputColorPrimaries::BT709,
                          OutputColorTransfer::SDR,
                          OutputColorRange::FULL,
                          OutputPreparationSupport::UNSUPPORTED,
                          OutputPreparationSupport::UNSUPPORTED,
                          0,
                          OutputMetadataPreparationKind::NATIVE_SDR};
  preparation.target = {6,
                        19,
                        OutputEncoding::SDR_BT709,
                        OutputColorRange::FULL,
                        1920,
                        1080,
                        VideoRenderTargetFormat::RGBA16_FLOAT_OR_BETTER,
                        OutputPreparationSupport::UNSUPPORTED};
  preparation.gui = {7, GuiCompositeEncoding::SDR_DIRECT, 203.0F, OutputColorRange::FULL,
                     OutputPreparationSupport::UNSUPPORTED, 0};
  return BuildVideoOutputContracts(policy, preparation);
}
} // namespace

TEST(VulkanOutputTransformContractTest, SdrPqAndHlgMappingsAreExplicit)
{
  const auto sdr = ResolveVulkanOutputTransformContract(
      Input(VulkanCompositionWorkingMode::SDR_LINEAR_BT709), Output(OutputSurfaceEncoding::SDR));
  EXPECT_TRUE(sdr.IsValid());
  EXPECT_EQ(sdr.contract->encoding, OutputEncoding::SDR_BT709);
  auto invalidSdrRange = *sdr.contract;
  invalidSdrRange.range = static_cast<OutputColorRange>(255);
  EXPECT_FALSE(invalidSdrRange.IsValid());

  const auto pq = ResolveVulkanOutputTransformContract(
      Input(VulkanCompositionWorkingMode::HDR_LINEAR_BT2020), Output(OutputSurfaceEncoding::PQ));
  EXPECT_TRUE(pq.IsValid());
  EXPECT_EQ(pq.contract->encoding, OutputEncoding::PQ_BT2020);

  const auto hlg = ResolveVulkanOutputTransformContract(Input(VulkanCompositionWorkingMode::HDR_LINEAR_BT2020),
                                                        Output(OutputSurfaceEncoding::HLG));
  EXPECT_TRUE(hlg.IsValid());
  EXPECT_EQ(hlg.contract->encoding, OutputEncoding::HLG_BT2020);
}

TEST(VulkanOutputTransformContractTest, LinearSdrRequiresExactFp16AndLogicalComposition)
{
  const auto sdr = ResolveVulkanOutputTransformContract(
      Input(VulkanCompositionWorkingMode::SDR_LINEAR_BT709), NativeSdrOutputFromBuilder());
  ASSERT_TRUE(sdr.IsValid());
  const auto fused = BindOutputTransformToLogicalComposition(*sdr.contract,
      {Context(), {1920, 1080}, VK_FORMAT_R16G16B16A16_SFLOAT,
       VulkanCompositionWorkingMode::SDR_LINEAR_BT709, true, true});
  ASSERT_TRUE(fused);
  EXPECT_TRUE(fused->MatchesSdrOutputFormat(VK_FORMAT_B8G8R8A8_UNORM));
  EXPECT_FALSE(fused->MatchesSdrOutputFormat(VK_FORMAT_R16G16B16A16_SFLOAT));
  auto linear = *fused;
  linear.channelDepth = 16;
  linear.sdrPixelTransfer = VulkanSdrPixelTransfer::LINEAR;
  ASSERT_TRUE(linear.IsValid());
  EXPECT_TRUE(linear.MatchesSdrOutputFormat(VK_FORMAT_R16G16B16A16_SFLOAT));
  EXPECT_FALSE(linear.MatchesSdrOutputFormat(VK_FORMAT_B8G8R8A8_UNORM));
  EXPECT_FALSE(linear.MatchesSdrOutputFormat(VK_FORMAT_R16G16B16A16_UNORM));
  auto wrong = linear;
  wrong.sdrPixelTransfer = VulkanSdrPixelTransfer::BT1886;
  EXPECT_FALSE(SameOutputTransform(wrong, linear));
  EXPECT_FALSE(wrong.MatchesSdrOutputFormat(VK_FORMAT_R16G16B16A16_SFLOAT));
  wrong = linear;
  wrong.range = OutputColorRange::LIMITED;
  EXPECT_FALSE(wrong.IsValid());
  wrong = linear;
  wrong.channelDepth = 8;
  EXPECT_FALSE(wrong.IsValid());
  wrong = *sdr.contract;
  wrong.channelDepth = 16;
  wrong.sdrPixelTransfer = VulkanSdrPixelTransfer::LINEAR;
  EXPECT_FALSE(wrong.IsValid());
}

TEST(VulkanOutputTransformContractTest, CrossDomainModesFailClosed)
{
  EXPECT_EQ(ResolveVulkanOutputTransformContract(Input(VulkanCompositionWorkingMode::SDR_LINEAR_BT709),
                                                 Output(OutputSurfaceEncoding::PQ))
                .status,
            VulkanOutputTransformResolveStatus::WORKING_MODE_MISMATCH);
  EXPECT_EQ(ResolveVulkanOutputTransformContract(Input(VulkanCompositionWorkingMode::SDR_LINEAR_BT709),
                                                 Output(OutputSurfaceEncoding::HLG))
                .status,
            VulkanOutputTransformResolveStatus::WORKING_MODE_MISMATCH);
  EXPECT_EQ(ResolveVulkanOutputTransformContract(Input(VulkanCompositionWorkingMode::HDR_LINEAR_BT2020),
                                                 Output(OutputSurfaceEncoding::SDR))
                .status,
            VulkanOutputTransformResolveStatus::WORKING_MODE_MISMATCH);
}

TEST(VulkanOutputTransformContractTest, CandidateGuiOnlySdrHasExactNonVideoAuthority)
{
  OutputEnvironmentSnapshot environment;
  environment.rangeStatus = OutputEnvironmentFactStatus::AVAILABLE;
  environment.range = OutputColorRange::FULL;
  environment.guiReferenceWhiteStatus = OutputEnvironmentFactStatus::AVAILABLE;
  environment.guiReferenceWhiteNits = 250.0F;
  environment.guiReferenceWhiteProvenance = GuiReferenceWhiteProvenance::USER_POLICY;
  environment.displayGeneration = 4;
  environment.settingsGeneration = 7;
  const OutputRealizationIntent intent{{9, 3}, OutputColorTransfer::SDR,
                                       OutputColorPrimaries::BT709, 250.0F};
  const KODI::WINDOWING::RuntimeOutputRequest request{
      12, KODI::WINDOWING::RuntimeOutputDomain::SDR,
      KODI::WINDOWING::RuntimeOutputParticipants::GUI_ONLY};

  const auto resolved = ResolveVulkanGuiOnlySdrOutputTransformContract(
      Input(VulkanCompositionWorkingMode::SDR_LINEAR_BT709), intent, OutputColorRange::FULL,
      environment, request);
  ASSERT_TRUE(resolved.IsValid());
  EXPECT_FALSE(resolved.contract->videoProvenance);
  EXPECT_EQ(resolved.contract->runtimeOutputRequest, request);
  EXPECT_EQ(resolved.contract->channelDepth, 8);
  EXPECT_EQ(resolved.contract->encoding, OutputEncoding::SDR_BT709);
  EXPECT_EQ(resolved.contract->sdrReferenceWhiteNits, 250.0F);

  auto wrongRequest = request;
  wrongRequest.domain = KODI::WINDOWING::RuntimeOutputDomain::HDR;
  EXPECT_FALSE(ResolveVulkanGuiOnlySdrOutputTransformContract(
                   Input(VulkanCompositionWorkingMode::SDR_LINEAR_BT709), intent,
                   OutputColorRange::FULL, environment, wrongRequest)
                   .IsValid());
}

TEST(VulkanOutputTransformContractTest, NativeSdrVideoCandidateUsesExactPreparationIdentity)
{
  OutputEnvironmentSnapshot environment;
  environment.rangeStatus = OutputEnvironmentFactStatus::AVAILABLE;
  environment.range = OutputColorRange::FULL;
  environment.guiReferenceWhiteStatus = OutputEnvironmentFactStatus::AVAILABLE;
  environment.guiReferenceWhiteNits = 203.0F;
  environment.guiReferenceWhiteProvenance = GuiReferenceWhiteProvenance::USER_POLICY;
  environment.displayGeneration = 4;
  environment.settingsGeneration = 7;
  const OutputRealizationIntent intent{{9, 3}, OutputColorTransfer::SDR,
                                       OutputColorPrimaries::BT709, 203.0F};
  const KODI::WINDOWING::RuntimeOutputRequest request{
      13, KODI::WINDOWING::RuntimeOutputDomain::SDR,
      KODI::WINDOWING::RuntimeOutputParticipants::VIDEO_GUI};
  const PresentationTargetOutputProjection projection{
      OutputSurfaceEncoding::SDR, OutputColorPrimaries::BT709, OutputColorTransfer::SDR,
      OutputColorRange::FULL, OutputEncoding::SDR_BT709};
  const auto format = BuildPresentationTargetFormatAlphaRequirements(projection);
  ASSERT_TRUE(format);
  const auto identity = BuildPresentationTargetIdentity(
      KODI::WINDOWING::PresentationSurfaceIdentity{5},
      KODI::WINDOWING::PresentationDrawableGeneration{6}, projection, *format);
  ASSERT_TRUE(identity);
  const VulkanNativeSdrVideoPreparationIdentity preparation{
      {8, 21, 3}, 17, {9, 3}, {22}, *identity};

  const auto resolved = ResolveVulkanNativeSdrVideoOutputTransformContract(
      Input(VulkanCompositionWorkingMode::SDR_LINEAR_BT709), intent, OutputColorRange::FULL,
      environment, request, preparation);
  ASSERT_TRUE(resolved.IsValid());
  EXPECT_EQ(resolved.contract->runtimeOutputRequest, request);
  EXPECT_EQ(resolved.contract->nativeSdrVideoPreparation, preparation);
  EXPECT_FALSE(resolved.contract->videoProvenance);
  EXPECT_EQ(resolved.contract->encoding, OutputEncoding::SDR_BT709);

  auto missingRequest = *resolved.contract;
  missingRequest.runtimeOutputRequest.reset();
  EXPECT_FALSE(missingRequest.IsValid());

  auto wrongRequest = request;
  wrongRequest.participants = KODI::WINDOWING::RuntimeOutputParticipants::GUI_ONLY;
  EXPECT_FALSE(ResolveVulkanNativeSdrVideoOutputTransformContract(
                   Input(VulkanCompositionWorkingMode::SDR_LINEAR_BT709), intent,
                   OutputColorRange::FULL, environment, wrongRequest, preparation)
                   .IsValid());
  auto stalePreparation = preparation;
  stalePreparation.intentGeneration = 0;
  EXPECT_FALSE(ResolveVulkanNativeSdrVideoOutputTransformContract(
                   Input(VulkanCompositionWorkingMode::SDR_LINEAR_BT709), intent,
                   OutputColorRange::FULL, environment, request, stalePreparation)
                   .IsValid());
}

TEST(VulkanOutputTransformContractTest, PreservesOutputFactsAndGenerations)
{
  const auto result = ResolveVulkanOutputTransformContract(
      Input(VulkanCompositionWorkingMode::HDR_LINEAR_BT2020), Output(OutputSurfaceEncoding::PQ));
  ASSERT_TRUE(result.IsValid());
  EXPECT_EQ(result.contract->inputTarget, Input(VulkanCompositionWorkingMode::HDR_LINEAR_BT2020).target);
  EXPECT_EQ(result.contract->range, OutputColorRange::LIMITED);
  EXPECT_EQ(result.contract->channelDepth, 10);
  EXPECT_FLOAT_EQ(result.contract->sdrReferenceWhiteNits, 203.0F);
  EXPECT_FLOAT_EQ(*result.contract->minimumLuminanceNits, 0.1F);
  EXPECT_FLOAT_EQ(*result.contract->peakLuminanceNits, 1000.0F);
  EXPECT_EQ(result.contract->luminanceSource, HdrOutputLuminanceSource::ACTIVE_DISPLAY);
  ASSERT_TRUE(result.contract->HasValidVideoProvenance());
  EXPECT_EQ(result.contract->videoProvenance->executionContextGeneration, 19U);
  EXPECT_EQ(result.contract->videoProvenance->metadataPreparedResourceGeneration, 6U);
}

TEST(VulkanOutputTransformContractTest, FusedInputCarriesSemanticContractWithoutImageIdentity)
{
  const auto physical = ResolveVulkanOutputTransformContract(
      Input(VulkanCompositionWorkingMode::SDR_LINEAR_BT709),
      Output(OutputSurfaceEncoding::SDR));
  ASSERT_TRUE(physical.IsValid());
  const VulkanLogicalCompositionContract logical{
      Context(), {1920, 1080}, VK_FORMAT_R16G16B16A16_SFLOAT,
      VulkanCompositionWorkingMode::SDR_LINEAR_BT709, true, true};

  const auto fused = BindOutputTransformToLogicalComposition(*physical.contract, logical);
  ASSERT_TRUE(fused);
  EXPECT_TRUE(fused->IsValid());
  EXPECT_FALSE(fused->inputTarget.IsValid());
  EXPECT_EQ(fused->inputTarget, VulkanCompositionTargetIdentity{});
  EXPECT_EQ(fused->inputLayout, VK_IMAGE_LAYOUT_UNDEFINED);
  EXPECT_EQ(fused->logicalComposition, logical);
  EXPECT_EQ(fused->inputExecutionContext, logical.executionContext);
  EXPECT_EQ(fused->inputExtent.width, logical.extent.width);
  EXPECT_EQ(fused->inputExtent.height, logical.extent.height);

  auto mismatchedPhysicalSource = *fused;
  mismatchedPhysicalSource.inputTarget = Input(VulkanCompositionWorkingMode::SDR_LINEAR_BT709).target;
  EXPECT_FALSE(mismatchedPhysicalSource.IsValid());

  auto mismatchedExtent = logical;
  mismatchedExtent.extent.width++;
  EXPECT_FALSE(BindOutputTransformToLogicalComposition(*physical.contract, mismatchedExtent));
  auto mismatchedContext = logical;
  mismatchedContext.executionContext.contextGeneration++;
  EXPECT_FALSE(BindOutputTransformToLogicalComposition(*physical.contract, mismatchedContext));
  auto wrongFormat = logical;
  wrongFormat.inputFormat = VK_FORMAT_R8G8B8A8_UNORM;
  EXPECT_FALSE(wrongFormat.IsValid());
}

TEST(VulkanOutputTransformContractTest, FusedPqContractPreservesOutputPolicyAndRejectsDomainMismatch)
{
  const auto physical = ResolveVulkanOutputTransformContract(
      Input(VulkanCompositionWorkingMode::HDR_LINEAR_BT2020),
      Output(OutputSurfaceEncoding::PQ));
  ASSERT_TRUE(physical.IsValid());
  const VulkanLogicalCompositionContract logical{
      Context(), {1920, 1080}, VK_FORMAT_R16G16B16A16_SFLOAT,
      VulkanCompositionWorkingMode::HDR_LINEAR_BT2020, true, true};
  const auto fused = BindOutputTransformToLogicalComposition(*physical.contract, logical);
  ASSERT_TRUE(fused);
  EXPECT_EQ(fused->encoding, OutputEncoding::PQ_BT2020);
  EXPECT_EQ(fused->surfaceEncoding, OutputSurfaceEncoding::PQ);
  EXPECT_EQ(fused->transfer, OutputColorTransfer::PQ);
  EXPECT_EQ(fused->primaries, OutputColorPrimaries::BT2020);
  EXPECT_EQ(fused->range, OutputColorRange::LIMITED);
  EXPECT_EQ(fused->channelDepth, 10);
  EXPECT_FLOAT_EQ(*fused->peakLuminanceNits, 1000.0F);
  ASSERT_TRUE(fused->HasValidVideoProvenance());

  auto wrongDomain = logical;
  wrongDomain.workingMode = VulkanCompositionWorkingMode::SDR_LINEAR_BT709;
  EXPECT_FALSE(BindOutputTransformToLogicalComposition(*physical.contract, wrongDomain));
  auto incoherentFusedContract = *fused;
  incoherentFusedContract.inputMode = VulkanCompositionWorkingMode::SDR_LINEAR_BT709;
  incoherentFusedContract.logicalComposition->workingMode =
      VulkanCompositionWorkingMode::SDR_LINEAR_BT709;
  EXPECT_FALSE(incoherentFusedContract.IsValid());
  auto missingAlpha = logical;
  missingAlpha.premultipliedAlpha = false;
  EXPECT_FALSE(missingAlpha.IsValid());
}

TEST(VulkanOutputTransformContractTest, NativeLinearHdrIsPhysicalStorageOfLogicalPq)
{
  // The physical selector maps to exactly two storages; no other format is HDR output.
  EXPECT_EQ(VulkanHdrOutputFormat(VulkanHdrPixelTransfer::PQ), VK_FORMAT_A2B10G10R10_UNORM_PACK32);
  EXPECT_EQ(VulkanHdrOutputFormat(VulkanHdrPixelTransfer::LINEAR), VK_FORMAT_R16G16B16A16_SFLOAT);
  EXPECT_EQ(VulkanHdrOutputChannelDepth(VulkanHdrPixelTransfer::PQ), 10);
  EXPECT_EQ(VulkanHdrOutputChannelDepth(VulkanHdrPixelTransfer::LINEAR), 16);
  EXPECT_EQ(VulkanHdrPixelTransferForFormat(VK_FORMAT_R16G16B16A16_SFLOAT),
            std::optional{VulkanHdrPixelTransfer::LINEAR});
  EXPECT_EQ(VulkanHdrPixelTransferForFormat(VK_FORMAT_A2B10G10R10_UNORM_PACK32),
            std::optional{VulkanHdrPixelTransfer::PQ});
  EXPECT_FALSE(VulkanHdrPixelTransferForFormat(VK_FORMAT_A2R10G10B10_UNORM_PACK32));
  EXPECT_FALSE(VulkanHdrPixelTransferForFormat(VK_FORMAT_B8G8R8A8_UNORM));

  const auto physical = ResolveVulkanOutputTransformContract(
      Input(VulkanCompositionWorkingMode::HDR_LINEAR_BT2020), Output(OutputSurfaceEncoding::PQ));
  ASSERT_TRUE(physical.IsValid());
  const VulkanLogicalCompositionContract logical{
      Context(), {1920, 1080}, VK_FORMAT_R16G16B16A16_SFLOAT,
      VulkanCompositionWorkingMode::HDR_LINEAR_BT2020, true, true};
  const auto fused = BindOutputTransformToLogicalComposition(*physical.contract, logical);
  ASSERT_TRUE(fused);

  // Native PQ policy shape, exactly as the runtime resolves it.
  auto packed = *fused;
  packed.videoProvenance.reset();
  packed.minimumLuminanceNits.reset();
  packed.peakLuminanceNits.reset();
  packed.luminanceSource = HdrOutputLuminanceSource::NONE;
  packed.range = OutputColorRange::FULL;
  packed.nativePqPolicy = OutputPolicyGenerationIdentity{11, 12};
  ASSERT_TRUE(packed.IsValid());
  EXPECT_FALSE(packed.IsLinearHdr());
  EXPECT_TRUE(packed.MatchesHdrOutputFormat(VK_FORMAT_A2B10G10R10_UNORM_PACK32));
  EXPECT_FALSE(packed.MatchesHdrOutputFormat(VK_FORMAT_R16G16B16A16_SFLOAT));
  EXPECT_FALSE(packed.MatchesSdrOutputFormat(VK_FORMAT_R16G16B16A16_SFLOAT));

  auto linear = packed;
  linear.hdrPixelTransfer = VulkanHdrPixelTransfer::LINEAR;
  EXPECT_FALSE(linear.IsValid()) << "depth must follow the storage";
  linear.channelDepth = 16;
  ASSERT_TRUE(linear.IsValid());
  EXPECT_TRUE(linear.IsLinearHdr());
  // The logical contract is unchanged.
  EXPECT_EQ(linear.transfer, OutputColorTransfer::PQ);
  EXPECT_EQ(linear.encoding, OutputEncoding::PQ_BT2020);
  EXPECT_TRUE(linear.MatchesHdrOutputFormat(VK_FORMAT_R16G16B16A16_SFLOAT));
  EXPECT_FALSE(linear.MatchesHdrOutputFormat(VK_FORMAT_A2B10G10R10_UNORM_PACK32));
  EXPECT_FALSE(SameOutputTransform(linear, packed));

  auto invalid = linear;
  invalid.range = OutputColorRange::LIMITED;
  EXPECT_FALSE(invalid.IsValid());
  invalid = linear;
  invalid.nativePqPolicy.reset();
  EXPECT_FALSE(invalid.IsValid()) << "linear HDR is owned by the native PQ output policy";
  invalid = linear;
  invalid.sdrPixelTransfer = VulkanSdrPixelTransfer::LINEAR;
  EXPECT_FALSE(invalid.IsValid());
  // A per-video PQ transform without the native output policy cannot select linear storage.
  auto perVideo = *fused;
  perVideo.hdrPixelTransfer = VulkanHdrPixelTransfer::LINEAR;
  perVideo.channelDepth = 16;
  EXPECT_FALSE(perVideo.IsValid());
}

TEST(VulkanOutputTransformContractTest, NativeGuiSelectsExactHdrStorageEncoding)
{
  const auto physical = ResolveVulkanOutputTransformContract(
      Input(VulkanCompositionWorkingMode::HDR_LINEAR_BT2020), Output(OutputSurfaceEncoding::PQ));
  ASSERT_TRUE(physical.IsValid());
  const VulkanLogicalCompositionContract logical{
      Context(), {1920, 1080}, VK_FORMAT_R16G16B16A16_SFLOAT,
      VulkanCompositionWorkingMode::HDR_LINEAR_BT2020, true, true};
  const auto fused = BindOutputTransformToLogicalComposition(*physical.contract, logical);
  ASSERT_TRUE(fused);
  VulkanFusedOutputRecordRequest draw;
  draw.compositionMode = VulkanCompositionMode::GUI_ONLY;
  draw.workingMode = logical.workingMode;
  auto& transform = draw.transform;
  transform = *fused;
  transform.videoProvenance.reset();
  transform.minimumLuminanceNits.reset();
  transform.peakLuminanceNits.reset();
  transform.luminanceSource = HdrOutputLuminanceSource::NONE;
  transform.range = OutputColorRange::FULL;
  transform.nativePqPolicy = OutputPolicyGenerationIdentity{11, 12};
  ASSERT_TRUE(transform.IsValid());

  VulkanWaylandPresentationFormatContract contract;
  contract.signal = VulkanWaylandPresentationSignal::PQ;
  contract.surfaceEncoding = OutputSurfaceEncoding::PQ;
  contract.primaries = OutputColorPrimaries::BT2020;
  contract.transfer = OutputColorTransfer::PQ;
  contract.range = OutputColorRange::FULL;
  contract.channelDepth = 10;
  contract.requiredImageUsage = VULKAN_WAYLAND_RENDERABLE_IMAGE_USAGE;
  contract.requireOpaqueComposite = true;
  const auto packed = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
  const auto linear = VK_FORMAT_R16G16B16A16_SFLOAT;
  const auto colorSpace = VK_COLOR_SPACE_PASS_THROUGH_EXT;
  EXPECT_EQ(ResolveVulkanNativeGuiOutputEncoding(contract, packed, colorSpace, draw),
            std::optional{VulkanFusedOutputEncoding::PQ_ST2084});
  EXPECT_FALSE(ResolveVulkanNativeGuiOutputEncoding(contract, linear, colorSpace, draw));
  auto wrong = draw;
  wrong.compositionMode = VulkanCompositionMode::VIDEO_GUI;
  EXPECT_FALSE(ResolveVulkanNativeGuiOutputEncoding(contract, packed, colorSpace, wrong));
  wrong = draw;
  wrong.workingMode = VulkanCompositionWorkingMode::SDR_LINEAR_BT709;
  EXPECT_FALSE(ResolveVulkanNativeGuiOutputEncoding(contract, packed, colorSpace, wrong));
  wrong = draw;
  wrong.transform.nativePqPolicy.reset();
  EXPECT_FALSE(ResolveVulkanNativeGuiOutputEncoding(contract, packed, colorSpace, wrong));
  auto copyOnly = contract;
  copyOnly.requiredImageUsage = VULKAN_WAYLAND_COPY_IMAGE_USAGE;
  EXPECT_FALSE(ResolveVulkanNativeGuiOutputEncoding(copyOnly, packed, colorSpace, draw));
  auto limited = contract;
  limited.range = OutputColorRange::LIMITED;
  EXPECT_FALSE(ResolveVulkanNativeGuiOutputEncoding(limited, packed, colorSpace, draw));
  EXPECT_FALSE(ResolveVulkanNativeGuiOutputEncoding(contract, packed,
                                                   VK_COLOR_SPACE_HDR10_ST2084_EXT, draw));

  transform.hdrPixelTransfer = VulkanHdrPixelTransfer::LINEAR;
  transform.channelDepth = 16;
  ASSERT_TRUE(transform.IsValid());
  EXPECT_FALSE(ResolveVulkanNativeGuiOutputEncoding(contract, packed, colorSpace, draw));
  contract.signal = VulkanWaylandPresentationSignal::HDR_LINEAR;
  contract.channelDepth = 16;
  EXPECT_EQ(ResolveVulkanNativeGuiOutputEncoding(contract, linear, colorSpace, draw),
            std::optional{VulkanFusedOutputEncoding::HDR_LINEAR});
  EXPECT_FALSE(ResolveVulkanNativeGuiOutputEncoding(contract, packed, colorSpace, draw));
}

TEST(VulkanOutputTransformContractTest, RejectsInvalidInputAndOutputFacts)
{
  auto input = Input(VulkanCompositionWorkingMode::SDR_LINEAR_BT709);
  input.format = VK_FORMAT_R8G8B8A8_UNORM;
  EXPECT_EQ(ResolveVulkanOutputTransformContract(input, Output(OutputSurfaceEncoding::SDR)).status,
            VulkanOutputTransformResolveStatus::INVALID_COMPOSITION_TARGET);

  input = Input(VulkanCompositionWorkingMode::SDR_LINEAR_BT709);
  input.layout = VK_IMAGE_LAYOUT_GENERAL;
  EXPECT_EQ(ResolveVulkanOutputTransformContract(input, Output(OutputSurfaceEncoding::SDR)).status,
            VulkanOutputTransformResolveStatus::INVALID_COMPOSITION_TARGET);

  auto output = Output(OutputSurfaceEncoding::SDR);
  output.contracts.target.width = 1280;
  EXPECT_EQ(ResolveVulkanOutputTransformContract(Input(VulkanCompositionWorkingMode::SDR_LINEAR_BT709), output)
                .status,
            VulkanOutputTransformResolveStatus::EXTENT_MISMATCH);

  output = Output(OutputSurfaceEncoding::SDR);
  output.contracts.gui.sdrReferenceWhiteNits = std::numeric_limits<float>::quiet_NaN();
  EXPECT_EQ(ResolveVulkanOutputTransformContract(Input(VulkanCompositionWorkingMode::SDR_LINEAR_BT709), output)
                .status,
            VulkanOutputTransformResolveStatus::REFERENCE_WHITE_UNQUALIFIED);
}

TEST(VulkanOutputTransformContractTest, RejectsGenerationAndExecutionMismatch)
{
  auto output = Output(OutputSurfaceEncoding::SDR);
  output.generations.metadataAdapterGeneration = 0;
  EXPECT_EQ(ResolveVulkanOutputTransformContract(Input(VulkanCompositionWorkingMode::SDR_LINEAR_BT709), output)
                .status,
            VulkanOutputTransformResolveStatus::INVALID_GENERATIONS);

  output = Output(OutputSurfaceEncoding::SDR);
  output.contracts.target.executionContextGeneration = 20;
  EXPECT_EQ(ResolveVulkanOutputTransformContract(Input(VulkanCompositionWorkingMode::SDR_LINEAR_BT709), output)
                .status,
            VulkanOutputTransformResolveStatus::EXECUTION_MISMATCH);
}

TEST(VulkanOutputTransformContractTest, AcceptsNativeSdrWithoutPreparedResources)
{
  const auto output = NativeSdrOutputFromBuilder();
  ASSERT_TRUE(output.IsValid());
  EXPECT_EQ(output.generations.metadataPreparedResourceGeneration, 0U);
  EXPECT_EQ(output.generations.guiPreparedResourceGeneration, 0U);

  const auto result = ResolveVulkanOutputTransformContract(
      Input(VulkanCompositionWorkingMode::SDR_LINEAR_BT709), output);
  ASSERT_TRUE(result.IsValid());
  EXPECT_TRUE(result.contract->IsValid());
  ASSERT_TRUE(result.contract->videoProvenance);
  EXPECT_EQ(result.contract->videoProvenance->metadataPreparedResourceGeneration, 0U);
  EXPECT_EQ(result.contract->videoProvenance->guiPreparedResourceGeneration, 0U);
}

TEST(VulkanOutputTransformContractTest, PixelContractCanBeValidWithoutVideoProvenance)
{
  auto resolved = ResolveVulkanOutputTransformContract(
      Input(VulkanCompositionWorkingMode::HDR_LINEAR_BT2020), Output(OutputSurfaceEncoding::PQ));
  ASSERT_TRUE(resolved.IsValid());

  auto transform = *resolved.contract;
  transform.videoProvenance.reset();
  EXPECT_TRUE(transform.IsValid());
  EXPECT_FALSE(transform.HasValidVideoProvenance());

  transform.videoProvenance.emplace();
  EXPECT_FALSE(transform.IsValid());
}

TEST(VulkanOutputTransformContractTest, RejectsEachMissingMandatoryGeneration)
{
  using GenerationMember = uint64_t VideoOutputContractGenerations::*;
  constexpr GenerationMember mandatory[] = {
      &VideoOutputContractGenerations::policyRendererGeneration,
      &VideoOutputContractGenerations::policyDisplayGeneration,
      &VideoOutputContractGenerations::policySettingsGeneration,
      &VideoOutputContractGenerations::surfaceAdapterGeneration,
      &VideoOutputContractGenerations::metadataAdapterGeneration,
      &VideoOutputContractGenerations::renderTargetAdapterGeneration,
      &VideoOutputContractGenerations::executionContextGeneration,
      &VideoOutputContractGenerations::guiAdapterGeneration,
  };

  for (const auto member : mandatory)
  {
    auto output = Output(OutputSurfaceEncoding::SDR);
    output.generations.*member = 0;
    EXPECT_EQ(ResolveVulkanOutputTransformContract(
                  Input(VulkanCompositionWorkingMode::SDR_LINEAR_BT709), output)
                  .status,
              VulkanOutputTransformResolveStatus::INVALID_GENERATIONS);
  }
}

TEST(VulkanOutputTransformContractTest, RejectsNativeDolbyVisionAndEightBitTarget)
{
  auto output = Output(OutputSurfaceEncoding::SDR);
  output.contracts.target.encoding = OutputEncoding::NATIVE_DOLBY_VISION;
  EXPECT_EQ(ResolveVulkanOutputTransformContract(Input(VulkanCompositionWorkingMode::SDR_LINEAR_BT709), output)
                .status,
            VulkanOutputTransformResolveStatus::UNSUPPORTED_OUTPUT_ENCODING);

  output = Output(OutputSurfaceEncoding::SDR);
  output.contracts.target.format = VideoRenderTargetFormat::RGBA8;
  EXPECT_EQ(ResolveVulkanOutputTransformContract(Input(VulkanCompositionWorkingMode::SDR_LINEAR_BT709), output)
                .status,
            VulkanOutputTransformResolveStatus::UNSUPPORTED_TARGET_FORMAT);
}

TEST(VulkanOutputTransformContractTest, JoinedSdrSeekRequiresExactPhysicallyActiveTarget)
{
  const PresentationTargetOutputProjection projection{
      OutputSurfaceEncoding::SDR, OutputColorPrimaries::BT709, OutputColorTransfer::SDR,
      OutputColorRange::FULL, OutputEncoding::SDR_BT709};
  const auto format = BuildPresentationTargetFormatAlphaRequirements(projection);
  ASSERT_TRUE(format);
  const auto identity = BuildPresentationTargetIdentity(
      KODI::WINDOWING::PresentationSurfaceIdentity{5},
      KODI::WINDOWING::PresentationDrawableGeneration{6}, projection, *format);
  ASSERT_TRUE(identity);
  const VulkanNativeSdrVideoPreparationIdentity preparation{{2, 21, 3}, 17, {9, 3}, {22}, *identity};
  const PresentationTargetUseCorrelation target{{22}, *identity};
  ASSERT_TRUE(preparation.IsValid());
  EXPECT_TRUE(preparation.MatchesJoinedSource({2, 22, 3}, {9, 3}, target, std::nullopt));
  EXPECT_FALSE(preparation.MatchesJoinedSource({2, 20, 3}, {9, 3}, target, target));
  EXPECT_FALSE(preparation.MatchesJoinedSource({3, 1, 4}, {9, 3}, target, std::nullopt));
  EXPECT_TRUE(preparation.MatchesJoinedSource({3, 1, 4}, {9, 3}, target, target));
  EXPECT_TRUE(preparation.MatchesJoinedSource({12, 1, 13}, {9, 3}, target, target));
  EXPECT_FALSE(preparation.MatchesJoinedSource({1, 1, 2}, {9, 3}, target, target));
  EXPECT_FALSE(preparation.MatchesJoinedSource({3, 1, 4}, {9, 4}, target, target));
  auto wrong = target;
  ++wrong.targetGeneration.value;
  EXPECT_FALSE(preparation.MatchesJoinedSource({3, 1, 4}, {9, 3}, target, wrong));
  EXPECT_FALSE(preparation.MatchesJoinedSource({3, 1, 4}, {9, 3}, wrong, wrong));
}
