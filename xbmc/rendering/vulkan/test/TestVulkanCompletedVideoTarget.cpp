#include "rendering/vulkan/VulkanCompletedVideoTarget.h"

#include <gtest/gtest.h>

using namespace KODI::RENDERING;
using namespace KODI::RENDERING::VULKAN;
using namespace KODI::VIDEO;

namespace
{
GraphicsExecutionContextIdentity Context(uint64_t generation = 3)
{
  return {GraphicsBackendType::VULKAN, GraphicsPhysicalDeviceIdentity{7}, generation};
}

VulkanCompletionToken Completion(const GraphicsExecutionContextIdentity& context)
{
  return {context, {2, 0}, reinterpret_cast<VkSemaphore>(0x11), 9};
}

VulkanCompletedVideoTarget Target()
{
  const auto context = Context();
  VulkanCompletedVideoTarget target;
  target.source = {4, 12, 8};
  target.executionContext = context;
  target.image = reinterpret_cast<VkImage>(0x21);
  target.consumerImageView = reinterpret_cast<VkImageView>(0x22);
  target.format = VK_FORMAT_R16G16B16A16_SFLOAT;
  target.extent = {3840, 2160};
  target.consumerLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  target.targetGeneration = 14;
  target.imageGeneration = 15;
  target.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
  target.color = {GuiColorModel::RGB, GuiColorPrimaries::BT709, GuiColorTransfer::LINEAR,
                  GuiColorDomainQualification::QUALIFIED};
  target.referenceWhiteIsSdr = true;
  target.alphaOpaque = true;
  target.signalEnvelope = LinearSignalEnvelope::Unknown(target.color, target.targetGeneration);
  target.producerCompletion = Completion(context);
  return target;
}
} // namespace

TEST(VulkanCompletedVideoTargetTest, ValidSdrTargetExposesExactImmutableFacts)
{
  const auto target = Target();
  ASSERT_TRUE(target.IsStructurallyValid());
  const auto view = MakeVulkanCompletedVideoTargetView(target);
  ASSERT_TRUE(view.IsStructurallyValid());
  EXPECT_EQ(view.image, target.image);
  EXPECT_EQ(view.imageView, target.consumerImageView);
  EXPECT_EQ(view.extent.width, 3840U);
  EXPECT_EQ(view.extent.height, 2160U);
  EXPECT_EQ(view.color.transfer, GuiColorTransfer::LINEAR);
  EXPECT_TRUE(view.referenceWhiteIsSdr);
  EXPECT_TRUE(view.alphaOpaque);
}

TEST(VulkanCompletedVideoTargetTest, HdrTargetUsesLinearBt2020AndOpaqueAlpha)
{
  auto target = Target();
  target.color.primaries = GuiColorPrimaries::BT2020;
  ASSERT_TRUE(target.IsStructurallyValid());
  EXPECT_EQ(MakeVulkanCompletedVideoTargetView(target).color.primaries,
            GuiColorPrimaries::BT2020);
}

TEST(VulkanCompletedVideoTargetTest, ExactSourceExecutionAndGenerationsAreRequired)
{
  const auto target = Target();
  EXPECT_TRUE(target.IsCurrentFor(Context(), target.source, 14, 15));
  EXPECT_FALSE(target.IsCurrentFor(Context(4), target.source, 14, 15));
  EXPECT_FALSE(target.IsCurrentFor(Context(), VideoPictureIdentity{5, 12, 8}, 14, 15));
  EXPECT_FALSE(target.IsCurrentFor(Context(), target.source, 16, 15));
  EXPECT_FALSE(target.IsCurrentFor(Context(), target.source, 14, 17));
}

TEST(VulkanCompletedVideoTargetTest, InvalidCompletionOrViewFailsClosed)
{
  auto target = Target();
  target.producerCompletion = {};
  EXPECT_FALSE(target.IsStructurallyValid());
  target = Target();
  target.consumerImageView = VK_NULL_HANDLE;
  EXPECT_FALSE(target.IsStructurallyValid());
}
