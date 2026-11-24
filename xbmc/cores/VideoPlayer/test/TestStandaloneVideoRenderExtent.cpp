/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */

#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/StandaloneVideoRenderExtent.h"
#include "cores/VideoPlayer/VideoOutputCoordinator.h"

#include <limits>

#include <gtest/gtest.h>

using namespace KODI::VIDEO::LIBPLACEBO;
using namespace KODI::VIDEO;

namespace
{
StandaloneVideoRenderExtent Resolve(float x1, float y1, float x2, float y2)
{
  const auto extent = ResolveStandaloneVideoRenderExtent({x1, y1, x2, y2});
  return extent.value_or(StandaloneVideoRenderExtent{});
}

GraphicsExecutionContextIdentity Context(uint64_t generation = 17)
{
  return {GraphicsBackendType::OPENGL, GraphicsPhysicalDeviceIdentity{7}, generation};
}

LibplaceboRenderTargetDescriptor Target(uint32_t width = 3840,
                                        uint32_t height = 2160,
                                        uint64_t contextGeneration = 17)
{
  return {{Context(contextGeneration), 29},
          width,
          height,
          LibplaceboRenderTargetFormat::FLOAT_RGBA_16_OR_BETTER};
}

StandaloneTargetSynchronizationRequest Request(StandaloneVideoRenderExtent extent,
                                               uint32_t backbufferWidth = 3840,
                                               uint32_t backbufferHeight = 2160,
                                               uint64_t contextGeneration = 17,
                                               bool targetRetirementRequested = false)
{
  return {extent, backbufferWidth, backbufferHeight, Context(contextGeneration),
          targetRetirementRequested};
}

KODI::VIDEO::PresentationTargetIdentity PresentationTarget(uint64_t surface,
                                                           uint64_t drawable,
                                                           bool hdr)
{
  using namespace KODI::VIDEO;
  const auto projection = PresentationTargetOutputProjection{
      hdr ? OutputSurfaceEncoding::PQ : OutputSurfaceEncoding::SDR,
      hdr ? OutputColorPrimaries::BT2020 : OutputColorPrimaries::BT709,
      hdr ? OutputColorTransfer::PQ : OutputColorTransfer::SDR,
      OutputColorRange::FULL,
      hdr ? OutputEncoding::PQ_BT2020 : OutputEncoding::SDR_BT709};
  return *BuildPresentationTargetIdentity(
      KODI::WINDOWING::PresentationSurfaceIdentity{surface},
      KODI::WINDOWING::PresentationDrawableGeneration{drawable}, projection,
      {PresentationTargetComponentModel::RGB, PresentationTargetPrecisionRequirement::UNKNOWN,
       PresentationTargetAlphaRequirement::UNKNOWN});
}

PresentationTargetRealizationBinding Binding(uint64_t generation,
                                             const PresentationTargetIdentity& target,
                                             const KODI::RENDERING::GraphicsRenderTargetIdentity& resource)
{
  return {{generation}, target, resource};
}
} // namespace

TEST(StandaloneVideoRenderExtentTest, UsesDestinationRasterSpanNotPosition)
{
  EXPECT_EQ(Resolve(0.0F, 0.0F, 3840.0F, 2160.0F), (StandaloneVideoRenderExtent{3840, 2160}));
  EXPECT_EQ(Resolve(0.0F, 1.0F, 3840.0F, 2161.0F), (StandaloneVideoRenderExtent{3840, 2160}));
  EXPECT_EQ(Resolve(0.0F, 0.5F, 3840.0F, 2160.5F), (StandaloneVideoRenderExtent{3840, 2160}));
  EXPECT_EQ(Resolve(100.0F, 50.0F, 2020.0F, 1130.0F), (StandaloneVideoRenderExtent{1920, 1080}));
}

TEST(StandaloneVideoRenderExtentTest, RejectsInvalidDestinationGeometry)
{
  EXPECT_FALSE(ResolveStandaloneVideoRenderExtent({0.0F, 0.0F, 0.0F, 2160.0F}));
  EXPECT_FALSE(ResolveStandaloneVideoRenderExtent({0.0F, 0.0F, 3840.0F, 0.0F}));
  EXPECT_FALSE(ResolveStandaloneVideoRenderExtent({3840.0F, 0.0F, 0.0F, 2160.0F}));
  EXPECT_FALSE(ResolveStandaloneVideoRenderExtent(
      {0.0F, 0.0F, std::numeric_limits<float>::quiet_NaN(), 2160.0F}));
  EXPECT_FALSE(ResolveStandaloneVideoRenderExtent(
      {0.0F, 0.0F, std::numeric_limits<float>::infinity(), 2160.0F}));
  EXPECT_FALSE(
      ResolveStandaloneVideoRenderExtent({0.0F, 0.0F, std::numeric_limits<float>::max(), 2160.0F}));
}

TEST(StandaloneVideoRenderExtentTest, BackingOnlyChangeDoesNotReplaceTarget)
{
  const auto target = Target();
  const auto extent = StandaloneVideoRenderExtent{3840, 2160};

  EXPECT_EQ(ResolveStandaloneTargetSynchronization(target, Request(extent, 3840, 2160)),
            StandaloneTargetSynchronizationRequirement::NONE);
  EXPECT_EQ(ResolveStandaloneTargetSynchronization(target, Request(extent, 3840, 2161)),
            StandaloneTargetSynchronizationRequirement::NONE);
}

