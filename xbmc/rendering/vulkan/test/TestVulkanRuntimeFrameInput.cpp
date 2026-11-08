#include "../VulkanRuntimeFrameCoordinator.h"
#include "../VulkanRuntimeBundle.h"
#include "VulkanRuntimeGenerationControllerTestAccess.h"

#include <gtest/gtest.h>

using namespace KODI::RENDERING::VULKAN;

namespace
{
KODI::VIDEO::VideoPresentationGeometryPublication GeometryPublication(VideoPictureIdentity frame)
{
  using namespace KODI::VIDEO;
  VideoSourceGeometry source;
  source.frame = frame;
  source.layout.kind = VideoSourceLayoutKind::PLATFORM_OPAQUE;
  source.layout.decodedWidth = 64;
  source.layout.decodedHeight = 36;
  source.layout.codedWidth = 64;
  source.layout.codedHeight = 36;
  source.layout.visibleWidth = 64;
  source.layout.visibleHeight = 36;
  source.sampleAspectRatio = {1, 1, VideoSourceFactOrigin::CODEC};
  source.orientationOrigin = VideoSourceFactOrigin::DEFAULTED;
  return {frame, source, {{0, 0, 64, 36}, {0, 0, 64, 36}, {0, 0, 64, 36},
                          VideoQuarterTurn::DEG_0, VideoSpatialWarp::LINEAR, {1}}};
}

KODI::VIDEO::PresentationTargetIdentity TargetIdentity(uint64_t drawable)
{
  using namespace KODI::VIDEO;
  return {{1}, {drawable}, {OutputSurfaceEncoding::SDR, OutputColorPrimaries::BT709,
                            OutputColorTransfer::SDR, OutputColorRange::FULL,
                            OutputEncoding::SDR_BT709},
          {PresentationTargetComponentModel::RGB,
           PresentationTargetPrecisionRequirement::UNKNOWN,
           PresentationTargetAlphaRequirement::UNKNOWN}};
}

VulkanRuntimeFrameInput::VideoFrame ValidVideoFrame(uint64_t runtimeGeneration = 1,
                                                    uint64_t targetDrawable = 1)
{
  VulkanRuntimeFrameInput::VideoFrame frame;
  frame.source = {1, 2, 3};
  frame.rendererExecutionGeneration = 7;
  frame.runtimeGeneration = runtimeGeneration;
  const KODI::VIDEO::PresentationTargetIdentity target{
      {1}, {targetDrawable}, {KODI::VIDEO::OutputSurfaceEncoding::SDR,
               KODI::VIDEO::OutputColorPrimaries::BT709,
               KODI::VIDEO::OutputColorTransfer::SDR, KODI::VIDEO::OutputColorRange::FULL,
               KODI::VIDEO::OutputEncoding::SDR_BT709},
      {KODI::VIDEO::PresentationTargetComponentModel::RGB,
       KODI::VIDEO::PresentationTargetPrecisionRequirement::UNKNOWN,
       KODI::VIDEO::PresentationTargetAlphaRequirement::UNKNOWN}};
  frame.geometry = KODI::VIDEO::ResolvedPresentationGeometry{
      frame.source, {1}, target, {1}, {8, 9}, {64, 36}, {128, 72}, {0, 0, 64, 36},
      {0, 0, 64, 36}, {4, 5, 68, 41}, KODI::VIDEO::VideoQuarterTurn::DEG_0,
      KODI::VIDEO::VideoSpatialWarp::LINEAR, {4, 5, 68, 41}, true};
  frame.placement = *MakeVulkanCompositionVideoPlacement(*frame.geometry, {128, 72});
  return frame;
}
} // namespace

TEST(VulkanRuntimeFrameInputTest, ValidVideoFrameCarriesExactIdentityAndPlacement)
{
  const auto frame = ValidVideoFrame();
  EXPECT_TRUE(frame.IsValid());
  EXPECT_EQ(frame.source.epoch, 1u);
  EXPECT_EQ(frame.source.sequence, 2u);
  EXPECT_EQ(frame.source.timelineGeneration, 3u);
  EXPECT_EQ(frame.placement.destination.x, 4.0F);
  EXPECT_EQ(frame.placement.destination.y, 5.0F);
  EXPECT_EQ(frame.placement.destination.width, 64.0F);
  EXPECT_EQ(frame.placement.destination.height, 36.0F);
}

TEST(VulkanRuntimeFrameInputTest, MissingExpectedVideoFrameIsNotGuiOnly)
{
  VulkanRuntimeFrameInput input;
  input.videoExpected = true;
  input.compositionMode = VulkanCompositionMode::VIDEO_GUI;

  EXPECT_TRUE(input.videoExpected);
  EXPECT_EQ(input.compositionMode, VulkanCompositionMode::VIDEO_GUI);
  EXPECT_FALSE(input.videoFrame.has_value());
}

TEST(VulkanRuntimeFrameInputTest,
     GuiDrivenPlaybackRemainsVideoGuiParticipantOutsideFullscreenVideoWindow)
{
  // The active GUI window and separate-video-plane flag do not define Vulkan composition
  // participation. A live video playback state keeps VIDEO_GUI requested even if its render
  // manager is between configurations; the coordinator still requires an exact current frame
  // before it can submit video composition.
  EXPECT_TRUE(IsVideoCompositionExpected(false, true));
  EXPECT_TRUE(IsVideoCompositionExpected(true, false));
  EXPECT_FALSE(IsVideoCompositionExpected(false, false));

  VulkanRuntimeFrameInput input;
  input.videoExpected = IsVideoCompositionExpected(false, true);
  input.compositionMode = input.videoExpected ? VulkanCompositionMode::VIDEO_GUI
                                              : VulkanCompositionMode::GUI_ONLY;
  EXPECT_TRUE(input.videoExpected);
  EXPECT_EQ(input.compositionMode, VulkanCompositionMode::VIDEO_GUI);
}

