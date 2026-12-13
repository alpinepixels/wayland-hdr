/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "application/ApplicationRenderWaitPolicy.h"
#include "cores/VideoPlayer/VideoPresentationInfo.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h"
#include "cores/VideoPlayer/VideoSettingsCapabilities.h"

#include <gtest/gtest.h>

using namespace KODI::VIDEO;

namespace
{
CurrentOutputAuthorizationCommand MakeObservationCommand()
{
  CurrentOutputAuthorizationCommand command;
  command.authorization = {OutputAuthorizationOwner::PRESENTATION,
                           {3, 4, 5},
                           {1, 9},
                           3,
                           6,
                           7,
                           std::nullopt};
  command.policy.desiredOutput.encoding = OutputEncoding::PQ_BT2020;
  command.policy.desiredOutput.mode = VideoOutputMode::HDR_PQ;
  command.policy.desiredOutput.renderTarget.peakLuminanceNits = 1000.0F;
  command.policy.desiredOutput.renderTarget.luminanceSource =
      HdrOutputLuminanceSource::ACTIVE_DISPLAY;
  command.policy.rendererGeneration = 3;
  command.policy.displayGeneration = 6;
  command.policy.settingsGeneration = 7;
  command.mailboxGeneration = 11;
  command.qualificationGeneration = 12;
  return command;
}
} // unnamed namespace

TEST(TestVideoPresentationInfo, DecoderProvenanceDefaultsUnknown)
{
  VideoPicture picture;
  VideoPresentationInfo presentation;
  EXPECT_EQ(picture.decoderRoute, VideoDecoderRoute::UNKNOWN);
  EXPECT_EQ(presentation.decoderRoute, VideoDecoderRoute::UNKNOWN);
}

TEST(TestVideoPresentationInfo, DecoderProvenanceSurvivesDelayedPictureCopies)
{
  // PendingPrimaryContributorQueue retains and releases primary pictures
  // through the same CopyRef method. A decoder reopen may occur in between.
  VideoPicture decoded;
  decoded.decoderRoute = VideoDecoderRoute::VULKAN_VIDEO;
  VideoPicture pending;
  pending.CopyRef(decoded);
  decoded.Reset();
  decoded.decoderRoute = VideoDecoderRoute::SOFTWARE;

  VideoPicture released;
  released.CopyRef(pending);
  EXPECT_EQ(released.decoderRoute, VideoDecoderRoute::VULKAN_VIDEO);
  EXPECT_EQ(decoded.decoderRoute, VideoDecoderRoute::SOFTWARE);
  pending.Reset();
  EXPECT_EQ(pending.decoderRoute, VideoDecoderRoute::UNKNOWN);
  EXPECT_EQ(released.decoderRoute, VideoDecoderRoute::VULKAN_VIDEO);
}

TEST(TestVideoPresentationInfo, DecoderProvenanceCopiesAndResetsWithoutResourceOwnership)
{
  VideoPicture original;
  original.decoderRoute = VideoDecoderRoute::VAAPI;
  VideoPicture params;
  params.SetParams(original);
  EXPECT_EQ(params.decoderRoute, VideoDecoderRoute::VAAPI);
  params.ResetFrameMetadata();
  EXPECT_EQ(params.decoderRoute, VideoDecoderRoute::UNKNOWN);

  VideoPresentationInfo snapshot;
  snapshot.decoderRoute = original.decoderRoute;
  const VideoPresentationInfo retained = snapshot;
  EXPECT_EQ(retained.decoderRoute, VideoDecoderRoute::VAAPI);
  snapshot.decoderRoute = VideoDecoderRoute::OTHER_HARDWARE;
  EXPECT_EQ(retained.decoderRoute, VideoDecoderRoute::VAAPI);
}

TEST(TestVideoPresentationInfo, DefaultApplicabilityIsConservative)
{
  const VideoSettingApplicability applicability;
  const VideoSettingsCapabilities capabilities;

  EXPECT_EQ(applicability.availability, VideoSettingAvailability::UNKNOWN);
  EXPECT_EQ(applicability.reason, VideoSettingApplicabilityReason::UNKNOWN);
  EXPECT_EQ(capabilities.peakDetection.availability, VideoSettingAvailability::UNKNOWN);
  EXPECT_EQ(capabilities.toneMapping.availability, VideoSettingAvailability::UNKNOWN);
}

TEST(TestVideoPresentationInfo, DefaultPresentationIsInvalidAndNotCurrent)
{
  const VideoPresentationInfo info;

  EXPECT_FALSE(info.valid);
  EXPECT_FALSE(info.current);
  EXPECT_FALSE(info.IsCurrent());
  EXPECT_FALSE(info.identity.IsPresentationAdmissible());
  EXPECT_TRUE(info.handle.IsReservedPresentation());
  EXPECT_FALSE(info.rendererExecution.has_value());
  EXPECT_FALSE(info.qualifiedOutput.has_value());
  EXPECT_FALSE(info.realizedOutput.has_value());
}

TEST(TestVideoPresentationInfo, ObservationDomainsRemainIndependent)
{
  VideoPresentationInfo info;
  info.valid = true;
  info.current = true;
  info.identity = {3, 4, 5};
  info.handle = {1, 9};

  RendererFrameRealizationResult execution;
  execution.identity = info.identity;
  execution.handle = info.handle;
  execution.rendererExecutionGeneration = 7;
  info.rendererExecution = execution;

  VideoRealizedOutputObservation realized;
  realized.status = VideoRealizedOutputStatus::UNCORRELATED;
  realized.outputLifetimeGeneration = 12;
  info.realizedOutput = realized;

  EXPECT_TRUE(info.IsCurrent());
  ASSERT_TRUE(info.rendererExecution.has_value());
  EXPECT_EQ(info.rendererExecution->rendererExecutionGeneration, 7U);
  ASSERT_TRUE(info.realizedOutput.has_value());
  EXPECT_EQ(info.realizedOutput->status, VideoRealizedOutputStatus::UNCORRELATED);
}

TEST(TestVideoPresentationInfo, NativePresentationUsesRendererInstanceGeneration)
{
  const auto command = MakeObservationCommand();
  QualifiedNativePresentationSubmissionObservation observation;
  observation.publicationGeneration = 13;
  observation.identity = {3, 4, 5};
  observation.handle = {1, 9};
  observation.rendererExecutionGeneration = 17;
  observation.outputCommand = command;

  EXPECT_TRUE(IsCurrentNativePresentation(observation, observation.identity,
                                           observation.handle, 17, command));
  EXPECT_FALSE(IsCurrentNativePresentation(observation, observation.identity,
                                            observation.handle, 3, command));
}

TEST(TestVideoPresentationInfo, GuiAndTargetObservationsRequireExactTargetUse)
{
  const PresentationTargetUseCorrelation use{{21}, {}};
  GuiCompositeParticipantSnapshot gui;
  gui.consumerUse = GuiCompositeTargetUse{{31}, use};
  EXPECT_TRUE(IsCurrentGuiCompositeObservation(gui, use));
  gui.consumerUse->target.targetGeneration.value++;
  EXPECT_FALSE(IsCurrentGuiCompositeObservation(gui, use));
}

TEST(TestVideoPresentationInfo, RealizedOutputDefaultsToUnknownAndNoPhysicalLinkClaim)
{
  const VideoRealizedOutputObservation observation;
  EXPECT_EQ(observation.status, VideoRealizedOutputStatus::UNKNOWN);
  EXPECT_FALSE(observation.IsActive());
  EXPECT_FALSE(observation.encoding.has_value());
  EXPECT_FALSE(observation.channelDepth.has_value());
  EXPECT_FALSE(observation.surface.has_value());
  EXPECT_FALSE(observation.geometry.has_value());
  EXPECT_FALSE(observation.physicalLinkCharacteristicsObservable);
}

