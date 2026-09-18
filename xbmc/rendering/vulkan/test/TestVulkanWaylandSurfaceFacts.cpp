#include "rendering/vulkan/VulkanWaylandSurfaceFacts.h"

#include <gtest/gtest.h>

using namespace KODI::RENDERING::VULKAN;

TEST(VulkanWaylandSurfaceFactsTest, DistinguishesSurfaceFormatClasses)
{
  EXPECT_EQ(ClassifyVulkanSurfaceFormat(VK_FORMAT_R8G8B8A8_UNORM),
            VulkanSurfaceFormatClass::UNORM8);
  EXPECT_EQ(ClassifyVulkanSurfaceFormat(VK_FORMAT_B8G8R8A8_SRGB),
            VulkanSurfaceFormatClass::SRGB8);
  EXPECT_EQ(ClassifyVulkanSurfaceFormat(VK_FORMAT_A2B10G10R10_UNORM_PACK32),
            VulkanSurfaceFormatClass::PACKED10);
  EXPECT_EQ(ClassifyVulkanSurfaceFormat(VK_FORMAT_R16G16B16A16_SFLOAT),
            VulkanSurfaceFormatClass::FP16);
  EXPECT_EQ(ClassifyVulkanSurfaceFormat(VK_FORMAT_R8_UNORM), VulkanSurfaceFormatClass::OTHER);
}

TEST(VulkanWaylandSurfaceFactsTest, PreservesColorSpaceCategories)
{
  EXPECT_TRUE(IsSrgbNonlinearVulkanColorSpace(VK_COLOR_SPACE_SRGB_NONLINEAR_KHR));
  EXPECT_TRUE(IsPqVulkanColorSpace(VK_COLOR_SPACE_HDR10_ST2084_EXT));
  EXPECT_TRUE(IsHlgVulkanColorSpace(VK_COLOR_SPACE_HDR10_HLG_EXT));
  EXPECT_FALSE(IsPqVulkanColorSpace(VK_COLOR_SPACE_SRGB_NONLINEAR_KHR));
  EXPECT_FALSE(IsHlgVulkanColorSpace(VK_COLOR_SPACE_SRGB_NONLINEAR_KHR));
}

TEST(VulkanWaylandSurfaceFactsTest, NamesKnownVulkanColorSpacesExactly)
{
  EXPECT_EQ(VulkanSurfaceColorSpaceName(VK_COLOR_SPACE_SRGB_NONLINEAR_KHR),
            "VK_COLOR_SPACE_SRGB_NONLINEAR_KHR");
  EXPECT_EQ(VulkanSurfaceColorSpaceName(VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT),
            "VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT");
  EXPECT_EQ(VulkanSurfaceColorSpaceName(VK_COLOR_SPACE_DISPLAY_P3_LINEAR_EXT),
            "VK_COLOR_SPACE_DISPLAY_P3_LINEAR_EXT");
  EXPECT_EQ(VulkanSurfaceColorSpaceName(VK_COLOR_SPACE_BT709_LINEAR_EXT),
            "VK_COLOR_SPACE_BT709_LINEAR_EXT");
  EXPECT_EQ(VulkanSurfaceColorSpaceName(VK_COLOR_SPACE_BT709_NONLINEAR_EXT),
            "VK_COLOR_SPACE_BT709_NONLINEAR_EXT");
  EXPECT_EQ(VulkanSurfaceColorSpaceName(VK_COLOR_SPACE_BT2020_LINEAR_EXT),
            "VK_COLOR_SPACE_BT2020_LINEAR_EXT");
  EXPECT_EQ(VulkanSurfaceColorSpaceName(VK_COLOR_SPACE_HDR10_ST2084_EXT),
            "VK_COLOR_SPACE_HDR10_ST2084_EXT");
  EXPECT_EQ(VulkanSurfaceColorSpaceName(VK_COLOR_SPACE_ADOBERGB_LINEAR_EXT),
            "VK_COLOR_SPACE_ADOBERGB_LINEAR_EXT");
  EXPECT_EQ(VulkanSurfaceColorSpaceName(VK_COLOR_SPACE_PASS_THROUGH_EXT),
            "VK_COLOR_SPACE_PASS_THROUGH_EXT");
}