TEST(VulkanRuntimeFrameInputTest, GuiOnlyInputHasNoVideoExpectation)
{
  VulkanRuntimeFrameInput input;
  input.compositionMode = VulkanCompositionMode::GUI_ONLY;

  EXPECT_EQ(input.compositionMode, VulkanCompositionMode::GUI_ONLY);
  EXPECT_FALSE(input.videoExpected);
  EXPECT_FALSE(input.videoFrame.has_value());
}

TEST(VulkanRuntimeFrameInputTest, InvalidVideoFrameFailsClosed)
{
  auto frame = ValidVideoFrame();
  frame.source.sequence = 0;
  EXPECT_FALSE(frame.IsValid());

  frame = ValidVideoFrame();
  frame.placement.destination.width = 0;
  EXPECT_FALSE(frame.IsValid());

  frame = ValidVideoFrame();
  frame.runtimeGeneration = 0;
  EXPECT_FALSE(frame.IsValid());
}

TEST(VulkanRuntimeFrameInputTest, RuntimeRejectsStaleVideoFrameGeneration)
{
  VulkanRuntimeBundle bundle;
  const KODI::VIDEO::PresentationTargetIdentity target{
      {1}, {1}, {KODI::VIDEO::OutputSurfaceEncoding::SDR,
               KODI::VIDEO::OutputColorPrimaries::BT709,
               KODI::VIDEO::OutputColorTransfer::SDR, KODI::VIDEO::OutputColorRange::FULL,
               KODI::VIDEO::OutputEncoding::SDR_BT709},
      {KODI::VIDEO::PresentationTargetComponentModel::RGB,
       KODI::VIDEO::PresentationTargetPrecisionRequirement::UNKNOWN,
       KODI::VIDEO::PresentationTargetAlphaRequirement::UNKNOWN}};
  const VulkanRuntimeRealizationKey realization{{1}, {1}, {1}};
  ASSERT_TRUE(TEST::VulkanRuntimeGenerationControllerTestAccess::SetPresentationOwnerFactsForTesting(
      bundle, 1, target, realization));

  EXPECT_FALSE(bundle.SetPresentedVideoFrame(true, ValidVideoFrame(2)));
  EXPECT_TRUE(bundle.SetPresentedVideoFrame(true, ValidVideoFrame(1)));
  EXPECT_FALSE(bundle.SetPresentedVideoFrame(true, ValidVideoFrame(1, 2)));
  EXPECT_TRUE(bundle.SetPresentedVideoFrame(false, std::nullopt));
}

TEST(VulkanRuntimeFrameInputTest, PreparingRuntimeResolvesGeometryWithoutPhysicalTargetUse)
{
  const auto publication = GeometryPublication({1, 2, 3});
  const auto frame = ResolveVulkanRuntimeVideoFrame(
      publication, 7, 9, TargetIdentity(2), {12}, {128, 72}, {{4, 5}, {64, 36}});

  ASSERT_TRUE(frame);
  EXPECT_TRUE(frame->IsValid());
  EXPECT_EQ(frame->geometry->targetIdentity, TargetIdentity(2));
  EXPECT_EQ(frame->geometry->targetGeneration, (KODI::VIDEO::PresentationTargetGeneration{12}));
  EXPECT_EQ(frame->geometry->targetExtent, (KODI::VIDEO::PixelExtent{128, 72}));
  EXPECT_EQ(frame->geometry->compositionResourceIdentity,
            (KODI::VIDEO::CompositionResourceGeometry::Identity{4, 5}));
}

TEST(VulkanRuntimeFrameInputTest, CurrentAndStagedRuntimesResolveIndependentTargetGeometry)
{
  const auto publication = GeometryPublication({1, 2, 3});
  const auto current = ResolveVulkanRuntimeVideoFrame(
      publication, 7, 8, TargetIdentity(2), {12}, {128, 72}, {{4, 5}, {64, 36}});
  const auto staged = ResolveVulkanRuntimeVideoFrame(
      publication, 7, 9, TargetIdentity(3), {13}, {256, 144}, {{6, 7}, {64, 36}});

  ASSERT_TRUE(current);
  ASSERT_TRUE(staged);
  EXPECT_EQ(current->geometry->targetIdentity, TargetIdentity(2));
  EXPECT_EQ(staged->geometry->targetIdentity, TargetIdentity(3));
  EXPECT_EQ(current->geometry->targetGeneration.value, 12u);
  EXPECT_EQ(staged->geometry->targetGeneration.value, 13u);
  EXPECT_EQ(current->geometry->compositionResourceIdentity,
            (KODI::VIDEO::CompositionResourceGeometry::Identity{4, 5}));
  EXPECT_EQ(staged->geometry->compositionResourceIdentity,
            (KODI::VIDEO::CompositionResourceGeometry::Identity{6, 7}));
  EXPECT_NE(current->geometry->destination, staged->geometry->destination);
  EXPECT_EQ(current->source, staged->source);
  EXPECT_EQ(current->geometry->semanticIdentity, staged->geometry->semanticIdentity);
}

TEST(VulkanRuntimeFrameInputTest, RuntimeGeometryRejectsUnpromisedResourceExtent)
{
  const auto publication = GeometryPublication({1, 2, 3});
  EXPECT_FALSE(ResolveVulkanRuntimeVideoFrame(
      publication, 7, 9, TargetIdentity(2), {12}, {128, 72}, {{4, 5}, {63, 36}}));
}
