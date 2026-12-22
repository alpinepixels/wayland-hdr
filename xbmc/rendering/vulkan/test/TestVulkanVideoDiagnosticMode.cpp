#include "rendering/vulkan/VulkanProductionRoutePolicy.h"
#include "rendering/vulkan/VulkanVideoDiagnosticMode.h"

#include <gtest/gtest.h>

using namespace KODI::RENDERING::VULKAN;

TEST(VulkanVideoDiagnosticModeTest, DefaultsToNormalAndRequiresExactOptIn)
{
  EXPECT_EQ(ParseVulkanVideoDiagnosticMode(""), VulkanVideoDiagnosticMode::NORMAL);
  EXPECT_EQ(ParseVulkanVideoDiagnosticMode("NORMAL"), VulkanVideoDiagnosticMode::NORMAL);
  EXPECT_EQ(ParseVulkanVideoDiagnosticMode("VIDEO_ONLY"), VulkanVideoDiagnosticMode::VIDEO_ONLY);
  EXPECT_EQ(ParseVulkanVideoDiagnosticMode("video_only"), VulkanVideoDiagnosticMode::NORMAL);
  EXPECT_EQ(ParseVulkanVideoDiagnosticMode(" VIDEO_ONLY"), VulkanVideoDiagnosticMode::NORMAL);
}

TEST(VulkanProductionRoutePolicyTest, DefaultOnWithExplicitDiagnosticOptOut)
{
  EXPECT_TRUE(VulkanProductionRouteEnabled(nullptr));
  EXPECT_TRUE(VulkanProductionRouteEnabled("1"));
  EXPECT_FALSE(VulkanProductionRouteEnabled("0"));
  EXPECT_FALSE(VulkanProductionRouteEnabled(""));
  EXPECT_FALSE(VulkanProductionRouteEnabled("invalid"));
}