TEST(TestVideoPresentationInfo, RealizedOutputRetainsCompleteActiveAuthorization)
{
  VideoRealizedOutputObservation observation;
  observation.status = VideoRealizedOutputStatus::ACTIVE;
  observation.authorization = {OutputAuthorizationOwner::PRESENTATION,
                               {3, 4, 5},
                               {1, 7},
                               11,
                               13,
                               17,
                               std::nullopt};

  EXPECT_TRUE(observation.authorization.IsValid());
  EXPECT_EQ(observation.authorization.identity.epoch, 3U);
  EXPECT_EQ(observation.authorization.handle.generation, 7U);
  EXPECT_EQ(observation.authorization.rendererGeneration, 11U);
  EXPECT_EQ(observation.authorization.displayGeneration, 13U);
  EXPECT_EQ(observation.authorization.settingsGeneration, 17U);
}

// Pure O3B.3 reporting predicate regressions. These never exercise the
// presentation authorizer or qualify pixels merely because an output is active.
namespace
{
PresentationTargetUseCorrelation PhysicalOutputTarget(uint64_t surface = 1,
                                                     uint64_t drawable = 3,
                                                     uint64_t generation = 4)
{
  const auto identity = BuildPresentationTargetIdentity(
      KODI::WINDOWING::PresentationSurfaceIdentity{surface},
      KODI::WINDOWING::PresentationDrawableGeneration{drawable},
      {OutputSurfaceEncoding::PQ, OutputColorPrimaries::BT2020, OutputColorTransfer::PQ,
       OutputColorRange::FULL, OutputEncoding::PQ_BT2020},
      {PresentationTargetComponentModel::RGB,
       PresentationTargetPrecisionRequirement::UNKNOWN,
       PresentationTargetAlphaRequirement::UNKNOWN});
  return {{generation}, *identity};
}

struct MediaInfoPhysicalFixture
{
  PresentationTargetUseCorrelation active{PhysicalOutputTarget()};
  VideoPictureIdentity picture{2, 107, 3};
  OutputPresentationAuthorization command{
      OutputAuthorizationOwner::PRESENTATION, {2, 2, 3}, {1, 7}, 11, 13, 17, active};
  VideoRealizedOutputObservation physical;

  MediaInfoPhysicalFixture()
  {
    physical.status = VideoRealizedOutputStatus::ACTIVE;
    physical.encoding = OutputSurfaceEncoding::PQ;
    physical.outputLifetimeGeneration = 1;
    physical.bindingGeneration = 1;
    physical.imageDescriptionGeneration = 1;
    physical.authorization = command;
  }

  bool Accepts() const
  {
    return IsActivePhysicalOutputEncodingForMediaInfo(physical, command, active, picture,
                                                     11, 13, 17);
  }
};
} // namespace

TEST(TestVideoPresentationInfo, O3B3ActivePhysicalEncodingOutlivesActivationPicture)
{
  const MediaInfoPhysicalFixture fixture;
  ASSERT_TRUE(fixture.active.IsValid());
  ASSERT_TRUE(fixture.command.IsValid());
  // No current-picture targetUse is passed or reconstructed by this predicate.
  EXPECT_TRUE(fixture.Accepts());
}

TEST(TestVideoPresentationInfo, O3B3StaleOrRetiredTargetCannotReportEncoding)
{
  MediaInfoPhysicalFixture fixture;
  fixture.active = PhysicalOutputTarget(1, 3, 5);
  EXPECT_FALSE(fixture.Accepts());
  fixture.active = PhysicalOutputTarget(1, 3, 4);
  EXPECT_TRUE(fixture.Accepts());
  fixture.active = PhysicalOutputTarget(2, 3, 4);
  EXPECT_FALSE(fixture.Accepts());
  fixture.active = PhysicalOutputTarget(1, 4, 4);
  EXPECT_FALSE(fixture.Accepts());
  fixture.active = PhysicalOutputTarget();
  EXPECT_TRUE(fixture.Accepts());
  fixture.active = {};
  EXPECT_FALSE(fixture.Accepts());
}

TEST(TestVideoPresentationInfo, O3B3RequiresCommittedPhysicalLifetimeAndEncoding)
{
  MediaInfoPhysicalFixture fixture;
  fixture.physical.status = VideoRealizedOutputStatus::UNCORRELATED;
  EXPECT_FALSE(fixture.Accepts());
  fixture.physical.status = VideoRealizedOutputStatus::ACTIVE;
  fixture.physical.encoding.reset();
  EXPECT_FALSE(fixture.Accepts());
  fixture.physical.encoding = OutputSurfaceEncoding::SDR;
  EXPECT_FALSE(fixture.Accepts()); // Active target is still PQ.
  fixture.physical.encoding = OutputSurfaceEncoding::PQ;
  fixture.physical.imageDescriptionGeneration = 0;
  EXPECT_FALSE(fixture.Accepts());
  fixture.physical.imageDescriptionGeneration = 1;
  fixture.physical.outputLifetimeGeneration = 0;
  EXPECT_FALSE(fixture.Accepts());
  fixture.physical.outputLifetimeGeneration = 1;
  fixture.physical.bindingGeneration = 0;
  EXPECT_FALSE(fixture.Accepts());
}

TEST(TestVideoPresentationInfo, O3B3OldPlaybackAndPolicyGenerationsFailClosed)
{
  MediaInfoPhysicalFixture fixture;
  fixture.picture = {3, 107, 3};
  EXPECT_FALSE(fixture.Accepts());
  fixture.picture = {2, 107, 4};
  EXPECT_FALSE(fixture.Accepts());
  fixture.picture = {2, 1, 3};
  EXPECT_FALSE(fixture.Accepts());
  fixture.picture = {2, 107, 3};
  fixture.command.settingsGeneration++;
  EXPECT_FALSE(fixture.Accepts());
  fixture.command.settingsGeneration--;
  fixture.physical.authorization.displayGeneration++;
  EXPECT_FALSE(fixture.Accepts());
}

TEST(TestVideoPresentationInfo, O3B3MissingCommandTargetCannotClaimEncoding)
{
  MediaInfoPhysicalFixture fixture;
  fixture.command.targetUse.reset();
  EXPECT_FALSE(fixture.Accepts());
  fixture.command.targetUse = fixture.active;
  fixture.physical.authorization.targetUse.reset();
  EXPECT_FALSE(fixture.Accepts());
}

namespace
{
PresentationTargetUseCorrelation PhysicalSdrTarget(uint64_t surface = 601,
                                                   uint64_t drawable = 701,
                                                   uint64_t generation = 905)
{
  const auto identity = BuildPresentationTargetIdentity(
      KODI::WINDOWING::PresentationSurfaceIdentity{surface},
      KODI::WINDOWING::PresentationDrawableGeneration{drawable},
      {OutputSurfaceEncoding::SDR, OutputColorPrimaries::BT709, OutputColorTransfer::SDR,
       OutputColorRange::FULL, OutputEncoding::SDR_BT709},
      {PresentationTargetComponentModel::RGB,
       PresentationTargetPrecisionRequirement::UNKNOWN,
       PresentationTargetAlphaRequirement::UNKNOWN});
  return {{generation}, *identity};
}

struct MediaInfoSdrFixture
{
  PresentationTargetUseCorrelation active{PhysicalSdrTarget()};
  VideoPictureIdentity picture{1, 107, 3};
  OutputPresentationAuthorization command{
      OutputAuthorizationOwner::PRESENTATION, {1, 2, 3}, {1, 4}, 5, 6, 7, std::nullopt};
  VideoRealizedOutputObservation physical;

  MediaInfoSdrFixture()
  {
    physical.status = VideoRealizedOutputStatus::ACTIVE;
    physical.encoding = OutputSurfaceEncoding::SDR;
    physical.outputLifetimeGeneration = 401;
    physical.bindingGeneration = 501;
    physical.authorization = command;
    physical.sdrPhysicalCompletion = VideoRealizedSdrPhysicalCompletion{
        901, 101, 301, 401, 501, active.targetIdentity.surface,
        active.targetIdentity.drawable, active};
  }

