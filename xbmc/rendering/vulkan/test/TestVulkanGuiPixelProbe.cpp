#include "rendering/vulkan/VulkanGuiPixelProbe.h"

#include <cmath>

#include <gtest/gtest.h>

using namespace KODI::RENDERING::VULKAN;

TEST(VulkanGuiPixelProbeTest, DecodesBinary16Values)
{
  EXPECT_FLOAT_EQ(VulkanGuiBinary16ToFloat(0x0000), 0.0F);
  EXPECT_FLOAT_EQ(VulkanGuiBinary16ToFloat(0x8000), -0.0F);
  EXPECT_FLOAT_EQ(VulkanGuiBinary16ToFloat(0x3c00), 1.0F);
  EXPECT_FLOAT_EQ(VulkanGuiBinary16ToFloat(0xc000), -2.0F);
  EXPECT_FLOAT_EQ(VulkanGuiBinary16ToFloat(0x0001), std::ldexp(1.0F, -24));
  EXPECT_TRUE(std::isinf(VulkanGuiBinary16ToFloat(0x7c00)));
  EXPECT_TRUE(std::isnan(VulkanGuiBinary16ToFloat(0x7e00)));
}
