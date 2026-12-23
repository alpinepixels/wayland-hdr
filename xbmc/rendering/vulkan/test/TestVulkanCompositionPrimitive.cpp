#include "rendering/vulkan/VulkanCompositionColor.h"
#include "rendering/vulkan/VulkanCompositionPrimitive.h"
#include "rendering/vulkan/VulkanGuiLegacyAppearance.h"
#include "rendering/vulkan/VulkanQualificationShaders.h"
#include "rendering/vulkan/test/VulkanTestFixtureHelpers.h"

#include <algorithm>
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

KODI::VIDEO::ResolvedPresentationGeometry CanonicalGeometry(
    const VulkanCompletedVideoTargetView& video, VkExtent2D outputExtent,
    VulkanCompositionVideoPlacement::Rect sample = {0, 0, 64, 32},
    VulkanCompositionVideoPlacement::Rect destination = {0, 0, 64, 32},
    uint32_t rotation = 0)
{
  using namespace KODI::VIDEO;
  const VideoQuarterTurn turn = rotation == 0   ? VideoQuarterTurn::DEG_0
                                : rotation == 90 ? VideoQuarterTurn::DEG_90
                                : rotation == 180 ? VideoQuarterTurn::DEG_180
                                                  : VideoQuarterTurn::DEG_270;
  const PresentationTargetIdentity target{
      {1}, {1}, {OutputSurfaceEncoding::SDR, OutputColorPrimaries::BT709,
               OutputColorTransfer::SDR, OutputColorRange::FULL, OutputEncoding::SDR_BT709},
      {PresentationTargetComponentModel::RGB, PresentationTargetPrecisionRequirement::UNKNOWN,
       PresentationTargetAlphaRequirement::UNKNOWN}};
  return {video.source,
          {1},
          target,
          {1},
          {video.targetGeneration, video.imageGeneration},
          {video.extent.width, video.extent.height},
          {outputExtent.width, outputExtent.height},
          {0, 0, static_cast<double>(video.extent.width),
           static_cast<double>(video.extent.height)},
          {sample.x, sample.y, sample.x + sample.width, sample.y + sample.height},
          {destination.x, destination.y, destination.x + destination.width,
           destination.y + destination.height},
          turn,
          VideoSpatialWarp::LINEAR,
          {static_cast<uint32_t>(std::max(0.0F, destination.x)),
           static_cast<uint32_t>(std::max(0.0F, destination.y)),
           static_cast<uint32_t>(destination.x + destination.width),
           static_cast<uint32_t>(destination.y + destination.height)},
          true};
}

void SetCanonicalPlacement(VulkanCompositionRequest& request,
                           VulkanCompositionVideoPlacement::Rect sample,
                           VulkanCompositionVideoPlacement::Rect destination,
                           uint32_t rotation = 0)
{
  const auto geometry = CanonicalGeometry(request.video, request.output.extent, sample,
                                          destination, rotation);
  const auto placement = MakeVulkanCompositionVideoPlacement(geometry, request.output.extent);
  if (placement)
    request.videoPlacement = *placement;
  else
    request.videoPlacement = {};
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
  SetCanonicalPlacement(request, {0, 0, 64, 32}, {0, 0, 64, 32});
  request.mode = mode;
  if (mode == VulkanCompositionWorkingMode::HDR_LINEAR_BT2020)
    request.guiReferenceWhiteNits = 203.0F;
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
  EXPECT_FLOAT_EQ(recordState.constants.guiWhiteScale, 1.0F);
  for (size_t i = 0; i < BT709_TO_BT2020_LINEAR.size(); ++i)
    EXPECT_FLOAT_EQ(recordState.constants.guiToWorking[i], BT709_TO_BT2020_LINEAR[i]);
}