  bool Accepts() const
  {
    return IsActivePhysicalSdrOutputForMediaInfo(physical, command, active, picture, 5, 6, 7);
  }
};
} // namespace

TEST(TestVideoPresentationInfo, O3B5CompletedSdrIsReportableWithoutActivationTargetUse)
{
  MediaInfoSdrFixture fixture;
  ASSERT_FALSE(fixture.command.targetUse);
  ASSERT_FALSE(fixture.physical.authorization.targetUse);
  EXPECT_TRUE(fixture.Accepts());
}

TEST(TestVideoPresentationInfo, O3B5SdrRequiresPhysicalCompletionAndPresentedTarget)
{
  MediaInfoSdrFixture fixture;
  fixture.physical.sdrPhysicalCompletion.reset();
  EXPECT_FALSE(fixture.Accepts());
  fixture = MediaInfoSdrFixture{};
  fixture.physical.sdrPhysicalCompletion->ticketId = 0;
  EXPECT_FALSE(fixture.Accepts());
  fixture = MediaInfoSdrFixture{};
  fixture.physical.sdrPhysicalCompletion->presentedTarget.reset();
  EXPECT_FALSE(fixture.Accepts());
  fixture = MediaInfoSdrFixture{};
  fixture.physical.sdrPhysicalCompletion->presentedTarget = PhysicalSdrTarget(601, 701, 906);
  EXPECT_FALSE(fixture.Accepts());
}

TEST(TestVideoPresentationInfo, O3B5SdrRejectsTargetAndLifetimeReplacement)
{
  MediaInfoSdrFixture fixture;
  fixture.active = PhysicalSdrTarget(602);
  EXPECT_FALSE(fixture.Accepts());
  fixture = MediaInfoSdrFixture{};
  fixture.active = PhysicalSdrTarget(601, 702);
  EXPECT_FALSE(fixture.Accepts());
  fixture = MediaInfoSdrFixture{};
  fixture.active = PhysicalSdrTarget(601, 701, 906);
  EXPECT_FALSE(fixture.Accepts());
  fixture = MediaInfoSdrFixture{};
  fixture.physical.outputLifetimeGeneration++;
  EXPECT_FALSE(fixture.Accepts());
  fixture = MediaInfoSdrFixture{};
  fixture.physical.bindingGeneration++;
  EXPECT_FALSE(fixture.Accepts());
  fixture = MediaInfoSdrFixture{};
  fixture.physical.imageDescriptionGeneration = 1;
  EXPECT_FALSE(fixture.Accepts());
}

TEST(TestVideoPresentationInfo, O3B5SdrRejectsOldPlaybackAndPolicy)
{
  MediaInfoSdrFixture fixture;
  fixture.picture.epoch++;
  EXPECT_FALSE(fixture.Accepts());
  fixture = MediaInfoSdrFixture{};
  fixture.picture.timelineGeneration++;
  EXPECT_FALSE(fixture.Accepts());
  fixture = MediaInfoSdrFixture{};
  fixture.picture.sequence = 1;
  EXPECT_FALSE(fixture.Accepts());
  fixture = MediaInfoSdrFixture{};
  fixture.command.rendererGeneration++;
  EXPECT_FALSE(fixture.Accepts());
  fixture = MediaInfoSdrFixture{};
  fixture.physical.authorization.settingsGeneration++;
  EXPECT_FALSE(fixture.Accepts());
}

TEST(TestVideoPresentationInfo, O3B5SdrDoesNotInferSdrFromSourceOrDesiredPolicy)
{
  MediaInfoSdrFixture fixture;
  fixture.physical.encoding = OutputSurfaceEncoding::PQ;
  EXPECT_FALSE(fixture.Accepts());
  fixture = MediaInfoSdrFixture{};
  fixture.physical.status = VideoRealizedOutputStatus::UNCORRELATED;
  EXPECT_FALSE(fixture.Accepts());
  fixture = MediaInfoSdrFixture{};
  fixture.command.owner = OutputAuthorizationOwner::SYSTEM_NEUTRAL;
  fixture.physical.authorization.owner = OutputAuthorizationOwner::SYSTEM_NEUTRAL;
  EXPECT_FALSE(fixture.Accepts());
}

TEST(TestVideoPresentationInfo, ImportedRepresentationPreservesExactNeutralFacts)
{
  VideoImportedRepresentation representation;
  representation.kind = VideoImportedRepresentationKind::VAAPI;
  representation.sourceLayoutKind = VideoSourceLayoutKind::HARDWARE_PLANES;
  representation.decodedWidth = 1920;
  representation.decodedHeight = 1080;
  representation.sampleDepth = 10;
  representation.storageDepth = 16;
  representation.bitShift = 6;
  representation.planes.push_back(
      {0, 1920, 1080, 1, {VideoImportedComponentMapping::COMPONENT_0,
                           VideoImportedComponentMapping::NONE,
                           VideoImportedComponentMapping::NONE,
                           VideoImportedComponentMapping::NONE}});
  representation.planes.push_back(
      {1, 960, 540, 2, {VideoImportedComponentMapping::COMPONENT_1,
                        VideoImportedComponentMapping::COMPONENT_2,
                        VideoImportedComponentMapping::NONE,
                        VideoImportedComponentMapping::NONE}});

  EXPECT_TRUE(representation.IsStructurallyValid());
  EXPECT_EQ(representation.kind, VideoImportedRepresentationKind::VAAPI);
  EXPECT_EQ(representation.sourceLayoutKind, VideoSourceLayoutKind::HARDWARE_PLANES);
  EXPECT_EQ(representation.sampleDepth, 10);
  EXPECT_EQ(representation.storageDepth, 16);
  EXPECT_EQ(representation.bitShift, 6);
  EXPECT_EQ(representation.planes[1].width, 960U);
  EXPECT_EQ(representation.planes[1].height, 540U);
  EXPECT_EQ(representation.planes[1].componentCount, 2U);
  EXPECT_EQ(representation.planes[1].componentMapping[1],
            VideoImportedComponentMapping::COMPONENT_2);
}

TEST(TestVideoPresentationInfo, ImportedRepresentationObservationRequiresQualification)
{
  VideoImportedRepresentationObservation observation;
  EXPECT_FALSE(observation.IsStructurallyValid());

  observation.identity = {1, 2, 3};
  observation.handle = {4, 5};
  observation.rendererExecutionGeneration = 6;
  observation.representation.kind = VideoImportedRepresentationKind::SOFTWARE;
  observation.representation.sourceLayoutKind = VideoSourceLayoutKind::SOFTWARE_PLANES;
  observation.representation.decodedWidth = 16;
  observation.representation.decodedHeight = 16;
  observation.representation.sampleDepth = 8;
  observation.representation.storageDepth = 8;
  observation.representation.planes.push_back({0, 16, 16, 1,
                                                {VideoImportedComponentMapping::COMPONENT_0,
                                                 VideoImportedComponentMapping::NONE,
                                                 VideoImportedComponentMapping::NONE,
                                                 VideoImportedComponentMapping::NONE}});
  EXPECT_TRUE(observation.IsStructurallyValid());
}

TEST(TestVideoPresentationInfo, DefaultRendererCapabilitiesClaimNothing)
{
  const RendererPresentationCapabilities capabilities;

  EXPECT_EQ(capabilities.rendererExecutionGeneration, 0U);
  EXPECT_FALSE(capabilities.activeRenderMethod.has_value());
  EXPECT_FALSE(capabilities.Supports(RENDERFEATURE_GAMMA).has_value());
  EXPECT_FALSE(capabilities.Supports(VS_SCALINGMETHOD_LINEAR).has_value());
  EXPECT_FALSE(capabilities.Supports(VS_INTERLACEMETHOD_NONE).has_value());
  EXPECT_FALSE(capabilities.deinterlaceMethods.has_value());
  EXPECT_FALSE(capabilities.colorCapabilities.has_value());
}

