/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/VideoOutputContractBuilder.h"
#include "cores/VideoPlayer/PresentationTargetOutputProjection.h"

#include <limits>

#include <gtest/gtest.h>

using namespace KODI::VIDEO;

namespace
{
VideoOutputPolicyContract PqPolicy()
{
  VideoOutputPolicyContract policy;
  policy.desiredOutput.encoding = OutputEncoding::PQ_BT2020;
  policy.desiredOutput.mode = VideoOutputMode::HDR_PQ;
  policy.desiredOutput.renderTarget.minimumLuminanceNits = 0.01F;
  policy.desiredOutput.renderTarget.peakLuminanceNits = 1000.0F;
  policy.desiredOutput.renderTarget.luminanceSource =
      HdrOutputLuminanceSource::ACTIVE_DISPLAY;
  policy.rendererGeneration = 11;
  policy.displayGeneration = 12;
  policy.settingsGeneration = 13;
  return policy;
}

VideoOutputPolicyContract SdrPolicy()
{
  auto policy = PqPolicy();
  policy.desiredOutput = {};
  policy.desiredOutput.encoding = OutputEncoding::SDR_BT709;
  policy.desiredOutput.mode = VideoOutputMode::SDR;
  return policy;
}

VideoOutputPolicyContract HlgPolicy()
{
  auto policy = PqPolicy();
  policy.desiredOutput.encoding = OutputEncoding::HLG_BT2020;
  policy.desiredOutput.mode = VideoOutputMode::HDR_HLG;
  return policy;
}

VideoOutputAdapterPreparation PqPreparation()
{
  VideoOutputAdapterPreparation preparation;
  preparation.surface = {21, OutputSurfaceEncoding::PQ, 10, OutputColorRange::FULL,
                         OutputPreparationSupport::UNSUPPORTED};
  preparation.metadata = {22,
                          OutputSurfaceEncoding::PQ,
                          OutputColorPrimaries::BT2020,
                          OutputColorTransfer::PQ,
                          OutputColorRange::FULL,
                          OutputPreparationSupport::SUPPORTED,
                          OutputPreparationSupport::UNSUPPORTED,
                          220};
  preparation.target = {23,
                        24,
                        OutputEncoding::PQ_BT2020,
                        OutputColorRange::FULL,
                        3840,
                        2160,
                        VideoRenderTargetFormat::RGBA16_FLOAT,
                        OutputPreparationSupport::UNSUPPORTED};
  preparation.gui = {25, GuiCompositeEncoding::SDR_IN_PQ, 203.0F, OutputColorRange::FULL,
                     OutputPreparationSupport::UNSUPPORTED};
  return preparation;
}

VideoOutputAdapterPreparation SdrPreparation()
{
  auto preparation = PqPreparation();
  preparation.surface.encoding = OutputSurfaceEncoding::SDR;
  preparation.surface.channelDepth = 8;
  preparation.metadata.encoding = OutputSurfaceEncoding::SDR;
  preparation.metadata.primaries = OutputColorPrimaries::BT709;
  preparation.metadata.transfer = OutputColorTransfer::SDR;
  preparation.target.encoding = OutputEncoding::SDR_BT709;
  preparation.gui.encoding = GuiCompositeEncoding::SDR_DIRECT;
  return preparation;
}

VideoOutputAdapterPreparation HlgPreparation()
{
  auto preparation = PqPreparation();
  preparation.surface.encoding = OutputSurfaceEncoding::HLG;
  preparation.surface.nativeHlg = OutputPreparationSupport::SUPPORTED;
  preparation.metadata.encoding = OutputSurfaceEncoding::HLG;
  preparation.metadata.transfer = OutputColorTransfer::HLG;
  preparation.metadata.nativeHlg = OutputPreparationSupport::SUPPORTED;
  preparation.target.encoding = OutputEncoding::HLG_BT2020;
  preparation.target.nativeHlg = OutputPreparationSupport::SUPPORTED;
  preparation.gui.encoding = GuiCompositeEncoding::SDR_IN_HLG;
  preparation.gui.nativeHlg = OutputPreparationSupport::SUPPORTED;
  return preparation;
}

OutputEnvironmentSnapshot AuthoritativeEnvironment()
{
  OutputEnvironmentSnapshot environment;
  environment.displayQuery.status = DisplayCapabilityQueryStatus::AVAILABLE;
  environment.rangeStatus = OutputEnvironmentFactStatus::AVAILABLE;
  environment.range = OutputColorRange::LIMITED;
  environment.guiReferenceWhiteStatus = OutputEnvironmentFactStatus::AVAILABLE;
  environment.guiReferenceWhiteNits = 250.0F;
  environment.guiReferenceWhiteProvenance = GuiReferenceWhiteProvenance::USER_POLICY;
  environment.displayGeneration = 12;
  environment.settingsGeneration = 13;
  return environment;
}

OutputPresentationAuthorization Authorization()
{
  return {OutputAuthorizationOwner::PRESENTATION, {1, 2, 3}, {4, 5}, 11, 12, 13, std::nullopt};
}
} // namespace

