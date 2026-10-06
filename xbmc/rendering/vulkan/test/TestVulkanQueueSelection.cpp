#include "rendering/vulkan/VulkanQueueSelection.h"

#include <gtest/gtest.h>

using namespace KODI::RENDERING::VULKAN;

namespace
{
VulkanQueueFamilyCandidate Family(uint32_t index,
                                  VkQueueFlags flags,
                                  bool present,
                                  uint32_t count = 1)
{
  return {index, count, flags, present};
}

TEST(VulkanQueueSelection, CombinedGraphicsPresent)
{
  const auto result = SelectQueueFamilies({Family(4, VK_QUEUE_GRAPHICS_BIT, true)});
  ASSERT_TRUE(result.Succeeded());
  EXPECT_EQ(result.status, VulkanQueueSelectionStatus::SUCCESS_COMBINED_GRAPHICS_PRESENT);
  EXPECT_EQ(result.graphicsFamily, 4U);
  EXPECT_EQ(result.presentFamily, 4U);
}

TEST(VulkanQueueSelection, CombinedPreferredOverSplit)
{
  const auto result =
      SelectQueueFamilies({Family(0, VK_QUEUE_GRAPHICS_BIT, false), Family(1, 0, true),
                           Family(2, VK_QUEUE_GRAPHICS_BIT, true)});
  ASSERT_TRUE(result.Succeeded());
  EXPECT_EQ(result.graphicsFamily, 2U);
  EXPECT_EQ(result.presentFamily, 2U);
}

TEST(VulkanQueueSelection, SplitFallback)
{
  const auto result =
      SelectQueueFamilies({Family(3, VK_QUEUE_GRAPHICS_BIT, false), Family(4, 0, true)});
  ASSERT_TRUE(result.Succeeded());
  EXPECT_EQ(result.status, VulkanQueueSelectionStatus::SUCCESS_SPLIT_GRAPHICS_PRESENT);
  EXPECT_EQ(result.graphicsFamily, 3U);
  EXPECT_EQ(result.presentFamily, 4U);
}

TEST(VulkanQueueSelection, MissingGraphicsFailsClosed)
{
  EXPECT_EQ(SelectQueueFamilies({Family(0, 0, true)}).status,
            VulkanQueueSelectionStatus::NO_GRAPHICS_QUEUE);
}

TEST(VulkanQueueSelection, MissingPresentFailsClosed)
{
  EXPECT_EQ(SelectQueueFamilies({Family(0, VK_QUEUE_GRAPHICS_BIT, false)}).status,
            VulkanQueueSelectionStatus::NO_WAYLAND_PRESENT_QUEUE);
}

TEST(VulkanQueueSelection, ZeroQueueCountIsNotSelectable)
{
  EXPECT_EQ(SelectQueueFamilies({Family(0, VK_QUEUE_GRAPHICS_BIT, true, 0)}).status,
            VulkanQueueSelectionStatus::NO_GRAPHICS_QUEUE);
}

TEST(VulkanQueueSelection, CombinedTieUsesLowestIndex)
{
  const auto result = SelectQueueFamilies(
      {Family(9, VK_QUEUE_GRAPHICS_BIT, true), Family(2, VK_QUEUE_GRAPHICS_BIT, true)});
  ASSERT_TRUE(result.Succeeded());
  EXPECT_EQ(result.graphicsFamily, 2U);
}

TEST(VulkanQueueSelection, SplitTieUsesLowestIndices)
{
  const auto result = SelectQueueFamilies({Family(9, VK_QUEUE_GRAPHICS_BIT, false),
                                           Family(3, VK_QUEUE_GRAPHICS_BIT, false),
                                           Family(8, 0, true), Family(4, 0, true)});
  ASSERT_TRUE(result.Succeeded());
  EXPECT_EQ(result.graphicsFamily, 3U);
  EXPECT_EQ(result.presentFamily, 4U);
}

TEST(VulkanQueueSelection, ExplicitIndicesOutrankContainerOrder)
{
  const auto result =
      SelectQueueFamilies({Family(8, 0, true), Family(1, VK_QUEUE_GRAPHICS_BIT, true),
                           Family(0, VK_QUEUE_GRAPHICS_BIT, true)});
  ASSERT_TRUE(result.Succeeded());
  EXPECT_EQ(result.graphicsFamily, 0U);
}

TEST(VulkanQueueSelection, VideoDecodePrefersAlreadyCreatedGraphicsOrPresentFamily)
{
  const std::vector<VulkanQueueFamilyCandidate> candidates{
      {0, 2, VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_VIDEO_DECODE_BIT_KHR, true,
       VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR},
      {1, 1, VK_QUEUE_VIDEO_DECODE_BIT_KHR, false, VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR}};
  EXPECT_EQ(SelectVideoDecodeFamily(candidates, VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR, 0, 0),
            0U);
}

TEST(VulkanQueueSelection, VideoDecodeSelectsLowestCompatibleSeparateFamily)
{
  const std::vector<VulkanQueueFamilyCandidate> candidates{
      {7, 1, VK_QUEUE_VIDEO_DECODE_BIT_KHR, false, VK_VIDEO_CODEC_OPERATION_DECODE_AV1_BIT_KHR},
      {3, 2, VK_QUEUE_VIDEO_DECODE_BIT_KHR, false, VK_VIDEO_CODEC_OPERATION_DECODE_AV1_BIT_KHR},
      {1, 1, VK_QUEUE_VIDEO_DECODE_BIT_KHR, false, VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR}};
  EXPECT_EQ(SelectVideoDecodeFamily(candidates, VK_VIDEO_CODEC_OPERATION_DECODE_AV1_BIT_KHR, 0, 2),
            3U);
  EXPECT_EQ(SelectVideoDecodeFamily(candidates, VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR, 0, 2),
            1U);
  EXPECT_EQ(SelectVideoDecodeFamily(candidates, VK_VIDEO_CODEC_OPERATION_DECODE_VP9_BIT_KHR, 0, 2),
            UINT32_MAX);
}
} // namespace