TEST(TestVideoPresentationInfo, MissingDeinterlaceCapabilityIsNotCollected)
{
  const VideoPresentationInfo info;
  EXPECT_FALSE(info.rendererCapabilities.deinterlaceMethods);
  EXPECT_EQ(info.rendererCapabilities.deinterlaceMethodsAvailability,
            VideoPresentationFactAvailability::NOT_COLLECTED);
}

TEST(TestVideoPresentationInfo, QualifiedCapabilityDomainsPreserveSupportState)
{
  RendererPresentationCapabilities capabilities;

  capabilities.renderFeatures.emplace();
  auto renderFeature = capabilities.Supports(RENDERFEATURE_GAMMA);
  ASSERT_TRUE(renderFeature.has_value());
  EXPECT_FALSE(*renderFeature);
  capabilities.renderFeatures->set(RENDERFEATURE_GAMMA);
  renderFeature = capabilities.Supports(RENDERFEATURE_GAMMA);
  ASSERT_TRUE(renderFeature.has_value());
  EXPECT_TRUE(*renderFeature);

  capabilities.scalingMethods.emplace();
  auto scalingMethod = capabilities.Supports(VS_SCALINGMETHOD_LINEAR);
  ASSERT_TRUE(scalingMethod.has_value());
  EXPECT_FALSE(*scalingMethod);
  capabilities.scalingMethods->set(VS_SCALINGMETHOD_LINEAR);
  scalingMethod = capabilities.Supports(VS_SCALINGMETHOD_LINEAR);
  ASSERT_TRUE(scalingMethod.has_value());
  EXPECT_TRUE(*scalingMethod);

  capabilities.deinterlaceMethods.emplace();
  auto deinterlaceMethod = capabilities.Supports(VS_INTERLACEMETHOD_NONE);
  ASSERT_TRUE(deinterlaceMethod.has_value());
  EXPECT_FALSE(*deinterlaceMethod);
  capabilities.deinterlaceMethods->set(VS_INTERLACEMETHOD_NONE);
  deinterlaceMethod = capabilities.Supports(VS_INTERLACEMETHOD_NONE);
  ASSERT_TRUE(deinterlaceMethod.has_value());
  EXPECT_TRUE(*deinterlaceMethod);
}

TEST(TestVideoPresentationInfo, CapabilityAccessorsAreBoundsSafe)
{
  RendererPresentationCapabilities capabilities;
  capabilities.renderFeatures.emplace();
  capabilities.scalingMethods.emplace();
  capabilities.deinterlaceMethods.emplace();

  const auto renderFeature =
      capabilities.Supports(static_cast<ERENDERFEATURE>(RENDER_FEATURE_CAPABILITY_COUNT));
  ASSERT_TRUE(renderFeature.has_value());
  EXPECT_FALSE(*renderFeature);

  const auto scalingMethod = capabilities.Supports(VS_SCALINGMETHOD_MAX);
  ASSERT_TRUE(scalingMethod.has_value());
  EXPECT_FALSE(*scalingMethod);

  const auto deinterlaceMethod = capabilities.Supports(VS_INTERLACEMETHOD_MAX);
  ASSERT_TRUE(deinterlaceMethod.has_value());
  EXPECT_FALSE(*deinterlaceMethod);
}

TEST(TestVideoPresentationInfo, UnknownFactsSurviveValueCopying)
{
  VideoPresentationInfo original;
  original.source.scan.scan = VideoSourceScanType::UNKNOWN;
  original.source.temporal.mode = VideoSourceTemporalMode::UNKNOWN;
  original.rendererCapabilities.deinterlaceMethods.reset();
  original.source.displayGeometry.orientationDegrees = 0;

  const VideoPresentationInfo copy = original;

  EXPECT_EQ(copy.source.scan.scan, VideoSourceScanType::UNKNOWN);
  EXPECT_EQ(copy.source.temporal.mode, VideoSourceTemporalMode::UNKNOWN);
  EXPECT_FALSE(copy.rendererCapabilities.deinterlaceMethods.has_value());
  EXPECT_EQ(copy.source.displayGeometry.orientationDegrees, 0);
}

TEST(TestVideoPresentationInfo, SelectableStreamCountSurvivesValueCopying)
{
  VideoPresentationInfo original;
  original.selectableVideoStreamCount = 3;

  const VideoPresentationInfo copy = original;

  ASSERT_TRUE(copy.selectableVideoStreamCount.has_value());
  EXPECT_EQ(*copy.selectableVideoStreamCount, 3U);
}

TEST(TestVideoPresentationInfo, QualifiedSourceCompositionPreservesContents)
{
  VideoPictureIdentity identity{2, 7, 11};
  VideoSourceColorState color;
  color.classification = VideoSourceClassification::HLG;
  const auto scan = MakeVideoSourceScanStateFromFrame(true, true);
  const auto temporal = MakeVideoSourceTemporalState(30000, 1001, false, false, 1);
  const auto display = MakeVideoSourceDisplayGeometryState(1, 1, 1, 1, 16.0 / 9.0, false, 180);

  const auto original = MakeQualifiedVideoSource(identity, color, scan, temporal, display);
  const auto copy = original;

  EXPECT_EQ(copy.identity.epoch, original.identity.epoch);
  EXPECT_EQ(copy.identity.sequence, original.identity.sequence);
  EXPECT_EQ(copy.identity.timelineGeneration, original.identity.timelineGeneration);
  EXPECT_EQ(copy.color.classification, original.color.classification);
  EXPECT_EQ(copy.scan.scan, original.scan.scan);
  EXPECT_EQ(copy.scan.fieldOrder, original.scan.fieldOrder);
  EXPECT_EQ(copy.temporal.nominalRate.rate, original.temporal.nominalRate.rate);
  EXPECT_EQ(copy.temporal.frameRepeatPict, original.temporal.frameRepeatPict);
  EXPECT_EQ(copy.displayGeometry.orientationDegrees, original.displayGeometry.orientationDegrees);
}

TEST(TestVideoPresentationInfo, DolbyVisionSourceMetadataCopiesByValue)
{
  VideoPictureIdentity identity{2, 7, 11};
  VideoSourceColorState color;
  color.dolbyVisionSignal.status = DolbyVisionSignalStatus::COMPLETE;
  color.dolbyVisionSignal.signalEotf = 2084;
  color.dolbyVisionSignal.sourceDiagonal = 42;
  const auto source = MakeQualifiedVideoSource(
      identity, color, MakeVideoSourceScanStateFromFrame(false, false),
      MakeVideoSourceTemporalState(24, 1, false, false, 1),
      MakeVideoSourceDisplayGeometryState(1, 1, 1, 1, 16.0 / 9.0, false, 0));
  const auto copy = source;
  EXPECT_EQ(copy.color.dolbyVisionSignal.signalEotf, 2084);
  EXPECT_EQ(copy.color.dolbyVisionSignal.sourceDiagonal, 42);
}

