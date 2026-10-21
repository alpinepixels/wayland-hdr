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