TEST(VulkanWaylandSurfaceFactsTest, DoesNotInferHdrPolicyFromUnrelatedColorSpaces)
{
  EXPECT_TRUE(IsPqVulkanColorSpace(VK_COLOR_SPACE_HDR10_ST2084_EXT));
  EXPECT_FALSE(IsPqVulkanColorSpace(VK_COLOR_SPACE_BT2020_LINEAR_EXT));
  EXPECT_FALSE(IsPqVulkanColorSpace(VK_COLOR_SPACE_PASS_THROUGH_EXT));
  EXPECT_FALSE(IsHlgVulkanColorSpace(VK_COLOR_SPACE_PASS_THROUGH_EXT));
  EXPECT_FALSE(IsHlgVulkanColorSpace(VK_COLOR_SPACE_BT709_NONLINEAR_EXT));
  EXPECT_EQ(VulkanSurfaceColorSpaceName(VK_COLOR_SPACE_HDR10_HLG_EXT),
            "VK_COLOR_SPACE_HDR10_HLG_EXT");
}

TEST(VulkanWaylandSurfaceFactsTest, PreservesExactFormatColorSpaceIdentityAndDuplicates)
{
  const std::vector<VkSurfaceFormatKHR> formats{{VK_FORMAT_R8G8B8A8_UNORM,
                                                  VK_COLOR_SPACE_SRGB_NONLINEAR_KHR},
                                                 {VK_FORMAT_A2B10G10R10_UNORM_PACK32,
                                                  VK_COLOR_SPACE_HDR10_ST2084_EXT}};
  EXPECT_EQ(formats[1].format, VK_FORMAT_A2B10G10R10_UNORM_PACK32);
  EXPECT_EQ(formats[1].colorSpace, VK_COLOR_SPACE_HDR10_ST2084_EXT);
  EXPECT_FALSE(HasDuplicateVulkanSurfaceFormats(formats));
  auto duplicate = formats;
  duplicate.push_back(formats.front());
  EXPECT_TRUE(HasDuplicateVulkanSurfaceFormats(duplicate));
}

TEST(VulkanWaylandSurfaceFactsTest, RepresentsQueueSupportAndSplitFamilies)
{
  EXPECT_TRUE(IsVulkanSurfacePresentSupported(VK_TRUE));
  EXPECT_FALSE(IsVulkanSurfacePresentSupported(VK_FALSE));
  EXPECT_FALSE(IsSplitVulkanPresentQueue(3, 3));
  EXPECT_TRUE(IsSplitVulkanPresentQueue(3, 5));
}

TEST(VulkanWaylandSurfaceFactsTest, ValidatesUsageExtentAndImageCount)
{
  VkSurfaceCapabilitiesKHR capabilities{};
  capabilities.minImageCount = 2;
  capabilities.maxImageCount = 4;
  capabilities.currentExtent = {1280, 720};
  capabilities.supportedUsageFlags = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                     VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
  EXPECT_TRUE(HasVulkanSurfaceUsage(capabilities, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT));
  EXPECT_FALSE(HasVulkanSurfaceUsage(capabilities, VK_IMAGE_USAGE_SAMPLED_BIT));
  EXPECT_TRUE(IsFixedVulkanSurfaceExtent(capabilities));
  EXPECT_TRUE(IsValidVulkanSurfaceImageCount(capabilities, 2));
  EXPECT_TRUE(IsValidVulkanSurfaceImageCount(capabilities, 4));
  EXPECT_FALSE(IsValidVulkanSurfaceImageCount(capabilities, 1));
  EXPECT_FALSE(IsValidVulkanSurfaceImageCount(capabilities, 5));

  capabilities.currentExtent = {UINT32_MAX, UINT32_MAX};
  capabilities.maxImageCount = 0;
  EXPECT_FALSE(IsFixedVulkanSurfaceExtent(capabilities));
  EXPECT_TRUE(IsValidVulkanSurfaceImageCount(capabilities, 100));
}
