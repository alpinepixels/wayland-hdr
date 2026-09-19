#include "rendering/vulkan/VulkanCompositionColor.h"
#include "rendering/vulkan/VulkanCompositionPrimitive.h"
#include "rendering/vulkan/VulkanQualificationShaders.h"
#include "rendering/vulkan/test/VulkanTestFixtureHelpers.h"

#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::RENDERING;
using namespace KODI::RENDERING::VULKAN;
using namespace KODI::RENDERING::VULKAN::TEST;
using namespace KODI::VIDEO;

namespace
{
const VkImageView VideoView = reinterpret_cast<VkImageView>(0x401);
const VkImageView GuiView = reinterpret_cast<VkImageView>(0x402);
const VkDescriptorSet DescriptorSet = reinterpret_cast<VkDescriptorSet>(0x403);
const VkImage VideoImage = reinterpret_cast<VkImage>(0x404);
const VkImage GuiImage = reinterpret_cast<VkImage>(0x405);

struct RecordState
{
  VkPipeline pipeline{};
  VkPipelineLayout layout{};
  VkDescriptorSet descriptorSet{};
  VkViewport viewport{};
  VkRect2D scissor{};
  VulkanCompositionPushConstants constants{};
  uint32_t drawCount{};
  std::vector<std::string> events;
};

RecordState* g_recordState{};

void VKAPI_PTR BindPipeline(VkCommandBuffer, VkPipelineBindPoint, VkPipeline pipeline)
{
  g_recordState->events.emplace_back("BindPipeline");
  g_recordState->pipeline = pipeline;
}

void VKAPI_PTR SetViewport(VkCommandBuffer, uint32_t, uint32_t, const VkViewport* viewport)
{
  g_recordState->events.emplace_back("SetViewport");
  g_recordState->viewport = *viewport;
}

void VKAPI_PTR SetScissor(VkCommandBuffer, uint32_t, uint32_t, const VkRect2D* scissor)
{
  g_recordState->events.emplace_back("SetScissor");
  g_recordState->scissor = *scissor;
}

void VKAPI_PTR BindDescriptorSets(VkCommandBuffer,
                                  VkPipelineBindPoint,
                                  VkPipelineLayout layout,
                                  uint32_t,
                                  uint32_t,
                                  const VkDescriptorSet* descriptorSets,
                                  uint32_t,
                                  const uint32_t*)
{
  g_recordState->events.emplace_back("BindDescriptorSets");
  g_recordState->layout = layout;
  g_recordState->descriptorSet = descriptorSets[0];
}

void VKAPI_PTR PushConstants(VkCommandBuffer,
                             VkPipelineLayout,
                             VkShaderStageFlags,
                             uint32_t,
                             uint32_t size,
                             const void* values)
{
  g_recordState->events.emplace_back("PushConstants");
  ASSERT_EQ(size, sizeof(VulkanCompositionPushConstants));
  std::memcpy(&g_recordState->constants, values, sizeof(g_recordState->constants));
}

void VKAPI_PTR Draw(VkCommandBuffer, uint32_t vertexCount, uint32_t instanceCount,
                    uint32_t firstVertex, uint32_t firstInstance)
{
  g_recordState->events.emplace_back("Draw");
  EXPECT_EQ(vertexCount, 3U);
  EXPECT_EQ(instanceCount, 1U);
  EXPECT_EQ(firstVertex, 0U);
  EXPECT_EQ(firstInstance, 0U);
  ++g_recordState->drawCount;
}

VulkanCompositionNativeApi RecordApi()
{
  return {BeginRendering, EndRendering, BindPipeline, SetViewport, SetScissor, BindDescriptorSets,
          PushConstants, Draw};
}

std::unique_ptr<VulkanGraphicsPipeline> MakePipeline()
{
  const auto context = Identity();
  const VulkanDevice device(reinterpret_cast<VkInstance>(0x11),
                            reinterpret_cast<VkPhysicalDevice>(0x12), Device, nullptr, 3, 3,
                            Queue, Queue, context, {VK_KHR_SWAPCHAIN_EXTENSION_NAME}, UINT64_MAX,
                            {BeginRendering, EndRendering});
  const VulkanGraphicsPipelineRequest request{
      context, VulkanGuiWorkingTargetContract::FORMAT, QualificationVertexShaderWords,
      QualificationFragmentShaderWords, {}, {}, {}, {}, {}, false};
  auto result = CreateVulkanGraphicsPipeline(device, request, PipelineApi());
  EXPECT_EQ(result.status, VulkanGraphicsPipelineStatus::SUCCESS);
  return std::move(result.pipeline);
}

VulkanCompletedVideoTargetView Video(VulkanCompositionWorkingMode mode)
{
  const auto context = Identity();
  VulkanCompletedVideoTargetView video;
  video.image = VideoImage;
  video.imageView = VideoView;
  video.format = VulkanGuiWorkingTargetContract::FORMAT;
  video.extent = {64, 32};
  video.layout = VK_IMAGE_LAYOUT_GENERAL;
  video.executionContext = context;
  video.source = {4, 12, 8};
  video.targetGeneration = 7;
  video.imageGeneration = 8;
  video.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
  video.color = {GuiColorModel::RGB,
                 mode == VulkanCompositionWorkingMode::HDR_LINEAR_BT2020
                     ? GuiColorPrimaries::BT2020
                     : GuiColorPrimaries::BT709,
                 GuiColorTransfer::LINEAR, GuiColorDomainQualification::QUALIFIED};
  video.referenceWhiteIsSdr = true;
  video.alphaOpaque = true;
  video.signalEnvelope = LinearSignalEnvelope::Unknown(video.color, video.targetGeneration);
  return video;
}

VulkanCompositionRequest Request(VulkanCompositionWorkingMode mode =
                                     VulkanCompositionWorkingMode::SDR_LINEAR_BT709)
{
  VulkanCompositionRequest request;
  request.video = Video(mode);
  request.gui = {GuiImage,
                 GuiView,
                 VulkanGuiWorkingTargetContract::FORMAT,
                 {64, 32},
                 VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                 VK_IMAGE_USAGE_SAMPLED_BIT,
                 11,
                 12,
                 {GuiColorModel::RGB, GuiColorPrimaries::BT709, GuiColorTransfer::LINEAR,
                  GuiColorDomainQualification::QUALIFIED},
                 true,
                 true,
                 Identity(),
                 LinearSignalEnvelope::Unknown(
                     {GuiColorModel::RGB, GuiColorPrimaries::BT709, GuiColorTransfer::LINEAR,
                      GuiColorDomainQualification::QUALIFIED},
                     11)};
  request.output = {Image,
                    View,
                    VulkanGuiWorkingTargetContract::FORMAT,
                    {64, 32},
                    VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                    {2, 0, 3, 13, 14, Identity()},
                    mode};
  request.descriptors = {DescriptorSet, VideoView, GuiView, VK_IMAGE_LAYOUT_GENERAL,
                         VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, Identity()};
  request.videoPlacement = {0, 0, 64, 32};
  request.mode = mode;
  return request;
}

class VulkanCompositionPrimitiveTest : public testing::Test
{
protected:
  DrawFixtureState drawState;
  RecordState recordState;

