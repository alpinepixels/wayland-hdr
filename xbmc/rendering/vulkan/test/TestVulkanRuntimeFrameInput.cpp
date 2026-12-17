#include "../VulkanRuntimeFrameCoordinator.h"
#include "../VulkanRuntimeBundle.h"
#include "../VulkanRuntimeVideoGraph.h"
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

TEST(VulkanRuntimeFrameInputTest, JoinedOutputCannotMasqueradeAsUnqualifiedRawVideoFrame)
{
  auto frame = ValidVideoFrame();
  ASSERT_TRUE(frame.IsValid());
  frame.joinedOutput = VulkanOutputTargetHandle{};
  EXPECT_FALSE(frame.IsValid());
  frame.joinedOutput.reset();
  EXPECT_TRUE(frame.IsValid());
}

TEST(VulkanRuntimeFrameInputTest, JoinedSelectionResolvesOnlyExactFullCanvasOutput)
{
  using namespace KODI::VIDEO;
  const auto publication = GeometryPublication({1, 2, 3});
  VideoPresentationWorkTicket ticket;
  ticket.identity = {1, 1};
  ticket.source = publication.frame;
  ticket.handle = {1, 1};
  ticket.timelineGeneration = publication.frame.timelineGeneration;
  ticket.schedulerLifecycleGeneration = 1;
  ticket.rendererLifecycleGeneration = 1;
  ticket.rendererExecutionGeneration = 7;
  ticket.runtimeOwnerIdentity = 1;
  ticket.runtimeGeneration = 1;
  ticket.executionContextGeneration = 19;
  ticket.presentationTargetGeneration = 1;
  ticket.presentationTargetIdentity = TargetIdentity(1);
  ticket.outputPolicyAuthorityIdentity = 1;
  ticket.outputPolicyGeneration = 1;
  ticket.rendererPolicyGeneration = 1;
  ticket.displayPolicyGeneration = 1;
  ticket.settingsPolicyGeneration = 1;
  ASSERT_TRUE(ticket.IsValid());
  VulkanOutputTargetView output{reinterpret_cast<VkImage>(0x11),
      reinterpret_cast<VkImageView>(0x12), VK_FORMAT_R8G8B8A8_UNORM, {64, 36},
      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
      {1, 0, 1, 8, 9, {KODI::RENDERING::GraphicsBackendType::VULKAN, {7}, 19}}};
  ASSERT_TRUE(output.IsValid());
  auto resolved = ResolveVulkanJoinedOutputVideoFrame(publication, ticket, output);
  ASSERT_TRUE(resolved);
  EXPECT_TRUE(resolved->IsValid());
  EXPECT_EQ(resolved->joinedOutput, std::optional{output.handle});
  EXPECT_EQ(resolved->workTicket, std::optional{ticket});
  EXPECT_EQ(resolved->geometry->compositionResourceIdentity.targetGeneration, 8u);
  EXPECT_EQ(resolved->geometry->compositionResourceIdentity.imageGeneration, 9u);
  ++resolved->joinedOutput->imageGeneration;
  EXPECT_FALSE(resolved->IsValid());
  auto wrong = ticket;
  ++wrong.executionContextGeneration;
  EXPECT_FALSE(ResolveVulkanJoinedOutputVideoFrame(publication, wrong, output));
  auto cropped = publication;
  cropped.semantic.source.x2 = 32;
  EXPECT_FALSE(ResolveVulkanJoinedOutputVideoFrame(cropped, ticket, output));
  output.format = VK_FORMAT_B8G8R8A8_UNORM;
  const auto bgra = ResolveVulkanJoinedOutputVideoFrame(publication, ticket, output);
  ASSERT_TRUE(bgra);
  EXPECT_TRUE(bgra->IsValid());
  EXPECT_EQ(bgra->joinedOutput, std::optional{output.handle});
  output.format = VK_FORMAT_R16G16B16A16_SFLOAT;
  const auto linear = ResolveVulkanJoinedOutputVideoFrame(publication, ticket, output);
  ASSERT_TRUE(linear);
  EXPECT_EQ(linear->joinedOutput, std::optional{output.handle});
  EXPECT_FALSE(ResolveVulkanJoinedOutputVideoFrame(cropped, ticket, output));
  EXPECT_FALSE(ResolveVulkanJoinedOutputVideoFrame(publication, wrong, output));
  // Upscale and downscale to a full canvas, independently of source dimensions.
  for (const auto extent : {VkExtent2D{128, 72}, VkExtent2D{32, 18}})
  {
    output.extent = extent;
    const auto scaled = ResolveVulkanJoinedOutputVideoFrame(publication, ticket, output);
    ASSERT_TRUE(scaled);
    EXPECT_TRUE(scaled->IsValid());
    EXPECT_EQ(scaled->joinedOutput, std::optional{output.handle});
    EXPECT_EQ(scaled->workTicket, std::optional{ticket});
    EXPECT_EQ(scaled->geometry->decodedSampleProvenance,
              linear->geometry->decodedSampleProvenance);
    EXPECT_EQ(scaled->geometry->compositionResourceExtent,
              (PixelExtent{extent.width, extent.height}));
    EXPECT_EQ(scaled->geometry->sample,
              (CompositionResourceSampleRectF{0, 0, static_cast<double>(extent.width),
                                               static_cast<double>(extent.height)}));
    EXPECT_EQ(scaled->placement.source, scaled->placement.destination);
    auto bars = publication;
    bars.semantic.destination.y1 = 4;
    bars.semantic.destination.y2 = 32;
    const auto letterboxed = ResolveVulkanJoinedOutputVideoFrame(bars, ticket, output);
    ASSERT_TRUE(letterboxed);
    EXPECT_TRUE(letterboxed->IsValid());
    EXPECT_EQ(letterboxed->geometry->decodedSampleProvenance,
              scaled->geometry->decodedSampleProvenance);
    EXPECT_EQ(letterboxed->geometry->coverage, (TargetPixelBounds{0, 0, extent.width, extent.height}));
    EXPECT_EQ(letterboxed->placement.source, letterboxed->placement.destination);
    const auto rect = ResolveVulkanJoinedVideoRectangle(bars, {extent.width, extent.height}, true);
    ASSERT_TRUE(rect);
    EXPECT_EQ(*rect, (TargetPixelBounds{0, extent.height == 72 ? 8U : 2U,
                                       extent.width, extent.height == 72 ? 64U : 16U}));
    auto clipped = bars;
    clipped.semantic.destination.x1 = -1;
    EXPECT_FALSE(ResolveVulkanJoinedOutputVideoFrame(clipped, ticket, output));
    auto rotated = publication;
    rotated.semantic.rotation = VideoQuarterTurn::DEG_90;
    EXPECT_FALSE(ResolveVulkanJoinedOutputVideoFrame(rotated, ticket, output));
    EXPECT_FALSE(ResolveVulkanJoinedOutputVideoFrame(cropped, ticket, output));
    EXPECT_FALSE(ResolveVulkanJoinedOutputVideoFrame(publication, wrong, output));
    output.format = VK_FORMAT_B8G8R8A8_UNORM;
    EXPECT_FALSE(ResolveVulkanJoinedOutputVideoFrame(bars, ticket, output));
    EXPECT_TRUE(ResolveVulkanJoinedOutputVideoFrame(publication, ticket, output));
    output.format = VK_FORMAT_R16G16B16A16_SFLOAT;
  }
  output.extent = {64, 36};
  output.format = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
  for (const auto extent : {VkExtent2D{64, 36}, VkExtent2D{128, 72}, VkExtent2D{32, 18}})
  {
    output.extent = extent;
    auto bars = publication;
    bars.semantic.destination.y1 = 4;
    bars.semantic.destination.y2 = 32;
    for (const auto& geometry : {publication, bars})
    {
      const auto frame = ResolveVulkanJoinedOutputVideoFrame(geometry, ticket, output);
      ASSERT_TRUE(frame);
      EXPECT_TRUE(frame->IsValid());
      EXPECT_EQ(frame->joinedOutput, std::optional{output.handle});
      EXPECT_EQ(frame->workTicket, std::optional{ticket});
      EXPECT_EQ(frame->geometry->coverage, (TargetPixelBounds{0, 0, extent.width, extent.height}));
      EXPECT_FALSE(ResolveVulkanJoinedOutputVideoFrame(geometry, wrong, output));
    }
    EXPECT_FALSE(ResolveVulkanJoinedOutputVideoFrame(cropped, ticket, output));
  }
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

TEST(VulkanRuntimeFrameInputTest, PromotedCandidateFrameRequiresExactActiveExecutionBinding)
{
  using namespace KODI::VIDEO;
  const auto target = TargetIdentity(2);
  VideoOutputPreparationCandidateScope scope;
  scope.sourceIdentity = {1, 1, 3};
  scope.intentGeneration = 4;
  scope.rendererGeneration = 6;
  scope.displayGeneration = 7;
  scope.settingsGeneration = 8;
  scope.presentationGeneration = {12};
  scope.presentationIdentity = target;
  scope.runtimeCandidateOwner = {30};
  scope.runtimeGeneration = 9;
  scope.outputPolicy = {4, 5};
  scope.outputEnvironment = {7, 8};
  scope.executionContextGeneration = 11;
  scope.desiredOutputState.encoding = OutputEncoding::SDR_BT709;
  scope.desiredOutputState.mode = VideoOutputMode::SDR;
  ASSERT_TRUE(scope.IsValid());
  const CandidateFrameExecutionAuthorization authorization{
      scope, {scope.runtimeCandidateOwner, scope.runtimeGeneration, scope.outputPolicy,
              scope.outputEnvironment, scope.executionContextGeneration,
              scope.presentationGeneration, scope.presentationIdentity, 0},
      {1, 2, 3}, {2, 31}, 2, 6, 19, std::nullopt};
  ASSERT_TRUE(authorization.IsValid());
  const VideoPresentationWorkTicket ticket{
      {1, 26}, authorization.frameIdentity, authorization.frameHandle, 3, 2, 2, 19,
      30, 9, 11, 12, target, 4, 5, 6, 7, 8};
  ASSERT_TRUE(ticket.IsValid());
  const PresentationTargetInstance active{target, {12}, PresentationTargetLifecycle::ACTIVE,
                                           PresentationTargetUseAdmission::OPEN};
  const auto matches = [&](const auto& auth, const auto& work, const auto& physical)
  {
    return MatchesPromotedCandidateVideoFrame(auth, work, physical, {30}, 9, 11, {4, 5}, {7, 8});
  };
  EXPECT_TRUE(matches(authorization, ticket, active));
  auto preparing = active;
  preparing.lifecycle = PresentationTargetLifecycle::PREPARING;
  EXPECT_FALSE(matches(authorization, ticket, preparing));
  auto closed = active;
  closed.useAdmission = PresentationTargetUseAdmission::CLOSED;
  EXPECT_FALSE(matches(authorization, ticket, closed));
  auto otherTarget = active;
  otherTarget.generation = {13};
  EXPECT_FALSE(matches(authorization, ticket, otherTarget));
  otherTarget = active;
  otherTarget.identity = TargetIdentity(3);
  EXPECT_FALSE(matches(authorization, ticket, otherTarget));
  auto different = ticket;
  ++different.source.sequence;
  EXPECT_FALSE(matches(authorization, different, active));
  different = ticket;
  ++different.handle.generation;
  EXPECT_FALSE(matches(authorization, different, active));
  different = ticket;
  ++different.rendererLifecycleGeneration;
  EXPECT_FALSE(matches(authorization, different, active));
  different = ticket;
  ++different.rendererExecutionGeneration;
  EXPECT_FALSE(matches(authorization, different, active));
  different = ticket;
  ++different.runtimeOwnerIdentity;
  EXPECT_FALSE(matches(authorization, different, active));
  different = ticket;
  ++different.runtimeGeneration;
  EXPECT_FALSE(matches(authorization, different, active));
  different = ticket;
  ++different.executionContextGeneration;
  EXPECT_FALSE(matches(authorization, different, active));
  different = ticket;
  ++different.outputPolicyGeneration;
  EXPECT_FALSE(matches(authorization, different, active));
  different = ticket;
  ++different.rendererPolicyGeneration;
  EXPECT_FALSE(matches(authorization, different, active));
  different = ticket;
  ++different.displayPolicyGeneration;
  EXPECT_FALSE(matches(authorization, different, active));
  different = ticket;
  ++different.settingsPolicyGeneration;
  EXPECT_FALSE(matches(authorization, different, active));
  EXPECT_FALSE(MatchesPromotedCandidateVideoFrame(
      authorization, ticket, active, {30}, 9, 11, {4, 5}, {7, 9}));
  EXPECT_FALSE(MatchesPromotedCandidateVideoFrame(
      authorization, ticket, active, {30}, 9, 11, {4, 6}, {7, 8}));
  EXPECT_FALSE(MatchesPromotedCandidateVideoFrame(
      authorization, ticket, active, {31}, 9, 11, {4, 5}, {7, 8}));
}
