#include "rendering/vulkan/VulkanCompletedVideoTarget.h"
#include "rendering/vulkan/VulkanVideoRenderTargetPreparation.h"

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

TEST(VulkanCompletedVideoTargetTest, ExactHdrLinearBt2020TargetQualifiesPqOutputPreparationT)
{
  auto target = Target();
  target.color.primaries = GuiColorPrimaries::BT2020;

  const auto facts = ResolveVulkanVideoRenderTargetPreparationFacts(
      &target, target.source, target.executionContext, OutputEncoding::PQ_BT2020,
      OutputColorRange::FULL);
  ASSERT_TRUE(facts);
  EXPECT_EQ(facts->availability, OutputPreparationAvailability::AVAILABLE);
  EXPECT_EQ(facts->encoding, OutputEncoding::PQ_BT2020);
  EXPECT_EQ(facts->range, OutputColorRange::FULL);
  EXPECT_EQ(facts->allocationWidth, target.extent.width);
  EXPECT_EQ(facts->allocationHeight, target.extent.height);
  EXPECT_EQ(facts->format, VideoRenderTargetFormat::RGBA16_FLOAT);
  EXPECT_EQ(facts->executionContextGeneration, target.executionContext.contextGeneration);

  // SDR remains the existing BT.709-linear FP16 route.
  target.color.primaries = GuiColorPrimaries::BT709;
  const auto sdrFacts = ResolveVulkanVideoRenderTargetPreparationFacts(
      &target, target.source, target.executionContext, OutputEncoding::SDR_BT709,
      OutputColorRange::FULL);
  ASSERT_TRUE(sdrFacts);
  EXPECT_EQ(sdrFacts->encoding, OutputEncoding::SDR_BT709);
}

TEST(VulkanCompletedVideoTargetTest, PqPreparationTRejectsWrongOrStalePhysicalTargetFacts)
{
  auto valid = Target();
  valid.color.primaries = GuiColorPrimaries::BT2020;
  const auto resolve = [&](const VulkanCompletedVideoTarget* target,
                           const VideoPictureIdentity& source,
                           const GraphicsExecutionContextIdentity& context)
  {
    return ResolveVulkanVideoRenderTargetPreparationFacts(
        target, source, context, OutputEncoding::PQ_BT2020, OutputColorRange::FULL);
  };
  ASSERT_TRUE(resolve(&valid, valid.source, valid.executionContext));
  EXPECT_FALSE(resolve(nullptr, valid.source, valid.executionContext));
  EXPECT_FALSE(resolve(&valid, VideoPictureIdentity{valid.source.epoch,
                                                    valid.source.sequence + 1,
                                                    valid.source.timelineGeneration},
                      valid.executionContext));
  EXPECT_FALSE(resolve(&valid, valid.source, Context(valid.executionContext.contextGeneration + 1)));

  auto invalid = valid;
  invalid.color.primaries = GuiColorPrimaries::BT709;
  EXPECT_FALSE(resolve(&invalid, invalid.source, invalid.executionContext));
  invalid = valid;
  invalid.color.transfer = GuiColorTransfer::PQ;
  EXPECT_FALSE(resolve(&invalid, invalid.source, invalid.executionContext));
  invalid = valid;
  invalid.format = VK_FORMAT_R8G8B8A8_UNORM;
  EXPECT_FALSE(resolve(&invalid, invalid.source, invalid.executionContext));
  invalid = valid;
  invalid.color.qualification = GuiColorDomainQualification::UNKNOWN;
  EXPECT_FALSE(resolve(&invalid, invalid.source, invalid.executionContext));
  invalid = valid;
  invalid.referenceWhiteIsSdr = false;
  EXPECT_FALSE(resolve(&invalid, invalid.source, invalid.executionContext));
  invalid = valid;
  invalid.alphaOpaque = false;
  EXPECT_FALSE(resolve(&invalid, invalid.source, invalid.executionContext));
  EXPECT_FALSE(ResolveVulkanVideoRenderTargetPreparationFacts(
      &valid, valid.source, valid.executionContext, OutputEncoding::HLG_BT2020,
      OutputColorRange::FULL));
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