  void SetUp() override
  {
    g_state = &drawState;
    g_recordState = &recordState;
  }

  void TearDown() override
  {
    g_recordState = nullptr;
    g_state = nullptr;
  }
};
} // namespace

TEST_F(VulkanCompositionPrimitiveTest, SdrRecordsExactFullscreenSourceOverDraw)
{
  auto pipeline = MakePipeline();
  ASSERT_TRUE(pipeline);
  const auto status = RecordVulkanComposition(Buffer, *pipeline, Request(), RecordApi());
  ASSERT_EQ(status, VulkanCompositionRecordStatus::SUCCESS);
  EXPECT_EQ(recordState.drawCount, 1U);
  EXPECT_EQ(recordState.pipeline, Pipeline);
  EXPECT_EQ(recordState.layout, Layout);
  EXPECT_EQ(recordState.descriptorSet, DescriptorSet);
  EXPECT_EQ(recordState.scissor.extent.width, 64U);
  EXPECT_EQ(recordState.scissor.extent.height, 32U);
  EXPECT_EQ(recordState.constants.hdrMode, 0U);
  EXPECT_FLOAT_EQ(recordState.constants.guiToWorking[0], 1.0F);
  EXPECT_FLOAT_EQ(recordState.constants.guiToWorking[4], 1.0F);
  EXPECT_FLOAT_EQ(recordState.constants.guiToWorking[8], 1.0F);
  EXPECT_EQ(recordState.events,
            (std::vector<std::string>{"BindPipeline", "SetViewport", "SetScissor",
                                      "BindDescriptorSets", "PushConstants", "Draw"}));
}

