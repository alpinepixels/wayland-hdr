/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "VideoPresentationGeometry.h"
#include "VideoRenderers/BaseRenderer.h"

#include <algorithm>
#include <array>

#include <gtest/gtest.h>

namespace
{
using namespace KODI::VIDEO;

class SemanticSnapshotRenderer final : public CBaseRenderer
{
public:
  void SetGeometry(
      CRect source, CRect destination, CRect view, unsigned int orientation, bool nonlinear)
  {
    m_sourceRect = source;
    m_destRect = destination;
    m_viewRect = view;
    m_renderOrientation = orientation;
    m_videoSettings.m_CustomNonLinStretch = nonlinear;
  }

  bool Configure(const VideoPicture&, float, unsigned int) override { return true; }
  bool IsConfigured() override { return true; }
  void AddVideoPicture(const VideoPicture&, int) override {}
  void UnInit() override {}
  void Update() override {}
  void RenderUpdate(int, int, bool, unsigned int, unsigned int) override {}
  bool RenderCapture(int, CRenderCapture*) override { return false; }
  bool ConfigChanged(const VideoPicture&) override { return false; }
  bool SupportsMultiPassRendering() override { return false; }
  bool Supports(ESCALINGMETHOD) const override { return false; }
};

VideoSourceGeometry SourceDimensions(uint32_t decodedWidth,
                                     uint32_t decodedHeight,
                                     uint32_t visibleWidth,
                                     uint32_t visibleHeight,
                                     uint32_t cropLeft = 0,
                                     uint32_t cropTop = 0,
                                     uint32_t cropRight = 0,
                                     uint32_t cropBottom = 0,
                                     VideoSourceAspectRatio sar = {1, 1,
                                                                   VideoSourceFactOrigin::CODEC})
{
  VideoSourceGeometry source;
  source.frame = {1, 4, 2};
  source.layout.kind = VideoSourceLayoutKind::PLATFORM_OPAQUE;
  source.layout.decodedWidth = decodedWidth;
  source.layout.decodedHeight = decodedHeight;
  source.layout.codedWidth = decodedWidth;
  source.layout.codedHeight = decodedHeight;
  source.layout.cropLeft = cropLeft;
  source.layout.cropTop = cropTop;
  source.layout.cropRight = cropRight;
  source.layout.cropBottom = cropBottom;
  source.layout.visibleWidth = visibleWidth;
  source.layout.visibleHeight = visibleHeight;
  source.sampleAspectRatio = sar;
  source.orientationOrigin = VideoSourceFactOrigin::DEFAULTED;
  return source;
}

VideoSourceGeometry Source(uint32_t cropLeft = 0,
                           uint32_t cropTop = 0,
                           uint32_t cropRight = 0,
                           uint32_t cropBottom = 8)
{
  return SourceDimensions(1920, 1088, 1920 - cropLeft - cropRight, 1088 - cropTop - cropBottom,
                          cropLeft, cropTop, cropRight, cropBottom);
}

CompositionResourceGeometry Resource(const VideoSourceGeometry& source)
{
  return {{1, 1}, ExpectedCompositionResourceExtent(source)};
}

std::optional<ResolvedPresentationGeometry> ResolvePresentationGeometry(
    const VideoSourceGeometry& source,
    const VideoSemanticGeometrySnapshot& semantic,
    const PresentationTargetGeometry& target)
{
  return KODI::VIDEO::ResolvePresentationGeometry(source, semantic, Resource(source), target);
}

PresentationTargetIdentity TargetIdentity(uint64_t drawable = 1)
{
  return {{1},
          {drawable},
          {OutputSurfaceEncoding::SDR, OutputColorPrimaries::BT709, OutputColorTransfer::SDR,
           OutputColorRange::FULL, OutputEncoding::SDR_BT709},
          {PresentationTargetComponentModel::RGB, PresentationTargetPrecisionRequirement::UNKNOWN,
           PresentationTargetAlphaRequirement::UNKNOWN}};
}

PresentationTargetGeometry Target(PixelExtent extent, uint64_t drawable = 1)
{
  return {TargetIdentity(drawable), {drawable + 10}, extent, std::nullopt, 1.7};
}

VideoSemanticGeometrySnapshot Semantic(VisibleSourceRectF source = {0, 0, 1920, 1080},
                                       ViewRectF destination = {0, 0, 1920, 1080},
                                       ViewRectF view = {0, 0, 1920, 1080})
{
  return {source, destination, view, VideoQuarterTurn::DEG_0, VideoSpatialWarp::LINEAR, {1}};
}
} // namespace