namespace
{
KODI::APPLICATION::GlRetainedCompositionWitness MakeGlCompositionWitness()
{
  KODI::APPLICATION::GlRetainedCompositionWitness witness;
  witness.command = MakeObservationCommand();
  witness.frame = witness.command.authorization.identity;
  witness.handle = witness.command.authorization.handle;
  witness.rendererGeneration = 17;
  witness.semanticGeometry = {18};
  witness.surface = {19};
  witness.drawable.configuredExtent = {3840, 2160};
  witness.drawable.logicalSurfaceExtent = {3840, 2160};
  witness.drawable.drawableExtent = {3840, 2160};
  witness.drawable.generation = KODI::WINDOWING::PresentationGeneration{20};
  witness.drawable.drawableGeneration = KODI::WINDOWING::PresentationDrawableGeneration{21};
  witness.gui = GuiCompositeResourceIdentity{22};
  witness.guiWork = 23;
  witness.outputLifetime = 24;
  witness.outputBinding = 25;
  witness.imageDescription = 26;
  witness.encoding = OutputSurfaceEncoding::PQ;
  const auto use = PhysicalOutputTarget(19, 21, 30);
  witness.targetBinding = PresentationTargetRealizationBinding{
      use.targetGeneration, use.targetIdentity,
      {{KODI::RENDERING::GraphicsBackendType::OPENGL,
        KODI::RENDERING::GraphicsPhysicalDeviceIdentity{7}, 8}, 9}};
  return witness;
}
} // unnamed namespace

TEST(TestVideoPresentationInfo, GlCompositionRequiresFreshExactNativeSubmission)
{
  using namespace KODI::APPLICATION;
  const auto before = MakeGlCompositionWitness();
  ASSERT_TRUE(before.IsValid());
  auto after = before;
  EXPECT_FALSE(CanAdoptGlRetainedComposition(before, after));
  EXPECT_FALSE(CanReuseGlRetainedComposition(before, after));
  after.submission = 31;
  EXPECT_TRUE(CanAdoptGlRetainedComposition(before, after));
  EXPECT_TRUE(CanReuseGlRetainedComposition(after, after));
  EXPECT_FALSE(CanAdoptGlRetainedComposition(after, after));
  EXPECT_FALSE(CanReuseGlRetainedComposition(after, before));
  auto stale = after;
  --stale.submission;
  EXPECT_FALSE(CanAdoptGlRetainedComposition(after, stale));
  EXPECT_FALSE(CanReuseGlRetainedComposition(after, stale));
  GlRetainedCompositionWitness invalid;
  auto invalidAfter = invalid;
  invalidAfter.submission = 1;
  EXPECT_FALSE(CanAdoptGlRetainedComposition(invalid, invalidAfter));
}

TEST(TestVideoPresentationInfo, GlCompositionRejectsChangedFrameAndPhysicalLifetimes)
{
  using namespace KODI::APPLICATION;
  auto before = MakeGlCompositionWitness();
  before.submission = 31;
  const auto reject = [&](auto mutate)
  {
    auto next = before;
    mutate(next);
    EXPECT_FALSE(CanReuseGlRetainedComposition(before, next));
    ++next.submission;
    EXPECT_FALSE(CanAdoptGlRetainedComposition(before, next));
  };
  reject([](auto& w) { ++w.frame.sequence; ++w.command.authorization.identity.sequence; });
  reject([](auto& w) { ++w.frame.timelineGeneration; ++w.command.authorization.identity.timelineGeneration; });
  reject([](auto& w) { ++w.handle.generation; ++w.command.authorization.handle.generation; });
  reject([](auto& w) { ++w.rendererGeneration; });
  reject([](auto& w) { ++w.semanticGeometry.value; });
  reject([](auto& w) { ++w.surface.generation; });
  reject([](auto& w) { ++w.drawable.drawableGeneration->value; });
  reject([](auto& w) { w.drawable.drawableExtent = {1920, 1080}; });
  reject([](auto& w) { ++w.gui.generation; });
  reject([](auto& w) { ++w.guiWork; });
  reject([](auto& w) { ++w.outputLifetime; });
  reject([](auto& w) { ++w.outputBinding; });
  reject([](auto& w) { ++w.imageDescription; });
  reject([](auto& w) { w.encoding = OutputSurfaceEncoding::SDR; });
  reject([](auto& w) { ++w.command.mailboxGeneration; });
  reject([](auto& w) { ++w.command.qualificationGeneration; });
}

TEST(TestVideoPresentationInfo, GlCompositionReusesOnlyProcessedCacheLevelWork)
{
  using namespace KODI::APPLICATION;
  CApplicationWakeSignal work;
  work.Notify(ApplicationWakeReason::GUI_STATE);
  auto submitted = MakeGlCompositionWitness();
  submitted.submission = 31;
  submitted.guiWork = work.SnapshotGuiWork();
  submitted.guiWorkExceptPlayerCacheLevel = work.SnapshotGuiWorkExceptPlayerCacheLevel();

  work.Notify(ApplicationWakeReason::PLAYER_CACHE_LEVEL);
  auto current = submitted;
  current.guiWork = work.SnapshotGuiWork();
  current.guiWorkExceptPlayerCacheLevel = work.SnapshotGuiWorkExceptPlayerCacheLevel();
  ASSERT_GT(current.guiWork, submitted.guiWork);
  EXPECT_FALSE(CanReuseGlRetainedComposition(submitted, current));
  EXPECT_TRUE(CanReuseGlRetainedComposition(submitted, current, true));
  EXPECT_FALSE(CanReuseGlRetainedComposition(current, submitted, true));
  auto missing = current;
  missing.guiWorkExceptPlayerCacheLevel.reset();
  EXPECT_FALSE(CanReuseGlRetainedComposition(submitted, missing, true));
  auto foreign = current;
  ++foreign.gui.generation;
  EXPECT_FALSE(CanReuseGlRetainedComposition(submitted, foreign, true));
  auto fresh = current;
  ++fresh.submission;
  EXPECT_FALSE(CanAdoptGlRetainedComposition(submitted, fresh));
  EXPECT_FALSE(CanReuseGlRetainedComposition(submitted, fresh, true));

  // Any non-cache GUI obligation must still revoke the witness, even if a
  // subsequent cache notification is the most recent global generation.
  for (const auto reason : {ApplicationWakeReason::GUI_STATE, ApplicationWakeReason::APP_INPUT,
                           ApplicationWakeReason::MESSAGE, ApplicationWakeReason::UNSPECIFIED})
  {
    work.Notify(reason);
    work.Notify(ApplicationWakeReason::PLAYER_CACHE_LEVEL);
    current.guiWork = work.SnapshotGuiWork();
    current.guiWorkExceptPlayerCacheLevel = work.SnapshotGuiWorkExceptPlayerCacheLevel();
    EXPECT_FALSE(CanReuseGlRetainedComposition(submitted, current, true));
  }
}

TEST(TestVideoPresentationInfo, GlRetainedCompositionKeepsCompatibilityRefreshServicing)
{
  using namespace KODI::APPLICATION;
  const auto high = GlCompatibilityRefreshInterval(144.0f);
  const auto low = GlCompatibilityRefreshInterval(24.0f);
  ASSERT_TRUE(high);
  ASSERT_TRUE(low);
  EXPECT_NEAR((std::chrono::duration<double, std::milli>(*high).count()), 1000.0 / 144.0, 0.001);
  EXPECT_NEAR((std::chrono::duration<double, std::milli>(*low).count()), 1000.0 / 24.0, 0.001);
  EXPECT_FALSE(GlCompatibilityRefreshInterval(0.0f));
  EXPECT_FALSE(GlCompatibilityRefreshInterval(-1.0f));
}

TEST(TestVideoPresentationInfo, GlCompatibilityWaitUsesExactSelectionAndServiceBound)
{
  using namespace KODI::APPLICATION;
  using namespace std::chrono_literals;
  const auto now = std::chrono::steady_clock::time_point{} + 1s;
  EXPECT_EQ(GlCompatibilityOwnerDeadline(now, 144.0f, now + 12ms), now + 12ms);
  EXPECT_EQ(GlCompatibilityOwnerDeadline(now, 144.0f, now + 40ms), now + 15ms);
  EXPECT_EQ(GlCompatibilityOwnerDeadline(now, 144.0f, now + 2ms), now + 2ms);
  EXPECT_EQ(GlCompatibilityOwnerDeadline(now, 144.0f, now - 1ms), now - 1ms);
  EXPECT_EQ(GlCompatibilityOwnerDeadline(now, 144.0f, std::nullopt),
            now + *GlCompatibilityRefreshInterval(144.0f));
  EXPECT_EQ(GlCompatibilityOwnerDeadline(now, 24.0f, now + 80ms),
            now + *GlCompatibilityRefreshInterval(24.0f));
  EXPECT_FALSE(GlCompatibilityOwnerDeadline(now, 0.0f, now + 10ms));

  auto submitted = MakeGlCompositionWitness();
  submitted.submission = 10;
  auto current = submitted;
  current.compatibilitySelectionDeadline = now + 12ms;
  EXPECT_TRUE(CanReuseGlRetainedComposition(submitted, current));
}