TEST(TestVideoOutputContractBuilder,
     GamescopeWsiHdr10ExplicitOmitPreparesWithoutSynthesizingMetadata)
{
  auto policy = PqPolicy();
  policy.desiredOutput.outputSignal.decision = OutputStaticMetadataDecision::OMIT;
  policy.desiredOutput.outputSignal.equivalence = OutputMetadataEquivalence::NOT_PROVEN;
  policy.desiredOutput.outputSignal.staticMetadata = {};

  auto preparation = PqPreparation();
  preparation.metadata.kind = OutputMetadataPreparationKind::GAMESCOPE_WSI_HDR10;
  preparation.metadata.preparedResourceGeneration = 0;

  const auto result = BuildVideoOutputContracts(policy, preparation);
  ASSERT_EQ(result.status, VideoOutputContractBuildStatus::VALID);
  EXPECT_FALSE(result.contracts.metadata.staticMetadata.masteringDisplay);
  EXPECT_FALSE(result.contracts.metadata.staticMetadata.contentLight);
  EXPECT_EQ(result.generations.metadataPreparedResourceGeneration, 0U);

  // OMIT cannot quietly hide source metadata or claim proven equivalence.
  policy.desiredOutput.outputSignal.staticMetadata.contentLight =
      VideoContentLightMetadata{1000, 400};
  EXPECT_FALSE(BuildVideoOutputContracts(policy, preparation).IsValid());
  policy.desiredOutput.outputSignal.staticMetadata = {};
  policy.desiredOutput.outputSignal.equivalence = OutputMetadataEquivalence::PROVEN_SOURCE;
  EXPECT_FALSE(BuildVideoOutputContracts(policy, preparation).IsValid());
  policy.desiredOutput.outputSignal.equivalence = OutputMetadataEquivalence::NOT_PROVEN;

  // WSI ownership must never acquire a Kodi image-description resource.
  preparation.metadata.preparedResourceGeneration = 77;
  EXPECT_FALSE(BuildVideoOutputContracts(policy, preparation).IsValid());

  // Existing Kodi-owned PQ and native SDR domains remain independent.
  EXPECT_TRUE(BuildVideoOutputContracts(PqPolicy(), PqPreparation()).IsValid());
  preparation.metadata.preparedResourceGeneration = 0;
  EXPECT_FALSE(BuildVideoOutputContracts(SdrPolicy(), preparation).IsValid());
}

TEST(TestVideoOutputContractBuilder, GamescopeWsiHdr10NeedsFullPqMetadataWithoutKodiResource)
{
  auto policy = PqPolicy();
  policy.desiredOutput.outputSignal.decision =
      OutputStaticMetadataDecision::PRESERVE_EQUIVALENT_SOURCE;
  policy.desiredOutput.outputSignal.equivalence = OutputMetadataEquivalence::PROVEN_SOURCE;
  VideoMasteringDisplayPrimaries primaries;
  primaries.red = {{640, 1000}, {330, 1000}};
  primaries.green = {{300, 1000}, {600, 1000}};
  primaries.blue = {{150, 1000}, {60, 1000}};
  primaries.whitePoint = {{3127, 10000}, {3290, 10000}};
  VideoMasteringDisplayMetadata mastering;
  mastering.primaries = primaries;
  mastering.luminance = VideoMasteringDisplayLuminance{{1, 10000}, {1000, 1}};
  policy.desiredOutput.outputSignal.staticMetadata.masteringDisplay = mastering;
  policy.desiredOutput.outputSignal.staticMetadata.contentLight =
      VideoContentLightMetadata{1000, 400};

  auto prepared = PqPreparation();
  prepared.metadata.kind = OutputMetadataPreparationKind::GAMESCOPE_WSI_HDR10;
  prepared.metadata.preparedResourceGeneration = 0;
  ASSERT_TRUE(BuildVideoOutputContracts(policy, prepared).IsValid());

  prepared.metadata.preparedResourceGeneration = 77;
  EXPECT_FALSE(BuildVideoOutputContracts(policy, prepared).IsValid());
  prepared.metadata.preparedResourceGeneration = 0;
  policy.desiredOutput.outputSignal.staticMetadata.contentLight.reset();
  EXPECT_FALSE(BuildVideoOutputContracts(policy, prepared).IsValid());
  policy.desiredOutput.outputSignal.staticMetadata.contentLight =
      VideoContentLightMetadata{1000, 400};
  policy.desiredOutput.outputSignal.staticMetadata.masteringDisplay->primaries.reset();
  EXPECT_FALSE(BuildVideoOutputContracts(policy, prepared).IsValid());
  policy = SdrPolicy();
  EXPECT_FALSE(BuildVideoOutputContracts(policy, prepared).IsValid());
}