TEST(TestVideoPresentationGeometry, QueuedAndSelectedSourcesUseTheSameExactGeometryDerivation)
{
  auto queuedSource = SourceDimensions(1280, 720, 1280, 720);
  queuedSource.frame = {1, 5, 2};
  const auto queuedSemantic = Semantic({0, 0, 1280, 720}, {0, 0, 1920, 1080},
                                       {0, 0, 1920, 1080});

  const VideoPresentationGeometryPublication selectedPath{queuedSource.frame, queuedSource,
                                                          queuedSemantic};
  const auto queuedPreparationPath =
      MakeVideoPresentationGeometryPublication(queuedSource, queuedSemantic);

  ASSERT_TRUE(selectedPath.IsStructurallyValid());
  ASSERT_TRUE(queuedPreparationPath);
  EXPECT_EQ(queuedPreparationPath->frame, selectedPath.frame);
  EXPECT_EQ(queuedPreparationPath->source.frame, selectedPath.source.frame);
  EXPECT_EQ(queuedPreparationPath->source.layout.decodedWidth,
            selectedPath.source.layout.decodedWidth);
  EXPECT_EQ(queuedPreparationPath->source.layout.visibleHeight,
            selectedPath.source.layout.visibleHeight);
  EXPECT_EQ(queuedPreparationPath->semantic.identity, selectedPath.semantic.identity);
  EXPECT_EQ(queuedPreparationPath->frame, queuedSource.frame);
  EXPECT_EQ(queuedPreparationPath->source.frame, queuedSource.frame);
  EXPECT_EQ(queuedPreparationPath->source.layout.decodedWidth,
            queuedSource.layout.decodedWidth);
  EXPECT_EQ(queuedPreparationPath->source.layout.visibleHeight,
            queuedSource.layout.visibleHeight);
  EXPECT_EQ(queuedPreparationPath->source.sampleAspectRatio.numerator,
            queuedSource.sampleAspectRatio.numerator);
  EXPECT_EQ(queuedPreparationPath->source.sampleAspectRatio.denominator,
            queuedSource.sampleAspectRatio.denominator);
  EXPECT_EQ(queuedPreparationPath->source.orientationOrigin,
            queuedSource.orientationOrigin);
  EXPECT_EQ(queuedPreparationPath->source.orientationDegrees,
            queuedSource.orientationDegrees);
  EXPECT_EQ(queuedPreparationPath->semantic, queuedSemantic);

  auto previousSource = Source();
  previousSource.frame = {1, 4, 2};
  const auto previousPublication =
      MakeVideoPresentationGeometryPublication(previousSource, Semantic());
  ASSERT_TRUE(previousPublication);
  EXPECT_NE(previousPublication->frame, queuedPreparationPath->frame);
  EXPECT_NE(previousPublication->source.layout.decodedWidth,
            queuedPreparationPath->source.layout.decodedWidth);
}

TEST(TestVideoPresentationGeometry, PreparationGeometryFailsClosedForMissingSourceOrSemanticFacts)
{
  const auto source = Source();
  auto invalidSource = source;
  invalidSource.frame = {};
  EXPECT_FALSE(MakeVideoPresentationGeometryPublication(invalidSource, Semantic()));

  auto invalidSemantic = Semantic();
  invalidSemantic.identity = {};
  EXPECT_FALSE(MakeVideoPresentationGeometryPublication(source, invalidSemantic));
}

