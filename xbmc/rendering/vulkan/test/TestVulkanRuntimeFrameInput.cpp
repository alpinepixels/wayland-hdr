#include "../VulkanRuntimeFrameCoordinator.h"
#include "../VulkanRuntimeBundle.h"

#include <gtest/gtest.h>

using namespace KODI::RENDERING::VULKAN;

namespace
{
VulkanRuntimeFrameInput::VideoFrame ValidVideoFrame(uint64_t runtimeGeneration = 1)
{
  VulkanRuntimeFrameInput::VideoFrame frame;
  frame.source = {1, 2, 3};
  frame.placement = {4, 5, 64, 36};
  frame.rendererExecutionGeneration = 7;
  frame.runtimeGeneration = runtimeGeneration;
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
  EXPECT_FALSE(bundle.SetPresentedVideoFrame(true, ValidVideoFrame(2)));
  EXPECT_TRUE(bundle.SetPresentedVideoFrame(true, ValidVideoFrame(1)));
  EXPECT_TRUE(bundle.SetPresentedVideoFrame(false, std::nullopt));
}