TEST(TestVideoOutputContractBuilder, BuildsPqContractsFromIndependentAuthorities)
{
  const auto result = BuildVideoOutputContracts(PqPolicy(), PqPreparation());
  ASSERT_TRUE(result.IsValid());
  EXPECT_EQ(result.contracts.surface.encoding, OutputSurfaceEncoding::PQ);
  EXPECT_EQ(result.contracts.metadata.primaries, OutputColorPrimaries::BT2020);
  EXPECT_EQ(result.contracts.metadata.transfer, OutputColorTransfer::PQ);
  EXPECT_FALSE(result.contracts.metadata.staticMetadata.masteringDisplay);
  EXPECT_FALSE(result.contracts.metadata.staticMetadata.contentLight);
  ASSERT_TRUE(result.contracts.target.peakLuminanceNits);
  EXPECT_FLOAT_EQ(*result.contracts.target.peakLuminanceNits, 1000.0F);
  EXPECT_EQ(result.contracts.target.width, 3840U);
  EXPECT_EQ(result.contracts.target.height, 2160U);
  EXPECT_EQ(result.contracts.target.executionContextGeneration, 24U);
  EXPECT_EQ(result.contracts.gui.sdrReferenceWhiteNits, 203.0F);
  EXPECT_EQ(result.generations.policyRendererGeneration, 11U);
  EXPECT_EQ(result.generations.policyDisplayGeneration, 12U);
  EXPECT_EQ(result.generations.policySettingsGeneration, 13U);
  EXPECT_EQ(result.generations.surfaceAdapterGeneration, 21U);
  EXPECT_EQ(result.generations.metadataAdapterGeneration, 22U);
  EXPECT_EQ(result.generations.metadataPreparedResourceGeneration, 220U);
  EXPECT_EQ(result.generations.renderTargetAdapterGeneration, 23U);
  EXPECT_EQ(result.generations.executionContextGeneration, 24U);
  EXPECT_EQ(result.generations.guiAdapterGeneration, 25U);
  EXPECT_EQ(result.generations.guiPreparedResourceGeneration, 0U);
}

TEST(TestVideoOutputContractBuilder, PerFrameTargetQualificationDoesNotChangeOutputEnvironment)
{
  auto firstFrame = PqPreparation();
  auto nextFrame = firstFrame;
  ++nextFrame.target.generation;

  EXPECT_TRUE(HasSameOutputAdapterEnvironment(firstFrame, nextFrame));
  const auto firstContracts = BuildVideoOutputContracts(PqPolicy(), firstFrame);
  const auto nextContracts = BuildVideoOutputContracts(PqPolicy(), nextFrame);
  ASSERT_TRUE(firstContracts.IsValid());
  ASSERT_TRUE(nextContracts.IsValid());
  EXPECT_TRUE(HasSameVideoOutputContracts(firstContracts.contracts, nextContracts.contracts));

  // A later frame advances T again but remains in the same platform-owned output environment.
  auto thirdFrame = nextFrame;
  ++thirdFrame.target.generation;
  EXPECT_TRUE(HasSameOutputAdapterEnvironment(nextFrame, thirdFrame));

  // A semantic GUI/output-environment change requires the successor path exactly at that
  // boundary; frame-local target publication changes alone do not.
  auto changedEnvironment = thirdFrame;
  changedEnvironment.gui.sdrReferenceWhiteNits += 1.0F;
  EXPECT_FALSE(HasSameOutputAdapterEnvironment(thirdFrame, changedEnvironment));

  // A real target realization change remains incompatible even when its frame-publication
  // generation is ignored for persistent output-environment identity.
  ++nextFrame.target.executionContextGeneration;
  EXPECT_FALSE(HasSameOutputAdapterEnvironment(firstFrame, nextFrame));
  nextFrame = firstFrame;
  ++nextFrame.target.allocationWidth;
  EXPECT_FALSE(HasSameOutputAdapterEnvironment(firstFrame, nextFrame));
  nextFrame = firstFrame;
  ++nextFrame.metadata.preparedResourceGeneration;
  EXPECT_FALSE(HasSameOutputAdapterEnvironment(firstFrame, nextFrame));
}

TEST(TestVideoOutputContractBuilder, TargetOutputProjectionDistinguishesQualifiedEncodingClasses)
{
  const auto sdr = BuildPresentationTargetOutputProjection(
      BuildVideoOutputContracts(SdrPolicy(), SdrPreparation()));
  const auto pq = BuildPresentationTargetOutputProjection(
      BuildVideoOutputContracts(PqPolicy(), PqPreparation()));
  const auto hlg = BuildPresentationTargetOutputProjection(
      BuildVideoOutputContracts(HlgPolicy(), HlgPreparation()));

  ASSERT_TRUE(sdr);
  ASSERT_TRUE(pq);
  ASSERT_TRUE(hlg);
  EXPECT_NE(*sdr, *pq);
  EXPECT_NE(*pq, *hlg);
  EXPECT_EQ(sdr->targetEncoding, OutputEncoding::SDR_BT709);
  EXPECT_EQ(pq->targetEncoding, OutputEncoding::PQ_BT2020);
  EXPECT_EQ(hlg->targetEncoding, OutputEncoding::HLG_BT2020);
}