TEST(TestVideoPresentationGeometry, VisiblePictureMapsToDecodedResourceCropExactlyOnce)
{
  const auto source = Source(13, 7, 19, 8);
  ASSERT_TRUE(source.IsStructurallyValid());
  const auto sample = ResolveDecodedResourceSampleRect(source, {2, 3, 102, 203});
  ASSERT_TRUE(sample);
  EXPECT_EQ(*sample, (DecodedResourceSampleRectF{15, 10, 115, 210}));
  EXPECT_FALSE(ResolveDecodedResourceSampleRect(source, {-1, 0, 10, 10}));
  EXPECT_FALSE(ResolveDecodedResourceSampleRect(source, {0, 0, 1889, 1}));
}

TEST(TestVideoPresentationGeometry, MapsAgainstExactPhysicalTargetWithoutPlatformScale)
{
  const ViewRectF view{0, 0, 3840, 2160};
  const auto mapped = MapViewRectToTarget(view, view, {3840, 2161});
  ASSERT_TRUE(mapped);
  EXPECT_EQ(*mapped, (TargetRectF{0, 0, 3840, 2161}));
  const auto windowed = MapViewRectToTarget({960, 540, 2880, 1620}, view, {2259, 1271});
  ASSERT_TRUE(windowed);
  EXPECT_NEAR(windowed->x1, 564.75, 1e-9);
  EXPECT_NEAR(windowed->y1, 317.75, 1e-9);
  EXPECT_NEAR(windowed->x2, 1694.25, 1e-9);
  EXPECT_NEAR(windowed->y2, 953.25, 1e-9);
}

TEST(TestVideoPresentationGeometry, ClipsDestinationAndSampleProportionally)
{
  auto semantic = Semantic({0, 0, 100, 100}, {-20, 10, 80, 110}, {0, 0, 100, 100});
  const auto resolved = ResolvePresentationGeometry(Source(), semantic, Target({100, 100}));
  ASSERT_TRUE(resolved);
  ASSERT_TRUE(resolved->visible);
  EXPECT_EQ(resolved->destination, (TargetRectF{0, 10, 80, 100}));
  EXPECT_EQ(resolved->sample, (CompositionResourceSampleRectF{20, 0, 100, 90}));
  EXPECT_EQ(resolved->coverage, (TargetPixelBounds{0, 10, 80, 100}));
}

TEST(TestVideoPresentationGeometry, FullyOutsideIsInvisibleAndUnsupportedRotationRejects)
{
  auto semantic = Semantic({0, 0, 100, 100}, {110, 0, 210, 100}, {0, 0, 100, 100});
  const auto invisible = ResolvePresentationGeometry(Source(), semantic, Target({100, 100}));
  ASSERT_TRUE(invisible);
  EXPECT_FALSE(invisible->visible);

  semantic.rotation = static_cast<VideoQuarterTurn>(4);
  EXPECT_FALSE(ResolvePresentationGeometry(Source(), semantic, Target({100, 100})));
}

TEST(TestVideoPresentationGeometry, CarriesIndependentFrameSemanticAndTargetIdentities)
{
  auto semantic = Semantic();
  const auto first = ResolvePresentationGeometry(Source(), semantic, Target({2259, 1271}, 7));
  ASSERT_TRUE(first);
  semantic.identity.value++;
  const auto semanticChanged =
      ResolvePresentationGeometry(Source(), semantic, Target({2259, 1271}, 7));
  ASSERT_TRUE(semanticChanged);
  EXPECT_EQ(first->frameIdentity.epoch, semanticChanged->frameIdentity.epoch);
  EXPECT_EQ(first->frameIdentity.sequence, semanticChanged->frameIdentity.sequence);
  EXPECT_EQ(first->frameIdentity.timelineGeneration,
            semanticChanged->frameIdentity.timelineGeneration);
  EXPECT_NE(first->semanticIdentity, semanticChanged->semanticIdentity);
  const auto targetChanged =
      ResolvePresentationGeometry(Source(), semantic, Target({3840, 2161}, 8));
  ASSERT_TRUE(targetChanged);
  EXPECT_EQ(semanticChanged->frameIdentity.epoch, targetChanged->frameIdentity.epoch);
  EXPECT_EQ(semanticChanged->frameIdentity.sequence, targetChanged->frameIdentity.sequence);
  EXPECT_EQ(semanticChanged->frameIdentity.timelineGeneration,
            targetChanged->frameIdentity.timelineGeneration);
  EXPECT_EQ(semanticChanged->semanticIdentity, targetChanged->semanticIdentity);
  EXPECT_NE(semanticChanged->targetIdentity, targetChanged->targetIdentity);
  EXPECT_NE(semanticChanged->targetGeneration, targetChanged->targetGeneration);
}

