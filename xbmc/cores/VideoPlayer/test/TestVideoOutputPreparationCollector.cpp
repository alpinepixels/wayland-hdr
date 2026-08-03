/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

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
  return {OutputAuthorizationOwner::PRESENTATION, {1, sequence, 4}, {5, handleGeneration}, 6, 7, 8};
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
            VideoOutputPreparationStatus::MISSING_IMAGE_DESCRIPTION);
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
            VideoOutputPreparationStatus::INCOMPLETE_IMAGE_DESCRIPTION);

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
                                VideoOutputPreparationStatus::UNSUPPORTED_IMAGE_DESCRIPTION,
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

} // namespace KODI::VIDEO