TEST(TestVideoOutputContractBuilder, TargetOutputProjectionIgnoresMetadataAndReferenceWhite)
{
  auto first = BuildVideoOutputContracts(PqPolicy(), PqPreparation());
  auto second = first;
  ASSERT_TRUE(first.IsValid());
  second.contracts.metadata.staticMetadata.masteringDisplay.reset();
  second.contracts.metadata.staticMetadata.contentLight.reset();
  second.contracts.gui.sdrReferenceWhiteNits = 450.0F;

  const auto firstProjection = BuildPresentationTargetOutputProjection(first);
  const auto secondProjection = BuildPresentationTargetOutputProjection(second);

  ASSERT_TRUE(firstProjection);
  ASSERT_TRUE(secondProjection);
  EXPECT_EQ(*firstProjection, *secondProjection);
}

TEST(TestVideoOutputContractBuilder, TargetOutputProjectionRejectsUnqualifiedOutput)
{
  VideoOutputContractBuildResult unknown;
  EXPECT_FALSE(BuildPresentationTargetOutputProjection(unknown));
}

TEST(TestVideoOutputContractBuilder, BuildsCoherentSdrWithoutHdrLuminance)
{
  const auto result = BuildVideoOutputContracts(SdrPolicy(), SdrPreparation());
  ASSERT_TRUE(result.IsValid());
  EXPECT_EQ(result.contracts.surface.encoding, OutputSurfaceEncoding::SDR);
  EXPECT_EQ(result.contracts.metadata.primaries, OutputColorPrimaries::BT709);
  EXPECT_EQ(result.contracts.target.encoding, OutputEncoding::SDR_BT709);
  EXPECT_FALSE(result.contracts.target.peakLuminanceNits);
  EXPECT_EQ(result.contracts.target.luminanceSource, HdrOutputLuminanceSource::NONE);
}

TEST(TestVideoOutputContractBuilder, ProcessingAndSurfacePrecisionRemainIndependent)
{
  auto preparation = PqPreparation();
  const auto floatTarget = BuildVideoOutputContracts(PqPolicy(), preparation);
  ASSERT_TRUE(floatTarget.IsValid());
  EXPECT_EQ(floatTarget.contracts.surface.channelDepth, 10);
  EXPECT_EQ(floatTarget.contracts.target.format, VideoRenderTargetFormat::RGBA16_FLOAT);

  preparation.surface.channelDepth = 8;
  const auto fixedSurface = BuildVideoOutputContracts(PqPolicy(), preparation);
  ASSERT_TRUE(fixedSurface.IsValid());
  EXPECT_EQ(fixedSurface.contracts.surface.channelDepth, 8);
  EXPECT_EQ(fixedSurface.contracts.target.format, VideoRenderTargetFormat::RGBA16_FLOAT);

  preparation.target.format = VideoRenderTargetFormat::RGBA16_FLOAT_OR_BETTER;
  const auto standaloneTarget = BuildVideoOutputContracts(PqPolicy(), preparation);
  ASSERT_TRUE(standaloneTarget.IsValid());
  EXPECT_EQ(standaloneTarget.contracts.target.format,
            VideoRenderTargetFormat::RGBA16_FLOAT_OR_BETTER);
}

TEST(TestVideoOutputContractBuilder, QualifiedSurfaceEncodingComesOnlyFromOutputContract)
{
  EXPECT_EQ(ResolveQualifiedOutputSurfaceEncoding(PqPolicy().desiredOutput),
            OutputSurfaceEncoding::PQ);
  EXPECT_EQ(ResolveQualifiedOutputSurfaceEncoding(HlgPolicy().desiredOutput),
            OutputSurfaceEncoding::HLG);
  EXPECT_EQ(ResolveQualifiedOutputSurfaceEncoding(SdrPolicy().desiredOutput),
            OutputSurfaceEncoding::SDR);

  auto invalid = PqPolicy().desiredOutput;
  invalid.mode = VideoOutputMode::HDR_HLG;
  EXPECT_FALSE(ResolveQualifiedOutputSurfaceEncoding(invalid));
}

TEST(TestVideoOutputContractBuilder, GuiEncodingComesOnlyFromOutputContract)
{
  EXPECT_EQ(ResolveGuiCompositeEncoding(PqPolicy().desiredOutput),
            GuiCompositeEncoding::SDR_IN_PQ);
  EXPECT_EQ(ResolveGuiCompositeEncoding(HlgPolicy().desiredOutput),
            GuiCompositeEncoding::SDR_IN_HLG);
  EXPECT_EQ(ResolveGuiCompositeEncoding(SdrPolicy().desiredOutput),
            GuiCompositeEncoding::SDR_DIRECT);

  auto invalid = PqPolicy().desiredOutput;
  invalid.mode = VideoOutputMode::HDR_HLG;
  EXPECT_FALSE(ResolveGuiCompositeEncoding(invalid));
}