TEST(TestVideoPresentationInfo, GlCompositionAdoptsLaterPictureUnderUnchangedOutput)
{
  using namespace KODI::APPLICATION;
  auto before = MakeGlCompositionWitness();
  ++before.frame.sequence;
  ++before.handle.generation;
  ASSERT_TRUE(before.IsValid());
  auto after = before;
  after.submission = 31;
  EXPECT_TRUE(CanAdoptGlRetainedComposition(before, after));
  EXPECT_TRUE(CanReuseGlRetainedComposition(after, after));
  auto next = after;
  ++next.frame.sequence;
  ++next.handle.generation;
  EXPECT_TRUE(next.IsValid());
  EXPECT_FALSE(CanReuseGlRetainedComposition(after, next));
  EXPECT_FALSE(CanAdoptGlRetainedComposition(after, next));
  auto wrongTimeline = after;
  ++wrongTimeline.frame.timelineGeneration;
  EXPECT_FALSE(wrongTimeline.IsValid());
  auto wrongEpoch = after;
  ++wrongEpoch.frame.epoch;
  EXPECT_FALSE(wrongEpoch.IsValid());
  auto futureCommand = after;
  futureCommand.command.authorization.identity.sequence = after.frame.sequence + 1;
  EXPECT_FALSE(futureCommand.IsValid());
}

TEST(TestVideoPresentationInfo, StableOutputObservationKeepsPictureAndReceiptIndependent)
{
  const auto command = MakeObservationCommand();
  VideoPresentationInfo info;
  info.valid = true;
  info.current = true;
  info.identity = {3, 5, 5};
  info.handle = {2, 10};
  info.colorPolicy.disposition = PolicyDisposition::SUPPORTED;
  info.colorPolicy.desiredOutput = command.policy.desiredOutput;
  info.colorPolicy.rendererGeneration = command.policy.rendererGeneration;
  info.colorPolicy.displayGeneration = command.policy.displayGeneration;
  info.colorPolicy.settingsGeneration = command.policy.settingsGeneration;
  info.colorPolicy.execution = command.policy.execution;
  info.colorPolicy.safeFallbackExecution = command.policy.safeFallbackExecution;
  info.colorPolicy.outputEnvironment = command.policy.outputEnvironment;
  constexpr uint64_t generation = 17;
  QualifiedNativePresentationSubmissionObservation receipt;
  receipt.publicationGeneration = 31;
  receipt.identity = info.identity;
  receipt.handle = info.handle;
  receipt.rendererExecutionGeneration = generation;
  receipt.outputCommand = command;

  const auto observation = ObserveStablePresentationOutput(info, generation, command, receipt);
  ASSERT_TRUE(observation);
  ASSERT_TRUE(observation->nativeSubmission);
  EXPECT_EQ(observation->nativeSubmission->identity, info.identity);
  EXPECT_EQ(observation->command.authorization.identity, command.authorization.identity);
  EXPECT_FALSE(info.qualifiedOutput);
  EXPECT_FALSE(info.presentedOutput);

  const auto before = ObserveStablePresentationOutput(info, generation, command, std::nullopt);
  ASSERT_TRUE(before);
  EXPECT_FALSE(before->nativeSubmission);
  const auto noReceipt = [&](auto mutate)
  {
    auto stale = receipt;
    mutate(stale);
    const auto result = ObserveStablePresentationOutput(info, generation, command, stale);
    ASSERT_TRUE(result);
    EXPECT_FALSE(result->nativeSubmission);
  };
  noReceipt([](auto& r) { --r.identity.sequence; });
  noReceipt([](auto& r) { ++r.handle.generation; });
  noReceipt([](auto& r) { ++r.rendererExecutionGeneration; });
  noReceipt([](auto& r) { ++r.outputCommand.mailboxGeneration; });
  noReceipt([](auto& r) { ++r.outputCommand.qualificationGeneration; });
  noReceipt([](auto& r) { r.publicationGeneration = 0; });

  const auto reject = [&](auto mutate)
  {
    auto changed = info;
    mutate(changed);
    EXPECT_FALSE(ObserveStablePresentationOutput(changed, generation, command, receipt));
  };
  reject([](auto& i) { ++i.identity.epoch; });
  reject([](auto& i) { ++i.identity.timelineGeneration; });
  reject([](auto& i) { i.identity.sequence = 1; });
  reject([](auto& i) { i.current = false; });
  reject([](auto& i) { ++i.colorPolicy.rendererGeneration; });
  reject([](auto& i) { ++i.colorPolicy.displayGeneration; });
  reject([](auto& i) { ++i.colorPolicy.settingsGeneration; });
  reject([](auto& i) { i.colorPolicy.desiredOutput.renderTarget.peakLuminanceNits = 400.0F; });
  reject([](auto& i) { i.colorPolicy.disposition = PolicyDisposition::INVALID_INPUT; });
  EXPECT_FALSE(ObserveStablePresentationOutput(info, 0, command, receipt));
}