TEST_F(VulkanCompositionPrimitiveTest, HdrUsesOnlyTheDeclaredBt709ToBt2020Matrix)
{
  auto pipeline = MakePipeline();
  ASSERT_TRUE(pipeline);
  auto request = Request(VulkanCompositionWorkingMode::HDR_LINEAR_BT2020);
  ASSERT_EQ(RecordVulkanComposition(Buffer, *pipeline, request, RecordApi()),
            VulkanCompositionRecordStatus::SUCCESS);
  EXPECT_EQ(recordState.drawCount, 1U);
  EXPECT_EQ(recordState.constants.hdrMode, 1U);
  for (size_t i = 0; i < BT709_TO_BT2020_LINEAR.size(); ++i)
    EXPECT_FLOAT_EQ(recordState.constants.guiToWorking[i], BT709_TO_BT2020_LINEAR[i]);
}

TEST_F(VulkanCompositionPrimitiveTest, RejectsContractOrGeometryMismatchBeforeRecording)
{
  auto pipeline = MakePipeline();
  ASSERT_TRUE(pipeline);

  auto request = Request();
  request.gui.layout = VK_IMAGE_LAYOUT_GENERAL;
  EXPECT_EQ(RecordVulkanComposition(Buffer, *pipeline, request, RecordApi()),
            VulkanCompositionRecordStatus::INVALID_GUI_CONTRACT);
  EXPECT_EQ(recordState.drawCount, 0U);

  request = Request();
  request.descriptors.videoImageView = GuiView;
  EXPECT_EQ(RecordVulkanComposition(Buffer, *pipeline, request, RecordApi()),
            VulkanCompositionRecordStatus::INVALID_DESCRIPTOR_BINDING);
  EXPECT_EQ(recordState.drawCount, 0U);

  request = Request();
  request.videoPlacement.width = 32;
  EXPECT_EQ(RecordVulkanComposition(Buffer, *pipeline, request, RecordApi()),
            VulkanCompositionRecordStatus::INVALID_GEOMETRY);
  EXPECT_EQ(recordState.drawCount, 0U);

  request = Request();
  request.output.identity.executionContext = {GraphicsBackendType::VULKAN,
                                                GraphicsPhysicalDeviceIdentity{8}, 19};
  EXPECT_EQ(RecordVulkanComposition(Buffer, *pipeline, request, RecordApi()),
            VulkanCompositionRecordStatus::INVALID_DESCRIPTOR_BINDING);
  EXPECT_EQ(recordState.drawCount, 0U);
}

TEST_F(VulkanCompositionPrimitiveTest, GuiOnlyUsesOnlyTheRealGuiBinding)
{
  auto pipeline = MakePipeline();
  ASSERT_TRUE(pipeline);
  auto request = Request();
  request.compositionMode = VulkanCompositionMode::GUI_ONLY;
  request.video = {};
  request.descriptors.videoImageView = VK_NULL_HANDLE;
  request.descriptors.videoLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  request.descriptors.mode = VulkanCompositionMode::GUI_ONLY;
  request.videoPlacement = {};

  EXPECT_EQ(RecordVulkanComposition(Buffer, *pipeline, request, RecordApi()),
            VulkanCompositionRecordStatus::SUCCESS);
  EXPECT_EQ(recordState.drawCount, 1U);
}

TEST_F(VulkanCompositionPrimitiveTest, GuiOnlyRejectsAStaleOrMissingGuiBinding)
{
  auto pipeline = MakePipeline();
  ASSERT_TRUE(pipeline);
  auto request = Request();
  request.compositionMode = VulkanCompositionMode::GUI_ONLY;
  request.video = {};
  request.descriptors.videoImageView = VK_NULL_HANDLE;
  request.descriptors.videoLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  request.descriptors.mode = VulkanCompositionMode::GUI_ONLY;
  request.descriptors.guiImageView = VK_NULL_HANDLE;
  EXPECT_EQ(RecordVulkanComposition(Buffer, *pipeline, request, RecordApi()),
            VulkanCompositionRecordStatus::INVALID_DESCRIPTOR_BINDING);
  EXPECT_EQ(recordState.drawCount, 0U);
}

TEST(VulkanCompositionColorTest, ConvertsLinearBt709WithoutTransferOrClamping)
{
  const auto converted = ConvertLinearBt709ToBt2020({1.0F, 0.0F, 0.0F});
  EXPECT_FLOAT_EQ(converted[0], BT709_TO_BT2020_LINEAR[0]);
  EXPECT_FLOAT_EQ(converted[1], BT709_TO_BT2020_LINEAR[3]);
  EXPECT_FLOAT_EQ(converted[2], BT709_TO_BT2020_LINEAR[6]);
}