TEST(TestVideoOutputContractBuilder, ModernGuiBootstrapDoesNotRequirePreparedGuiResource)
{
  auto policy = PqPolicy();
  policy.outputEnvironment = AuthoritativeEnvironment();

  const auto request = BuildGuiCompositePreparationRequest(Authorization(), policy);
  ASSERT_TRUE(request);
  EXPECT_EQ(request->contract.encoding, GuiCompositeEncoding::SDR_IN_PQ);
  EXPECT_EQ(request->contract.range, OutputColorRange::LIMITED);
  EXPECT_FLOAT_EQ(request->contract.sdrReferenceWhiteNits, 250.0F);
  EXPECT_EQ(request->environment.displayGeneration, 12U);
  EXPECT_EQ(request->environment.settingsGeneration, 13U);

  auto sdr = SdrPolicy();
  sdr.outputEnvironment = AuthoritativeEnvironment();
  EXPECT_FALSE(BuildGuiCompositePreparationRequest(Authorization(), sdr));
}

TEST(TestVideoOutputContractBuilder,
     QualifiedOutputAuthorityIgnoresFrameExecutionButNotContractFacts)
{
  auto active = PqPolicy();
  active.execution = ColorExecutionDisposition::QUALIFIED;

  // Dynamic metadata belongs to frame execution and is intentionally absent
  // from this physical-output policy contract. The same PQ target therefore
  // retains its authority across decoded-picture changes.
  auto equivalent = active;
  EXPECT_TRUE(HasSameQualifiedOutputPolicyContract(active, equivalent));

  equivalent.desiredOutput.renderTarget.peakLuminanceNits = 600.0F;
  EXPECT_FALSE(HasSameQualifiedOutputPolicyContract(active, equivalent));

  equivalent = active;
  equivalent.desiredOutput.outputSignal.staticMetadata.contentLight =
      VideoContentLightMetadata{1000, 400};
  EXPECT_FALSE(HasSameQualifiedOutputPolicyContract(active, equivalent));

  equivalent = active;
  equivalent.execution = ColorExecutionDisposition::DIRECT;
  EXPECT_FALSE(HasSameQualifiedOutputPolicyContract(active, equivalent));

  equivalent = active;
  equivalent.desiredOutput.encoding = OutputEncoding::HLG_BT2020;
  equivalent.desiredOutput.mode = VideoOutputMode::HDR_HLG;
  EXPECT_FALSE(HasSameQualifiedOutputPolicyContract(active, equivalent));
}

TEST(TestVideoOutputContractBuilder, ModernGuiRequestCopiesTheExactOutputEnvironment)
{
  auto policy = PqPolicy();
  policy.outputEnvironment = AuthoritativeEnvironment();
  auto preparation = PqPreparation();
  preparation.surface.range = OutputColorRange::LIMITED;
  preparation.metadata.range = OutputColorRange::LIMITED;
  preparation.target.range = OutputColorRange::LIMITED;
  preparation.gui.range = OutputColorRange::LIMITED;
  preparation.gui.sdrReferenceWhiteNits = 250.0F;

  const auto request = BuildGuiCompositePreparationRequest(Authorization(), policy, preparation);
  ASSERT_TRUE(request);
  EXPECT_EQ(request->environment.displayGeneration, 12U);
  EXPECT_EQ(request->environment.settingsGeneration, 13U);
  EXPECT_EQ(request->contract.range, OutputColorRange::LIMITED);
  EXPECT_FLOAT_EQ(request->contract.sdrReferenceWhiteNits, 250.0F);

  // Later mutable-policy changes cannot alter the already-authorized request.
  policy.outputEnvironment->range = OutputColorRange::FULL;
  policy.outputEnvironment->guiReferenceWhiteNits = 203.0F;
  EXPECT_EQ(request->contract.range, OutputColorRange::LIMITED);
  EXPECT_FLOAT_EQ(request->contract.sdrReferenceWhiteNits, 250.0F);
}

TEST(TestVideoOutputContractBuilder, RejectsStaticHdrMetadataForSdr)
{
  auto policy = SdrPolicy();
  policy.desiredOutput.outputSignal.staticMetadata.contentLight =
      VideoContentLightMetadata{1000, 400};
  EXPECT_EQ(BuildVideoOutputContracts(policy, SdrPreparation()).status,
            VideoOutputContractBuildStatus::INVALID_OUTPUT_STATE);

  policy = SdrPolicy();
  VideoMasteringDisplayMetadata mastering;
  mastering.luminance = VideoMasteringDisplayLuminance{{0, 1}, {1000, 1}};
  policy.desiredOutput.outputSignal.staticMetadata.masteringDisplay = mastering;
  EXPECT_EQ(BuildVideoOutputContracts(policy, SdrPreparation()).status,
            VideoOutputContractBuildStatus::INVALID_OUTPUT_STATE);
}