TEST_F(VulkanCompositionPrimitiveTest, LegacyAppearancePushContractFollowsOutputGate)
{
  auto pipeline = MakePipeline();
  ASSERT_TRUE(pipeline);
  const bool enabled = GetVulkanGuiLegacyAppearance();
  auto request = Request();
  request.linearFp16Output = true;
  ASSERT_EQ(RecordVulkanComposition(Buffer, *pipeline, request, RecordApi()),
            VulkanCompositionRecordStatus::SUCCESS);
  EXPECT_EQ(recordState.constants.hdrMode,
            enabled ? VULKAN_GUI_COMPOSITION_FLAG_LEGACY_APPEARANCE : 0U);
  EXPECT_FLOAT_EQ(recordState.constants.bt1886A,
                  enabled ? VULKAN_GUI_LEGACY_BT1886_A : 0.0F);
  EXPECT_FLOAT_EQ(recordState.constants.bt1886B,
                  enabled ? VULKAN_GUI_LEGACY_BT1886_B : 0.0F);

  recordState = {};
  request.linearFp16Output = false;
  ASSERT_EQ(RecordVulkanComposition(Buffer, *pipeline, request, RecordApi()),
            VulkanCompositionRecordStatus::SUCCESS);
  EXPECT_EQ(recordState.constants.hdrMode, 0U);
  EXPECT_FLOAT_EQ(recordState.constants.bt1886A, 0.0F);
  EXPECT_FLOAT_EQ(recordState.constants.bt1886B, 0.0F);

  recordState = {};
  auto hdr = Request(VulkanCompositionWorkingMode::HDR_LINEAR_BT2020);
  hdr.linearFp16Output = true;
  ASSERT_EQ(RecordVulkanComposition(Buffer, *pipeline, hdr, RecordApi()),
            VulkanCompositionRecordStatus::SUCCESS);
  EXPECT_EQ(recordState.constants.hdrMode,
            VULKAN_GUI_COMPOSITION_FLAG_HDR_LINEAR_BT2020 |
                (enabled ? VULKAN_GUI_COMPOSITION_FLAG_LEGACY_APPEARANCE : 0U));
  EXPECT_FLOAT_EQ(recordState.constants.guiWhiteScale, 1.0F);
}

TEST_F(VulkanCompositionPrimitiveTest, HdrWhiteScaleAndMatrixAreSharedByBothCompositionRoutes)
{
  auto pipeline = MakePipeline();
  ASSERT_TRUE(pipeline);
  auto videoRequest = Request(VulkanCompositionWorkingMode::HDR_LINEAR_BT2020);
  videoRequest.guiReferenceWhiteNits = 250.0F;
  ASSERT_EQ(RecordVulkanComposition(Buffer, *pipeline, videoRequest, RecordApi()),
            VulkanCompositionRecordStatus::SUCCESS);
  const auto videoConstants = recordState.constants;
  EXPECT_FLOAT_EQ(videoConstants.guiWhiteScale, 250.0F / 203.0F);

  recordState = {};
  auto guiOnlyRequest = videoRequest;
  guiOnlyRequest.compositionMode = VulkanCompositionMode::GUI_ONLY;
  guiOnlyRequest.video = {};
  guiOnlyRequest.videoPlacement = {};
  guiOnlyRequest.descriptors.videoImageView = VK_NULL_HANDLE;
  guiOnlyRequest.descriptors.videoLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  guiOnlyRequest.descriptors.mode = VulkanCompositionMode::GUI_ONLY;
  ASSERT_EQ(RecordVulkanComposition(Buffer, *pipeline, guiOnlyRequest, RecordApi()),
            VulkanCompositionRecordStatus::SUCCESS);
  EXPECT_EQ(recordState.constants.guiWhiteScale, videoConstants.guiWhiteScale);
  EXPECT_EQ(std::memcmp(recordState.constants.guiToWorking, videoConstants.guiToWorking,
                        sizeof(videoConstants.guiToWorking)), 0);
  EXPECT_EQ(recordState.constants.hdrMode, videoConstants.hdrMode);
}