TEST(TestVideoPresentationGeometry, TargetQualificationMatrixUsesExactPhysicalExtents)
{
  constexpr std::array<PixelExtent, 19> targets{{{1024, 768},
                                                 {1600, 1200},
                                                 {1280, 1024},
                                                 {1920, 1200},
                                                 {2560, 1600},
                                                 {1280, 720},
                                                 {1920, 1080},
                                                 {2560, 1440},
                                                 {3840, 2160},
                                                 {2560, 1080},
                                                 {3440, 1440},
                                                 {3840, 1600},
                                                 {3840, 1080},
                                                 {5120, 1440},
                                                 {1080, 1920},
                                                 {1440, 2560},
                                                 {2259, 1271},
                                                 {3840, 2161},
                                                 {1733, 911}}};
  for (size_t i = 0; i < targets.size(); ++i)
  {
    SCOPED_TRACE(i);
    const ViewRectF view{0, 0, 1920, 1080};
    const auto resolved = ResolvePresentationGeometry(
        Source(), Semantic({0, 0, 1920, 1080}, view, view), Target(targets[i], i + 1));
    ASSERT_TRUE(resolved);
    ASSERT_TRUE(resolved->visible);
    EXPECT_EQ(resolved->targetExtent, targets[i]);
    EXPECT_EQ(resolved->destination, (TargetRectF{0, 0, static_cast<double>(targets[i].width),
                                                  static_cast<double>(targets[i].height)}));
    EXPECT_EQ(resolved->coverage, (TargetPixelBounds{0, 0, targets[i].width, targets[i].height}));
  }
}

TEST(TestVideoPresentationGeometry, SourceAspectFamiliesRemainSourceFactsNotTargetPolicy)
{
  struct SourceCase
  {
    uint32_t width;
    uint32_t height;
    VideoSourceAspectRatio sar;
  };
  const std::array<SourceCase, 8> cases{{
      {1440, 1080, {1, 1, VideoSourceFactOrigin::CODEC}},
      {1920, 1080, {1, 1, VideoSourceFactOrigin::CODEC}},
      {1920, 1200, {1, 1, VideoSourceFactOrigin::CODEC}},
      {1850, 1000, {1, 1, VideoSourceFactOrigin::CODEC}},
      {2000, 1000, {1, 1, VideoSourceFactOrigin::CODEC}},
      {2390, 1000, {1, 1, VideoSourceFactOrigin::CODEC}},
      {900, 1600, {1, 1, VideoSourceFactOrigin::CODEC}},
      {720, 576, {16, 15, VideoSourceFactOrigin::CODEC}},
  }};
  for (size_t i = 0; i < cases.size(); ++i)
  {
    const auto& item = cases[i];
    SCOPED_TRACE(i);
    const auto source =
        SourceDimensions(item.width, item.height, item.width, item.height, 0, 0, 0, 0, item.sar);
    const ViewRectF view{0, 0, static_cast<double>(item.width), static_cast<double>(item.height)};
    const auto resolved = ResolvePresentationGeometry(
        source, Semantic({0, 0, view.x2, view.y2}, view, view), Target({3440, 1440}));
    ASSERT_TRUE(resolved);
    EXPECT_EQ(resolved->sample, (CompositionResourceSampleRectF{0, 0,
                                                                 static_cast<double>(item.width),
                                                                 static_cast<double>(item.height)}));
  }
}