TEST(TestVideoOutputContractBuilder, RejectsInvalidPqLuminanceContract)
{
  auto expectInvalid = [](VideoOutputPolicyContract policy)
  {
    EXPECT_EQ(BuildVideoOutputContracts(policy, PqPreparation()).status,
              VideoOutputContractBuildStatus::INVALID_OUTPUT_STATE);
  };

  auto policy = PqPolicy();
  policy.desiredOutput.renderTarget.peakLuminanceNits.reset();
  expectInvalid(policy);
  policy = PqPolicy();
  policy.desiredOutput.renderTarget.peakLuminanceNits = 0.0F;
  expectInvalid(policy);
  policy = PqPolicy();
  policy.desiredOutput.renderTarget.peakLuminanceNits = -1.0F;
  expectInvalid(policy);
  policy = PqPolicy();
  policy.desiredOutput.renderTarget.peakLuminanceNits =
      std::numeric_limits<float>::quiet_NaN();
  expectInvalid(policy);
  policy = PqPolicy();
  policy.desiredOutput.renderTarget.peakLuminanceNits =
      std::numeric_limits<float>::infinity();
  expectInvalid(policy);
  policy = PqPolicy();
  policy.desiredOutput.renderTarget.luminanceSource = HdrOutputLuminanceSource::NONE;
  expectInvalid(policy);

  policy = PqPolicy();
  policy.desiredOutput.renderTarget.minimumLuminanceNits = -1.0F;
  expectInvalid(policy);
  policy = PqPolicy();
  policy.desiredOutput.renderTarget.minimumLuminanceNits =
      std::numeric_limits<float>::quiet_NaN();
  expectInvalid(policy);
  policy = PqPolicy();
  policy.desiredOutput.renderTarget.minimumLuminanceNits =
      std::numeric_limits<float>::infinity();
  expectInvalid(policy);
  policy = PqPolicy();
  policy.desiredOutput.renderTarget.minimumLuminanceNits = 1001.0F;
  expectInvalid(policy);
}

TEST(TestVideoOutputContractBuilder, OutputImageDescriptionUsesCanonicalStaticMetadata)
{
  auto policy = PqPolicy();
  policy.desiredOutput.outputSignal = {
      OutputStaticMetadataDecision::PRESERVE_EQUIVALENT_SOURCE,
      OutputMetadataEquivalence::PROVEN_SOURCE,
      {{}, VideoContentLightMetadata{1000, 400}}};

  const auto full = BuildOutputImageDescriptionPreparationContract(
      policy.desiredOutput, OutputColorRange::FULL);
  ASSERT_TRUE(full);
  EXPECT_EQ(full->encoding, OutputSurfaceEncoding::PQ);
  EXPECT_EQ(full->primaries, OutputColorPrimaries::BT2020);
  EXPECT_EQ(full->transfer, OutputColorTransfer::PQ);
  EXPECT_EQ(full->range, OutputColorRange::FULL);
  EXPECT_TRUE(HasSameStaticHdrMetadata(
      full->staticMetadata, policy.desiredOutput.outputSignal.staticMetadata));

  const auto limited = BuildOutputImageDescriptionPreparationContract(
      policy.desiredOutput, OutputColorRange::LIMITED);
  ASSERT_TRUE(limited);
  EXPECT_FALSE(HasSameOutputImageDescriptionContract(*full, *limited));
}

TEST(TestVideoOutputContractBuilder, MissingPersistentTargetFactsAreTyped)
{
  auto preparation = PqPreparation();
  preparation.target.allocationWidth = 0;
  EXPECT_EQ(BuildVideoOutputContracts(PqPolicy(), preparation).status,
            VideoOutputContractBuildStatus::MISSING_TARGET_FACTS);
  preparation = PqPreparation();
  preparation.target.allocationHeight = 0;
  EXPECT_EQ(BuildVideoOutputContracts(PqPolicy(), preparation).status,
            VideoOutputContractBuildStatus::MISSING_TARGET_FACTS);
  preparation = PqPreparation();
  preparation.target.executionContextGeneration = 0;
  EXPECT_EQ(BuildVideoOutputContracts(PqPolicy(), preparation).status,
            VideoOutputContractBuildStatus::MISSING_TARGET_FACTS);
}

TEST(TestVideoOutputContractBuilder, TargetUsesActualPreparedAllocationExtent)
{
  auto preparation = PqPreparation();
  preparation.target.allocationWidth = 4096;
  preparation.target.allocationHeight = 2304;
  const auto result = BuildVideoOutputContracts(PqPolicy(), preparation);
  ASSERT_TRUE(result.IsValid());
  EXPECT_EQ(result.contracts.target.width, 4096U);
  EXPECT_EQ(result.contracts.target.height, 2304U);
}