TEST(TestVideoPresentationInfo, StableOutputAdmitsLaterTargetUseUnderUnchangedCommand)
{
  const auto command = MakeObservationCommand();
  ASSERT_FALSE(command.authorization.targetUse);
  VideoPresentationInfo info;
  info.valid = true;
  info.current = true;
  info.identity = {3, 5, 5};
  info.handle = {2, 10};
  info.colorPolicy.disposition = PolicyDisposition::SUPPORTED;
  info.colorPolicy.desiredOutput = command.policy.desiredOutput;
  info.colorPolicy.rendererGeneration = command.policy.rendererGeneration;
  info.colorPolicy.displayGeneration = command.policy.displayGeneration;
  info.colorPolicy.settingsGeneration = command.policy.settingsGeneration;
  info.colorPolicy.execution = command.policy.execution;
  info.colorPolicy.safeFallbackExecution = command.policy.safeFallbackExecution;
  info.colorPolicy.outputEnvironment = command.policy.outputEnvironment;
  constexpr uint64_t generation = 17;
  info.targetUse = PhysicalOutputTarget(19, 21, 30);
  ASSERT_TRUE(info.targetUse->IsValid());
  const PresentationTargetRealizationBinding binding{
      info.targetUse->targetGeneration, info.targetUse->targetIdentity,
      {{KODI::RENDERING::GraphicsBackendType::OPENGL,
        KODI::RENDERING::GraphicsPhysicalDeviceIdentity{7}, 8}, 9}};
  ASSERT_TRUE(binding.IsStructurallyValid());
  info.presentationTarget.emplace();
  info.presentationTarget->active = PresentationTargetInstance{
      binding.targetIdentity, binding.targetGeneration, PresentationTargetLifecycle::ACTIVE,
      PresentationTargetUseAdmission::OPEN};
  info.targetRealization.emplace();
  info.targetRealization->participation = PresentationTargetRealizationParticipation::PARTICIPATING;
  info.targetRealization->current = true;
  info.targetRealization->rendererExecutionGeneration = generation;
  info.targetRealization->realizationIdentity = binding.realizationIdentity;
  info.targetRealization->realization = PresentationTargetRealizationObservation{
      binding, PresentationTargetRealizationLifecycle::READY, true};
  QualifiedNativePresentationSubmissionObservation receipt;
  receipt.publicationGeneration = 31;
  receipt.identity = info.identity;
  receipt.handle = info.handle;
  receipt.rendererExecutionGeneration = generation;
  receipt.outputCommand = command;
  const auto observation = ObserveStablePresentationOutput(info, generation, command, receipt);
  ASSERT_TRUE(observation);
  ASSERT_TRUE(observation->nativeSubmission);
  EXPECT_EQ(observation->nativeSubmission->identity, info.identity);
  EXPECT_FALSE(observation->command.authorization.targetUse);
  ASSERT_TRUE(observation->targetBinding);
  EXPECT_EQ(*observation->targetBinding, binding);

  // Exercise the exact explicit snapshots supplied by RenderManager, not just
  // the optional reporting fields on VideoPresentationInfo.
  const auto target = *info.presentationTarget;
  const auto participant = *info.targetRealization;
  info.presentationTarget.reset();
  info.targetRealization.reset();
  const auto before = ObserveStablePresentationOutput(info, generation, command, std::nullopt,
                                                       &target, &participant);
  ASSERT_TRUE(before);
  ASSERT_TRUE(before->targetBinding);
  EXPECT_FALSE(before->nativeSubmission);
  const auto after = ObserveStablePresentationOutput(info, generation, command, receipt,
                                                      &target, &participant);
  ASSERT_TRUE(after);
  ASSERT_TRUE(after->nativeSubmission);
  ASSERT_TRUE(after->targetBinding);
  auto witnessBefore = MakeGlCompositionWitness();
  witnessBefore.frame = info.identity;
  witnessBefore.handle = info.handle;
  witnessBefore.command = before->command;
  witnessBefore.targetBinding = before->targetBinding;
  auto witnessAfter = witnessBefore;
  witnessAfter.command = after->command;
  witnessAfter.targetBinding = after->targetBinding;
  witnessAfter.submission = after->nativeSubmission->publicationGeneration;
  ASSERT_TRUE(witnessBefore.IsValid());
  EXPECT_TRUE(KODI::APPLICATION::CanAdoptGlRetainedComposition(witnessBefore, witnessAfter));
  EXPECT_TRUE(KODI::APPLICATION::CanReuseGlRetainedComposition(witnessAfter, witnessAfter));
  auto replaced = witnessAfter;
  ++replaced.targetBinding->realizationIdentity.targetGeneration;
  EXPECT_FALSE(KODI::APPLICATION::CanReuseGlRetainedComposition(witnessAfter, replaced));
  replaced = witnessAfter;
  ++replaced.targetBinding->targetGeneration.value;
  EXPECT_FALSE(KODI::APPLICATION::CanReuseGlRetainedComposition(witnessAfter, replaced));
  replaced = witnessAfter;
  replaced.targetBinding.reset();
  EXPECT_FALSE(replaced.IsValid());

  EXPECT_FALSE(ObserveStablePresentationOutput(info, generation, command, receipt));
  auto closed = target;
  closed.active->useAdmission = PresentationTargetUseAdmission::CLOSED;
  EXPECT_FALSE(ObserveStablePresentationOutput(info, generation, command, receipt, &closed,
                                               &participant));
  auto changedTarget = target;
  ++changedTarget.active->generation.value;
  EXPECT_FALSE(ObserveStablePresentationOutput(info, generation, command, receipt, &changedTarget,
                                               &participant));
  const auto rejectParticipant = [&](auto mutate)
  {
    auto changed = participant;
    mutate(changed);
    EXPECT_FALSE(ObserveStablePresentationOutput(info, generation, command, receipt, &target,
                                                 &changed));
  };
  rejectParticipant([](auto& p) { ++p.rendererExecutionGeneration; });
  rejectParticipant([](auto& p) { p.current = false; });
  rejectParticipant([](auto& p) { p.realization->current = false; });
  rejectParticipant([](auto& p) { p.realization->lifecycle = PresentationTargetRealizationLifecycle::RETIRING; });
  rejectParticipant([](auto& p) { ++p.realizationIdentity->targetGeneration; });
  rejectParticipant([](auto& p) { p.realizationIdentity.reset(); });
  auto wrongCommand = command;
  wrongCommand.authorization.targetUse = PhysicalOutputTarget(19, 21, 31);
  EXPECT_FALSE(ObserveStablePresentationOutput(info, generation, wrongCommand, receipt, &target,
                                               &participant));
  auto stale = receipt;
  --stale.identity.sequence;
  const auto staleObservation = ObserveStablePresentationOutput(info, generation, command, stale,
                                                                &target, &participant);
  ASSERT_TRUE(staleObservation);
  EXPECT_FALSE(staleObservation->nativeSubmission);
}

TEST(TestVideoPresentationInfo, NativeStorageRequiresExactActivePhysicalTarget)
{
  MediaInfoSdrFixture sdr;
  VideoNativeOutputStorageObservation native{sdr.active, 42, VideoNativeOutputStorage::BGRA8_UNORM};
  EXPECT_EQ(ExactNativeOutputStorageForMediaInfo(sdr.physical, native),
            std::optional{VideoNativeOutputStorage::BGRA8_UNORM});
  native.target = PhysicalSdrTarget(601, 701, 906);
  EXPECT_FALSE(ExactNativeOutputStorageForMediaInfo(sdr.physical, native));
  native.target = sdr.active;
  native.swapchainGeneration = 0;
  EXPECT_FALSE(ExactNativeOutputStorageForMediaInfo(sdr.physical, native));
  native.swapchainGeneration = 42;
  ++sdr.physical.bindingGeneration;
  EXPECT_FALSE(ExactNativeOutputStorageForMediaInfo(sdr.physical, native));
  --sdr.physical.bindingGeneration;
  sdr.physical.sdrPhysicalCompletion.reset();
  EXPECT_FALSE(ExactNativeOutputStorageForMediaInfo(sdr.physical, native));

  MediaInfoPhysicalFixture pq;
  native = {pq.active, 43, VideoNativeOutputStorage::A2B10G10R10_UNORM};
  EXPECT_EQ(ExactNativeOutputStorageForMediaInfo(pq.physical, native),
            std::optional{VideoNativeOutputStorage::A2B10G10R10_UNORM});
  native.target = PhysicalOutputTarget(1, 3, 5);
  EXPECT_FALSE(ExactNativeOutputStorageForMediaInfo(pq.physical, native));
  native.target = pq.active;
  pq.physical.status = VideoRealizedOutputStatus::UNCORRELATED;
  EXPECT_FALSE(ExactNativeOutputStorageForMediaInfo(pq.physical, native));
}