TEST(TestVideoPresentationGeometry, CropOnEveryEdgeAndBottomPaddingMapOnce)
{
  const auto cropped = SourceDimensions(1920, 1088, 1880, 1060, 7, 5, 33, 23);
  ASSERT_TRUE(cropped.IsStructurallyValid());
  const auto decodedSample = ResolveDecodedResourceSampleRect(cropped, {0, 0, 1880, 1060});
  const auto sample = ResolveCompositionResourceSampleRect(
      {0, 0, 1880, 1060}, Resource(cropped));
  ASSERT_TRUE(decodedSample);
  EXPECT_EQ(*decodedSample, (DecodedResourceSampleRectF{7, 5, 1887, 1065}));
  ASSERT_TRUE(sample);
  EXPECT_EQ(*sample, (CompositionResourceSampleRectF{0, 0, 1880, 1060}));

  const auto padded = SourceDimensions(1920, 1088, 1920, 1080, 0, 0, 0, 8);
  const auto paddedSample = ResolveCompositionResourceSampleRect(
      {0, 0, 1920, 1080}, Resource(padded));
  ASSERT_TRUE(paddedSample);
  EXPECT_EQ(*paddedSample, (CompositionResourceSampleRectF{0, 0, 1920, 1080}));
  EXPECT_FALSE(ResolveCompositionResourceSampleRect(
      {0, 0, 1920, 1081}, Resource(padded)));
}

TEST(TestVideoPresentationGeometry, DecodedAndCompositionSamplesRemainDistinctDomains)
{
  const auto source = SourceDimensions(1920, 1088, 1880, 1060, 7, 5, 33, 23);
  const CompositionResourceGeometry resource{{41, 9}, {1880, 1060}};

  const auto decoded = ResolveDecodedResourceSampleRect(source, {20, 10, 120, 210});
  const auto composition = ResolveCompositionResourceSampleRect({20, 10, 120, 210}, resource);
  ASSERT_TRUE(decoded);
  ASSERT_TRUE(composition);
  EXPECT_EQ(*decoded, (DecodedResourceSampleRectF{27, 15, 127, 215}));
  EXPECT_EQ(*composition, (CompositionResourceSampleRectF{20, 10, 120, 210}));
  EXPECT_NE(*decoded, (DecodedResourceSampleRectF{composition->x1, composition->y1,
                                                  composition->x2, composition->y2}));

  const VisibleSourceRectF stereoEye{940, 0, 1880, 1060};
  const auto eyeDecoded = ResolveDecodedResourceSampleRect(source, stereoEye);
  const auto eyeComposition = ResolveCompositionResourceSampleRect(stereoEye, resource);
  ASSERT_TRUE(eyeDecoded);
  ASSERT_TRUE(eyeComposition);
  EXPECT_EQ(*eyeDecoded, (DecodedResourceSampleRectF{947, 5, 1887, 1065}));
  EXPECT_EQ(*eyeComposition, (CompositionResourceSampleRectF{940, 0, 1880, 1060}));

  EXPECT_NE(resource.extent, (PixelExtent{1920, 1080}));
}

TEST(TestVideoPresentationGeometry, EveryPhysicalClipEdgeAndCornerAdjustsSamplesProportionally)
{
  struct ClipCase
  {
    ViewRectF destination;
    CompositionResourceSampleRectF sample;
  };
  const std::array<ClipCase, 8> cases{{
      {{-20, 0, 80, 100}, {20, 0, 100, 100}},
      {{20, 0, 120, 100}, {0, 0, 80, 100}},
      {{0, -20, 100, 80}, {0, 20, 100, 100}},
      {{0, 20, 100, 120}, {0, 0, 100, 80}},
      {{-20, -20, 80, 80}, {20, 20, 100, 100}},
      {{20, -20, 120, 80}, {0, 20, 80, 100}},
      {{-20, 20, 80, 120}, {20, 0, 100, 80}},
      {{20, 20, 120, 120}, {0, 0, 80, 80}},
  }};
  for (size_t i = 0; i < cases.size(); ++i)
  {
    SCOPED_TRACE(i);
    auto semantic = Semantic({0, 0, 100, 100}, cases[i].destination, {0, 0, 100, 100});
    const auto resolved = ResolvePresentationGeometry(
        SourceDimensions(100, 100, 100, 100, 0, 0, 0, 0), semantic, Target({100, 100}));
    ASSERT_TRUE(resolved);
    ASSERT_TRUE(resolved->visible);
    EXPECT_EQ(resolved->destination, (TargetRectF{std::max(0.0, cases[i].destination.x1),
                                                  std::max(0.0, cases[i].destination.y1),
                                                  std::min(100.0, cases[i].destination.x2),
                                                  std::min(100.0, cases[i].destination.y2)}));
    EXPECT_EQ(resolved->sample, cases[i].sample);
  }
}

