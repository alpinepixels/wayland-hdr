/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/VideoOutputPreparationProducer.h"
#include "cores/VideoPlayer/VideoOutputAuthority.h"
#include "cores/VideoPlayer/VideoRenderers/BaseRenderer.h"
#include "windowing/WinSystem.h"

#include <limits>
#include <functional>
#include <type_traits>
#include <utility>

#include "cores/VideoPlayer/VideoOutputPreparationCollector.h"

#include <algorithm>
#include <array>
#include <limits>

#include <gtest/gtest.h>

namespace KODI::VIDEO
{
namespace
{
OutputPresentationAuthorization Authorization(uint64_t sequence = 2, uint64_t handleGeneration = 3)
{
  return {OutputAuthorizationOwner::PRESENTATION, {1, sequence, 4}, {5, handleGeneration}, 6, 7,
          8, std::nullopt};
}

TEST(VideoOutputPreparationDomainContract, MapsQualifiedPqAndNativeSdrVideoGuiDomains)
{
  const auto pq = ExpectedVideoGuiDomainContract(OutputEncoding::PQ_BT2020,
                                                 VideoOutputMode::HDR_PQ);
  ASSERT_TRUE(pq);
  EXPECT_EQ(pq->surfaceEncoding, OutputSurfaceEncoding::PQ);
  EXPECT_EQ(pq->surfaceChannelDepth, 10);
  EXPECT_EQ(pq->metadataKind, OutputMetadataPreparationKind::PREPARED_RESOURCE);
  EXPECT_EQ(pq->primaries, OutputColorPrimaries::BT2020);
  EXPECT_EQ(pq->transfer, OutputColorTransfer::PQ);
  EXPECT_EQ(pq->targetEncoding, OutputEncoding::PQ_BT2020);
  EXPECT_EQ(pq->guiEncoding, GuiCompositeEncoding::SDR_IN_PQ);
  EXPECT_TRUE(pq->imageDescriptionResourceRequired);

  const auto sdr = ExpectedVideoGuiDomainContract(OutputEncoding::SDR_BT709,
                                                 VideoOutputMode::SDR);
  ASSERT_TRUE(sdr);
  EXPECT_EQ(sdr->surfaceEncoding, OutputSurfaceEncoding::SDR);
  EXPECT_EQ(sdr->surfaceChannelDepth, 8);
  EXPECT_EQ(sdr->metadataKind, OutputMetadataPreparationKind::NATIVE_SDR);
  EXPECT_EQ(sdr->primaries, OutputColorPrimaries::BT709);
  EXPECT_EQ(sdr->transfer, OutputColorTransfer::SDR);
  EXPECT_EQ(sdr->targetEncoding, OutputEncoding::SDR_BT709);
  EXPECT_EQ(sdr->guiEncoding, GuiCompositeEncoding::SDR_DIRECT);
  EXPECT_FALSE(sdr->imageDescriptionResourceRequired);
}

TEST(VideoOutputPreparationDomainContract, GamescopeWsiHdr10IsAnExplicitPqOnlyRoute)
{
  const auto original = ExpectedVideoGuiDomainContract(OutputEncoding::PQ_BT2020,
                                                        VideoOutputMode::HDR_PQ);
  const auto gamescope = ExpectedVideoGuiDomainContract(OutputEncoding::PQ_BT2020,
                                                         VideoOutputMode::HDR_PQ, true);
  ASSERT_TRUE(original);
  ASSERT_TRUE(gamescope);
  EXPECT_EQ(original->metadataKind, OutputMetadataPreparationKind::PREPARED_RESOURCE);
  EXPECT_TRUE(original->imageDescriptionResourceRequired);
  EXPECT_EQ(gamescope->metadataKind, OutputMetadataPreparationKind::GAMESCOPE_WSI_HDR10);
  EXPECT_FALSE(gamescope->imageDescriptionResourceRequired);
  EXPECT_EQ(gamescope->surfaceEncoding, OutputSurfaceEncoding::PQ);
  EXPECT_EQ(gamescope->surfaceChannelDepth, 10);
  EXPECT_EQ(gamescope->primaries, OutputColorPrimaries::BT2020);
  EXPECT_EQ(gamescope->transfer, OutputColorTransfer::PQ);
  EXPECT_FALSE(ExpectedVideoGuiDomainContract(OutputEncoding::SDR_BT709,
                                               VideoOutputMode::SDR, true));
  EXPECT_FALSE(ExpectedVideoGuiDomainContract(OutputEncoding::HLG_BT2020,
                                               VideoOutputMode::HDR_HLG, true));
}

TEST(VideoOutputPreparationDomainContract, RejectsUnsupportedOrMismatchedDomains)
{
  EXPECT_FALSE(ExpectedVideoGuiDomainContract(OutputEncoding::HLG_BT2020,
                                             VideoOutputMode::HDR_HLG));
  EXPECT_FALSE(ExpectedVideoGuiDomainContract(OutputEncoding::NATIVE_DOLBY_VISION,
                                             VideoOutputMode::NATIVE_DOLBY_VISION));
  EXPECT_FALSE(ExpectedVideoGuiDomainContract(OutputEncoding::SDR_BT709,
                                             VideoOutputMode::HDR_PQ));
  EXPECT_FALSE(ExpectedVideoGuiDomainContract(OutputEncoding::PQ_BT2020,
                                             VideoOutputMode::SDR));
}

TEST(VideoOutputPreparationDomainContract, SeparatesUnavailableTargetFactsFromDomainMismatch)
{
  EXPECT_EQ(ClassifyVideoGuiTargetFactsDomain(OutputPreparationAvailability::INCOMPLETE,
                                              OutputEncoding::INVALID,
                                              OutputEncoding::SDR_BT709),
            VideoGuiTargetFactsDomainResult::TARGET_FACTS_UNAVAILABLE);
  EXPECT_EQ(ClassifyVideoGuiTargetFactsDomain(OutputPreparationAvailability::UNSUPPORTED,
                                              OutputEncoding::INVALID,
                                              OutputEncoding::SDR_BT709),
            VideoGuiTargetFactsDomainResult::TARGET_FACTS_UNAVAILABLE);
  EXPECT_EQ(ClassifyVideoGuiTargetFactsDomain(OutputPreparationAvailability::AVAILABLE,
                                              OutputEncoding::PQ_BT2020,
                                              OutputEncoding::SDR_BT709),
            VideoGuiTargetFactsDomainResult::TARGET_DOMAIN_MISMATCH);
  EXPECT_EQ(ClassifyVideoGuiTargetFactsDomain(OutputPreparationAvailability::AVAILABLE,
                                              OutputEncoding::INVALID,
                                              OutputEncoding::SDR_BT709),
            VideoGuiTargetFactsDomainResult::TARGET_DOMAIN_MISMATCH);
  EXPECT_EQ(ClassifyVideoGuiTargetFactsDomain(OutputPreparationAvailability::AVAILABLE,
                                              OutputEncoding::SDR_BT709,
                                              OutputEncoding::SDR_BT709),
            VideoGuiTargetFactsDomainResult::MATCH);
}

TEST(VideoOutputPreparationDomainContract, ClassifiesExactTargetNominationAndSameDomainReuse)
{
  const auto pq = ExpectedVideoGuiDomainContract(OutputEncoding::PQ_BT2020,
                                                 VideoOutputMode::HDR_PQ);
  const auto sdr = ExpectedVideoGuiDomainContract(OutputEncoding::SDR_BT709,
                                                  VideoOutputMode::SDR);
  ASSERT_TRUE(pq);
  ASSERT_TRUE(sdr);
  using KODI::WINDOWING::RuntimeOutputDomain;
  using KODI::WINDOWING::RuntimeOutputParticipants;
  const KODI::WINDOWING::RuntimeOutputRequest nativeSdr{
      14, RuntimeOutputDomain::SDR, RuntimeOutputParticipants::VIDEO_GUI};
  const KODI::WINDOWING::RuntimeOutputRequest hdr{
      15, RuntimeOutputDomain::HDR, RuntimeOutputParticipants::VIDEO_GUI};
  const KODI::WINDOWING::RuntimeOutputRequest guiOnlySdr{
      16, RuntimeOutputDomain::SDR, RuntimeOutputParticipants::GUI_ONLY};

  EXPECT_EQ(ClassifyVideoGuiTargetNomination(*sdr, nativeSdr, OutputSurfaceEncoding::PQ,
                                             OutputColorPrimaries::BT2020, true),
            VideoGuiTargetNomination::NOMINATE_SUCCESSOR);
  EXPECT_EQ(ClassifyVideoGuiTargetNomination(*sdr, nativeSdr, OutputSurfaceEncoding::SDR,
                                             OutputColorPrimaries::BT709, true),
            VideoGuiTargetNomination::REUSE_ACTIVE_DOMAIN);
  EXPECT_EQ(ClassifyVideoGuiTargetNomination(*sdr, hdr, OutputSurfaceEncoding::PQ,
                                             OutputColorPrimaries::BT2020, true),
            VideoGuiTargetNomination::REJECT);
  EXPECT_EQ(ClassifyVideoGuiTargetNomination(*sdr, guiOnlySdr, OutputSurfaceEncoding::PQ,
                                             OutputColorPrimaries::BT2020, true),
            VideoGuiTargetNomination::REJECT);
  EXPECT_EQ(ClassifyVideoGuiTargetNomination(*sdr, nativeSdr, OutputSurfaceEncoding::HLG,
                                             OutputColorPrimaries::BT2020, true),
            VideoGuiTargetNomination::REJECT);

  // A same-domain SDR runtime realized for an older output environment (for example before a
  // display mode change) is replaced through the successor route instead of being reused.
  EXPECT_EQ(ClassifyVideoGuiTargetNomination(*sdr, nativeSdr, OutputSurfaceEncoding::SDR,
                                             OutputColorPrimaries::BT709, false),
            VideoGuiTargetNomination::NOMINATE_SUCCESSOR);
  EXPECT_EQ(ClassifyVideoGuiTargetNomination(*sdr, nativeSdr, OutputSurfaceEncoding::PQ,
                                             OutputColorPrimaries::BT2020, false),
            VideoGuiTargetNomination::NOMINATE_SUCCESSOR);
  EXPECT_EQ(ClassifyVideoGuiTargetNomination(*sdr, guiOnlySdr, OutputSurfaceEncoding::SDR,
                                             OutputColorPrimaries::BT709, false),
            VideoGuiTargetNomination::REJECT);
  EXPECT_EQ(ClassifyVideoGuiTargetNomination(*pq, hdr, OutputSurfaceEncoding::SDR,
                                             OutputColorPrimaries::BT709, false),
            VideoGuiTargetNomination::NOMINATE_SUCCESSOR);

  // Existing HDR/PQ preparation behavior remains a successor route from either qualified SDR
  // or PQ physical output; only the native-SDR case has a same-domain reuse result.
  EXPECT_EQ(ClassifyVideoGuiTargetNomination(*pq, hdr, OutputSurfaceEncoding::SDR,
                                             OutputColorPrimaries::BT709, true),
            VideoGuiTargetNomination::NOMINATE_SUCCESSOR);
  EXPECT_EQ(ClassifyVideoGuiTargetNomination(*pq, hdr, OutputSurfaceEncoding::PQ,
                                             OutputColorPrimaries::BT2020, true),
            VideoGuiTargetNomination::NOMINATE_SUCCESSOR);
}

VideoOutputColorState PqOutput()
{
  VideoOutputColorState output;
  output.encoding = OutputEncoding::PQ_BT2020;
  output.mode = VideoOutputMode::HDR_PQ;
  output.renderTarget.minimumLuminanceNits = 0.01F;
  output.renderTarget.peakLuminanceNits = 1000.0F;
  output.renderTarget.luminanceSource = HdrOutputLuminanceSource::ACTIVE_DISPLAY;
  return output;
}

VideoOutputColorState SdrOutput()
{
  VideoOutputColorState output;
  output.encoding = OutputEncoding::SDR_BT709;
  output.mode = VideoOutputMode::SDR;
  return output;
}

VideoOutputColorState HlgOutput()
{
  auto output = PqOutput();
  output.encoding = OutputEncoding::HLG_BT2020;
  output.mode = VideoOutputMode::HDR_HLG;
  return output;
}

OutputEnvironmentSnapshot CandidateEnvironment()
{
  OutputEnvironmentSnapshot environment;
  environment.rangeStatus = OutputEnvironmentFactStatus::AVAILABLE;
  environment.range = OutputColorRange::FULL;
  environment.guiReferenceWhiteStatus = OutputEnvironmentFactStatus::AVAILABLE;
  environment.guiReferenceWhiteNits = 203.0F;
  environment.guiReferenceWhiteProvenance = GuiReferenceWhiteProvenance::SYSTEM_POLICY;
  environment.displayGeneration = 7;
  environment.settingsGeneration = 8;
  return environment;
}

OutputSurfacePreparationPublication Surface(uint64_t generation = 1)
{
  return {generation,
          OutputPreparationAvailability::AVAILABLE,
          OutputSurfaceEncoding::PQ,
          10,
          OutputColorRange::FULL,
          OutputPreparationSupport::UNSUPPORTED};
}

OutputImageDescriptionPreparationPublication Metadata(uint64_t publicationGeneration = 1,
                                                      uint64_t resourceGeneration = 101)
{
  return {publicationGeneration,
          OutputPreparationAvailability::AVAILABLE,
          OutputSurfaceEncoding::PQ,
          OutputColorPrimaries::BT2020,
          OutputColorTransfer::PQ,
          OutputColorRange::FULL,
          OutputPreparationSupport::SUPPORTED,
          OutputPreparationSupport::UNSUPPORTED,
          resourceGeneration};
}

VideoRenderTargetPreparationPublication Target(uint64_t generation = 1,
                                               uint64_t sequence = 2,
                                               uint64_t handleGeneration = 3)
{
  return {generation,
          OutputPreparationAvailability::AVAILABLE,
          {1, sequence, 4},
          {5, handleGeneration},
          6,
          9,
          OutputEncoding::PQ_BT2020,
          OutputColorRange::FULL,
          3840,
          2160,
          VideoRenderTargetFormat::RGBA16_FLOAT,
          OutputPreparationSupport::UNSUPPORTED};
}

GuiCompositePreparationPublication Gui(uint64_t generation = 1)
{
  return {generation,
          OutputPreparationAvailability::AVAILABLE,
          GuiCompositeEncoding::SDR_IN_PQ,
          203.0F,
          OutputColorRange::FULL,
          OutputPreparationSupport::UNSUPPORTED};
}

OutputSurfacePreparationPublication SdrSurface(uint64_t generation = 1)
{
  auto value = Surface(generation);
  value.encoding = OutputSurfaceEncoding::SDR;
  value.channelDepth = 8;
  return value;
}

OutputImageDescriptionPreparationPublication NativeSdrMetadata(uint64_t generation = 1)
{
  return {generation, OutputPreparationAvailability::AVAILABLE, OutputSurfaceEncoding::SDR,
          OutputColorPrimaries::BT709, OutputColorTransfer::SDR, OutputColorRange::FULL,
          OutputPreparationSupport::UNSUPPORTED, OutputPreparationSupport::UNSUPPORTED, 0,
          OutputMetadataPreparationKind::NATIVE_SDR};
}

OutputImageDescriptionPreparationPublication ResourceSdrMetadata(uint64_t generation = 1)
{
  auto value = NativeSdrMetadata(generation);
  value.kind = OutputMetadataPreparationKind::PREPARED_RESOURCE;
  value.preparedResourceGeneration = 101;
  return value;
}

VideoRenderTargetPreparationPublication SdrTarget(uint64_t generation = 1,
                                                  uint64_t sequence = 2,
                                                  uint64_t handleGeneration = 3)
{
  auto value = Target(generation, sequence, handleGeneration);
  value.encoding = OutputEncoding::SDR_BT709;
  return value;
}

GuiCompositePreparationPublication SdrGui(uint64_t generation = 1)
{
  auto value = Gui(generation);
  value.encoding = GuiCompositeEncoding::SDR_DIRECT;
  return value;
}

VideoOutputPreparationCandidateScope PqCandidateScope(uint64_t intent = 3,
                                                       uint64_t runtimeOwner = 30,
                                                       uint64_t runtimeGeneration = 4,
                                                       uint64_t ptaGeneration = 12)
{
  const PresentationTargetOutputProjection projection{
      OutputSurfaceEncoding::PQ, OutputColorPrimaries::BT2020, OutputColorTransfer::PQ,
      OutputColorRange::FULL, OutputEncoding::PQ_BT2020};
  const auto identity = BuildPresentationTargetIdentity(
      KODI::WINDOWING::PresentationSurfaceIdentity{8},
      KODI::WINDOWING::PresentationDrawableGeneration{20}, projection,
      {PresentationTargetComponentModel::RGB, PresentationTargetPrecisionRequirement::UNKNOWN,
       PresentationTargetAlphaRequirement::UNKNOWN});
  EXPECT_TRUE(identity);
  VideoOutputPreparationCandidateScope scope{
      {1, 2, 4}, intent, 6, 7, 8, {ptaGeneration}, *identity, {runtimeOwner},
      runtimeGeneration, {7, 9}, {7, 8}, 9, 101, {}, std::nullopt};
  scope.desiredOutputState = PqOutput();
  return scope;
}

VideoStaticHdrMetadata CompleteGamescopeMetadata()
{
  VideoMasteringDisplayPrimaries primaries;
  primaries.red = {{640, 1000}, {330, 1000}};
  primaries.green = {{300, 1000}, {600, 1000}};
  primaries.blue = {{150, 1000}, {60, 1000}};
  primaries.whitePoint = {{3127, 10000}, {3290, 10000}};
  VideoMasteringDisplayMetadata mastering;
  mastering.primaries = primaries;
  mastering.luminance = VideoMasteringDisplayLuminance{{1, 10000}, {1000, 1}};
  VideoStaticHdrMetadata result;
  result.masteringDisplay = mastering;
  result.contentLight = VideoContentLightMetadata{1000, 400};
  return result;
}

VideoOutputPreparationCandidateScope GamescopeWsiCandidateScope()
{
  auto scope = PqCandidateScope();
  scope.imageDescriptionResourceGeneration = 0;
  scope.desiredOutputState.outputSignal.decision =
      OutputStaticMetadataDecision::PRESERVE_EQUIVALENT_SOURCE;
  scope.desiredOutputState.outputSignal.equivalence = OutputMetadataEquivalence::PROVEN_SOURCE;
  scope.desiredOutputState.outputSignal.staticMetadata = CompleteGamescopeMetadata();
  scope.gamescopeWsiHdr10 = VideoOutputPreparationCandidateScope::GamescopeWsiHdr10Witness{
      34, 35, 36, 37, 38, scope.presentationIdentity.surface.generation,
      scope.presentationIdentity.drawable.value, scope.runtimeCandidateOwner,
      scope.runtimeGeneration, scope.executionContextGeneration,
      scope.outputPolicy, scope.outputEnvironment};
  return scope;
}

OutputImageDescriptionPreparationPublication GamescopeWsiMetadata()
{
  auto metadata = Metadata();
  metadata.preparedResourceGeneration = 0;
  metadata.kind = OutputMetadataPreparationKind::GAMESCOPE_WSI_HDR10;
  return metadata;
}

VideoOutputPreparationCandidateScope SdrCandidateScope(uint64_t intent = 3,
                                                        uint64_t runtimeOwner = 30,
                                                        uint64_t runtimeGeneration = 4,
                                                        uint64_t ptaGeneration = 12)
{
  auto scope = PqCandidateScope(intent, runtimeOwner, runtimeGeneration, ptaGeneration);
  const PresentationTargetOutputProjection projection{
      OutputSurfaceEncoding::SDR, OutputColorPrimaries::BT709, OutputColorTransfer::SDR,
      OutputColorRange::FULL, OutputEncoding::SDR_BT709};
  const auto identity = BuildPresentationTargetIdentity(
      KODI::WINDOWING::PresentationSurfaceIdentity{8},
      KODI::WINDOWING::PresentationDrawableGeneration{20}, projection,
      {PresentationTargetComponentModel::RGB, PresentationTargetPrecisionRequirement::UNKNOWN,
       PresentationTargetAlphaRequirement::UNKNOWN});
  EXPECT_TRUE(identity);
  scope.presentationIdentity = *identity;
  scope.imageDescriptionResourceGeneration = 0;
  scope.desiredOutputState = SdrOutput();
  return scope;
}

OutputPresentationAuthorization CandidateAuthorization(
    const VideoOutputPreparationCandidateScope& scope)
{
  auto authorization = OutputPresentationAuthorization{
      OutputAuthorizationOwner::PRESENTATION, scope.sourceIdentity,
      {5, static_cast<uint64_t>(scope.sourceIdentity.sequence + 1)},
      scope.rendererGeneration, scope.displayGeneration, scope.settingsGeneration, std::nullopt};
  authorization.targetUse =
      PresentationTargetUseCorrelation{scope.presentationGeneration, scope.presentationIdentity};
  return authorization;
}

CandidateFrameExecutionAuthorization FrameAuthorization(
    const VideoOutputPreparationCandidateScope& scope)
{
  RendererOutputExecutionBinding binding;
  binding.owner = scope.runtimeCandidateOwner;
  binding.runtimeGeneration = scope.runtimeGeneration;
  binding.outputPolicy = scope.outputPolicy;
  binding.outputEnvironment = scope.outputEnvironment;
  binding.executionContextGeneration = scope.executionContextGeneration;
  binding.presentationGeneration = scope.presentationGeneration;
  binding.presentationIdentity = scope.presentationIdentity;
  binding.imageDescriptionResourceGeneration = scope.imageDescriptionResourceGeneration;
  return {scope, binding, scope.sourceIdentity,
          {5, static_cast<uint64_t>(scope.sourceIdentity.sequence + 1)}, 2,
          scope.rendererGeneration, 19, std::nullopt};
}

void PublishCompleteCandidate(VideoOutputPreparationAuthority& authority,
                              const VideoOutputPreparationCandidateScope& scope)
{
  EXPECT_EQ(authority.PublishCandidateSurface(scope, Surface()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  EXPECT_EQ(authority.PublishCandidateImageDescription(scope, Metadata()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  EXPECT_EQ(authority.PublishCandidateRenderTarget(FrameAuthorization(scope), Target()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  auto gui = Gui();
  gui.preparedResourceGeneration = scope.runtimeGeneration;
  EXPECT_EQ(authority.PublishCandidateGui(scope, gui).status,
            OutputPreparationPublicationStatus::PUBLISHED);
}

void PublishCompleteSdrCandidate(VideoOutputPreparationAuthority& authority,
                                 const VideoOutputPreparationCandidateScope& scope)
{
  EXPECT_EQ(authority.PublishCandidateSurface(scope, SdrSurface()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  EXPECT_EQ(authority.PublishCandidateImageDescription(scope, NativeSdrMetadata()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  EXPECT_EQ(authority.PublishCandidateRenderTarget(FrameAuthorization(scope), SdrTarget()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  auto gui = SdrGui();
  gui.preparedResourceGeneration = scope.runtimeGeneration;
  EXPECT_EQ(authority.PublishCandidateGui(scope, gui).status,
            OutputPreparationPublicationStatus::PUBLISHED);
}

void PublishCompleteSdr(VideoOutputPreparationCollector& collector,
                        const OutputImageDescriptionPreparationPublication& metadata)
{
  EXPECT_EQ(collector.PublishSurface(SdrSurface()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  EXPECT_EQ(collector.PublishImageDescription(metadata).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  EXPECT_EQ(collector.PublishRenderTarget(SdrTarget()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  EXPECT_EQ(collector.PublishGui(SdrGui()).status, OutputPreparationPublicationStatus::PUBLISHED);
}

TEST(TestVideoOutputPreparationCollector, NativeSdrMetadataIsValidWithoutResource)
{
  VideoOutputPreparationCollector collector;
  PublishCompleteSdr(collector, NativeSdrMetadata());
  EXPECT_TRUE(collector.Prepare(Authorization(), SdrOutput(), 9).IsValid());
}

TEST(TestVideoOutputPreparationCollector,
     PreparingPqCandidateTupleDoesNotReplaceActiveSdrTuple)
{
  VideoOutputPreparationAuthority authority;
  EXPECT_EQ(authority.PublishSurface(SdrSurface()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  EXPECT_EQ(authority.PublishImageDescription(NativeSdrMetadata()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  EXPECT_EQ(authority.PublishRenderTarget(SdrTarget()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  EXPECT_EQ(authority.PublishGui(SdrGui()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_TRUE(authority.Prepare(Authorization(), SdrOutput(), 9).IsValid());

  const auto candidate = PqCandidateScope();
  ASSERT_TRUE(authority.BeginCandidate(candidate));
  PublishCompleteCandidate(authority, candidate);

  EXPECT_EQ(authority.StoredSurfacePreparation()->encoding, OutputSurfaceEncoding::SDR);
  EXPECT_TRUE(authority.Prepare(Authorization(), SdrOutput(), 9).IsValid());
  EXPECT_TRUE(authority
                  .PrepareCandidate(candidate, CandidateAuthorization(candidate), PqOutput(), 9,
                                    CandidateEnvironment())
                  .IsValid());
}

TEST(TestVideoOutputPreparationCollector,
     GamescopePqWitnessPublishesOnlyItsOwnCandidateSemanticFacts)
{
  VideoOutputPreparationAuthority authority;
  const auto scope = GamescopeWsiCandidateScope();
  ASSERT_TRUE(scope.IsValid());
  ASSERT_TRUE(FrameAuthorization(scope).IsValid());
  ASSERT_TRUE(authority.BeginCandidate(scope));
  EXPECT_EQ(authority.PublishCandidateSurface(scope, Surface()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  EXPECT_EQ(authority.PublishCandidateImageDescription(scope, Metadata()).status,
            OutputPreparationPublicationStatus::INVALID)
      << "Kodi-owned resource cannot be substituted for the WSI route";
  EXPECT_EQ(authority.PublishCandidateImageDescription(scope, GamescopeWsiMetadata()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  auto gui = Gui();
  gui.preparedResourceGeneration = scope.runtimeGeneration;
  EXPECT_EQ(authority.PublishCandidateGui(scope, gui).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  EXPECT_EQ(static_cast<unsigned int>(*authority.CandidateStoredComponentMask(scope)),
            static_cast<unsigned int>(OutputPreparationComponentMask::SURFACE) |
                static_cast<unsigned int>(OutputPreparationComponentMask::OUTPUT_METADATA) |
                static_cast<unsigned int>(OutputPreparationComponentMask::GUI));
  EXPECT_FALSE(authority
                   .PrepareCandidate(scope, CandidateAuthorization(scope),
                                     scope.desiredOutputState, scope.executionContextGeneration,
                                     CandidateEnvironment())
                   .IsValid())
      << "S/I/G facts alone do not authorize a video frame";
  EXPECT_EQ(authority.PublishCandidateRenderTarget(FrameAuthorization(scope), Target()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  const auto prepared = authority.PrepareCandidate(
      scope, CandidateAuthorization(scope), scope.desiredOutputState,
      scope.executionContextGeneration, CandidateEnvironment());
  ASSERT_TRUE(prepared.IsValid())
      << "Exact Gamescope S/I/G plus admitted T must prepare the semantic PQ contract";
  EXPECT_EQ(prepared.preparation.metadata.kind,
            OutputMetadataPreparationKind::GAMESCOPE_WSI_HDR10);
  EXPECT_EQ(prepared.preparation.metadata.preparedResourceGeneration, 0U);

  const auto stale = [&]() {
    auto changed = scope;
    ++changed.runtimeGeneration;
    return changed;
  }();
  EXPECT_FALSE(stale.IsValid());
  EXPECT_EQ(authority.PublishCandidateImageDescription(stale, GamescopeWsiMetadata()).status,
            OutputPreparationPublicationStatus::STALE);
}

TEST(TestVideoOutputPreparationCollector,
     GamescopePqWitnessRejectsStaleSurfaceDrawableOwnerAndMetadata)
{
  const auto scope = GamescopeWsiCandidateScope();
  ASSERT_TRUE(scope.IsValid());
  auto changed = scope;
  ++changed.gamescopeWsiHdr10->surfaceGeneration;
  EXPECT_FALSE(changed.IsValid());
  changed = scope;
  ++changed.gamescopeWsiHdr10->drawableGeneration;
  EXPECT_FALSE(changed.IsValid());
  changed = scope;
  ++changed.gamescopeWsiHdr10->runtimeOwner.value;
  EXPECT_FALSE(changed.IsValid());
  changed = scope;
  ++changed.gamescopeWsiHdr10->controlDisplayInfoGeneration;
  EXPECT_TRUE(changed.IsValid());
  EXPECT_NE(changed, scope) << "revoked Gamescope report must change candidate identity";
  changed = scope;
  ++changed.gamescopeWsiHdr10->outputPolicy.generation;
  EXPECT_FALSE(changed.IsValid());
  changed = scope;
  ++changed.gamescopeWsiHdr10->outputEnvironment.displayGeneration;
  EXPECT_FALSE(changed.IsValid());
  changed = scope;
  ++changed.gamescopeWsiHdr10->executionContextGeneration;
  EXPECT_FALSE(changed.IsValid());
  changed = scope;
  changed.gamescopeWsiHdr10.reset();
  EXPECT_FALSE(changed.IsValid());
  changed = scope;
  changed.imageDescriptionResourceGeneration = 77;
  EXPECT_FALSE(changed.IsValid());
  changed = scope;
  changed.desiredOutputState.outputSignal.staticMetadata.contentLight.reset();
  EXPECT_FALSE(changed.IsValid());

  VideoOutputPreparationAuthority authority;
  ASSERT_TRUE(authority.BeginCandidate(scope));
  auto wrongKind = GamescopeWsiMetadata();
  wrongKind.kind = OutputMetadataPreparationKind::NATIVE_SDR;
  EXPECT_EQ(authority.PublishCandidateImageDescription(scope, wrongKind).status,
            OutputPreparationPublicationStatus::INVALID);
  auto wrongEncoding = GamescopeWsiMetadata();
  wrongEncoding.transfer = OutputColorTransfer::SDR;
  EXPECT_EQ(authority.PublishCandidateImageDescription(scope, wrongEncoding).status,
            OutputPreparationPublicationStatus::INVALID);
}

TEST(TestVideoOutputPreparationCollector,
     GamescopePqOmittedMetadataPreparesExactWitnessWithoutFabrication)
{
  auto scope = GamescopeWsiCandidateScope();
  scope.desiredOutputState.outputSignal.decision = OutputStaticMetadataDecision::OMIT;
  scope.desiredOutputState.outputSignal.equivalence = OutputMetadataEquivalence::NOT_PROVEN;
  scope.desiredOutputState.outputSignal.staticMetadata = {};
  ASSERT_TRUE(scope.IsValid());
  ASSERT_TRUE(FrameAuthorization(scope).IsValid());

  VideoOutputPreparationAuthority authority;
  ASSERT_TRUE(authority.BeginCandidate(scope));
  EXPECT_EQ(authority.PublishCandidateSurface(scope, Surface()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  EXPECT_EQ(authority.PublishCandidateImageDescription(scope, GamescopeWsiMetadata()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  auto gui = Gui();
  gui.preparedResourceGeneration = scope.runtimeGeneration;
  EXPECT_EQ(authority.PublishCandidateGui(scope, gui).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  EXPECT_FALSE(authority
                   .PrepareCandidate(scope, CandidateAuthorization(scope),
                                     scope.desiredOutputState, scope.executionContextGeneration,
                                     CandidateEnvironment())
                   .IsValid()) << "S/I/G alone must not grant candidate frame execution";
  EXPECT_EQ(authority.PublishCandidateRenderTarget(FrameAuthorization(scope), Target()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  const auto prepared = authority.PrepareCandidate(
      scope, CandidateAuthorization(scope), scope.desiredOutputState,
      scope.executionContextGeneration, CandidateEnvironment());
  ASSERT_TRUE(prepared.IsValid());
  EXPECT_EQ(prepared.preparation.metadata.kind,
            OutputMetadataPreparationKind::GAMESCOPE_WSI_HDR10);
  EXPECT_EQ(prepared.preparation.metadata.preparedResourceGeneration, 0U);
  EXPECT_FALSE(scope.desiredOutputState.outputSignal.staticMetadata.masteringDisplay);
  EXPECT_FALSE(scope.desiredOutputState.outputSignal.staticMetadata.contentLight);

  auto stale = scope;
  ++stale.gamescopeWsiHdr10->runtimeOwner.value;
  EXPECT_FALSE(stale.IsValid());
  stale = scope;
  ++stale.gamescopeWsiHdr10->outputEnvironment.displayGeneration;
  EXPECT_FALSE(stale.IsValid());
  stale = scope;
  ++stale.gamescopeWsiHdr10->controlDisplayInfoGeneration;
  EXPECT_NE(stale, scope) << "Changed compositor report must change candidate identity";

  auto fabricated = scope;
  fabricated.desiredOutputState.outputSignal.staticMetadata = CompleteGamescopeMetadata();
  EXPECT_FALSE(fabricated.IsValid()) << "OMIT cannot conceal attached mastering metadata";
  auto incomplete = GamescopeWsiCandidateScope();
  incomplete.desiredOutputState.outputSignal.staticMetadata.contentLight.reset();
  EXPECT_FALSE(incomplete.IsValid()) << "Present-but-incomplete metadata cannot become OMIT";
}

TEST(TestVideoOutputPreparationCollector, CandidateTupleRejectsMixedAndSupersededFacts)
{
  VideoOutputPreparationAuthority authority;
  const auto first = PqCandidateScope();
  ASSERT_TRUE(authority.BeginCandidate(first));
  EXPECT_EQ(authority.PublishCandidateSurface(first, SdrSurface()).status,
            OutputPreparationPublicationStatus::INVALID);
  EXPECT_EQ(authority.PublishCandidateImageDescription(first, Metadata()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  EXPECT_EQ(authority.PublishCandidateRenderTarget(FrameAuthorization(first), Target()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  auto firstGui = Gui();
  firstGui.preparedResourceGeneration = first.runtimeGeneration;
  EXPECT_EQ(authority.PublishCandidateGui(first, firstGui).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  EXPECT_FALSE(authority
                   .PrepareCandidate(first, CandidateAuthorization(first), PqOutput(), 9,
                                     CandidateEnvironment())
                   .IsValid());

  const auto replacement = PqCandidateScope(4, 31, 5, 13);
  ASSERT_TRUE(authority.BeginCandidate(replacement));
  EXPECT_FALSE(authority.CandidateMatches(first));
  auto staleGui = Gui(2);
  staleGui.preparedResourceGeneration = first.runtimeGeneration;
  EXPECT_EQ(authority.PublishCandidateGui(first, staleGui).status,
            OutputPreparationPublicationStatus::STALE);
  EXPECT_FALSE(authority
                   .PrepareCandidate(first, CandidateAuthorization(first), PqOutput(), 9,
                                     CandidateEnvironment())
                   .IsValid());
  EXPECT_EQ(authority.PublishCandidateSurface(replacement, Surface()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  EXPECT_FALSE(authority
                   .PrepareCandidate(replacement, CandidateAuthorization(replacement),
                                     PqOutput(), 9, CandidateEnvironment())
                   .IsValid());
}

TEST(TestVideoOutputPreparationCollector, CandidateFrameRefreshRetainsEnvironmentAndRequiresFreshTarget)
{
  VideoOutputPreparationAuthority authority;
  const auto first = PqCandidateScope();
  ASSERT_TRUE(authority.BeginCandidate(first));
  EXPECT_EQ(authority.PublishCandidateSurface(first, Surface()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  EXPECT_EQ(authority.PublishCandidateImageDescription(first, Metadata()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  auto gui = Gui();
  gui.preparedResourceGeneration = first.runtimeGeneration;
  EXPECT_EQ(authority.PublishCandidateGui(first, gui).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  EXPECT_EQ(authority.PublishCandidateRenderTarget(FrameAuthorization(first), Target()).status,
            OutputPreparationPublicationStatus::PUBLISHED);

  auto next = first;
  next.sourceIdentity.sequence++;
  next.intentGeneration++;
  ASSERT_TRUE(authority.RefreshCandidateFrameScope(first, next));
  EXPECT_FALSE(authority.CandidateMatches(first));
  EXPECT_TRUE(authority.CandidateMatches(next));
  // Candidate components live in the candidate-local collector; the refresh retains the
  // immutable S/I/G facts and drops only the exact frame-local T publication.
  EXPECT_EQ(authority.PublishCandidateRenderTarget(FrameAuthorization(next), Target(2, 3, 4)).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  EXPECT_TRUE(authority
                  .PrepareCandidate(next, CandidateAuthorization(next), PqOutput(), 9,
                                    CandidateEnvironment())
                  .IsValid());
  EXPECT_FALSE(authority.RefreshCandidateFrameScope(next, first));

  auto wrongTarget = next;
  ++wrongTarget.presentationGeneration.value;
  ++wrongTarget.intentGeneration;
  EXPECT_FALSE(authority.RefreshCandidateFrameScope(next, wrongTarget));
}

TEST(TestVideoOutputPreparationCollector,
     NativeSdrCandidatePreparesWithoutDescriptionResourceAndRetargetsExactFrames)
{
  VideoOutputPreparationAuthority authority;
  const auto first = SdrCandidateScope();
  ASSERT_TRUE(first.IsValid());
  ASSERT_TRUE(authority.BeginCandidate(first));
  PublishCompleteSdrCandidate(authority, first);

  const auto prepared = authority.PrepareCandidate(
      first, CandidateAuthorization(first), SdrOutput(), first.executionContextGeneration,
      CandidateEnvironment());
  ASSERT_TRUE(prepared.IsValid());
  EXPECT_EQ(prepared.preparation.metadata.kind, OutputMetadataPreparationKind::NATIVE_SDR);
  EXPECT_EQ(prepared.preparation.metadata.preparedResourceGeneration, 0);
  EXPECT_EQ(prepared.preparation.target.encoding, OutputEncoding::SDR_BT709);
  EXPECT_EQ(prepared.preparation.gui.encoding, GuiCompositeEncoding::SDR_DIRECT);

  // A new picture can use the same prepared environment, but receives a fresh exact T.
  VideoOutputPreparationAuthority advancingAuthority;
  ASSERT_TRUE(advancingAuthority.BeginCandidate(first));
  PublishCompleteSdrCandidate(advancingAuthority, first);
  auto advanced = first;
  ++advanced.sourceIdentity.sequence;
  ASSERT_TRUE(advancingAuthority.RefreshCandidateFrameScope(first, advanced));
  auto nextTarget = SdrTarget(2, 3, 4);
  EXPECT_EQ(advancingAuthority
                .PublishCandidateRenderTarget(FrameAuthorization(advanced), nextTarget)
                .status,
            OutputPreparationPublicationStatus::PUBLISHED);
  const auto advancedPrepared = advancingAuthority.PrepareCandidate(
      advanced, CandidateAuthorization(advanced), SdrOutput(),
      advanced.executionContextGeneration, CandidateEnvironment());
  EXPECT_TRUE(advancedPrepared.IsValid());
  EXPECT_EQ(advancingAuthority.PreparedCandidateFrameAuthorization(),
            std::optional<CandidateFrameExecutionAuthorization>{FrameAuthorization(advanced)});
}

TEST(TestVideoOutputPreparationCollector, LinearHdrScopeKeepsLogicalPqDomainAndPhysicalDepth)
{
  auto scope = PqCandidateScope();
  ASSERT_TRUE(scope.IsValid());
  const auto packedDomain = ExpectedVideoGuiDomainContract(scope);
  ASSERT_TRUE(packedDomain);
  EXPECT_EQ(packedDomain->surfaceChannelDepth, 10);

  scope.nativeLinearHdr = true;
  ASSERT_TRUE(scope.IsValid());
  const auto domain = ExpectedVideoGuiDomainContract(scope);
  ASSERT_TRUE(domain);
  // Logical HDR policy and semantic metadata resource are unchanged.
  EXPECT_EQ(domain->surfaceEncoding, OutputSurfaceEncoding::PQ);
  EXPECT_EQ(domain->transfer, OutputColorTransfer::PQ);
  EXPECT_EQ(domain->primaries, OutputColorPrimaries::BT2020);
  EXPECT_EQ(domain->metadataKind, packedDomain->metadataKind);
  EXPECT_TRUE(domain->imageDescriptionResourceRequired);
  EXPECT_EQ(scope.imageDescriptionResourceGeneration, 101U);
  EXPECT_EQ(domain->surfaceChannelDepth, 16);

  auto packed = scope;
  packed.nativeLinearHdr = false;
  EXPECT_FALSE(packed == scope);
  EXPECT_FALSE(HasSameCandidateOutputEnvironment(scope, packed));
  auto invalid = scope;
  invalid.nativeLinearSdr =
      VideoOutputPreparationCandidateScope::NativeLinearSdrWitness{101, 220, 219.7096F};
  EXPECT_FALSE(invalid.IsValid());
  invalid = SdrCandidateScope();
  invalid.nativeLinearHdr = true;
  EXPECT_FALSE(invalid.IsValid());

  VideoOutputPreparationAuthority authority;
  ASSERT_TRUE(authority.BeginCandidate(scope));
  EXPECT_FALSE(authority.CandidateMatches(packed));
  EXPECT_EQ(authority.PublishCandidateSurface(scope, Surface()).status,
            OutputPreparationPublicationStatus::INVALID)
      << "packed 10-bit surface facts cannot satisfy FP16 storage";
  auto surface = Surface();
  surface.channelDepth = 16;
  EXPECT_EQ(authority.PublishCandidateSurface(scope, surface).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  EXPECT_EQ(authority.PublishCandidateImageDescription(scope, Metadata()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
}

TEST(TestVideoOutputPreparationCollector, LinearSdrScopePreservesSemanticDomainAndNativeWitness)
{
  auto scope = SdrCandidateScope();
  scope.nativeLinearSdr = VideoOutputPreparationCandidateScope::NativeLinearSdrWitness{101, 220, 219.7096F};
  ASSERT_TRUE(scope.IsValid());
  const auto domain = ExpectedVideoGuiDomainContract(scope);
  ASSERT_TRUE(domain);
  EXPECT_EQ(domain->surfaceEncoding, OutputSurfaceEncoding::SDR);
  EXPECT_EQ(domain->surfaceChannelDepth, 16);
  EXPECT_EQ(domain->metadataKind, OutputMetadataPreparationKind::NATIVE_SDR);
  EXPECT_FALSE(domain->imageDescriptionResourceRequired);

  auto stale = scope;
  ++stale.nativeLinearSdr->descriptionResourceGeneration;
  EXPECT_FALSE(HasSameCandidateOutputEnvironment(scope, stale));
  stale.nativeLinearSdr->descriptionResourceGeneration = 0;
  EXPECT_FALSE(stale.IsValid());
  stale = scope;
  ++stale.nativeLinearSdr->referenceWhiteNits;
  EXPECT_FALSE(HasSameCandidateOutputEnvironment(scope, stale));
  stale.nativeLinearSdr->referenceWhiteNits = 0;
  EXPECT_FALSE(stale.IsValid());
  stale = PqCandidateScope();
  stale.nativeLinearSdr = scope.nativeLinearSdr;
  EXPECT_FALSE(stale.IsValid());
  stale = scope;
  stale.imageDescriptionResourceGeneration = 101;
  EXPECT_FALSE(stale.IsValid());

  VideoOutputPreparationAuthority authority;
  ASSERT_TRUE(authority.BeginCandidate(scope));
  auto oldDescription = scope;
  ++oldDescription.nativeLinearSdr->descriptionResourceGeneration;
  EXPECT_FALSE(authority.CandidateMatches(oldDescription));
  EXPECT_EQ(authority.PublishCandidateSurface(oldDescription, SdrSurface()).status,
            OutputPreparationPublicationStatus::STALE);
  auto surface = SdrSurface();
  EXPECT_EQ(authority.PublishCandidateSurface(scope, surface).status,
            OutputPreparationPublicationStatus::INVALID);
  surface.channelDepth = 16;
  EXPECT_EQ(authority.PublishCandidateSurface(scope, surface).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  EXPECT_EQ(authority.PublishCandidateImageDescription(scope, ResourceSdrMetadata()).status,
            OutputPreparationPublicationStatus::INVALID);
  EXPECT_EQ(authority.PublishCandidateImageDescription(scope, NativeSdrMetadata()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  auto gui = SdrGui();
  gui.preparedResourceGeneration = scope.runtimeGeneration;
  gui.sdrReferenceWhiteNits = 99.0F;
  EXPECT_EQ(authority.PublishCandidateGui(scope, gui).status,
            OutputPreparationPublicationStatus::INVALID);
  // Different logical values in the same integer bin are NOT equivalent candidate facts.
  gui.sdrReferenceWhiteNits = 219.8F;
  EXPECT_EQ(authority.PublishCandidateGui(scope, gui).status,
            OutputPreparationPublicationStatus::INVALID);
  gui.sdrReferenceWhiteNits = 219.7096F;
  EXPECT_EQ(authority.PublishCandidateGui(scope, gui).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  EXPECT_EQ(LinearSdrWireReferenceWhiteNits(219.7096), 220U);
  EXPECT_EQ(LinearSdrWireReferenceWhiteNits(219.49), 219U);
  EXPECT_EQ(LinearSdrWireReferenceWhiteNits(203.0), 203U);
  EXPECT_FALSE(LinearSdrWireReferenceWhiteNits(0.0));
  EXPECT_FALSE(LinearSdrWireReferenceWhiteNits(0.49));
  EXPECT_FALSE(LinearSdrWireReferenceWhiteNits(-1.0));
  EXPECT_FALSE(LinearSdrWireReferenceWhiteNits(std::numeric_limits<double>::infinity()));
  EXPECT_FALSE(LinearSdrWireReferenceWhiteNits(std::numeric_limits<double>::quiet_NaN()));
  EXPECT_FALSE(LinearSdrWireReferenceWhiteNits(4294967296.0));
}

TEST(TestVideoOutputPreparationCollector,
     LinearSdrVideoFrameBindingSeparatesPhysicalDescriptionFromSemanticMetadata)
{
  auto scope = SdrCandidateScope();
  scope.nativeLinearSdr = VideoOutputPreparationCandidateScope::NativeLinearSdrWitness{
      101, 220, 219.7096F};
  ASSERT_TRUE(scope.IsValid());
  auto frame = FrameAuthorization(scope);
  // Reproduce the old renderer binding: the physical linear description exists,
  // but placing it in the semantic metadata field invalidates frame admission.
  frame.executionBinding.imageDescriptionResourceGeneration = 101;
  EXPECT_FALSE(frame.IsValid());
  frame.executionBinding.BindSemanticImageDescriptionResource(101);
  ASSERT_TRUE(frame.IsValid());
  EXPECT_EQ(frame.executionBinding.imageDescriptionResourceGeneration, 0U);
  EXPECT_EQ(frame.candidateScope.nativeLinearSdr, scope.nativeLinearSdr);

  VideoOutputPreparationAuthority authority;
  ASSERT_TRUE(authority.BeginCandidate(scope));
  auto surface = SdrSurface();
  surface.channelDepth = 16;
  ASSERT_EQ(authority.PublishCandidateSurface(scope, surface).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(authority.PublishCandidateImageDescription(scope, NativeSdrMetadata()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  auto gui = SdrGui();
  gui.preparedResourceGeneration = scope.runtimeGeneration;
  gui.sdrReferenceWhiteNits = 219.7096F;
  ASSERT_EQ(authority.PublishCandidateGui(scope, gui).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  auto foreign = frame;
  ++foreign.candidateScope.nativeLinearSdr->descriptionResourceGeneration;
  EXPECT_NE(authority.PublishCandidateRenderTarget(foreign, SdrTarget()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(authority.PublishCandidateRenderTarget(frame, SdrTarget()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  auto environment = CandidateEnvironment();
  environment.guiReferenceWhiteNits = gui.sdrReferenceWhiteNits;
  ASSERT_TRUE(authority.PrepareCandidate(frame, CandidateAuthorization(scope), SdrOutput(),
                                        scope.executionContextGeneration, environment).IsValid());
  EXPECT_EQ(authority.PreparedCandidateFrameAuthorization(), std::optional{frame});
  const OutputTransitionCorrelation correlation{{7}, 9};
  ASSERT_TRUE(authority.BindCandidateCorrelation(frame, correlation));
  EXPECT_EQ(authority.CandidateCorrelation(frame), std::optional{correlation});
  EXPECT_FALSE(authority.CandidateCorrelation(foreign));

  auto pq = FrameAuthorization(PqCandidateScope());
  pq.executionBinding.BindSemanticImageDescriptionResource(101);
  EXPECT_TRUE(pq.IsValid());
  EXPECT_EQ(pq.executionBinding.imageDescriptionResourceGeneration, 101U);
  auto conventional = FrameAuthorization(SdrCandidateScope());
  conventional.executionBinding.BindSemanticImageDescriptionResource(0);
  EXPECT_TRUE(conventional.IsValid());
  auto gamescope = FrameAuthorization(GamescopeWsiCandidateScope());
  gamescope.executionBinding.BindSemanticImageDescriptionResource(0);
  EXPECT_TRUE(gamescope.IsValid());
}

TEST(TestVideoOutputPreparationCollector,
     NativeSdrCandidateRejectsForeignTargetOwnerAndColourDomain)
{
  const auto scope = SdrCandidateScope();
  ASSERT_TRUE(scope.IsValid());

  VideoOutputPreparationAuthority wrongTargetAuthority;
  ASSERT_TRUE(wrongTargetAuthority.BeginCandidate(scope));
  auto wrongTarget = SdrTarget();
  wrongTarget.identity.epoch++;
  EXPECT_EQ(wrongTargetAuthority
                .PublishCandidateRenderTarget(FrameAuthorization(scope), wrongTarget)
                .status,
            OutputPreparationPublicationStatus::INVALID);

  VideoOutputPreparationAuthority wrongOwnerAuthority;
  ASSERT_TRUE(wrongOwnerAuthority.BeginCandidate(scope));
  auto foreignOwner = FrameAuthorization(scope);
  ++foreignOwner.executionBinding.owner.value;
  EXPECT_EQ(wrongOwnerAuthority
                .PublishCandidateRenderTarget(foreignOwner, SdrTarget())
                .status,
            OutputPreparationPublicationStatus::STALE);

  VideoOutputPreparationAuthority wrongDomainAuthority;
  ASSERT_TRUE(wrongDomainAuthority.BeginCandidate(scope));
  EXPECT_EQ(wrongDomainAuthority.PublishCandidateSurface(scope, Surface()).status,
            OutputPreparationPublicationStatus::INVALID);
  EXPECT_EQ(wrongDomainAuthority.PublishCandidateImageDescription(scope, Metadata()).status,
            OutputPreparationPublicationStatus::INVALID);
  auto pqGui = Gui();
  pqGui.preparedResourceGeneration = scope.runtimeGeneration;
  EXPECT_EQ(wrongDomainAuthority.PublishCandidateGui(scope, pqGui).status,
            OutputPreparationPublicationStatus::INVALID);

  auto fabricatedDescription = scope;
  fabricatedDescription.imageDescriptionResourceGeneration = 1;
  EXPECT_FALSE(fabricatedDescription.IsValid());
}

TEST(TestVideoOutputPreparationCollector,
     CandidateFrameRefreshAcceptsSameIntentGenerationAndRejectsRegression)
{
  VideoOutputPreparationAuthority authority;
  const auto first = PqCandidateScope();
  ASSERT_TRUE(authority.BeginCandidate(first));
  EXPECT_EQ(authority.PublishCandidateRenderTarget(FrameAuthorization(first), Target()).status,
            OutputPreparationPublicationStatus::PUBLISHED);

  auto next = first;
  ++next.sourceIdentity.sequence;
  ASSERT_TRUE(authority.RefreshCandidateFrameScope(first, next));
  EXPECT_TRUE(authority.CandidateMatches(next));
  EXPECT_EQ(authority.CandidateScope()->intentGeneration, first.intentGeneration);
  EXPECT_EQ(authority.PublishCandidateRenderTarget(FrameAuthorization(next), Target(2, 3, 4)).status,
            OutputPreparationPublicationStatus::PUBLISHED);

  auto stale = next;
  --stale.sourceIdentity.sequence;
  EXPECT_FALSE(authority.RefreshCandidateFrameScope(next, stale));

  auto staleGeneration = next;
  --staleGeneration.intentGeneration;
  ++staleGeneration.sourceIdentity.sequence;
  EXPECT_FALSE(authority.RefreshCandidateFrameScope(next, staleGeneration));

  auto changedTarget = next;
  ++changedTarget.presentationGeneration.value;
  EXPECT_FALSE(authority.RefreshCandidateFrameScope(next, changedTarget));
}

TEST(TestVideoOutputPreparationCollector,
     AdmittedOlderFrameCompletesCandidateTargetAfterNewerIntent)
{
  VideoOutputPreparationAuthority authority;
  const auto frame18Scope = PqCandidateScope();
  ASSERT_TRUE(authority.BeginCandidate(frame18Scope));
  EXPECT_EQ(authority.PublishCandidateSurface(frame18Scope, Surface()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  EXPECT_EQ(authority.PublishCandidateImageDescription(frame18Scope, Metadata()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  auto gui = Gui();
  gui.preparedResourceGeneration = frame18Scope.runtimeGeneration;
  EXPECT_EQ(authority.PublishCandidateGui(frame18Scope, gui).status,
            OutputPreparationPublicationStatus::PUBLISHED);

  // The exact authorization is minted at frame-18 admission and remains owned by that frame.
  const auto frame18 = FrameAuthorization(frame18Scope);
  ASSERT_TRUE(frame18.IsValid());

  // A newer source intent advances only candidate scope. S/I/G remain valid, while no frame T
  // is present until an admitted frame completes.
  auto frame19Scope = frame18Scope;
  ++frame19Scope.sourceIdentity.sequence;
  ++frame19Scope.intentGeneration;
  ASSERT_TRUE(authority.RefreshCandidateFrameScope(frame18Scope, frame19Scope));
  ASSERT_EQ(authority.CandidateScope(), frame19Scope);

  // Frame 18 completes after frame 19 is the latest intent. Its own authority, not the latest
  // scope, joins its exact target and presentation authorization.
  EXPECT_EQ(authority.PublishCandidateRenderTarget(frame18, Target()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  auto frame18Presentation = CandidateAuthorization(frame18Scope);
  EXPECT_TRUE(authority
                  .PrepareCandidate(frame18, frame18Presentation, PqOutput(),
                                    frame18Scope.executionContextGeneration,
                                    CandidateEnvironment())
                  .IsValid());

  const OutputTransitionCorrelation exactCorrelation{{44}, 7};
  EXPECT_TRUE(authority.BindCandidateCorrelation(frame18, exactCorrelation));
  EXPECT_EQ(authority.CandidateCorrelation(frame18), exactCorrelation);
  EXPECT_EQ(authority.CandidateCorrelation(frame19Scope), exactCorrelation);
  EXPECT_FALSE(authority.CandidateCorrelation(frame18Scope));
  EXPECT_FALSE(authority.PromoteCandidateToActive(frame18, {{44}, 8}));
}

TEST(TestVideoOutputPreparationCollector,
     CandidateIntentMayPrecedeExactAdmittedFrameWithoutLosingFrameCorrelation)
{
  VideoOutputPreparationAuthority authority;
  const auto intentScope = PqCandidateScope();
  ASSERT_TRUE(authority.BeginCandidate(intentScope));
  EXPECT_EQ(authority.PublishCandidateSurface(intentScope, Surface()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  EXPECT_EQ(authority.PublishCandidateImageDescription(intentScope, Metadata()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  auto gui = Gui();
  gui.preparedResourceGeneration = intentScope.runtimeGeneration;
  EXPECT_EQ(authority.PublishCandidateGui(intentScope, gui).status,
            OutputPreparationPublicationStatus::PUBLISHED);

  // Candidate S/I/G describes the stable PQ output environment. Its source sequence is the
  // preparation-intent watermark; the frame-owned authorization and T remain exact to the
  // subsequently admitted picture.
  auto frameAuthorization = FrameAuthorization(intentScope);
  ++frameAuthorization.frameIdentity.sequence;
  ASSERT_TRUE(frameAuthorization.IsValid());
  EXPECT_EQ(frameAuthorization.candidateScope.sourceIdentity.sequence,
            intentScope.sourceIdentity.sequence);
  EXPECT_EQ(frameAuthorization.frameIdentity.sequence,
            intentScope.sourceIdentity.sequence + 1);

  auto exactTarget = Target(2, frameAuthorization.frameIdentity.sequence,
                            frameAuthorization.frameHandle.generation);
  EXPECT_EQ(authority.PublishCandidateRenderTarget(frameAuthorization, exactTarget).status,
            OutputPreparationPublicationStatus::PUBLISHED);

  auto presentationAuthorization = CandidateAuthorization(intentScope);
  presentationAuthorization.identity = frameAuthorization.frameIdentity;
  presentationAuthorization.handle = frameAuthorization.frameHandle;
  const auto prepared = authority.PrepareCandidate(
      frameAuthorization, presentationAuthorization, PqOutput(),
      intentScope.executionContextGeneration, CandidateEnvironment());
  ASSERT_TRUE(prepared.IsValid());
  EXPECT_EQ(prepared.preparation.target.encoding, OutputEncoding::PQ_BT2020);
  EXPECT_EQ(authority.PreparedCandidateFrameAuthorization(), frameAuthorization);

  auto wrongTimeline = frameAuthorization;
  ++wrongTimeline.frameIdentity.timelineGeneration;
  EXPECT_FALSE(wrongTimeline.IsValid());

  auto wrongOwner = frameAuthorization;
  ++wrongOwner.executionBinding.owner.value;
  EXPECT_EQ(authority.PublishCandidateRenderTarget(wrongOwner, exactTarget).status,
            OutputPreparationPublicationStatus::STALE);
}

TEST(TestVideoOutputPreparationCollector,
     CandidateFrameTargetRejectsWrongBindingAndOlderOutOfOrderCompletion)
{
  VideoOutputPreparationAuthority authority;
  const auto frame18Scope = PqCandidateScope();
  ASSERT_TRUE(authority.BeginCandidate(frame18Scope));
  EXPECT_EQ(authority.PublishCandidateRenderTarget(frame18Scope, Target()).status,
            OutputPreparationPublicationStatus::INVALID)
      << "candidate S/I/G scope alone cannot authorize a frame-local T";
  auto frame18 = FrameAuthorization(frame18Scope);
  auto frame19Scope = frame18Scope;
  ++frame19Scope.sourceIdentity.sequence;
  ++frame19Scope.intentGeneration;
  auto frame19 = FrameAuthorization(frame19Scope);

  ASSERT_TRUE(authority.RefreshCandidateFrameScope(frame18Scope, frame19Scope));
  EXPECT_EQ(authority.PublishCandidateRenderTarget(frame19, Target(2, 3, 4)).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  EXPECT_EQ(authority.PublishCandidateRenderTarget(frame18, Target()).status,
            OutputPreparationPublicationStatus::STALE)
      << "a late older T cannot replace the already accepted frame-19 target";

  VideoOutputPreparationAuthority wrongBindingAuthority;
  ASSERT_TRUE(wrongBindingAuthority.BeginCandidate(frame18Scope));
  auto wrongBinding = frame18;
  ++wrongBinding.executionBinding.runtimeGeneration;
  EXPECT_EQ(wrongBindingAuthority.PublishCandidateRenderTarget(wrongBinding, Target()).status,
            OutputPreparationPublicationStatus::STALE);
  EXPECT_EQ(wrongBindingAuthority
                .PublishCandidateRenderTarget(frame18, Target(2, 3, 4))
                .status,
            OutputPreparationPublicationStatus::INVALID)
      << "the publication handle must be the exact admitted frame handle";
  auto reusedFrameHandle = frame18;
  ++reusedFrameHandle.frameHandle.generation;
  EXPECT_EQ(wrongBindingAuthority
                .PublishCandidateRenderTarget(reusedFrameHandle, Target())
                .status,
            OutputPreparationPublicationStatus::INVALID)
      << "a retired/reused slot generation cannot complete the prior frame's T";
}

TEST(TestVideoOutputPreparationCollector,
     CandidateFrameAuthorizationRejectsStaleIdentityAndSupersededCandidate)
{
  VideoOutputPreparationAuthority authority;
  const auto frame18Scope = PqCandidateScope();
  ASSERT_TRUE(authority.BeginCandidate(frame18Scope));
  auto frame18 = FrameAuthorization(frame18Scope);
  ASSERT_TRUE(frame18.IsValid());

  auto wrongEpoch = frame18;
  ++wrongEpoch.frameIdentity.epoch;
  EXPECT_FALSE(wrongEpoch.IsValid());
  auto wrongTimeline = frame18;
  ++wrongTimeline.frameIdentity.timelineGeneration;
  EXPECT_FALSE(wrongTimeline.IsValid());
  auto wrongTarget = frame18;
  ++wrongTarget.executionBinding.presentationGeneration.value;
  EXPECT_FALSE(wrongTarget.IsValid());
  auto wrongEnvironment = frame18;
  ++wrongEnvironment.executionBinding.outputEnvironment.settingsGeneration;
  EXPECT_FALSE(wrongEnvironment.IsValid());

  auto newerScope = frame18Scope;
  ++newerScope.sourceIdentity.sequence;
  ++newerScope.intentGeneration;
  ASSERT_TRUE(authority.RefreshCandidateFrameScope(frame18Scope, newerScope));
  EXPECT_EQ(authority.PublishCandidateRenderTarget(newerScope, Target()).status,
            OutputPreparationPublicationStatus::INVALID)
      << "the scope-only publisher cannot adopt a frame-18 target after scope advances";
  EXPECT_EQ(authority.PublishCandidateRenderTarget(frame18, Target()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  EXPECT_EQ(authority.PublishCandidateRenderTarget(frame18, Target(2)).status,
            OutputPreparationPublicationStatus::UNCHANGED)
      << "duplicate completion of the same exact target is idempotent";

  const auto replacement = PqCandidateScope(6, 90, 11, 14);
  ASSERT_TRUE(authority.BeginCandidate(replacement));
  EXPECT_EQ(authority.PublishCandidateRenderTarget(frame18, Target()).status,
            OutputPreparationPublicationStatus::STALE)
      << "candidate replacement terminalizes the old frame authorization";
}

TEST(TestVideoOutputPreparationCollector, CandidateCorrelationBindsOnceAndRevocationIsScoped)
{
  VideoOutputPreparationAuthority authority;
  const auto candidate = PqCandidateScope();
  ASSERT_TRUE(authority.BeginCandidate(candidate));
  const OutputTransitionCorrelation correlation{{44}, 7};
  EXPECT_TRUE(authority.BindCandidateCorrelation(candidate, correlation));
  EXPECT_TRUE(authority.BindCandidateCorrelation(candidate, correlation));
  EXPECT_FALSE(authority.BindCandidateCorrelation(candidate, {{44}, 8}));
  EXPECT_EQ(authority.CandidateCorrelation(candidate), correlation);
  EXPECT_TRUE(authority.RevokeCandidate(candidate));
  EXPECT_FALSE(authority.CandidateCorrelation(candidate));
}

TEST(TestVideoOutputPreparationCollector,
     CandidateTuplePromotesOnlyAfterExactCorrelationAndBecomesActive)
{
  VideoOutputPreparationAuthority authority;
  const auto activeScope = PqCandidateScope();
  ASSERT_TRUE(authority.BeginCandidate(activeScope));
  PublishCompleteCandidate(authority, activeScope);
  ASSERT_TRUE(authority
                  .PrepareCandidate(activeScope, CandidateAuthorization(activeScope), PqOutput(),
                                    activeScope.executionContextGeneration,
                                    CandidateEnvironment())
                  .IsValid());

  const OutputTransitionCorrelation correlation{{44}, 7};
  ASSERT_TRUE(authority.BindCandidateCorrelation(activeScope, correlation));
  EXPECT_FALSE(authority.PromoteCandidateToActive(activeScope, {{44}, 8}));
  ASSERT_TRUE(authority.PromoteCandidateToActive(activeScope, correlation));
  EXPECT_FALSE(authority.CandidateMatches(activeScope));
  ASSERT_TRUE(authority.StoredSurfacePreparation());
  EXPECT_EQ(authority.StoredSurfacePreparation()->encoding, OutputSurfaceEncoding::PQ);
  EXPECT_TRUE(authority
                  .Prepare(CandidateAuthorization(activeScope), PqOutput(),
                           activeScope.executionContextGeneration, CandidateEnvironment())
                  .IsValid());
}

TEST(TestVideoOutputPreparationCollector,
     ActiveAdapterWaitsForExactTargetAfterCandidatePromotion)
{
  VideoOutputPreparationAuthority authority;
  const auto scope = PqCandidateScope();
  ASSERT_TRUE(authority.BeginCandidate(scope));
  PublishCompleteCandidate(authority, scope);
  const auto first = CandidateAuthorization(scope);
  ASSERT_TRUE(authority
                  .PrepareCandidate(scope, first, PqOutput(), scope.executionContextGeneration,
                                    CandidateEnvironment())
                  .IsValid());

  const OutputTransitionCorrelation correlation{{44}, 7};
  ASSERT_TRUE(authority.BindCandidateCorrelation(scope, correlation));
  ASSERT_TRUE(authority.PromoteCandidateToActive(scope, correlation));
  const auto original = authority.PrepareForCurrentTarget(first, PqOutput(),
                                                          CandidateEnvironment());
  ASSERT_TRUE(original.IsValid());
  const auto qualification = authority.QualificationGeneration();

  auto current = first;
  current.identity.sequence += 3;
  current.handle = {5, 6};
  EXPECT_EQ(authority.PrepareForCurrentTarget(current, PqOutput(), CandidateEnvironment()).status,
            VideoOutputPreparationStatus::WAITING_CURRENT_RENDER_TARGET);
  EXPECT_EQ(authority.Prepare(current, PqOutput(), scope.executionContextGeneration,
                              CandidateEnvironment()).status,
            VideoOutputPreparationStatus::STALE_RENDER_TARGET);
  EXPECT_EQ(authority.StoredComponentCount(), 4U);
  EXPECT_EQ(authority.QualificationGeneration(), qualification);

  // Only a genuine producer publication may establish the new exact T.
  auto target = Target(2, current.identity.sequence, 6);
  const auto rebound = authority.PublishNextRenderTarget(target);
  ASSERT_EQ(rebound.status, OutputPreparationPublicationStatus::UNCHANGED);
  const auto next = authority.PrepareForCurrentTarget(current, PqOutput(),
                                                      CandidateEnvironment());
  ASSERT_TRUE(next.IsValid());
  EXPECT_EQ(next.preparation.target.generation, original.preparation.target.generation);
  EXPECT_EQ(next.preparation.surface.generation, original.preparation.surface.generation);
  EXPECT_EQ(next.preparation.metadata.generation, original.preparation.metadata.generation);
  EXPECT_EQ(next.preparation.gui.generation, original.preparation.gui.generation);
  EXPECT_EQ(authority.QualificationGeneration(), qualification);
  EXPECT_EQ(authority.PrepareForCurrentTarget(first, PqOutput(), CandidateEnvironment()).status,
            VideoOutputPreparationStatus::WAITING_CURRENT_RENDER_TARGET);
}

TEST(TestVideoOutputPreparationCollector, ActiveAdapterPreservesUnavailableTargetStatus)
{
  VideoOutputPreparationCollector collector;
  EXPECT_EQ(collector.PrepareForCurrentTarget(Authorization(), PqOutput()).status,
            VideoOutputPreparationStatus::MISSING_RENDER_TARGET);
  ASSERT_EQ(collector.PublishSurface(Surface()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(collector.PublishImageDescription(Metadata()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(collector.PublishRenderTarget(Target()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(collector.PublishGui(Gui()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  auto target = Target(2);
  target.availability = OutputPreparationAvailability::INCOMPLETE;
  ASSERT_EQ(collector.PublishRenderTarget(target).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  EXPECT_EQ(collector.PrepareForCurrentTarget(Authorization(), PqOutput()).status,
            VideoOutputPreparationStatus::INCOMPLETE_RENDER_TARGET);
  target.publicationGeneration = 3;
  target.availability = OutputPreparationAvailability::UNSUPPORTED;
  ASSERT_EQ(collector.PublishRenderTarget(target).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  EXPECT_EQ(collector.PrepareForCurrentTarget(Authorization(), PqOutput()).status,
            VideoOutputPreparationStatus::UNSUPPORTED_RENDER_TARGET);
}

TEST(TestVideoOutputPreparationCollector,
     CandidateComponentsRequireExactPhysicalResourceAndEnvironmentIdentity)
{
  VideoOutputPreparationAuthority authority;
  const auto candidate = PqCandidateScope();
  ASSERT_TRUE(authority.BeginCandidate(candidate));

  auto wrongSurface = Surface();
  wrongSurface.channelDepth = 8;
  EXPECT_EQ(authority.PublishCandidateSurface(candidate, wrongSurface).status,
            OutputPreparationPublicationStatus::INVALID);

  EXPECT_EQ(authority.PublishCandidateSurface(candidate, Surface()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  auto wrongMetadata = Metadata();
  wrongMetadata.preparedResourceGeneration++;
  EXPECT_EQ(authority.PublishCandidateImageDescription(candidate, wrongMetadata).status,
            OutputPreparationPublicationStatus::INVALID);
  EXPECT_EQ(authority.PublishCandidateImageDescription(candidate, Metadata()).status,
            OutputPreparationPublicationStatus::PUBLISHED);

  auto wrongTarget = Target();
  ++wrongTarget.executionContextGeneration;
  EXPECT_EQ(authority.PublishCandidateRenderTarget(candidate, wrongTarget).status,
            OutputPreparationPublicationStatus::INVALID);
  EXPECT_EQ(authority.PublishCandidateRenderTarget(FrameAuthorization(candidate), Target()).status,
            OutputPreparationPublicationStatus::PUBLISHED);

  auto wrongGui = Gui();
  wrongGui.preparedResourceGeneration = candidate.runtimeGeneration + 1;
  EXPECT_EQ(authority.PublishCandidateGui(candidate, wrongGui).status,
            OutputPreparationPublicationStatus::INVALID);
  auto gui = Gui();
  gui.preparedResourceGeneration = candidate.runtimeGeneration;
  EXPECT_EQ(authority.PublishCandidateGui(candidate, gui).status,
            OutputPreparationPublicationStatus::PUBLISHED);

  auto staleEnvironment = CandidateEnvironment();
  ++staleEnvironment.settingsGeneration;
  EXPECT_FALSE(authority
                   .PrepareCandidate(candidate, CandidateAuthorization(candidate), PqOutput(),
                                     candidate.executionContextGeneration, staleEnvironment)
                   .IsValid());
  EXPECT_TRUE(authority
                  .PrepareCandidate(candidate, CandidateAuthorization(candidate), PqOutput(),
                                    candidate.executionContextGeneration,
                                    CandidateEnvironment())
                  .IsValid());
}

TEST(TestVideoOutputPreparationCollector,
     ExactCandidateTupleCreatesAndBindsOneExistingCoordinatorCorrelation)
{
  VideoOutputPreparationAuthority authority;
  const auto candidate = PqCandidateScope();
  ASSERT_TRUE(authority.BeginCandidate(candidate));
  PublishCompleteCandidate(authority, candidate);
  const auto candidateAuthorization = CandidateAuthorization(candidate);
  const auto prepared = authority.PrepareCandidate(
      candidate, candidateAuthorization, PqOutput(), candidate.executionContextGeneration,
      CandidateEnvironment());
  ASSERT_TRUE(prepared.IsValid());

  CurrentOutputAuthorizationCommand command;
  command.authorization = candidateAuthorization;
  command.policy.desiredOutput = PqOutput();
  command.policy.rendererGeneration = candidate.rendererGeneration;
  command.policy.displayGeneration = candidate.displayGeneration;
  command.policy.settingsGeneration = candidate.settingsGeneration;
  command.policy.outputEnvironment = CandidateEnvironment();
  command.preparation = prepared.preparation;
  command.candidatePreparationScope = candidate;

  CurrentOutputAuthorizationMailbox mailbox;
  ASSERT_EQ(mailbox.Publish(command), CurrentOutputMailboxResult::PUBLISHED);
  const auto event = mailbox.Take();
  ASSERT_TRUE(event);
  VideoOutputAuthority observer;
  const auto observation = observer.Observe(*event, mailbox.QualificationGeneration());
  ASSERT_TRUE(observation.correlation);
  ASSERT_TRUE(observation.coordinatorRequest);
  ASSERT_TRUE(authority.BindCandidateCorrelation(candidate, *observation.correlation));
  EXPECT_EQ(authority.CandidateCorrelation(candidate), observation.correlation);
  ASSERT_TRUE(observer.Coordinator().GetPending());
  EXPECT_EQ(observer.Coordinator().GetPending()->state, PendingOutputState::REQUESTED);
}

TEST(TestVideoOutputPreparationCollector, SystemNeutralSdrTargetCompletesStartupPreparation)
{
  VideoOutputPreparationCollector collector;
  ASSERT_EQ(collector.PublishSurface(SdrSurface()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(collector.PublishImageDescription(NativeSdrMetadata()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  auto target = SdrTarget();
  target.identity = {};
  target.handle = RenderFrameHandle::ReservedPresentation();
  target.systemNeutral = true;
  ASSERT_EQ(collector.PublishRenderTarget(target).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(collector.PublishGui(SdrGui()).status,
            OutputPreparationPublicationStatus::PUBLISHED);

  const OutputPresentationAuthorization authorization{
      OutputAuthorizationOwner::SYSTEM_NEUTRAL,
      {},
      RenderFrameHandle::ReservedPresentation(),
      6,
      7,
      8,
      std::nullopt};
  EXPECT_TRUE(collector.Prepare(authorization, SdrOutput(), 9).IsValid());
}

TEST(TestVideoOutputPreparationCollector, MetadataPreparationKindsValidateResourceOwnership)
{
  VideoOutputPreparationCollector collector;
  auto native = NativeSdrMetadata();
  native.preparedResourceGeneration = 101;
  EXPECT_EQ(collector.PublishImageDescription(native).status,
            OutputPreparationPublicationStatus::INVALID);

  auto resource = ResourceSdrMetadata();
  resource.preparedResourceGeneration = 0;
  EXPECT_EQ(collector.PublishImageDescription(resource).status,
            OutputPreparationPublicationStatus::INVALID);
}

TEST(TestVideoOutputPreparationCollector, NativeSdrMetadataRejectsHdrSemantics)
{
  const std::array<std::function<void(OutputImageDescriptionPreparationPublication&)>, 5> mutate{
      [](auto& value) { value.encoding = OutputSurfaceEncoding::PQ; },
      [](auto& value) { value.primaries = OutputColorPrimaries::BT2020; },
      [](auto& value) { value.transfer = OutputColorTransfer::PQ; },
      [](auto& value) { value.staticMetadata = OutputPreparationSupport::SUPPORTED; },
      [](auto& value) { value.nativeHlg = OutputPreparationSupport::SUPPORTED; }};
  for (const auto& change : mutate)
  {
    VideoOutputPreparationCollector collector;
    auto native = NativeSdrMetadata();
    change(native);
    EXPECT_EQ(collector.PublishImageDescription(native).status,
              OutputPreparationPublicationStatus::INVALID);
  }
}

TEST(TestVideoOutputPreparationCollector, MetadataPreparationKindsAreDistinctSemantics)
{
  VideoOutputPreparationCollector collector;
  ASSERT_EQ(collector.PublishImageDescription(NativeSdrMetadata()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  EXPECT_EQ(collector.PublishImageDescription(ResourceSdrMetadata(2)).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  EXPECT_EQ(collector.PublishImageDescription(NativeSdrMetadata(3)).status,
            OutputPreparationPublicationStatus::PUBLISHED);
}

TEST(TestVideoOutputPreparationCollector, StoredTargetExecutionContextRequiresTargetPublication)
{
  VideoOutputPreparationCollector collector;
  EXPECT_FALSE(collector.StoredRenderTargetExecutionContextGeneration());

  auto target = Target();
  target.executionContextGeneration = 42;
  ASSERT_EQ(collector.PublishRenderTarget(target).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_TRUE(collector.StoredRenderTargetExecutionContextGeneration());
  EXPECT_EQ(*collector.StoredRenderTargetExecutionContextGeneration(), 42U);
}

OutputSurfacePreparationPublication HlgSurface(uint64_t generation = 1)
{
  auto value = Surface(generation);
  value.encoding = OutputSurfaceEncoding::HLG;
  value.nativeHlg = OutputPreparationSupport::SUPPORTED;
  return value;
}

OutputImageDescriptionPreparationPublication HlgMetadata(uint64_t generation = 1)
{
  auto value = Metadata(generation);
  value.encoding = OutputSurfaceEncoding::HLG;
  value.transfer = OutputColorTransfer::HLG;
  value.nativeHlg = OutputPreparationSupport::SUPPORTED;
  return value;
}

VideoRenderTargetPreparationPublication HlgTarget(uint64_t generation = 1)
{
  auto value = Target(generation);
  value.encoding = OutputEncoding::HLG_BT2020;
  value.nativeHlg = OutputPreparationSupport::SUPPORTED;
  return value;
}

GuiCompositePreparationPublication HlgGui(uint64_t generation = 1)
{
  auto value = Gui(generation);
  value.encoding = GuiCompositeEncoding::SDR_IN_HLG;
  value.nativeHlg = OutputPreparationSupport::SUPPORTED;
  return value;
}

void PublishComplete(VideoOutputPreparationCollector& collector)
{
  EXPECT_EQ(collector.PublishSurface(Surface()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  EXPECT_EQ(collector.PublishImageDescription(Metadata()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  EXPECT_EQ(collector.PublishRenderTarget(Target()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  EXPECT_EQ(collector.PublishGui(Gui()).status, OutputPreparationPublicationStatus::PUBLISHED);
}
} // namespace

TEST(TestVideoOutputPreparationCollector, ComponentsMayArriveInAnyOrderAndStorageIsBounded)
{
  std::array<int, 4> order{0, 1, 2, 3};
  do
  {
    VideoOutputPreparationCollector collector;
    for (const int component : order)
    {
      if (component == 0)
        EXPECT_EQ(collector.PublishSurface(Surface()).status,
                  OutputPreparationPublicationStatus::PUBLISHED);
      else if (component == 1)
        EXPECT_EQ(collector.PublishImageDescription(Metadata()).status,
                  OutputPreparationPublicationStatus::PUBLISHED);
      else if (component == 2)
        EXPECT_EQ(collector.PublishRenderTarget(Target()).status,
                  OutputPreparationPublicationStatus::PUBLISHED);
      else
        EXPECT_EQ(collector.PublishGui(Gui()).status,
                  OutputPreparationPublicationStatus::PUBLISHED);
    }
    EXPECT_EQ(collector.StoredComponentCount(), 4U);
    EXPECT_TRUE(collector.Prepare(Authorization(), PqOutput(), 9).IsValid());
  } while (std::next_permutation(order.begin(), order.end()));

  VideoOutputPreparationCollector collector;
  PublishComplete(collector);
  for (uint64_t generation = 2; generation < 1002; ++generation)
  {
    auto gui = Gui(generation);
    gui.sdrReferenceWhiteNits += static_cast<float>(generation % 2);
    EXPECT_NE(collector.PublishGui(gui).status, OutputPreparationPublicationStatus::INVALID);
  }
  EXPECT_EQ(collector.StoredComponentCount(), 4U);
}

TEST(TestVideoOutputPreparationCollector, ReportsEachMissingComponent)
{
  VideoOutputPreparationCollector collector;
  EXPECT_EQ(collector.Prepare(Authorization(), PqOutput(), 9).status,
            VideoOutputPreparationStatus::MISSING_SURFACE);
  ASSERT_EQ(collector.PublishSurface(Surface()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  EXPECT_EQ(collector.Prepare(Authorization(), PqOutput(), 9).status,
            VideoOutputPreparationStatus::MISSING_OUTPUT_METADATA);
  ASSERT_EQ(collector.PublishImageDescription(Metadata()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  EXPECT_EQ(collector.Prepare(Authorization(), PqOutput(), 9).status,
            VideoOutputPreparationStatus::MISSING_RENDER_TARGET);
  ASSERT_EQ(collector.PublishRenderTarget(Target()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  EXPECT_EQ(collector.Prepare(Authorization(), PqOutput(), 9).status,
            VideoOutputPreparationStatus::MISSING_GUI);
}

TEST(TestVideoOutputPreparationCollector, MissingRangeRemainsTypedIncomplete)
{
  VideoOutputPreparationCollector collector;
  auto surface = Surface();
  surface.range.reset();
  ASSERT_EQ(collector.PublishSurface(surface).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(collector.PublishImageDescription(Metadata()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(collector.PublishRenderTarget(Target()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(collector.PublishGui(Gui()).status, OutputPreparationPublicationStatus::PUBLISHED);
  EXPECT_EQ(collector.Prepare(Authorization(), PqOutput(), 9).status,
            VideoOutputPreparationStatus::INCOMPLETE_SURFACE);

  collector = {};
  auto metadata = Metadata();
  metadata.range.reset();
  ASSERT_EQ(collector.PublishSurface(Surface()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(collector.PublishImageDescription(metadata).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(collector.PublishRenderTarget(Target()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(collector.PublishGui(Gui()).status, OutputPreparationPublicationStatus::PUBLISHED);
  EXPECT_EQ(collector.Prepare(Authorization(), PqOutput(), 9).status,
            VideoOutputPreparationStatus::INCOMPLETE_OUTPUT_METADATA);

  collector = {};
  auto target = Target();
  target.range.reset();
  ASSERT_EQ(collector.PublishSurface(Surface()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(collector.PublishImageDescription(Metadata()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(collector.PublishRenderTarget(target).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(collector.PublishGui(Gui()).status, OutputPreparationPublicationStatus::PUBLISHED);
  EXPECT_EQ(collector.Prepare(Authorization(), PqOutput(), 9).status,
            VideoOutputPreparationStatus::INCOMPLETE_RENDER_TARGET);

  collector = {};
  auto gui = Gui();
  gui.range.reset();
  ASSERT_EQ(collector.PublishSurface(Surface()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(collector.PublishImageDescription(Metadata()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(collector.PublishRenderTarget(Target()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(collector.PublishGui(gui).status, OutputPreparationPublicationStatus::PUBLISHED);
  EXPECT_EQ(collector.Prepare(Authorization(), PqOutput(), 9).status,
            VideoOutputPreparationStatus::INCOMPLETE_GUI);
}

TEST(TestVideoOutputPreparationCollector, RejectsStaleAndMalformedPublications)
{
  VideoOutputPreparationCollector collector;
  ASSERT_EQ(collector.PublishSurface(Surface(2)).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  EXPECT_EQ(collector.PublishSurface(Surface(1)).status, OutputPreparationPublicationStatus::STALE);
  auto invalid = Surface(3);
  invalid.encoding = static_cast<OutputSurfaceEncoding>(99);
  EXPECT_EQ(collector.PublishSurface(invalid).status, OutputPreparationPublicationStatus::INVALID);
  invalid = Surface(0);
  EXPECT_EQ(collector.PublishSurface(invalid).status, OutputPreparationPublicationStatus::INVALID);

  EXPECT_EQ(collector.PublishImageDescription(Metadata(0)).status,
            OutputPreparationPublicationStatus::INVALID);
  EXPECT_EQ(collector.PublishRenderTarget(Target(0)).status,
            OutputPreparationPublicationStatus::INVALID);
  EXPECT_EQ(collector.PublishGui(Gui(0)).status, OutputPreparationPublicationStatus::INVALID);

  auto target = Target();
  target.allocationWidth = 0;
  EXPECT_EQ(collector.PublishRenderTarget(target).status,
            OutputPreparationPublicationStatus::INVALID);
  auto gui = Gui();
  gui.sdrReferenceWhiteNits = std::numeric_limits<float>::quiet_NaN();
  EXPECT_EQ(collector.PublishGui(gui).status, OutputPreparationPublicationStatus::INVALID);
}

TEST(TestVideoOutputPreparationCollector, EveryComponentRejectsStalePublication)
{
  VideoOutputPreparationCollector collector;
  ASSERT_EQ(collector.PublishSurface(Surface(2)).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(collector.PublishImageDescription(Metadata(2)).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(collector.PublishRenderTarget(Target(2)).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(collector.PublishGui(Gui(2)).status, OutputPreparationPublicationStatus::PUBLISHED);
  EXPECT_EQ(collector.PublishSurface(Surface(1)).status, OutputPreparationPublicationStatus::STALE);
  EXPECT_EQ(collector.PublishImageDescription(Metadata(1)).status,
            OutputPreparationPublicationStatus::STALE);
  EXPECT_EQ(collector.PublishRenderTarget(Target(1)).status,
            OutputPreparationPublicationStatus::STALE);
  EXPECT_EQ(collector.PublishGui(Gui(1)).status, OutputPreparationPublicationStatus::STALE);
}

TEST(TestVideoOutputPreparationCollector, EqualRepublicationPreservesSemanticGeneration)
{
  VideoOutputPreparationCollector collector;
  PublishComplete(collector);
  const std::array unchanged{
      collector.PublishSurface(Surface(2)), collector.PublishImageDescription(Metadata(2)),
      collector.PublishRenderTarget(Target(2)), collector.PublishGui(Gui(2))};
  for (const auto& result : unchanged)
  {
    EXPECT_EQ(result.status, OutputPreparationPublicationStatus::UNCHANGED);
    EXPECT_EQ(result.semanticGeneration, 1U);
  }
  auto changed = Surface(3);
  changed.channelDepth = 12;
  EXPECT_EQ(collector.PublishSurface(changed).semanticGeneration, 2U);
}

TEST(TestVideoOutputPreparationCollector,
     MetadataResourceGenerationIsIndependentAndExactlyPropagated)
{
  VideoOutputPreparationCollector collector;
  PublishComplete(collector);

  const auto first = collector.Prepare(Authorization(), PqOutput(), 9);
  ASSERT_TRUE(first.IsValid());
  EXPECT_EQ(first.preparation.metadata.generation, 1U);
  EXPECT_EQ(first.preparation.metadata.preparedResourceGeneration, 101U);

  const auto replacement = collector.PublishImageDescription(Metadata(7, 9001));
  EXPECT_EQ(replacement.status, OutputPreparationPublicationStatus::UNCHANGED);
  EXPECT_EQ(replacement.semanticGeneration, 1U);

  const auto prepared = collector.Prepare(Authorization(), PqOutput(), 9);
  ASSERT_TRUE(prepared.IsValid());
  EXPECT_EQ(prepared.preparation.metadata.generation, 1U);
  EXPECT_EQ(prepared.preparation.metadata.preparedResourceGeneration, 9001U);
}

TEST(TestVideoOutputPreparationCollector,
     GuiResourceGenerationIsIndependentAndExactlyPropagated)
{
  VideoOutputPreparationCollector collector;
  PublishComplete(collector);

  auto firstGui = Gui(2);
  firstGui.preparedResourceGeneration = 701;
  ASSERT_EQ(collector.PublishGui(firstGui).status,
            OutputPreparationPublicationStatus::UNCHANGED);
  const auto first = collector.Prepare(Authorization(), PqOutput(), 9);
  ASSERT_TRUE(first.IsValid());
  EXPECT_EQ(first.preparation.gui.generation, 1U);
  EXPECT_EQ(first.preparation.gui.preparedResourceGeneration, 701U);

  auto replacementGui = Gui(7);
  replacementGui.preparedResourceGeneration = 702;
  const auto replacement = collector.PublishGui(replacementGui);
  EXPECT_EQ(replacement.status, OutputPreparationPublicationStatus::UNCHANGED);
  EXPECT_EQ(replacement.semanticGeneration, 1U);

  const auto replacementPrepared = collector.Prepare(Authorization(), PqOutput(), 9);
  ASSERT_TRUE(replacementPrepared.IsValid());
  EXPECT_EQ(replacementPrepared.preparation.gui.generation, 1U);
  EXPECT_EQ(replacementPrepared.preparation.gui.preparedResourceGeneration, 702U);
}

TEST(TestVideoOutputPreparationCollector,
     MetadataResourceGenerationValidationIsFailureAtomic)
{
  VideoOutputPreparationCollector collector;
  ASSERT_EQ(collector.PublishImageDescription(Metadata(5, 500)).status,
            OutputPreparationPublicationStatus::PUBLISHED);

  EXPECT_EQ(collector.PublishImageDescription(Metadata(6, 0)).status,
            OutputPreparationPublicationStatus::INVALID);
  EXPECT_EQ(collector.PublishImageDescription(Metadata(4, 400)).status,
            OutputPreparationPublicationStatus::STALE);
  EXPECT_EQ(collector.PublishImageDescription(Metadata(5, 501)).status,
            OutputPreparationPublicationStatus::STALE);

  ASSERT_EQ(collector.PublishSurface(Surface()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(collector.PublishRenderTarget(Target()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(collector.PublishGui(Gui()).status, OutputPreparationPublicationStatus::PUBLISHED);
  const auto prepared = collector.Prepare(Authorization(), PqOutput(), 9);
  ASSERT_TRUE(prepared.IsValid());
  EXPECT_EQ(prepared.preparation.metadata.generation, 1U);
  EXPECT_EQ(prepared.preparation.metadata.preparedResourceGeneration, 500U);
}

TEST(TestVideoOutputPreparationCollector,
     MetadataSemanticChangeAdvancesIndependentlyOfResourceGeneration)
{
  VideoOutputPreparationCollector collector;
  PublishComplete(collector);

  auto changed = Metadata(41, 7001);
  changed.staticMetadata = OutputPreparationSupport::UNSUPPORTED;
  const auto publication = collector.PublishImageDescription(changed);
  EXPECT_EQ(publication.status, OutputPreparationPublicationStatus::PUBLISHED);
  EXPECT_EQ(publication.semanticGeneration, 2U);

  const auto prepared = collector.Prepare(Authorization(), PqOutput(), 9);
  ASSERT_TRUE(prepared.IsValid());
  EXPECT_EQ(prepared.preparation.metadata.generation, 2U);
  EXPECT_EQ(prepared.preparation.metadata.preparedResourceGeneration, 7001U);
}

TEST(TestVideoOutputPreparationCollector, ComponentsAdvanceIndependently)
{
  VideoOutputPreparationCollector collector;
  PublishComplete(collector);
  auto metadata = Metadata(2);
  metadata.staticMetadata = OutputPreparationSupport::UNSUPPORTED;
  EXPECT_EQ(collector.PublishImageDescription(metadata).semanticGeneration, 2U);
  EXPECT_EQ(collector.PublishSurface(Surface(2)).semanticGeneration, 1U);
  const auto result = collector.Prepare(Authorization(), PqOutput(), 9);
  ASSERT_TRUE(result.IsValid());
  EXPECT_EQ(result.preparation.surface.generation, 1U);
  EXPECT_EQ(result.preparation.metadata.generation, 2U);
  EXPECT_EQ(result.preparation.target.generation, 1U);
  EXPECT_EQ(result.preparation.gui.generation, 1U);
}

TEST(TestVideoOutputPreparationCollector, TargetQualificationIsExactButNotSemantic)
{
  VideoOutputPreparationCollector collector;
  PublishComplete(collector);
  EXPECT_EQ(collector.Prepare(Authorization(), PqOutput(), 9).status,
            VideoOutputPreparationStatus::VALID);
  EXPECT_EQ(collector.Prepare(Authorization(20), PqOutput(), 9).status,
            VideoOutputPreparationStatus::STALE_RENDER_TARGET);
  EXPECT_EQ(collector.Prepare(Authorization(2, 20), PqOutput(), 9).status,
            VideoOutputPreparationStatus::STALE_RENDER_TARGET);
  auto wrongRenderer = Authorization();
  wrongRenderer.rendererGeneration = 20;
  EXPECT_EQ(collector.Prepare(wrongRenderer, PqOutput(), 9).status,
            VideoOutputPreparationStatus::STALE_RENDER_TARGET);
  EXPECT_EQ(collector.Prepare(Authorization(), PqOutput(), 10).status,
            VideoOutputPreparationStatus::STALE_RENDER_TARGET);

  const auto rebound = collector.PublishRenderTarget(Target(2, 20, 30));
  EXPECT_EQ(rebound.status, OutputPreparationPublicationStatus::UNCHANGED);
  EXPECT_EQ(rebound.semanticGeneration, 1U);
  EXPECT_TRUE(collector.Prepare(Authorization(20, 30), PqOutput(), 9).IsValid());
  EXPECT_EQ(collector.PublishRenderTarget(Target(1)).status,
            OutputPreparationPublicationStatus::STALE);
  EXPECT_TRUE(collector.Prepare(Authorization(20, 30), PqOutput(), 9).IsValid());

  auto resized = Target(3, 20, 30);
  resized.allocationWidth = 4096;
  EXPECT_EQ(collector.PublishRenderTarget(resized).semanticGeneration, 2U);
}

TEST(TestVideoOutputPreparationCollector, SemanticGenerationExhaustionIsFailureAtomic)
{
  constexpr auto maximum = std::numeric_limits<uint64_t>::max();
  for (int component = 0; component < 4; ++component)
  {
    VideoOutputPreparationCollector collector;
    PublishComplete(collector);
    collector.SetSemanticGenerationsForTest(
        component == 0 ? maximum : 1, component == 1 ? maximum : 1, component == 2 ? maximum : 1,
        component == 3 ? maximum : 1);
    const auto before = collector.Prepare(Authorization(), PqOutput(), 9);
    ASSERT_TRUE(before.IsValid());

    OutputPreparationPublicationResult exhausted;
    if (component == 0)
    {
      auto changed = Surface(2);
      changed.channelDepth = 12;
      exhausted = collector.PublishSurface(changed);
    }
    else if (component == 1)
    {
      auto changed = Metadata(2, 202);
      changed.staticMetadata = OutputPreparationSupport::UNSUPPORTED;
      exhausted = collector.PublishImageDescription(changed);
    }
    else if (component == 2)
    {
      auto changed = Target(2);
      changed.allocationWidth = 4096;
      exhausted = collector.PublishRenderTarget(changed);
    }
    else
    {
      auto changed = Gui(2);
      changed.sdrReferenceWhiteNits = 250.0F;
      exhausted = collector.PublishGui(changed);
    }
    EXPECT_EQ(exhausted.status, OutputPreparationPublicationStatus::GENERATION_EXHAUSTED);
    EXPECT_EQ(exhausted.semanticGeneration, maximum);

    const auto after = collector.Prepare(Authorization(), PqOutput(), 9);
    ASSERT_TRUE(after.IsValid());
    EXPECT_EQ(after.preparation.surface.channelDepth, before.preparation.surface.channelDepth);
    EXPECT_EQ(after.preparation.metadata.staticMetadata,
              before.preparation.metadata.staticMetadata);
    EXPECT_EQ(after.preparation.target.allocationWidth, before.preparation.target.allocationWidth);
    EXPECT_EQ(after.preparation.gui.sdrReferenceWhiteNits,
              before.preparation.gui.sdrReferenceWhiteNits);
    EXPECT_EQ(after.preparation.surface.generation, before.preparation.surface.generation);
    EXPECT_EQ(after.preparation.metadata.generation, before.preparation.metadata.generation);
    EXPECT_EQ(after.preparation.metadata.preparedResourceGeneration,
              before.preparation.metadata.preparedResourceGeneration);
    EXPECT_EQ(after.preparation.target.generation, before.preparation.target.generation);
    EXPECT_EQ(after.preparation.gui.generation, before.preparation.gui.generation);
  }
}

TEST(TestVideoOutputPreparationCollector, BuildsCoherentSdrAndPqDeterministically)
{
  VideoOutputPreparationCollector collector;
  PublishComplete(collector);
  const auto first = collector.Prepare(Authorization(), PqOutput(), 9);
  const auto second = collector.Prepare(Authorization(), PqOutput(), 9);
  ASSERT_TRUE(first.IsValid());
  ASSERT_TRUE(second.IsValid());
  EXPECT_EQ(first.preparation.surface.generation, second.preparation.surface.generation);
  EXPECT_EQ(first.preparation.metadata.generation, second.preparation.metadata.generation);
  EXPECT_EQ(first.preparation.target.generation, second.preparation.target.generation);
  EXPECT_EQ(first.preparation.gui.generation, second.preparation.gui.generation);

  VideoOutputPreparationCollector sdr;
  auto surface = Surface();
  surface.encoding = OutputSurfaceEncoding::SDR;
  surface.channelDepth = 8;
  auto metadata = Metadata();
  metadata.encoding = OutputSurfaceEncoding::SDR;
  metadata.primaries = OutputColorPrimaries::BT709;
  metadata.transfer = OutputColorTransfer::SDR;
  auto target = Target();
  target.encoding = OutputEncoding::SDR_BT709;
  auto gui = Gui();
  gui.encoding = GuiCompositeEncoding::SDR_DIRECT;
  ASSERT_EQ(sdr.PublishSurface(surface).status, OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(sdr.PublishImageDescription(metadata).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(sdr.PublishRenderTarget(target).status, OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(sdr.PublishGui(gui).status, OutputPreparationPublicationStatus::PUBLISHED);
  EXPECT_TRUE(sdr.Prepare(Authorization(), SdrOutput(), 9).IsValid());
}

TEST(TestVideoOutputPreparationAuthority, SharesCollectorHistoryAcrossParticipants)
{
  VideoOutputPreparationAuthority authority;
  ASSERT_EQ(authority.PublishSurface(Surface()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(authority.PublishImageDescription(Metadata()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(authority.PublishRenderTarget(Target()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(authority.PublishGui(Gui()).status, OutputPreparationPublicationStatus::PUBLISHED);

  EXPECT_EQ(authority.StoredComponentCount(), 4U);
  EXPECT_TRUE(authority.Prepare(Authorization(), PqOutput(), 9).IsValid());
}

TEST(TestVideoOutputPreparationAuthority, RetainedPqMetadataRequiresCompleteEquivalentTuple)
{
  VideoOutputPreparationAuthority original;
  ASSERT_EQ(original.PublishSurface(Surface()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(original.PublishImageDescription(Metadata()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(original.PublishRenderTarget(Target()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(original.PublishGui(Gui()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  const auto auth = Authorization();
  const VideoOutputPolicyContract policy{PqOutput(), 6, 7, 8, std::nullopt};
  const auto previous = original.Prepare(auth, policy.desiredOutput, 9);
  ASSERT_TRUE(previous.IsValid());
  const auto committed = BuildVideoOutputContracts(policy, previous.preparation);
  ASSERT_TRUE(committed.IsValid());

  VideoOutputPreparationAuthority recovered;
  ASSERT_EQ(recovered.PublishSurface(Surface()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(recovered.PublishRenderTarget(Target()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  auto metadata = Metadata();
  const RetainedRuntimeMetadataIdentity identity{{30}, {{12}, 5}, {19}};
  metadata.retainedRuntimeMetadata = identity;
  EXPECT_EQ(recovered.PublishImageDescription(metadata).status,
            OutputPreparationPublicationStatus::INVALID);
  EXPECT_FALSE(recovered.PublishRetainedRuntimeMetadata(
      metadata, auth, policy, 9, committed.contracts));
  EXPECT_EQ(recovered.StoredComponentCount(), 2U);
  ASSERT_EQ(recovered.PublishGui(Gui()).status, OutputPreparationPublicationStatus::PUBLISHED);
  auto changed = committed.contracts;
  ++changed.outputWidth;
  EXPECT_FALSE(recovered.PublishRetainedRuntimeMetadata(metadata, auth, policy, 9, changed));
  EXPECT_EQ(recovered.StoredComponentCount(), 3U);
  auto invalid = metadata;
  invalid.retainedRuntimeMetadata->token = {};
  EXPECT_FALSE(recovered.PublishRetainedRuntimeMetadata(
      invalid, auth, policy, 9, committed.contracts));
  EXPECT_EQ(recovered.StoredComponentCount(), 3U);
  ASSERT_TRUE(recovered.PublishRetainedRuntimeMetadata(metadata, auth, policy, 9,
                                                        committed.contracts));
  const auto prepared = recovered.Prepare(auth, policy.desiredOutput, 9);
  ASSERT_TRUE(prepared.IsValid());
  EXPECT_EQ(prepared.preparation.metadata.retainedRuntimeMetadata, std::optional{identity});
  EXPECT_EQ(prepared.preparation.metadata.preparedResourceGeneration,
            metadata.preparedResourceGeneration);
  EXPECT_FALSE(recovered.PublishRetainedRuntimeMetadata(metadata, auth, policy, 9,
                                                         committed.contracts));
  EXPECT_EQ(recovered.StoredComponentCount(), 4U);
}

TEST(TestVideoOutputPreparationAuthority, RetainedPqTimelineTargetRequiresCompleteExactTuple)
{
  VideoOutputPreparationAuthority original;
  ASSERT_EQ(original.PublishSurface(Surface()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(original.PublishImageDescription(Metadata()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(original.PublishRenderTarget(Target()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(original.PublishGui(Gui()).status, OutputPreparationPublicationStatus::PUBLISHED);
  const auto priorAuth = Authorization();
  const VideoOutputPolicyContract policy{PqOutput(), 6, 7, 8, std::nullopt};
  const auto previous = original.Prepare(priorAuth, policy.desiredOutput, 9);
  ASSERT_TRUE(previous.IsValid());
  const auto committed = BuildVideoOutputContracts(policy, previous.preparation);
  ASSERT_TRUE(committed.IsValid());

  VideoOutputPreparationAuthority recovered;
  ASSERT_EQ(recovered.PublishSurface(Surface()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(recovered.PublishGui(Gui()).status, OutputPreparationPublicationStatus::PUBLISHED);
  auto metadata = Metadata();
  metadata.retainedRuntimeMetadata = RetainedRuntimeMetadataIdentity{{30}, {{12}, 5}, {19}};
  auto auth = Authorization(9, 10);
  auth.identity.timelineGeneration = 5;
  auto target = Target();
  target.identity = auth.identity;
  target.handle = auth.handle;
  auto wrong = target;
  wrong.identity.sequence++;
  EXPECT_FALSE(recovered.PublishRetainedPqTimelineOutput(
      wrong, metadata, auth, policy, 9, committed.contracts));
  EXPECT_EQ(recovered.StoredComponentCount(), 2U);
  auto changed = committed.contracts;
  ++changed.outputWidth;
  EXPECT_FALSE(recovered.PublishRetainedPqTimelineOutput(
      target, metadata, auth, policy, 9, changed));
  EXPECT_EQ(recovered.StoredComponentCount(), 2U);
  ASSERT_TRUE(recovered.PublishRetainedPqTimelineOutput(
      target, metadata, auth, policy, 9, committed.contracts));
  EXPECT_TRUE(recovered.Prepare(auth, policy.desiredOutput, 9).IsValid());
  EXPECT_EQ(recovered.StoredComponentCount(), 4U);
  EXPECT_FALSE(recovered.PublishRetainedPqTimelineOutput(
      target, metadata, auth, policy, 9, committed.contracts));
}

TEST(TestVideoOutputPreparationAuthority, EquivalentRepublishAndSingleComponentChangeAreScoped)
{
  VideoOutputPreparationAuthority authority;
  ASSERT_EQ(authority.PublishSurface(Surface()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(authority.PublishImageDescription(Metadata()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(authority.PublishRenderTarget(Target()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(authority.PublishGui(Gui()).status, OutputPreparationPublicationStatus::PUBLISHED);

  const auto initial = authority.Prepare(Authorization(), PqOutput(), 9);
  ASSERT_TRUE(initial.IsValid());

  EXPECT_EQ(authority.PublishSurface(Surface()).status,
            OutputPreparationPublicationStatus::UNCHANGED);
  const auto equivalent = authority.Prepare(Authorization(), PqOutput(), 9);
  ASSERT_TRUE(equivalent.IsValid());
  EXPECT_EQ(equivalent.preparation.surface.generation,
            initial.preparation.surface.generation);
  EXPECT_EQ(equivalent.preparation.metadata.generation,
            initial.preparation.metadata.generation);
  EXPECT_EQ(equivalent.preparation.target.generation,
            initial.preparation.target.generation);
  EXPECT_EQ(equivalent.preparation.gui.generation, initial.preparation.gui.generation);

  auto changedSurface = Surface(2);
  changedSurface.channelDepth = 12;
  ASSERT_EQ(authority.PublishSurface(changedSurface).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  const auto changed = authority.Prepare(Authorization(), PqOutput(), 9);
  ASSERT_TRUE(changed.IsValid());
  EXPECT_GT(changed.preparation.surface.generation,
            initial.preparation.surface.generation);
  EXPECT_EQ(changed.preparation.metadata.generation,
            initial.preparation.metadata.generation);
  EXPECT_EQ(changed.preparation.target.generation,
            initial.preparation.target.generation);
  EXPECT_EQ(changed.preparation.gui.generation, initial.preparation.gui.generation);
}

TEST(TestVideoOutputPreparationAuthority,
     RuntimeReplacementUsesApplicationLifetimeRenderTargetPublicationOrdering)
{
  VideoOutputPreparationAuthority authority;
  auto generation2 = Target(0);
  generation2.publicationGeneration = 0;
  generation2.systemNeutral = true;
  generation2.identity = {};
  generation2.handle = RenderFrameHandle::ReservedPresentation();
  generation2.allocationWidth = 2259;
  generation2.allocationHeight = 1271;
  generation2.encoding = OutputEncoding::SDR_BT709;
  generation2.executionContextGeneration = 101;

  const auto publishedGeneration2 = authority.PublishNextRenderTarget(generation2);
  ASSERT_EQ(publishedGeneration2.status, OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(publishedGeneration2.publicationGeneration, 1U);

  auto generation3 = generation2;
  generation3.allocationWidth = 3840;
  generation3.allocationHeight = 2161;
  generation3.executionContextGeneration = 202;
  // This is the former Wayland behavior: reusing generation 1 for changed facts is stale.
  generation3.publicationGeneration = publishedGeneration2.publicationGeneration;
  EXPECT_EQ(authority.PublishRenderTarget(generation3).status,
            OutputPreparationPublicationStatus::STALE);

  const auto publishedGeneration3 = authority.PublishNextRenderTarget(generation3);
  EXPECT_EQ(publishedGeneration3.status, OutputPreparationPublicationStatus::PUBLISHED);
  EXPECT_EQ(publishedGeneration3.publicationGeneration, 2U);

  // Drawable generations are not the publication sequence. A retry for the same drawable can
  // legitimately carry new execution facts and receives a fresh authority-issued value.
  auto sameDrawableRetry = generation3;
  sameDrawableRetry.executionContextGeneration = 303;
  const auto retry = authority.PublishNextRenderTarget(sameDrawableRetry);
  EXPECT_EQ(retry.status, OutputPreparationPublicationStatus::UNCHANGED);
  EXPECT_EQ(retry.publicationGeneration, 3U);

  // The existing explicit API retains equal-generation idempotence and stale rejection.
  sameDrawableRetry.publicationGeneration = retry.publicationGeneration;
  EXPECT_EQ(authority.PublishRenderTarget(sameDrawableRetry).status,
            OutputPreparationPublicationStatus::UNCHANGED);
  auto changedAtSameGeneration = sameDrawableRetry;
  changedAtSameGeneration.publicationGeneration = retry.publicationGeneration;
  changedAtSameGeneration.allocationWidth = 2259;
  EXPECT_EQ(authority.PublishRenderTarget(changedAtSameGeneration).status,
            OutputPreparationPublicationStatus::STALE);
  auto older = sameDrawableRetry;
  older.publicationGeneration = 1;
  EXPECT_EQ(authority.PublishRenderTarget(older).status, OutputPreparationPublicationStatus::STALE);
}

TEST(TestVideoOutputPreparationCollector, FullyProvenCoherentHlgSucceeds)
{
  VideoOutputPreparationCollector collector;
  ASSERT_EQ(collector.PublishSurface(HlgSurface()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(collector.PublishImageDescription(HlgMetadata()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(collector.PublishRenderTarget(HlgTarget()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(collector.PublishGui(HlgGui()).status, OutputPreparationPublicationStatus::PUBLISHED);
  EXPECT_TRUE(collector.Prepare(Authorization(), HlgOutput(), 9).IsValid());
}

TEST(TestVideoOutputPreparationCollector, HlgRequiresEveryIndependentProof)
{
  for (int component = 0; component < 4; ++component)
  {
    VideoOutputPreparationCollector collector;
    auto surface = HlgSurface();
    auto metadata = HlgMetadata();
    auto target = HlgTarget();
    auto gui = HlgGui();
    if (component == 0)
      surface.nativeHlg = OutputPreparationSupport::UNSUPPORTED;
    else if (component == 1)
      metadata.nativeHlg = OutputPreparationSupport::UNSUPPORTED;
    else if (component == 2)
      target.nativeHlg = OutputPreparationSupport::UNSUPPORTED;
    else
      gui.nativeHlg = OutputPreparationSupport::UNSUPPORTED;
    ASSERT_EQ(collector.PublishSurface(surface).status,
              OutputPreparationPublicationStatus::PUBLISHED);
    ASSERT_EQ(collector.PublishImageDescription(metadata).status,
              OutputPreparationPublicationStatus::PUBLISHED);
    ASSERT_EQ(collector.PublishRenderTarget(target).status,
              OutputPreparationPublicationStatus::PUBLISHED);
    ASSERT_EQ(collector.PublishGui(gui).status, OutputPreparationPublicationStatus::PUBLISHED);
    EXPECT_EQ(collector.Prepare(Authorization(), HlgOutput(), 9).status,
              VideoOutputPreparationStatus::NATIVE_HLG_UNSUPPORTED);
  }
}

TEST(TestVideoOutputPreparationCollector, RejectsStaticMetadataCapabilityMismatch)
{
  VideoOutputPreparationCollector collector;
  PublishComplete(collector);

  auto metadata = Metadata(2);
  metadata.staticMetadata = OutputPreparationSupport::UNSUPPORTED;
  ASSERT_EQ(collector.PublishImageDescription(metadata).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  auto pq = PqOutput();
  pq.outputSignal = {OutputStaticMetadataDecision::PRESERVE_EQUIVALENT_SOURCE,
                     OutputMetadataEquivalence::PROVEN_SOURCE,
                     {{}, VideoContentLightMetadata{1000, 400}}};
  EXPECT_EQ(collector.Prepare(Authorization(), pq, 9).status,
            VideoOutputPreparationStatus::STATIC_METADATA_UNSUPPORTED);
}

TEST(TestVideoOutputPreparationCollector, UnavailableComponentsAreTyped)
{
  constexpr std::array expected{VideoOutputPreparationStatus::UNSUPPORTED_SURFACE,
                                VideoOutputPreparationStatus::UNSUPPORTED_OUTPUT_METADATA,
                                VideoOutputPreparationStatus::UNSUPPORTED_RENDER_TARGET,
                                VideoOutputPreparationStatus::UNSUPPORTED_GUI};
  for (int component = 0; component < 4; ++component)
  {
    VideoOutputPreparationCollector collector;
    auto surface = Surface();
    auto metadata = Metadata();
    auto target = Target();
    auto gui = Gui();
    if (component == 0)
      surface.availability = OutputPreparationAvailability::UNSUPPORTED;
    else if (component == 1)
      metadata.availability = OutputPreparationAvailability::UNSUPPORTED;
    else if (component == 2)
      target.availability = OutputPreparationAvailability::UNSUPPORTED;
    else
      gui.availability = OutputPreparationAvailability::UNSUPPORTED;
    ASSERT_EQ(collector.PublishSurface(surface).status,
              OutputPreparationPublicationStatus::PUBLISHED);
    ASSERT_EQ(collector.PublishImageDescription(metadata).status,
              OutputPreparationPublicationStatus::PUBLISHED);
    ASSERT_EQ(collector.PublishRenderTarget(target).status,
              OutputPreparationPublicationStatus::PUBLISHED);
    ASSERT_EQ(collector.PublishGui(gui).status, OutputPreparationPublicationStatus::PUBLISHED);
    EXPECT_EQ(collector.Prepare(Authorization(), PqOutput(), 9).status, expected[component]);
  }
}


TEST(TestVideoOutputPreparationCollector,
     ExactFrameRequalificationNeedsLogicalPublicationOrdering)
{
  VideoOutputPreparationCollector collector;

  ASSERT_EQ(collector.PublishSurface(Surface()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(collector.PublishImageDescription(Metadata()).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(collector.PublishGui(Gui()).status,
            OutputPreparationPublicationStatus::PUBLISHED);

  const auto first = Target(10, 2, 3);
  const auto firstResult = collector.PublishRenderTarget(first);
  ASSERT_EQ(firstResult.status, OutputPreparationPublicationStatus::PUBLISHED);
  EXPECT_EQ(firstResult.semanticGeneration, 1U);
  EXPECT_TRUE(
      collector.Prepare(Authorization(2, 3), PqOutput(), first.executionContextGeneration)
          .IsValid());

  const auto samePhysicalNewFrameSameOrdering = Target(10, 22, 33);
  const auto stale =
      collector.PublishRenderTarget(samePhysicalNewFrameSameOrdering);
  EXPECT_EQ(stale.status, OutputPreparationPublicationStatus::STALE);
  EXPECT_EQ(stale.semanticGeneration, 1U);

  EXPECT_TRUE(
      collector.Prepare(Authorization(2, 3), PqOutput(), first.executionContextGeneration)
          .IsValid());

  auto samePhysicalNewFrameNewOrdering = samePhysicalNewFrameSameOrdering;
  samePhysicalNewFrameNewOrdering.publicationGeneration = 11;
  const auto requalified =
      collector.PublishRenderTarget(samePhysicalNewFrameNewOrdering);

  // Exact presentation authority changed, but target semantics/physical facts did not.
  // Collector ordering advances while semantic generation remains stable.
  EXPECT_EQ(requalified.status, OutputPreparationPublicationStatus::UNCHANGED);
  EXPECT_EQ(requalified.semanticGeneration, 1U);
  EXPECT_TRUE(
      collector
          .Prepare(Authorization(22, 33), PqOutput(),
                   samePhysicalNewFrameNewOrdering.executionContextGeneration)
          .IsValid());
}


} // namespace KODI::VIDEO


namespace
{
using namespace KODI::VIDEO;

OutputSurfacePreparationProducerFacts ProducerSurfaceFacts()
{
  OutputSurfacePreparationProducerFacts facts;
  facts.availability = OutputPreparationAvailability::AVAILABLE;
  facts.encoding = OutputSurfaceEncoding::PQ;
  facts.channelDepth = 10;
  facts.range = OutputColorRange::FULL;
  facts.nativeHlg = OutputPreparationSupport::UNSUPPORTED;
  return facts;
}

VideoRenderTargetPreparationProducerFacts ProducerTargetFacts()
{
  VideoRenderTargetPreparationProducerFacts facts;
  facts.availability = OutputPreparationAvailability::AVAILABLE;
  facts.executionContextGeneration = 11;
  facts.encoding = OutputEncoding::PQ_BT2020;
  facts.range = OutputColorRange::FULL;
  facts.allocationWidth = 3840;
  facts.allocationHeight = 2160;
  facts.format = VideoRenderTargetFormat::RGBA16_FLOAT;
  facts.nativeHlg = OutputPreparationSupport::UNSUPPORTED;
  return facts;
}

GuiCompositePreparationProducerFacts ProducerGuiFacts()
{
  GuiCompositePreparationProducerFacts facts;
  facts.availability = OutputPreparationAvailability::AVAILABLE;
  facts.encoding = GuiCompositeEncoding::SDR_IN_PQ;
  facts.sdrReferenceWhiteNits = 203.0F;
  facts.range = OutputColorRange::FULL;
  facts.nativeHlg = OutputPreparationSupport::UNSUPPORTED;
  return facts;
}
} // unnamed namespace

TEST(TestOutputPreparationProducerState, FirstUnchangedAndForcedLifetimeAreIndependent)
{
  OutputPreparationProducerState<OutputSurfacePreparationProducerFacts> state;
  const auto facts = ProducerSurfaceFacts();

  const auto first = state.Publish(facts);
  EXPECT_EQ(first.status, OutputPreparationProducerPublicationStatus::PUBLISHED);
  EXPECT_EQ(first.publicationGeneration, 1U);
  const auto firstSnapshot = state.GetSnapshot();
  ASSERT_TRUE(firstSnapshot.IsValid());
  EXPECT_EQ(firstSnapshot.publicationGeneration, 1U);

  const auto unchanged = state.Publish(facts);
  EXPECT_EQ(unchanged.status, OutputPreparationProducerPublicationStatus::UNCHANGED);
  EXPECT_EQ(unchanged.publicationGeneration, 1U);

  const auto forced = state.Publish(
      facts, OutputPreparationProducerPublicationMode::NEW_PHYSICAL_LIFETIME);
  EXPECT_EQ(forced.status, OutputPreparationProducerPublicationStatus::PUBLISHED);
  EXPECT_EQ(forced.publicationGeneration, 2U);
  EXPECT_EQ(state.GetSnapshot().publicationGeneration, 2U);
}

TEST(TestOutputPreparationProducerState, SemanticChangeAdvancesAndOldCopyRemainsImmutable)
{
  OutputPreparationProducerState<VideoRenderTargetPreparationProducerFacts> state;
  const auto first = state.Publish(ProducerTargetFacts());
  ASSERT_EQ(first.status, OutputPreparationProducerPublicationStatus::PUBLISHED);

  const auto copied = state.GetSnapshot();
  ASSERT_TRUE(copied.IsValid());
  EXPECT_EQ(copied.facts.allocationWidth, 3840U);

  auto resized = ProducerTargetFacts();
  resized.allocationWidth = 4096;
  const auto changed = state.Publish(resized);
  EXPECT_EQ(changed.status, OutputPreparationProducerPublicationStatus::PUBLISHED);
  EXPECT_EQ(changed.publicationGeneration, 2U);
  EXPECT_EQ(state.GetSnapshot().facts.allocationWidth, 4096U);
  EXPECT_EQ(copied.publicationGeneration, 1U);
  EXPECT_EQ(copied.facts.allocationWidth, 3840U);
}

TEST(TestOutputPreparationProducerState, InvalidPublicationIsFailureAtomic)
{
  OutputPreparationProducerState<GuiCompositePreparationProducerFacts> state;
  ASSERT_EQ(state.Publish(ProducerGuiFacts()).status,
            OutputPreparationProducerPublicationStatus::PUBLISHED);
  const auto before = state.GetSnapshot();

  auto invalid = ProducerGuiFacts();
  invalid.sdrReferenceWhiteNits = 0.0F;
  const auto result = state.Publish(invalid);
  EXPECT_EQ(result.status, OutputPreparationProducerPublicationStatus::INVALID);

  const auto after = state.GetSnapshot();
  EXPECT_EQ(after.publicationGeneration, before.publicationGeneration);
  EXPECT_TRUE(after.facts == before.facts);
}

TEST(TestOutputPreparationProducerState, GenerationExhaustionIsFailureAtomic)
{
  OutputPreparationProducerState<OutputSurfacePreparationProducerFacts> state;
  ASSERT_EQ(state.Publish(ProducerSurfaceFacts()).status,
            OutputPreparationProducerPublicationStatus::PUBLISHED);
  state.SetPublicationGenerationForTest(std::numeric_limits<uint64_t>::max());
  const auto before = state.GetSnapshot();

  auto changed = ProducerSurfaceFacts();
  changed.channelDepth = 12;
  const auto result = state.Publish(changed);
  EXPECT_EQ(result.status,
            OutputPreparationProducerPublicationStatus::GENERATION_EXHAUSTED);
  EXPECT_EQ(result.publicationGeneration, std::numeric_limits<uint64_t>::max());

  const auto after = state.GetSnapshot();
  EXPECT_EQ(after.publicationGeneration, before.publicationGeneration);
  EXPECT_TRUE(after.facts == before.facts);
}

TEST(TestOutputPreparationProducerState, BaseInterfacesExposeBoundedCompatibilitySnapshots)
{
  static_assert(std::is_same_v<
                decltype(std::declval<const CBaseRenderer&>()
                             .GetOutputPreparationRenderTargetSnapshot()),
                VideoRenderTargetPreparationProducerSnapshot>);
  static_assert(std::is_same_v<
                decltype(std::declval<const CWinSystemBase&>()
                             .GetOutputPreparationSurfaceSnapshot()),
                OutputSurfacePreparationProducerSnapshot>);
  static_assert(std::is_same_v<
                decltype(std::declval<const CWinSystemBase&>()
                             .GetOutputPreparationGuiSnapshot()),
                GuiCompositePreparationProducerSnapshot>);
  SUCCEED();
}
TEST(TestOutputPreparationSurfaceOwner, PhysicalReplacementIsIncompleteUntilCommit)
{
  using namespace KODI::VIDEO;

  OutputSurfacePreparationProducerOwner owner;
  const auto first = owner.BeginPhysicalLifetime(OutputSurfaceEncoding::PQ);
  ASSERT_EQ(first.status, OutputPreparationProducerPublicationStatus::PUBLISHED);

  const auto incomplete = owner.GetSnapshot();
  ASSERT_TRUE(incomplete.IsValid());
  EXPECT_EQ(incomplete.facts.availability, OutputPreparationAvailability::INCOMPLETE);
  EXPECT_EQ(incomplete.facts.encoding, OutputSurfaceEncoding::PQ);
  EXPECT_FALSE(incomplete.facts.range.has_value());

  const auto available = owner.PublishAvailable(
      OutputSurfaceEncoding::PQ, 10, OutputColorRange::FULL);
  ASSERT_EQ(available.status, OutputPreparationProducerPublicationStatus::PUBLISHED);
  EXPECT_GT(available.publicationGeneration, first.publicationGeneration);

  const auto committed = owner.GetSnapshot();
  EXPECT_EQ(committed.facts.availability, OutputPreparationAvailability::AVAILABLE);
  EXPECT_EQ(committed.facts.channelDepth, 10);
  ASSERT_TRUE(committed.facts.range.has_value());
  EXPECT_EQ(*committed.facts.range, OutputColorRange::FULL);
}

TEST(TestOutputPreparationSurfaceOwner, RetirementCannotLeaveOldAvailableFactsCurrent)
{
  using namespace KODI::VIDEO;

  OutputSurfacePreparationProducerOwner owner;
  ASSERT_EQ(owner.BeginPhysicalLifetime(OutputSurfaceEncoding::SDR).status,
            OutputPreparationProducerPublicationStatus::PUBLISHED);
  ASSERT_EQ(owner.PublishAvailable(
                      OutputSurfaceEncoding::SDR, 8, OutputColorRange::LIMITED)
                .status,
            OutputPreparationProducerPublicationStatus::PUBLISHED);

  const auto available = owner.GetSnapshot();
  const auto retired = owner.RetirePhysicalLifetime();
  ASSERT_EQ(retired.status, OutputPreparationProducerPublicationStatus::PUBLISHED);
  EXPECT_GT(retired.publicationGeneration, available.publicationGeneration);

  const auto snapshot = owner.GetSnapshot();
  EXPECT_EQ(snapshot.facts.availability, OutputPreparationAvailability::INCOMPLETE);
  EXPECT_EQ(snapshot.facts.channelDepth, 0);
  EXPECT_FALSE(snapshot.facts.range.has_value());

  const auto repeated = owner.RetirePhysicalLifetime();
  EXPECT_EQ(repeated.status, OutputPreparationProducerPublicationStatus::UNCHANGED);
  EXPECT_EQ(repeated.publicationGeneration, snapshot.publicationGeneration);
}

TEST(TestOutputPreparationRenderTargetOwner, PhysicalReplacementIsIncompleteUntilCommit)
{
  using namespace KODI::VIDEO;

  VideoRenderTargetPreparationProducerOwner owner;
  const auto begun = owner.BeginPhysicalLifetime(11, OutputEncoding::PQ_BT2020);
  ASSERT_EQ(begun.status, OutputPreparationProducerPublicationStatus::PUBLISHED);

  const auto incomplete = owner.GetSnapshot();
  ASSERT_TRUE(incomplete.IsValid());
  EXPECT_EQ(incomplete.facts.availability, OutputPreparationAvailability::INCOMPLETE);
  EXPECT_EQ(incomplete.facts.executionContextGeneration, 11U);
  EXPECT_EQ(incomplete.facts.encoding, OutputEncoding::PQ_BT2020);
  EXPECT_EQ(incomplete.facts.allocationWidth, 0U);
  EXPECT_EQ(incomplete.facts.allocationHeight, 0U);
  EXPECT_FALSE(incomplete.facts.range.has_value());

  const auto available = owner.PublishAvailable(
      11, OutputEncoding::PQ_BT2020, OutputColorRange::FULL, 3840, 2160);
  ASSERT_EQ(available.status, OutputPreparationProducerPublicationStatus::PUBLISHED);
  EXPECT_GT(available.publicationGeneration, begun.publicationGeneration);

  const auto committed = owner.GetSnapshot();
  ASSERT_TRUE(committed.IsValid());
  EXPECT_EQ(committed.facts.availability, OutputPreparationAvailability::AVAILABLE);
  EXPECT_EQ(committed.facts.executionContextGeneration, 11U);
  EXPECT_EQ(committed.facts.encoding, OutputEncoding::PQ_BT2020);
  ASSERT_TRUE(committed.facts.range.has_value());
  EXPECT_EQ(*committed.facts.range, OutputColorRange::FULL);
  EXPECT_EQ(committed.facts.allocationWidth, 3840U);
  EXPECT_EQ(committed.facts.allocationHeight, 2160U);
  EXPECT_EQ(committed.facts.format, VideoRenderTargetFormat::RGBA16_FLOAT);
}

TEST(TestOutputPreparationRenderTargetOwner,
     EquivalentConsecutiveFramesDoNotCreateAnotherPhysicalLifetime)
{
  using namespace KODI::VIDEO;

  VideoRenderTargetPreparationProducerOwner owner;
  ASSERT_EQ(owner.BeginPhysicalLifetime(17, OutputEncoding::PQ_BT2020).status,
            OutputPreparationProducerPublicationStatus::PUBLISHED);
  ASSERT_EQ(owner.PublishAvailable(
                      17, OutputEncoding::PQ_BT2020, OutputColorRange::FULL, 1920, 1080)
                .status,
            OutputPreparationProducerPublicationStatus::PUBLISHED);

  const auto first = owner.GetSnapshot();
  const auto repeated = owner.PublishAvailable(
      17, OutputEncoding::PQ_BT2020, OutputColorRange::FULL, 1920, 1080);
  EXPECT_EQ(repeated.status, OutputPreparationProducerPublicationStatus::UNCHANGED);
  EXPECT_EQ(repeated.publicationGeneration, first.publicationGeneration);

  const auto semanticOnly = owner.PublishAvailable(
      17, OutputEncoding::SDR_BT709, OutputColorRange::FULL, 1920, 1080);
  EXPECT_EQ(semanticOnly.status, OutputPreparationProducerPublicationStatus::PUBLISHED);
  EXPECT_EQ(owner.GetSnapshot().facts.availability, OutputPreparationAvailability::AVAILABLE);
  EXPECT_EQ(owner.GetSnapshot().facts.executionContextGeneration, 17U);
  EXPECT_EQ(owner.GetSnapshot().facts.encoding, OutputEncoding::SDR_BT709);
}

TEST(TestOutputPreparationRenderTargetOwner,
     ExplicitPhysicalReplacementForcesGenerationWithEqualFacts)
{
  using namespace KODI::VIDEO;

  VideoRenderTargetPreparationProducerOwner owner;
  ASSERT_EQ(owner.BeginPhysicalLifetime(23, OutputEncoding::PQ_BT2020).status,
            OutputPreparationProducerPublicationStatus::PUBLISHED);
  ASSERT_EQ(owner.PublishAvailable(
                      23, OutputEncoding::PQ_BT2020, OutputColorRange::FULL, 3840, 2160)
                .status,
            OutputPreparationProducerPublicationStatus::PUBLISHED);
  const auto first = owner.GetSnapshot();

  const auto replacing = owner.BeginPhysicalLifetime(23, OutputEncoding::PQ_BT2020);
  ASSERT_EQ(replacing.status, OutputPreparationProducerPublicationStatus::PUBLISHED);
  EXPECT_GT(replacing.publicationGeneration, first.publicationGeneration);
  EXPECT_EQ(owner.GetSnapshot().facts.availability, OutputPreparationAvailability::INCOMPLETE);

  const auto replacement = owner.PublishAvailable(
      23, OutputEncoding::PQ_BT2020, OutputColorRange::FULL, 3840, 2160);
  EXPECT_EQ(replacement.status, OutputPreparationProducerPublicationStatus::PUBLISHED);
  EXPECT_EQ(owner.GetSnapshot().facts.availability, OutputPreparationAvailability::AVAILABLE);
}

TEST(TestOutputPreparationRenderTargetOwner, RetirementClearsExactPhysicalFacts)
{
  using namespace KODI::VIDEO;

  VideoRenderTargetPreparationProducerOwner owner;
  ASSERT_EQ(owner.BeginPhysicalLifetime(29, OutputEncoding::HLG_BT2020).status,
            OutputPreparationProducerPublicationStatus::PUBLISHED);
  ASSERT_EQ(owner.PublishAvailable(
                      29, OutputEncoding::HLG_BT2020, OutputColorRange::FULL, 2560, 1440)
                .status,
            OutputPreparationProducerPublicationStatus::PUBLISHED);

  const auto retired = owner.RetirePhysicalLifetime();
  ASSERT_EQ(retired.status, OutputPreparationProducerPublicationStatus::PUBLISHED);

  const auto snapshot = owner.GetSnapshot();
  EXPECT_EQ(snapshot.facts.availability, OutputPreparationAvailability::INCOMPLETE);
  EXPECT_EQ(snapshot.facts.executionContextGeneration, 0U);
  EXPECT_EQ(snapshot.facts.encoding, OutputEncoding::INVALID);
  EXPECT_FALSE(snapshot.facts.range.has_value());
  EXPECT_EQ(snapshot.facts.allocationWidth, 0U);
  EXPECT_EQ(snapshot.facts.allocationHeight, 0U);

  const auto repeated = owner.RetirePhysicalLifetime();
  EXPECT_EQ(repeated.status, OutputPreparationProducerPublicationStatus::UNCHANGED);
  EXPECT_EQ(repeated.publicationGeneration, snapshot.publicationGeneration);
}

TEST(TestOutputPreparationGuiOwner, PhysicalReplacementIsIncompleteUntilCommit)
{
  using namespace KODI::VIDEO;

  GuiCompositePreparationProducerOwner owner;
  const auto begun = owner.BeginPhysicalLifetime(GuiCompositeEncoding::SDR_IN_PQ);
  ASSERT_EQ(begun.status, OutputPreparationProducerPublicationStatus::PUBLISHED);

  const auto incomplete = owner.GetSnapshot();
  ASSERT_TRUE(incomplete.IsValid());
  EXPECT_EQ(incomplete.facts.availability, OutputPreparationAvailability::INCOMPLETE);
  EXPECT_EQ(incomplete.facts.encoding, GuiCompositeEncoding::SDR_IN_PQ);
  EXPECT_EQ(incomplete.facts.sdrReferenceWhiteNits, 0.0F);
  EXPECT_FALSE(incomplete.facts.range.has_value());

  const auto available = owner.PublishAvailable(
      GuiCompositeEncoding::SDR_IN_PQ, 203.0F, OutputColorRange::FULL);
  ASSERT_EQ(available.status, OutputPreparationProducerPublicationStatus::PUBLISHED);
  EXPECT_GT(available.publicationGeneration, begun.publicationGeneration);

  const auto committed = owner.GetSnapshot();
  ASSERT_TRUE(committed.IsValid());
  EXPECT_EQ(committed.facts.availability, OutputPreparationAvailability::AVAILABLE);
  EXPECT_EQ(committed.facts.encoding, GuiCompositeEncoding::SDR_IN_PQ);
  EXPECT_FLOAT_EQ(committed.facts.sdrReferenceWhiteNits, 203.0F);
  ASSERT_TRUE(committed.facts.range.has_value());
  EXPECT_EQ(*committed.facts.range, OutputColorRange::FULL);
  EXPECT_EQ(committed.facts.nativeHlg, OutputPreparationSupport::UNSUPPORTED);
}

TEST(TestOutputPreparationGuiOwner, EquivalentFactsAndSemanticUpdatesRemainIndependent)
{
  using namespace KODI::VIDEO;

  GuiCompositePreparationProducerOwner owner;
  ASSERT_EQ(owner.BeginPhysicalLifetime(GuiCompositeEncoding::SDR_IN_PQ).status,
            OutputPreparationProducerPublicationStatus::PUBLISHED);
  ASSERT_EQ(owner.PublishAvailable(
                      GuiCompositeEncoding::SDR_IN_PQ, 203.0F, OutputColorRange::FULL)
                .status,
            OutputPreparationProducerPublicationStatus::PUBLISHED);

  const auto first = owner.GetSnapshot();
  const auto repeated = owner.PublishAvailable(
      GuiCompositeEncoding::SDR_IN_PQ, 203.0F, OutputColorRange::FULL);
  EXPECT_EQ(repeated.status, OutputPreparationProducerPublicationStatus::UNCHANGED);
  EXPECT_EQ(repeated.publicationGeneration, first.publicationGeneration);

  const auto semantic = owner.PublishAvailable(
      GuiCompositeEncoding::SDR_IN_PQ, 250.0F, OutputColorRange::FULL);
  EXPECT_EQ(semantic.status, OutputPreparationProducerPublicationStatus::PUBLISHED);
  EXPECT_GT(semantic.publicationGeneration, first.publicationGeneration);
  EXPECT_EQ(owner.GetSnapshot().facts.availability, OutputPreparationAvailability::AVAILABLE);
  EXPECT_FLOAT_EQ(owner.GetSnapshot().facts.sdrReferenceWhiteNits, 250.0F);
}

TEST(TestOutputPreparationGuiOwner,
     ExplicitPhysicalReplacementForcesGenerationWithEqualFacts)
{
  using namespace KODI::VIDEO;

  GuiCompositePreparationProducerOwner owner;
  ASSERT_EQ(owner.BeginPhysicalLifetime(GuiCompositeEncoding::SDR_IN_PQ).status,
            OutputPreparationProducerPublicationStatus::PUBLISHED);
  ASSERT_EQ(owner.PublishAvailable(
                      GuiCompositeEncoding::SDR_IN_PQ, 203.0F, OutputColorRange::FULL)
                .status,
            OutputPreparationProducerPublicationStatus::PUBLISHED);
  const auto first = owner.GetSnapshot();

  const auto replacing = owner.BeginPhysicalLifetime(GuiCompositeEncoding::SDR_IN_PQ);
  ASSERT_EQ(replacing.status, OutputPreparationProducerPublicationStatus::PUBLISHED);
  EXPECT_GT(replacing.publicationGeneration, first.publicationGeneration);
  EXPECT_EQ(owner.GetSnapshot().facts.availability, OutputPreparationAvailability::INCOMPLETE);

  const auto replacement = owner.PublishAvailable(
      GuiCompositeEncoding::SDR_IN_PQ, 203.0F, OutputColorRange::FULL);
  EXPECT_EQ(replacement.status, OutputPreparationProducerPublicationStatus::PUBLISHED);
  EXPECT_EQ(owner.GetSnapshot().facts.availability, OutputPreparationAvailability::AVAILABLE);
}

TEST(TestOutputPreparationGuiOwner, RetirementClearsExactPhysicalFacts)
{
  using namespace KODI::VIDEO;

  GuiCompositePreparationProducerOwner owner;
  ASSERT_EQ(owner.BeginPhysicalLifetime(GuiCompositeEncoding::SDR_IN_PQ).status,
            OutputPreparationProducerPublicationStatus::PUBLISHED);
  ASSERT_EQ(owner.PublishAvailable(
                      GuiCompositeEncoding::SDR_IN_PQ, 203.0F, OutputColorRange::LIMITED)
                .status,
            OutputPreparationProducerPublicationStatus::PUBLISHED);

  const auto retired = owner.RetirePhysicalLifetime();
  ASSERT_EQ(retired.status, OutputPreparationProducerPublicationStatus::PUBLISHED);

  const auto snapshot = owner.GetSnapshot();
  EXPECT_EQ(snapshot.facts.availability, OutputPreparationAvailability::INCOMPLETE);
  EXPECT_EQ(snapshot.facts.encoding, GuiCompositeEncoding::SDR_DIRECT);
  EXPECT_EQ(snapshot.facts.sdrReferenceWhiteNits, 0.0F);
  EXPECT_FALSE(snapshot.facts.range.has_value());

  const auto repeated = owner.RetirePhysicalLifetime();
  EXPECT_EQ(repeated.status, OutputPreparationProducerPublicationStatus::UNCHANGED);
  EXPECT_EQ(repeated.publicationGeneration, snapshot.publicationGeneration);
}
