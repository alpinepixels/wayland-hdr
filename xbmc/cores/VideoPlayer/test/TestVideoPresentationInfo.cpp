/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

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