TEST_F(VulkanCompositionPrimitiveTest, VideoLayoutSupportsOneToOneUpscaleAndDownscale)
{
  auto pipeline = MakePipeline();
  ASSERT_TRUE(pipeline);

  auto request = Request();
  ASSERT_EQ(RecordVulkanComposition(Buffer, *pipeline, request, RecordApi()),
            VulkanCompositionRecordStatus::SUCCESS);
  EXPECT_FLOAT_EQ(recordState.constants.videoRect[0], 0.0F);
  EXPECT_FLOAT_EQ(recordState.constants.videoRect[2], 64.0F);
  EXPECT_FLOAT_EQ(recordState.constants.sourceRect[0], 0.0F);
  EXPECT_FLOAT_EQ(recordState.constants.sourceRect[2], 64.0F);

  recordState = {};
  request = Request();
  request.gui.extent = {128, 64};
  request.output.extent = {128, 64};
  SetCanonicalPlacement(request, {0, 0, 64, 32}, {0, 0, 128, 64});
  ASSERT_EQ(RecordVulkanComposition(Buffer, *pipeline, request, RecordApi()),
            VulkanCompositionRecordStatus::SUCCESS);
  EXPECT_FLOAT_EQ(recordState.constants.videoRect[2], 128.0F);
  EXPECT_FLOAT_EQ(recordState.constants.videoRect[3], 64.0F);
  EXPECT_EQ(request.videoPlacement.sampling,
            VulkanCompositionVideoPlacement::SamplingPolicy::LINEAR_CLAMP);

  recordState = {};
  request = Request();
  SetCanonicalPlacement(request, {0, 0, 64, 32}, {0, 0, 32, 16});
  EXPECT_EQ(RecordVulkanComposition(Buffer, *pipeline, request, RecordApi()),
            VulkanCompositionRecordStatus::SUCCESS);
}

TEST_F(VulkanCompositionPrimitiveTest, SourceCropAndOrientationAreCarriedToComposition)
{
  auto pipeline = MakePipeline();
  ASSERT_TRUE(pipeline);
  auto request = Request();
  SetCanonicalPlacement(request, {8.0F, 4.0F, 32.0F, 16.0F}, {16.0F, 8.0F, 32.0F, 16.0F});
  ASSERT_EQ(RecordVulkanComposition(Buffer, *pipeline, request, RecordApi()),
            VulkanCompositionRecordStatus::SUCCESS);
  EXPECT_FLOAT_EQ(recordState.constants.sourceRect[0], 8.0F);
  EXPECT_FLOAT_EQ(recordState.constants.sourceRect[1], 4.0F);
  EXPECT_FLOAT_EQ(recordState.constants.sourceRect[2], 32.0F);
  EXPECT_FLOAT_EQ(recordState.constants.sourceRect[3], 16.0F);
  EXPECT_FLOAT_EQ(recordState.constants.videoRect[0], 16.0F);
  EXPECT_FLOAT_EQ(recordState.constants.videoRect[1], 8.0F);

  recordState = {};
  SetCanonicalPlacement(request, {8.0F, 4.0F, 32.0F, 16.0F}, {16.0F, 8.0F, 32.0F, 16.0F}, 90);
  EXPECT_EQ(RecordVulkanComposition(Buffer, *pipeline, request, RecordApi()),
            VulkanCompositionRecordStatus::SUCCESS);
  EXPECT_EQ(recordState.drawCount, 1U);
  EXPECT_EQ(recordState.constants.padding[0], 90U);
}

TEST_F(VulkanCompositionPrimitiveTest, OutOfBoundsSourceLayoutFailsBeforeRecording)
{
  auto pipeline = MakePipeline();
  ASSERT_TRUE(pipeline);
  auto request = Request();
  ASSERT_TRUE(request.videoPlacement.canonicalGeometry);
  request.videoPlacement.source = {60.0F, 0.0F, 8.0F, 32.0F};
  request.videoPlacement.canonicalGeometry->sample = {60.0, 0.0, 68.0, 32.0};
  EXPECT_EQ(RecordVulkanComposition(Buffer, *pipeline, request, RecordApi()),
            VulkanCompositionRecordStatus::INVALID_GEOMETRY);
  EXPECT_EQ(recordState.drawCount, 0U);
}