TEST(TestVideoPresentationGeometry, ClippingMapsThroughEveryQuarterTurn)
{
  struct ClipCase
  {
    TargetRectF destination;
  };
  const std::array<ClipCase, 10> clips{{
      {{0, 0, 100, 100}}, {{-20, 0, 80, 100}}, {{20, 0, 120, 100}},
      {{0, -20, 100, 80}}, {{0, 20, 100, 120}}, {{-20, -20, 80, 80}},
      {{20, -20, 120, 80}}, {{-20, 20, 80, 120}}, {{20, 20, 120, 120}},
      {{110, 0, 210, 100}},
  }};
  constexpr std::array turns{VideoQuarterTurn::DEG_0, VideoQuarterTurn::DEG_90,
                             VideoQuarterTurn::DEG_180, VideoQuarterTurn::DEG_270};
  const auto source = SourceDimensions(112, 88, 100, 80, 7, 3, 5, 5);
  for (const auto turn : turns)
  {
    for (size_t i = 0; i < clips.size(); ++i)
    {
      SCOPED_TRACE(static_cast<int>(turn));
      SCOPED_TRACE(i);
      auto semantic = Semantic({0, 0, 100, 80},
                               {clips[i].destination.x1, clips[i].destination.y1,
                                clips[i].destination.x2, clips[i].destination.y2},
                               {0, 0, 100, 100});
      semantic.rotation = turn;
      const auto resolved = ResolvePresentationGeometry(source, semantic,
                                                        Target({100, 100}));
      ASSERT_TRUE(resolved);
      if (i == clips.size() - 1)
      {
        EXPECT_FALSE(resolved->visible);
        continue;
      }

      const auto& d = clips[i].destination;
      const double dw = d.x2 - d.x1;
      const double dh = d.y2 - d.y1;
      const double u0 = std::clamp((std::max(0.0, d.x1) - d.x1) / dw, 0.0, 1.0);
      const double u1 = std::clamp((std::min(100.0, d.x2) - d.x1) / dw, 0.0, 1.0);
      const double v0 = std::clamp((std::max(0.0, d.y1) - d.y1) / dh, 0.0, 1.0);
      const double v1 = std::clamp((std::min(100.0, d.y2) - d.y1) / dh, 0.0, 1.0);
      double sx0{}, sx1{}, sy0{}, sy1{};
      switch (turn)
      {
        case VideoQuarterTurn::DEG_0:
          sx0 = u0; sx1 = u1; sy0 = v0; sy1 = v1; break;
        case VideoQuarterTurn::DEG_90:
          sx0 = v0; sx1 = v1; sy0 = 1.0 - u1; sy1 = 1.0 - u0; break;
        case VideoQuarterTurn::DEG_180:
          sx0 = 1.0 - u1; sx1 = 1.0 - u0; sy0 = 1.0 - v1; sy1 = 1.0 - v0; break;
        case VideoQuarterTurn::DEG_270:
          sx0 = 1.0 - v1; sx1 = 1.0 - v0; sy0 = u0; sy1 = u1; break;
      }
      EXPECT_EQ(resolved->sample,
                (CompositionResourceSampleRectF{100.0 * sx0, 80.0 * sy0,
                                                100.0 * sx1, 80.0 * sy1}));
    }
  }
}