TEST(TestVideoOutputContractBuilder, PromotedStaticMetadataChangesOnlyImageDescription)
{
  auto firstPolicy = PqPolicy();
  auto secondPolicy = firstPolicy;
  firstPolicy.desiredOutput.outputSignal = {
      OutputStaticMetadataDecision::PRESERVE_EQUIVALENT_SOURCE,
      OutputMetadataEquivalence::PROVEN_SOURCE,
      {{}, VideoContentLightMetadata{1000, 400}}};
  secondPolicy.desiredOutput.outputSignal = {
      OutputStaticMetadataDecision::PRESERVE_EQUIVALENT_SOURCE,
      OutputMetadataEquivalence::PROVEN_SOURCE,
      {{}, VideoContentLightMetadata{600, 200}}};
  const auto first = BuildVideoOutputContracts(firstPolicy, PqPreparation());
  const auto second = BuildVideoOutputContracts(secondPolicy, PqPreparation());
  ASSERT_TRUE(first.IsValid());
  ASSERT_TRUE(second.IsValid());
  EXPECT_TRUE(
      HasSamePhysicalOutputSurfaceContract(first.contracts.surface, second.contracts.surface));
  EXPECT_TRUE(HasSameVideoRenderTargetContract(first.contracts.target, second.contracts.target));
  EXPECT_TRUE(HasSameGuiCompositeContract(first.contracts.gui, second.contracts.gui));
  EXPECT_FALSE(
      HasSameOutputImageDescriptionContract(first.contracts.metadata, second.contracts.metadata));
}

TEST(TestVideoOutputContractBuilder, StaticMetadataRequiresExplicitAdapterSupport)
{
  auto policy = PqPolicy();
  policy.desiredOutput.outputSignal = {
      OutputStaticMetadataDecision::PRESERVE_EQUIVALENT_SOURCE,
      OutputMetadataEquivalence::PROVEN_SOURCE,
      {{}, VideoContentLightMetadata{1000, 400}}};
  auto preparation = PqPreparation();
  preparation.metadata.staticMetadata = OutputPreparationSupport::UNSUPPORTED;
  EXPECT_EQ(BuildVideoOutputContracts(policy, preparation).status,
            VideoOutputContractBuildStatus::STATIC_METADATA_UNSUPPORTED);
}

TEST(TestVideoOutputContractBuilder, NativeHlgRequiresEveryPreparedBoundary)
{
  auto preparation = HlgPreparation();
  EXPECT_TRUE(BuildVideoOutputContracts(HlgPolicy(), preparation).IsValid());

  preparation.surface.nativeHlg = OutputPreparationSupport::UNSUPPORTED;
  EXPECT_EQ(BuildVideoOutputContracts(HlgPolicy(), preparation).status,
            VideoOutputContractBuildStatus::NATIVE_HLG_PATH_UNPROVEN);
  preparation = HlgPreparation();
  preparation.metadata.nativeHlg = OutputPreparationSupport::UNSUPPORTED;
  EXPECT_EQ(BuildVideoOutputContracts(HlgPolicy(), preparation).status,
            VideoOutputContractBuildStatus::NATIVE_HLG_PATH_UNPROVEN);
  preparation = HlgPreparation();
  preparation.target.nativeHlg = OutputPreparationSupport::UNSUPPORTED;
  EXPECT_EQ(BuildVideoOutputContracts(HlgPolicy(), preparation).status,
            VideoOutputContractBuildStatus::NATIVE_HLG_PATH_UNPROVEN);
  preparation = HlgPreparation();
  preparation.gui.nativeHlg = OutputPreparationSupport::UNSUPPORTED;
  EXPECT_EQ(BuildVideoOutputContracts(HlgPolicy(), preparation).status,
            VideoOutputContractBuildStatus::NATIVE_HLG_PATH_UNPROVEN);
}