TEST_F(VulkanCompositionPrimitiveTest, VideoGuiRequiresCanonicalFrameResourceAndTargetGeometry)
{
  auto pipeline = MakePipeline();
  ASSERT_TRUE(pipeline);

  auto request = Request();
  request.videoPlacement.canonicalGeometry.reset();
  EXPECT_EQ(RecordVulkanComposition(Buffer, *pipeline, request, RecordApi()),
            VulkanCompositionRecordStatus::INVALID_VIDEO_CONTRACT);

  request = Request();
  request.video.source.sequence++;
  EXPECT_EQ(RecordVulkanComposition(Buffer, *pipeline, request, RecordApi()),
            VulkanCompositionRecordStatus::INVALID_VIDEO_CONTRACT);

  request = Request();
  request.video.extent.width++;
  EXPECT_EQ(RecordVulkanComposition(Buffer, *pipeline, request, RecordApi()),
            VulkanCompositionRecordStatus::INVALID_VIDEO_CONTRACT);

  request = Request();
  request.output.extent.width++;
  EXPECT_EQ(RecordVulkanComposition(Buffer, *pipeline, request, RecordApi()),
            VulkanCompositionRecordStatus::INVALID_GEOMETRY);

  request = Request();
  request.videoPlacement.canonicalGeometry->warp =
      KODI::VIDEO::VideoSpatialWarp::KODI_NONLINEAR_HORIZONTAL;
  EXPECT_EQ(RecordVulkanComposition(Buffer, *pipeline, request, RecordApi()),
            VulkanCompositionRecordStatus::INVALID_GEOMETRY);
  EXPECT_EQ(recordState.drawCount, 0U);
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
  request.videoPlacement.destination.width = 32;
  EXPECT_EQ(RecordVulkanComposition(Buffer, *pipeline, request, RecordApi()),
            VulkanCompositionRecordStatus::INVALID_GEOMETRY);
  EXPECT_EQ(recordState.drawCount, 0U);

  recordState = {};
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

TEST_F(VulkanCompositionPrimitiveTest, VideoOnlyUsesExactVideoInputWithoutGuiContract)
{
  auto pipeline = MakePipeline();
  ASSERT_TRUE(pipeline);
  auto request = Request();
  request.compositionMode = VulkanCompositionMode::VIDEO_ONLY;
  request.gui = {};
  request.guiReferenceWhiteNits.reset();
  request.descriptors.guiImageView = VK_NULL_HANDLE;
  request.descriptors.guiLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  request.descriptors.mode = VulkanCompositionMode::VIDEO_ONLY;
  request.linearFp16Output = true;

  EXPECT_EQ(RecordVulkanComposition(Buffer, *pipeline, request, RecordApi()),
            VulkanCompositionRecordStatus::SUCCESS);
  EXPECT_EQ(recordState.drawCount, 1U);
  EXPECT_EQ(recordState.constants.hdrMode, 0U);
  EXPECT_FLOAT_EQ(recordState.constants.bt1886A, 0.0F);
  EXPECT_FLOAT_EQ(recordState.constants.bt1886B, 0.0F);
}

TEST_F(VulkanCompositionPrimitiveTest, VideoOnlyFailsClosedForStaleTargetOrInvalidEncoding)
{
  auto pipeline = MakePipeline();
  ASSERT_TRUE(pipeline);
  auto request = Request();
  request.compositionMode = VulkanCompositionMode::VIDEO_ONLY;
  request.gui = {};
  request.guiReferenceWhiteNits.reset();
  request.descriptors.guiImageView = VK_NULL_HANDLE;
  request.descriptors.guiLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  request.descriptors.mode = VulkanCompositionMode::VIDEO_ONLY;

  request.video.targetGeneration++;
  EXPECT_EQ(RecordVulkanComposition(Buffer, *pipeline, request, RecordApi()),
            VulkanCompositionRecordStatus::INVALID_VIDEO_CONTRACT);
  EXPECT_EQ(recordState.drawCount, 0U);

  request = Request();
  request.compositionMode = VulkanCompositionMode::VIDEO_ONLY;
  request.gui = {};
  request.guiReferenceWhiteNits.reset();
  request.descriptors.guiImageView = VK_NULL_HANDLE;
  request.descriptors.guiLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  request.descriptors.mode = VulkanCompositionMode::VIDEO_ONLY;
  request.video.color.primaries = GuiColorPrimaries::BT2020;
  EXPECT_EQ(RecordVulkanComposition(Buffer, *pipeline, request, RecordApi()),
            VulkanCompositionRecordStatus::INCOMPATIBLE_COLOR_DOMAIN);
  EXPECT_EQ(recordState.drawCount, 0U);
}

TEST(VulkanCompositionColorTest, ConvertsLinearBt709WithoutTransferOrClamping)
{
  const auto converted = ConvertLinearBt709ToBt2020({1.0F, 0.0F, 0.0F});
  EXPECT_FLOAT_EQ(converted[0], BT709_TO_BT2020_LINEAR[0]);
  EXPECT_FLOAT_EQ(converted[1], BT709_TO_BT2020_LINEAR[3]);
  EXPECT_FLOAT_EQ(converted[2], BT709_TO_BT2020_LINEAR[6]);
}

TEST(VulkanCompositionColorTest, MapsLinearGuiAtCandidateWhiteIntoHdrWorkingDomain)
{
  EXPECT_FLOAT_EQ(*ResolveGuiHdrWhiteScale(100.0F), 100.0F / 203.0F);
  EXPECT_FLOAT_EQ(*ResolveGuiHdrWhiteScale(203.0F), 1.0F);
  EXPECT_FLOAT_EQ(*ResolveGuiHdrWhiteScale(250.0F), 250.0F / 203.0F);

  const auto black = MapLinearGuiBt709ToHdrWorking({0.0F, 0.0F, 0.0F}, 250.0F);
  EXPECT_NEAR(black[0], 0.0F, 1e-7F);
  EXPECT_NEAR(black[1], 0.0F, 1e-7F);
  EXPECT_NEAR(black[2], 0.0F, 1e-7F);

  for (const float referenceWhite : {203.0F, 250.0F})
  {
    const float expected = referenceWhite / 203.0F;
    const auto white = MapLinearGuiBt709ToHdrWorking({1.0F, 1.0F, 1.0F}, referenceWhite);
    EXPECT_NEAR(white[0], expected, 2e-6F);
    EXPECT_NEAR(white[1], expected, 2e-6F);
    EXPECT_NEAR(white[2], expected, 2e-6F);
    const auto half = MapLinearGuiBt709ToHdrWorking({0.5F, 0.5F, 0.5F}, referenceWhite);
    EXPECT_NEAR(half[0], expected * 0.5F, 2e-6F);
    EXPECT_NEAR(half[1], expected * 0.5F, 2e-6F);
    EXPECT_NEAR(half[2], expected * 0.5F, 2e-6F);
  }

  for (size_t channel = 0; channel < 3; ++channel)
  {
    std::array<float, 3> primary{};
    primary[channel] = 1.0F;
    const auto expected = ConvertLinearBt709ToBt2020(primary);
    const auto actual = MapLinearGuiBt709ToHdrWorking(primary, 203.0F);
    for (size_t component = 0; component < 3; ++component)
      EXPECT_FLOAT_EQ(actual[component], expected[component]);
    const auto scaled = MapLinearGuiBt709ToHdrWorking(primary, 250.0F);
    for (size_t component = 0; component < 3; ++component)
      EXPECT_NEAR(scaled[component], expected[component] * (250.0F / 203.0F), 2e-6F);
  }
  EXPECT_GT(MapLinearGuiBt709ToHdrWorking({1.0F, 1.0F, 1.0F}, 250.0F)[0], 1.0F);
  EXPECT_FALSE(ResolveGuiHdrWhiteScale(0.0F));
}

TEST(VulkanCompositionColorTest, EncodedSrgbReferenceDecodesBeforeWhitePlacement)
{
  const auto decodeSrgb = [](float encoded) {
    return encoded <= 0.04045F ? encoded / 12.92F
                               : std::pow((encoded + 0.055F) / 1.055F, 2.4F);
  };
  const float textureEncoded = 0.5F;
  const float tintEncoded = 0.8F;
  const std::array<float, 3> decodedMultiplied{
      decodeSrgb(textureEncoded) * decodeSrgb(tintEncoded),
      decodeSrgb(textureEncoded) * decodeSrgb(tintEncoded),
      decodeSrgb(textureEncoded) * decodeSrgb(tintEncoded)};
  const auto expected = MapLinearGuiBt709ToHdrWorking(decodedMultiplied, 250.0F);
  const float encodedMultiplyThenDecode = decodeSrgb(textureEncoded * (250.0F / 203.0F));
  EXPECT_NEAR(expected[0], ConvertLinearBt709ToBt2020(decodedMultiplied)[0] * (250.0F / 203.0F),
              1e-7F);
  EXPECT_NE(expected[0], encodedMultiplyThenDecode * decodeSrgb(tintEncoded));
}

TEST(VulkanCompositionColorTest, PremultipliedRgbMappingPreservesCoverageAlpha)
{
  constexpr std::array<float, 4> input{0.25F, 0.125F, 0.0625F, 0.375F};
  const auto mappedRgb = MapLinearGuiBt709ToHdrWorking({input[0], input[1], input[2]}, 250.0F);
  // This mirrors the shader's vec3 mapping and vec4 assembly: transform RGB
  // only, retain the source coverage component exactly.
  const std::array<float, 4> mapped{mappedRgb[0], mappedRgb[1], mappedRgb[2], input[3]};
  EXPECT_FLOAT_EQ(mapped[3], input[3]);
  EXPECT_GT(mapped[0], 0.0F);

  const auto transparent = MapLinearGuiBt709ToHdrWorking({0.0F, 0.0F, 0.0F}, 250.0F);
  EXPECT_FLOAT_EQ(transparent[0], 0.0F);
  EXPECT_FLOAT_EQ(transparent[1], 0.0F);
  EXPECT_FLOAT_EQ(transparent[2], 0.0F);
}

TEST(VulkanCompositionColorTest, MapsPremultipliedGuiEnvelopeWithoutChangingWorkingUnit)
{
  const GuiCompositionColorDomain linear709{GuiColorModel::RGB, GuiColorPrimaries::BT709,
                                             GuiColorTransfer::LINEAR,
                                             GuiColorDomainQualification::QUALIFIED};
  const auto source = LinearSignalEnvelope::Proven(
      linear709, 0.0F, 1.0F, HdrLinearWorkingScale::NITS_PER_UNIT,
      LinearSignalEnvelopeProvenance::PROVEN_BY_PRODUCER_CONTRACT, 31);
  const auto mapped = MapGuiSignalEnvelopeToHdrWorking(source, 250.0F, 31, 42);
  ASSERT_TRUE(mapped);
  EXPECT_EQ(mapped->domain.primaries, GuiColorPrimaries::BT2020);
  EXPECT_FLOAT_EQ(mapped->minimumLinearComponent, 0.0F);
  EXPECT_NEAR(mapped->maximumLinearComponent, 250.0F / 203.0F, 2e-6F);
  EXPECT_FLOAT_EQ(mapped->sdrReferenceWhiteNits, HdrLinearWorkingScale::NITS_PER_UNIT);
  EXPECT_EQ(mapped->compositionGeneration, 42U);
  EXPECT_FALSE(MapGuiSignalEnvelopeToHdrWorking(source, 250.0F, 30, 42));
}

TEST(VulkanCompositionColorTest, SourceOverEnvelopeUsesMappedPremultipliedGuiBound)
{
  const GuiCompositionColorDomain linear2020{GuiColorModel::RGB, GuiColorPrimaries::BT2020,
                                             GuiColorTransfer::LINEAR,
                                             GuiColorDomainQualification::QUALIFIED};
  const auto destination = LinearSignalEnvelope::Proven(
      linear2020, 0.0F, 0.2F, HdrLinearWorkingScale::NITS_PER_UNIT,
      LinearSignalEnvelopeProvenance::PROVEN_BY_PRODUCER_CONTRACT, 7);
  const auto gui = LinearSignalEnvelope::Proven(
      linear2020, 0.0F, 250.0F / 203.0F,
      HdrLinearWorkingScale::NITS_PER_UNIT,
      LinearSignalEnvelopeProvenance::PROVEN_BY_COMPOSITION, 8);
  const LinearSignalBlendContract blend{linear2020, GuiBlendOperator::SOURCE_OVER, true, true,
                                         0.0F, 1.0F, 9};
  const auto result = DeriveCompositionSignalEnvelope(destination, gui, blend);
  ASSERT_EQ(result.status, LinearSignalEnvelopeStatus::VALID);
  EXPECT_FLOAT_EQ(result.envelope.minimumLinearComponent, 0.0F);
  EXPECT_NEAR(result.envelope.maximumLinearComponent, 250.0F / 203.0F, 2e-6F);
}