TEST(TestVideoPresentationGeometry, QuarterTurnsAndNonlinearIntentAreCarriedExactly)
{
  constexpr std::array turns{VideoQuarterTurn::DEG_0, VideoQuarterTurn::DEG_90,
                             VideoQuarterTurn::DEG_180, VideoQuarterTurn::DEG_270};
  for (const auto turn : turns)
  {
    auto semantic = Semantic();
    semantic.rotation = turn;
    const auto resolved = ResolvePresentationGeometry(Source(), semantic, Target({1920, 1080}));
    ASSERT_TRUE(resolved);
    EXPECT_EQ(resolved->rotation, turn);
  }

  auto nonlinear = Semantic();
  nonlinear.warp = VideoSpatialWarp::KODI_NONLINEAR_HORIZONTAL;
  const auto resolved = ResolvePresentationGeometry(Source(), nonlinear, Target({1920, 1080}));
  ASSERT_TRUE(resolved);
  EXPECT_EQ(resolved->warp, VideoSpatialWarp::KODI_NONLINEAR_HORIZONTAL);
}

TEST(TestVideoPresentationGeometry, ExplicitStereoSourceRegionsAreNotSelectedAgain)
{
  const auto source = SourceDimensions(1920, 1080, 1920, 1080, 0, 0, 0, 0);
  const std::array<VisibleSourceRectF, 4> selected{
      {{0, 0, 960, 1080}, {960, 0, 1920, 1080}, {0, 0, 1920, 540}, {0, 540, 1920, 1080}}};
  for (size_t i = 0; i < selected.size(); ++i)
  {
    SCOPED_TRACE(i);
    const auto sample = ResolveCompositionResourceSampleRect(
        selected[i], Resource(source));
    ASSERT_TRUE(sample);
    EXPECT_EQ(*sample, (CompositionResourceSampleRectF{selected[i].x1, selected[i].y1,
                                                        selected[i].x2, selected[i].y2}));
  }
}

TEST(TestVideoPresentationGeometry, ZeroAreaSemanticRectanglesReject)
{
  auto semantic = Semantic();
  semantic.destination.x2 = semantic.destination.x1;
  EXPECT_FALSE(ResolvePresentationGeometry(Source(), semantic, Target({1920, 1080})));
}

TEST(TestVideoPresentationGeometry, SealedGeometryRemainsBoundToItsExactTargetAcrossSuccessors)
{
  const auto source = Source();
  const auto semantic = Semantic();
  const auto targetA = Target({2259, 1271}, 28);
  const auto geometryA = ResolvePresentationGeometry(source, semantic, targetA);
  ASSERT_TRUE(geometryA);

  const auto targetB = Target({3840, 2161}, 29);
  const auto geometryB = ResolvePresentationGeometry(source, semantic, targetB);
  ASSERT_TRUE(geometryB);
  const auto targetC = Target({1733, 911}, 30);
  const auto geometryC = ResolvePresentationGeometry(source, semantic, targetC);
  ASSERT_TRUE(geometryC);

  EXPECT_EQ(geometryA->targetIdentity, targetA.identity);
  EXPECT_EQ(geometryA->targetGeneration, targetA.generation);
  EXPECT_EQ(geometryA->targetExtent, targetA.physicalExtent);
  EXPECT_TRUE(MatchesPresentationTarget(*geometryA, targetA.identity, targetA.generation));
  EXPECT_FALSE(MatchesPresentationTarget(*geometryA, targetB.identity, targetB.generation));
  EXPECT_FALSE(MatchesPresentationTarget(*geometryA, targetA.identity, targetB.generation));
  EXPECT_NE(geometryA->targetIdentity, geometryB->targetIdentity);
  EXPECT_NE(geometryB->targetIdentity, geometryC->targetIdentity);
  EXPECT_EQ(geometryA->frameIdentity, geometryB->frameIdentity);
  EXPECT_EQ(geometryA->semanticIdentity, geometryB->semanticIdentity);
  EXPECT_NE(geometryA->destination, geometryB->destination);
}