TEST(TestVideoOutputContractBuilder, RejectsMissingIndependentGenerations)
{
  auto policy = PqPolicy();
  policy.rendererGeneration = 0;
  EXPECT_EQ(BuildVideoOutputContracts(policy, PqPreparation()).status,
            VideoOutputContractBuildStatus::INVALID_POLICY_GENERATION);
  policy = PqPolicy();
  policy.displayGeneration = 0;
  EXPECT_EQ(BuildVideoOutputContracts(policy, PqPreparation()).status,
            VideoOutputContractBuildStatus::INVALID_POLICY_GENERATION);
  policy = PqPolicy();
  policy.settingsGeneration = 0;
  EXPECT_EQ(BuildVideoOutputContracts(policy, PqPreparation()).status,
            VideoOutputContractBuildStatus::INVALID_POLICY_GENERATION);

  auto preparation = PqPreparation();
  preparation.surface.generation = 0;
  EXPECT_EQ(BuildVideoOutputContracts(PqPolicy(), preparation).status,
            VideoOutputContractBuildStatus::MISSING_SURFACE_FACTS);
  preparation = PqPreparation();
  preparation.metadata.generation = 0;
  EXPECT_EQ(BuildVideoOutputContracts(PqPolicy(), preparation).status,
            VideoOutputContractBuildStatus::MISSING_METADATA_FACTS);
  preparation = PqPreparation();
  preparation.metadata.preparedResourceGeneration = 0;
  EXPECT_EQ(BuildVideoOutputContracts(PqPolicy(), preparation).status,
            VideoOutputContractBuildStatus::MISSING_METADATA_FACTS);
  preparation = PqPreparation();
  preparation.target.generation = 0;
  EXPECT_EQ(BuildVideoOutputContracts(PqPolicy(), preparation).status,
            VideoOutputContractBuildStatus::MISSING_TARGET_FACTS);
  preparation = PqPreparation();
  preparation.target.executionContextGeneration = 0;
  EXPECT_EQ(BuildVideoOutputContracts(PqPolicy(), preparation).status,
            VideoOutputContractBuildStatus::MISSING_TARGET_FACTS);
  preparation = PqPreparation();
  preparation.gui.generation = 0;
  EXPECT_EQ(BuildVideoOutputContracts(PqPolicy(), preparation).status,
            VideoOutputContractBuildStatus::MISSING_GUI_FACTS);
}

TEST(TestVideoOutputContractBuilder, RejectsIncoherentRangeWithoutNormalization)
{
  auto expectInvalid = [](const VideoOutputAdapterPreparation& preparation)
  {
    EXPECT_EQ(BuildVideoOutputContracts(PqPolicy(), preparation).status,
              VideoOutputContractBuildStatus::INCOHERENT_RANGE);
  };

  auto preparation = PqPreparation();
  preparation.surface.range = OutputColorRange::LIMITED;
  expectInvalid(preparation);
  preparation = PqPreparation();
  preparation.metadata.range = OutputColorRange::LIMITED;
  expectInvalid(preparation);
  preparation = PqPreparation();
  preparation.target.range = OutputColorRange::LIMITED;
  expectInvalid(preparation);
  preparation = PqPreparation();
  preparation.gui.range = OutputColorRange::LIMITED;
  expectInvalid(preparation);
}

TEST(TestVideoOutputContractBuilder, RejectsInvalidAdapterEnums)
{
  auto preparation = PqPreparation();
  const auto invalidRange = static_cast<OutputColorRange>(99);
  preparation.surface.range = invalidRange;
  preparation.metadata.range = invalidRange;
  preparation.target.range = invalidRange;
  preparation.gui.range = invalidRange;
  EXPECT_EQ(BuildVideoOutputContracts(PqPolicy(), preparation).status,
            VideoOutputContractBuildStatus::INVALID_ADAPTER_FACTS);

  preparation = PqPreparation();
  preparation.target.format = static_cast<VideoRenderTargetFormat>(99);
  EXPECT_EQ(BuildVideoOutputContracts(PqPolicy(), preparation).status,
            VideoOutputContractBuildStatus::INVALID_ADAPTER_FACTS);
}

TEST(TestVideoOutputContractBuilder, RepeatedConstructionIsDeterministic)
{
  const auto first = BuildVideoOutputContracts(PqPolicy(), PqPreparation());
  const auto second = BuildVideoOutputContracts(PqPolicy(), PqPreparation());
  ASSERT_TRUE(first.IsValid());
  ASSERT_TRUE(second.IsValid());
  EXPECT_TRUE(HasSameVideoOutputContracts(first.contracts, second.contracts));
  EXPECT_EQ(first.generations.policyRendererGeneration,
            second.generations.policyRendererGeneration);
  EXPECT_EQ(first.generations.policyDisplayGeneration, second.generations.policyDisplayGeneration);
  EXPECT_EQ(first.generations.policySettingsGeneration,
            second.generations.policySettingsGeneration);
  EXPECT_EQ(first.generations.surfaceAdapterGeneration,
            second.generations.surfaceAdapterGeneration);
  EXPECT_EQ(first.generations.metadataAdapterGeneration,
            second.generations.metadataAdapterGeneration);
  EXPECT_EQ(first.generations.renderTargetAdapterGeneration,
            second.generations.renderTargetAdapterGeneration);
  EXPECT_EQ(first.generations.executionContextGeneration,
            second.generations.executionContextGeneration);
  EXPECT_EQ(first.generations.guiAdapterGeneration, second.generations.guiAdapterGeneration);
}

TEST(TestVideoOutputContractBuilder, DoesNotInventUnsupportedEncoding)
{
  auto policy = PqPolicy();
  policy.desiredOutput.encoding = OutputEncoding::NATIVE_DOLBY_VISION;
  policy.desiredOutput.mode = VideoOutputMode::NATIVE_DOLBY_VISION;
  EXPECT_EQ(BuildVideoOutputContracts(policy, PqPreparation()).status,
            VideoOutputContractBuildStatus::UNSUPPORTED_OUTPUT_ENCODING);
}
