#include "rendering/vulkan/VulkanGuiWorkingTargetContract.h"

#include <cmath>

#include <gtest/gtest.h>

using namespace KODI::RENDERING::VULKAN;

namespace
{
float SrgbToLinear(float c)
{
  return c <= 0.04045F ? c / 12.92F : std::pow((c + 0.055F) / 1.055F, 2.4F);
}
} // namespace

TEST(VulkanGuiWorkingTargetTest, UsesModernFp16SampledColorAttachment)
{
  EXPECT_EQ(VulkanGuiWorkingTargetContract::FORMAT, VK_FORMAT_R16G16B16A16_SFLOAT);
  EXPECT_EQ(VulkanGuiWorkingTargetContract::USAGE,
            VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
  EXPECT_EQ(VulkanGuiWorkingTargetContract::REQUIRED_FORMAT_FEATURES,
            VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT |
                VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT);
  EXPECT_EQ(VulkanGuiWorkingTargetContract::PIXEL_PROBE_USAGE,
            VulkanGuiWorkingTargetContract::USAGE | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
  EXPECT_EQ(VulkanGuiWorkingTargetContract::PIXEL_PROBE_REQUIRED_FORMAT_FEATURES,
            VulkanGuiWorkingTargetContract::REQUIRED_FORMAT_FEATURES |
                VK_FORMAT_FEATURE_TRANSFER_SRC_BIT);
}

TEST(VulkanGuiWorkingTargetTest, UsesTransparentClear)
{
  const auto& clear = VulkanGuiWorkingTargetContract::CLEAR.float32;
  EXPECT_FLOAT_EQ(clear[0], 0.0F);
  EXPECT_FLOAT_EQ(clear[1], 0.0F);
  EXPECT_FLOAT_EQ(clear[2], 0.0F);
  EXPECT_FLOAT_EQ(clear[3], 0.0F);
}

TEST(VulkanGuiWorkingTargetTest, SrgbReferenceValues)
{
  EXPECT_FLOAT_EQ(SrgbToLinear(0.0F), 0.0F);
  EXPECT_NEAR(SrgbToLinear(0.04045F), 0.003130805F, 1e-7F);
  EXPECT_NEAR(SrgbToLinear(0.5F), 0.21404114F, 1e-7F);
  EXPECT_FLOAT_EQ(SrgbToLinear(1.0F), 1.0F);
}

TEST(VulkanGuiWorkingTargetTest, SourceOverProducesPremultipliedCoverage)
{
  constexpr float source = 0.5F;
  constexpr float alpha = 0.5F;
  const float firstRgb = source * alpha;
  const float firstAlpha = alpha;
  const float secondRgb = source * alpha + firstRgb * (1.0F - alpha);
  const float secondAlpha = alpha + firstAlpha * (1.0F - alpha);
  EXPECT_FLOAT_EQ(firstRgb, 0.25F);
  EXPECT_FLOAT_EQ(firstAlpha, 0.5F);
  EXPECT_FLOAT_EQ(secondRgb, 0.375F);
  EXPECT_FLOAT_EQ(secondAlpha, 0.75F);
}