TEST(StandaloneVideoRenderExtentTest, SemanticExtentChangeReplacesTarget)
{
  EXPECT_EQ(ResolveStandaloneTargetSynchronization(Target(), Request({3840, 1608}, 3840, 2161)),
            StandaloneTargetSynchronizationRequirement::VIDEO_EXTENT_REPLACEMENT);
}

TEST(StandaloneVideoRenderExtentTest, SameSizeRetiringTargetRequiresSuccessor)
{
  EXPECT_EQ(ResolveStandaloneTargetSynchronization(
                Target(), Request({3840, 2160}, 3840, 2160, 17, true)),
            StandaloneTargetSynchronizationRequirement::PRESENTATION_TARGET_REPLACEMENT);
  EXPECT_EQ(ResolveStandaloneTargetSynchronization(
                Target(), Request({3840, 2160}, 3840, 2160, 17, false)),
            StandaloneTargetSynchronizationRequirement::NONE);
}

TEST(StandaloneVideoRenderExtentTest, RetiredPredecessorEvidenceIsExactAndTerminal)
{
  const auto predecessor =
      Binding(4, PresentationTarget(1, 10, true), Target().identity);
  const auto poolResource = KODI::RENDERING::GraphicsRenderTargetIdentity{Context(), 30};
  const auto evidence = BuildTerminalStandaloneTargetRetirementObservation(
      predecessor, {Target().identity, poolResource});

  ASSERT_EQ(evidence.realizations.size(), 2U);
  EXPECT_TRUE(QualifyPresentationTargetRealizationRetirement(evidence));
  EXPECT_EQ(evidence.targetGeneration, predecessor.targetGeneration);
  EXPECT_EQ(evidence.targetIdentity, predecessor.targetIdentity);

  auto stale = evidence;
  stale.targetGeneration.value++;
  EXPECT_FALSE(QualifyPresentationTargetRealizationRetirement(stale));

  auto invalid = BuildTerminalStandaloneTargetRetirementObservation(predecessor, {});
  EXPECT_FALSE(QualifyPresentationTargetRealizationRetirement(invalid));
}

TEST(StandaloneVideoRenderExtentTest, SuccessorAdmissionWaitsForExactReplacement)
{
  const auto predecessor =
      Binding(4, PresentationTarget(1, 10, true), Target().identity);
  const auto successorResource = KODI::RENDERING::GraphicsRenderTargetIdentity{Context(), 30};
  const auto successor =
      Binding(5, PresentationTarget(1, 11, false), successorResource);
  const auto retirement =
      BuildTerminalStandaloneTargetRetirementObservation(predecessor, {Target().identity});

  EXPECT_TRUE(CanResumeStandaloneTargetAdmission(predecessor, retirement, successor,
                                                successorResource, true));
  EXPECT_FALSE(CanResumeStandaloneTargetAdmission(predecessor, retirement, successor,
                                                 successorResource, false));

  auto staleSuccessor = successor;
  staleSuccessor.realizationIdentity.targetGeneration++;
  EXPECT_FALSE(CanResumeStandaloneTargetAdmission(predecessor, retirement, staleSuccessor,
                                                 successorResource, true));

  auto staleRetirement = retirement;
  staleRetirement.targetIdentity = PresentationTarget(1, 99, true);
  EXPECT_FALSE(CanResumeStandaloneTargetAdmission(predecessor, staleRetirement, successor,
                                                 successorResource, true));
}

TEST(StandaloneVideoRenderExtentTest, RepeatedHdrSdrTransitionsKeepExactPredecessors)
{
  const auto hdr = Binding(4, PresentationTarget(1, 10, true), Target().identity);
  const auto sdrResource = KODI::RENDERING::GraphicsRenderTargetIdentity{Context(), 30};
  const auto sdr = Binding(5, PresentationTarget(1, 11, false), sdrResource);
  const auto hdr2Resource = KODI::RENDERING::GraphicsRenderTargetIdentity{Context(), 31};
  const auto hdr2 = Binding(6, PresentationTarget(1, 12, true), hdr2Resource);

  const auto hdrRetirement =
      BuildTerminalStandaloneTargetRetirementObservation(hdr, {Target().identity});
  EXPECT_TRUE(CanResumeStandaloneTargetAdmission(hdr, hdrRetirement, sdr, sdrResource, true));

  const auto sdrRetirement =
      BuildTerminalStandaloneTargetRetirementObservation(sdr, {sdrResource});
  EXPECT_TRUE(CanResumeStandaloneTargetAdmission(sdr, sdrRetirement, hdr2, hdr2Resource, true));
}

TEST(StandaloneVideoRenderExtentTest, ContextChangeReplacesPhysicalTarget)
{
  EXPECT_EQ(ResolveStandaloneTargetSynchronization(Target(), Request({3840, 2160}, 3840, 2161, 18)),
            StandaloneTargetSynchronizationRequirement::EXECUTION_CONTEXT_REPLACEMENT);
}

TEST(StandaloneVideoRenderExtentTest, InvalidTargetSynchronizationFailsClosed)
{
  EXPECT_EQ(ResolveStandaloneTargetSynchronization(Target(0), Request({3840, 2160})),
            StandaloneTargetSynchronizationRequirement::INVALID);
  EXPECT_EQ(ResolveStandaloneTargetSynchronization(Target(), Request({}, 3840, 2160)),
            StandaloneTargetSynchronizationRequirement::INVALID);
  EXPECT_EQ(ResolveStandaloneTargetSynchronization(Target(), Request({3840, 2160}, 0, 2160)),
            StandaloneTargetSynchronizationRequirement::INVALID);
}