TEST(TestVideoPresentationInfo, NativePqReportRequiresCommittedExactPhysicalAuthority)
{
  MediaInfoPhysicalFixture fixture;
  const VideoNativeOutputStorageObservation storage{
      fixture.active, 43, VideoNativeOutputStorage::A2B10G10R10_UNORM};
  ActiveOutputRecord active;
  active.ownerIdentity = {9};
  active.outputGeneration = 5;
  active.authorization = fixture.command;
  active.targetUse = fixture.active;
  active.contracts.surface.encoding = OutputSurfaceEncoding::PQ;
  active.contracts.surface.channelDepth = 10;
  active.contracts.participants = OutputParticipantComposition::VIDEO_GUI;
  active.contracts.videoRenderTargetRequired = true;
  EXPECT_FALSE(ObserveNativePqOutputForMediaInfo(active, storage, 0));
  const auto observation = ObserveNativePqOutputForMediaInfo(active, storage, 7);
  ASSERT_TRUE(observation);
  ASSERT_TRUE(observation->nativePqProof);
  EXPECT_EQ(observation->outputLifetimeGeneration, 0U);
  EXPECT_EQ(observation->bindingGeneration, 0U);
  EXPECT_EQ(observation->imageDescriptionGeneration, 0U);
  fixture.physical = *observation;
  EXPECT_TRUE(fixture.Accepts());
  EXPECT_EQ(ExactNativeOutputStorageForMediaInfo(fixture.physical, storage),
            std::optional{VideoNativeOutputStorage::A2B10G10R10_UNORM});
  auto wrongStorage = storage;
  ++wrongStorage.swapchainGeneration;
  EXPECT_FALSE(ExactNativeOutputStorageForMediaInfo(fixture.physical, wrongStorage));
  wrongStorage = storage;
  wrongStorage.storage = VideoNativeOutputStorage::RGBA16_FLOAT;
  // FP16 is native PQ storage only for an active native linear (16-bit) PQ surface.
  EXPECT_FALSE(ObserveNativePqOutputForMediaInfo(active, wrongStorage, 7));
  {
    auto linear = active;
    linear.contracts.surface.channelDepth = 16;
    const auto linearObservation = ObserveNativePqOutputForMediaInfo(linear, wrongStorage, 7);
    ASSERT_TRUE(linearObservation);
    ASSERT_TRUE(linearObservation->nativePqProof);
    EXPECT_EQ(linearObservation->nativePqProof->storage.storage,
              VideoNativeOutputStorage::RGBA16_FLOAT);
    EXPECT_FALSE(ObserveNativePqOutputForMediaInfo(linear, storage, 7))
        << "packed storage cannot prove a linear active surface";
  }
  auto unspecifiedDepth = active;
  unspecifiedDepth.contracts.surface.channelDepth = 0;
  EXPECT_FALSE(ObserveNativePqOutputForMediaInfo(unspecifiedDepth, storage, 7));
  active.targetUse = PhysicalOutputTarget(1, 3, 5);
  EXPECT_FALSE(ObserveNativePqOutputForMediaInfo(active, storage, 7));
  active.targetUse = fixture.active;
  active.physicalAvailability = ActiveOutputRecord::PhysicalAvailability::PREVIOUS_SURFACE_DESTROYED;
  EXPECT_FALSE(ObserveNativePqOutputForMediaInfo(active, storage, 7));
  ++fixture.picture.timelineGeneration;
  EXPECT_FALSE(fixture.Accepts());
  --fixture.picture.timelineGeneration;
  fixture.physical.nativePqProof->descriptionResourceGeneration = 0;
  EXPECT_FALSE(fixture.Accepts());
}

TEST(TestVideoPresentationInfo, NativePqReportFollowsOnlyExactSameLifetimeRebind)
{
  // F14: a new playback epoch/timeline presented into the unchanged native lifetime is a
  // same-contract REBOUND_ACTIVE (no new physical activation, no target use on the request).
  MediaInfoPhysicalFixture fixture;
  const VideoNativeOutputStorageObservation storage{
      fixture.active, 43, VideoNativeOutputStorage::RGBA16_FLOAT};
  ActiveOutputRecord active;
  active.ownerIdentity = {9};
  active.outputGeneration = 5;
  active.authorization = fixture.command;
  active.targetUse = fixture.active;
  active.contracts.surface.encoding = OutputSurfaceEncoding::PQ;
  active.contracts.surface.channelDepth = 16;
  active.contracts.participants = OutputParticipantComposition::VIDEO_GUI;
  active.contracts.videoRenderTargetRequired = true;
  const auto observation = ObserveNativePqOutputForMediaInfo(active, storage, 7);
  ASSERT_TRUE(observation);

  const VideoPictureIdentity next{3, 40, 4};
  const OutputPresentationAuthorization rebound{
      OutputAuthorizationOwner::PRESENTATION, {3, 1, 4}, {1, 8}, 11, 13, 17, std::nullopt};
  active.authorization = rebound; // the coordinator retains active.targetUse
  const auto accepts = [&](const ActiveOutputRecord& record,
                           const OutputPresentationAuthorization& command,
                           const PresentationTargetUseCorrelation& target,
                           const VideoPictureIdentity& picture,
                           const VideoRealizedOutputObservation& physical) {
    return IsReboundNativePqOutputForMediaInfo(physical, record, command, target, picture, 11, 13,
                                               17);
  };
  // The activation-time observation alone cannot describe the new playback...
  EXPECT_FALSE(IsActivePhysicalOutputEncodingForMediaInfo(*observation, rebound, fixture.active,
                                                          next, 11, 13, 17));
  // ...the exact coordinator record that owns the same proven lifetime can.
  EXPECT_TRUE(accepts(active, rebound, fixture.active, next, *observation));
  {
    auto named = active; // a rebind that names this target is equally exact
    named.authorization.targetUse = fixture.active;
    EXPECT_TRUE(accepts(named, rebound, fixture.active, next, *observation));
    named.authorization.targetUse = PhysicalOutputTarget(1, 3, 5);
    EXPECT_FALSE(accepts(named, rebound, fixture.active, next, *observation));
  }
  {
    auto other = active;
    other.ownerIdentity = {10};
    EXPECT_FALSE(accepts(other, rebound, fixture.active, next, *observation));
    other = active;
    ++other.outputGeneration;
    EXPECT_FALSE(accepts(other, rebound, fixture.active, next, *observation));
    other = active;
    other.targetUse = PhysicalOutputTarget(1, 3, 5);
    EXPECT_FALSE(accepts(other, rebound, fixture.active, next, *observation));
    other = active;
    other.targetUse.reset();
    EXPECT_FALSE(accepts(other, rebound, fixture.active, next, *observation));
    other = active;
    other.contracts.surface.channelDepth = 10; // the FP16 proof is not a packed lifetime
    EXPECT_FALSE(accepts(other, rebound, fixture.active, next, *observation));
    other = active;
    other.physicalAvailability =
        ActiveOutputRecord::PhysicalAvailability::PREVIOUS_SURFACE_DESTROYED;
    EXPECT_FALSE(accepts(other, rebound, fixture.active, next, *observation));
  }
  {
    auto command = rebound; // the stable command must be exactly what the coordinator rebound to
    ++command.identity.sequence;
    EXPECT_FALSE(accepts(active, command, fixture.active, next, *observation));
    command = rebound;
    command.targetUse = PhysicalOutputTarget(1, 3, 5);
    EXPECT_FALSE(accepts(active, command, fixture.active, next, *observation));
    command = rebound;
    command.targetUse = fixture.active;
    EXPECT_TRUE(accepts(active, command, fixture.active, next, *observation));
  }
  // No other target, picture, playback or policy generation inherits the report.
  EXPECT_FALSE(accepts(active, rebound, PhysicalOutputTarget(1, 3, 5), next, *observation));
  EXPECT_FALSE(accepts(active, rebound, fixture.active, fixture.picture, *observation));
  EXPECT_FALSE(accepts(active, rebound, fixture.active, VideoPictureIdentity{3, 40, 5},
                       *observation));
  EXPECT_FALSE(accepts(active, rebound, fixture.active, VideoPictureIdentity{3, 0, 4},
                       *observation));
  EXPECT_FALSE(IsReboundNativePqOutputForMediaInfo(*observation, active, rebound, fixture.active,
                                                   next, 12, 13, 17));
  EXPECT_FALSE(IsReboundNativePqOutputForMediaInfo(*observation, active, rebound, fixture.active,
                                                   next, 11, 14, 17));
  EXPECT_FALSE(IsReboundNativePqOutputForMediaInfo(*observation, active, rebound, fixture.active,
                                                   next, 11, 13, 18));
  // Only a native proof is re-correlated; a lifetime-only observation is not.
  auto lifetimeOnly = *observation;
  lifetimeOnly.nativePqProof.reset();
  EXPECT_FALSE(accepts(active, rebound, fixture.active, next, lifetimeOnly));
  auto uncorrelated = *observation;
  uncorrelated.status = VideoRealizedOutputStatus::UNCORRELATED;
  EXPECT_FALSE(accepts(active, rebound, fixture.active, next, uncorrelated));
}