TEST(TestVideoPresentationGeometry, BaseRendererReportsSemanticFactsWithoutMintingIdentity)
{
  SemanticSnapshotRenderer renderer;
  renderer.SetGeometry(CRect{0, 0, 1920, 1080}, CRect{0, 0, 1920, 1080}, CRect{0, 0, 1920, 1080},
                       90, true);
  const auto first = renderer.GetSemanticGeometryFacts();
  ASSERT_TRUE(first);
  EXPECT_EQ(first->rotation, VideoQuarterTurn::DEG_90);
  EXPECT_EQ(first->warp, VideoSpatialWarp::KODI_NONLINEAR_HORIZONTAL);

  const auto same = renderer.GetSemanticGeometryFacts();
  ASSERT_TRUE(same);
  EXPECT_EQ(*same, *first);

  renderer.SetGeometry(CRect{0, 0, 1920, 1080}, CRect{10, 0, 1910, 1080}, CRect{0, 0, 1920, 1080},
                       90, true);
  const auto changed = renderer.GetSemanticGeometryFacts();
  ASSERT_TRUE(changed);
  EXPECT_NE(changed->destination, first->destination);
  EXPECT_EQ(changed->rotation, first->rotation);
  EXPECT_EQ(changed->warp, first->warp);

  renderer.SetGeometry(CRect{0, 0, 1920, 1080}, CRect{10, 0, 1910, 1080}, CRect{0, 0, 1920, 1080},
                       45, true);
  EXPECT_FALSE(renderer.GetSemanticGeometryFacts());
}

TEST(TestVideoPresentationGeometry, SemanticAuthorityRetainsSameStateAndClocksAtoBtoA)
{
  VideoSemanticGeometryAuthority authority;
  const auto factsA = Semantic();
  const VideoSemanticGeometryFacts a{factsA.source, factsA.destination, factsA.view,
                                     factsA.rotation, factsA.warp};
  auto factsB = a;
  factsB.destination = {10, 0, 1910, 1080};

  const auto a1 = authority.Observe(a);
  const auto sameA = authority.Observe(a);
  const auto b = authority.Observe(factsB);
  const auto a2 = authority.Observe(a);
  ASSERT_TRUE(a1);
  ASSERT_TRUE(sameA);
  ASSERT_TRUE(b);
  ASSERT_TRUE(a2);
  EXPECT_EQ(a1->identity, sameA->identity);
  EXPECT_NE(a1->identity, b->identity);
  EXPECT_NE(b->identity, a2->identity);
  EXPECT_NE(a1->identity, a2->identity);
  EXPECT_LT(a1->identity.value, b->identity.value);
  EXPECT_LT(b->identity.value, a2->identity.value);
}

TEST(TestVideoPresentationGeometry, RendererReconstructionDoesNotOwnOrRestartIdentity)
{
  VideoSemanticGeometryAuthority authority;
  VideoSemanticGeometryFacts firstFacts;
  {
    SemanticSnapshotRenderer firstRenderer;
    firstRenderer.SetGeometry(CRect{0, 0, 1920, 1080}, CRect{0, 0, 1920, 1080},
                              CRect{0, 0, 1920, 1080}, 0, false);
    const auto facts = firstRenderer.GetSemanticGeometryFacts();
    ASSERT_TRUE(facts);
    firstFacts = *facts;
  }

  const auto first = authority.Observe(firstFacts);
  ASSERT_TRUE(first);
  {
    SemanticSnapshotRenderer replacement;
    replacement.SetGeometry(CRect{0, 0, 1920, 1080}, CRect{0, 0, 1920, 1080},
                            CRect{0, 0, 1920, 1080}, 0, false);
    const auto reconstructedFacts = replacement.GetSemanticGeometryFacts();
    ASSERT_TRUE(reconstructedFacts);
    EXPECT_EQ(*reconstructedFacts, firstFacts);
    const auto reconstructed = authority.Observe(reconstructedFacts);
    ASSERT_TRUE(reconstructed);
    EXPECT_EQ(reconstructed->identity, first->identity);
  }

  SemanticSnapshotRenderer changedRenderer;
  changedRenderer.SetGeometry(CRect{0, 0, 1920, 1080}, CRect{20, 0, 1900, 1080},
                              CRect{0, 0, 1920, 1080}, 0, false);
  const auto changedFacts = changedRenderer.GetSemanticGeometryFacts();
  ASSERT_TRUE(changedFacts);
  const auto changed = authority.Observe(changedFacts);
  ASSERT_TRUE(changed);
  EXPECT_NE(changed->identity, first->identity);
}
