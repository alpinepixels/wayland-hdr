#include "rendering/vulkan/VulkanGraphicsPipeline.h"
#include "rendering/vulkan/VulkanFusedOutputPipeline.h"
#include "rendering/vulkan/VulkanCompositionPipeline.h"

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::RENDERING;
using namespace KODI::RENDERING::VULKAN;

namespace
{
const VkDevice Device = reinterpret_cast<VkDevice>(0x21);
const VkQueue Queue = reinterpret_cast<VkQueue>(0x31);
const VkShaderModule Vertex = reinterpret_cast<VkShaderModule>(0x41);
const VkShaderModule Fragment = reinterpret_cast<VkShaderModule>(0x42);
const VkPipelineLayout Layout = reinterpret_cast<VkPipelineLayout>(0x51);
const VkPipeline Pipeline = reinterpret_cast<VkPipeline>(0x61);
const VkDescriptorSetLayout DescriptorLayout = reinterpret_cast<VkDescriptorSetLayout>(0x71);

GraphicsExecutionContextIdentity Identity(uint64_t generation = 19)
{
  return {GraphicsBackendType::VULKAN, GraphicsPhysicalDeviceIdentity{7}, generation};
}

struct State
{
  VkShaderModuleCreateInfo shaderInfo[2]{};
  VkPipelineLayoutCreateInfo layoutInfo{};
  std::vector<VkPushConstantRange> pushConstantRanges;
  VkDescriptorSetLayoutCreateInfo descriptorLayoutInfo{};
  std::vector<VkDescriptorSetLayoutBinding> descriptorBindings;
  VkGraphicsPipelineCreateInfo pipelineInfo{};
  VkPipelineRenderingCreateInfo renderingInfo{};
  VkFormat renderingColorFormat{VK_FORMAT_UNDEFINED};
  VkPipelineShaderStageCreateInfo stages[2]{};
  VkPipelineVertexInputStateCreateInfo vertexInput{};
  VkPipelineInputAssemblyStateCreateInfo inputAssembly{};
  VkPipelineRasterizationStateCreateInfo raster{};
  VkPipelineMultisampleStateCreateInfo multisample{};
  VkPipelineColorBlendStateCreateInfo blend{};
  VkPipelineColorBlendAttachmentState blendAttachment{};
  VkPipelineDynamicStateCreateInfo dynamic{};
  std::vector<VkDynamicState> dynamicStates;
  VkResult vertexResult{VK_SUCCESS};
  VkResult fragmentResult{VK_SUCCESS};
  VkResult layoutResult{VK_SUCCESS};
  VkResult pipelineResult{VK_SUCCESS};
  int shaderCreateCalls{};
  int shaderDestroyCalls{};
  int layoutCreateCalls{};
  int layoutDestroyCalls{};
  int pipelineCreateCalls{};
  int pipelineDestroyCalls{};
  int descriptorLayoutCreateCalls{};
  int descriptorLayoutDestroyCalls{};
};

State* g_state{};

VKAPI_ATTR VkResult VKAPI_CALL CreateShader(VkDevice, const VkShaderModuleCreateInfo* info,
                                             const VkAllocationCallbacks*, VkShaderModule* module)
{
  const int index = g_state->shaderCreateCalls++;
  g_state->shaderInfo[index] = *info;
  const VkResult result = index == 0 ? g_state->vertexResult : g_state->fragmentResult;
  *module = index == 0 ? Vertex : Fragment;
  return result;
}
VKAPI_ATTR void VKAPI_CALL DestroyShader(VkDevice, VkShaderModule, const VkAllocationCallbacks*)
{
  ++g_state->shaderDestroyCalls;
}
VKAPI_ATTR VkResult VKAPI_CALL CreateLayout(VkDevice, const VkPipelineLayoutCreateInfo* info,
                                             const VkAllocationCallbacks*, VkPipelineLayout* layout)
{
  ++g_state->layoutCreateCalls;
  g_state->layoutInfo = *info;
  // Native create-info pointer members are borrowed only during this call.
  g_state->pushConstantRanges.clear();
  if (info->pushConstantRangeCount != 0)
    g_state->pushConstantRanges.assign(info->pPushConstantRanges,
                                      info->pPushConstantRanges + info->pushConstantRangeCount);
  g_state->layoutInfo.pPushConstantRanges = nullptr;
  *layout = Layout;
  return g_state->layoutResult;
}
VKAPI_ATTR void VKAPI_CALL DestroyLayout(VkDevice, VkPipelineLayout,
                                          const VkAllocationCallbacks*)
{
  ++g_state->layoutDestroyCalls;
}
VKAPI_ATTR VkResult VKAPI_CALL CreatePipeline(VkDevice, VkPipelineCache, uint32_t count,
                                               const VkGraphicsPipelineCreateInfo* info,
                                               const VkAllocationCallbacks*, VkPipeline* pipeline)
{
  ++g_state->pipelineCreateCalls;
  EXPECT_EQ(count, 1U);
  g_state->pipelineInfo = *info;
  g_state->renderingInfo = *static_cast<const VkPipelineRenderingCreateInfo*>(info->pNext);
  g_state->renderingColorFormat = g_state->renderingInfo.pColorAttachmentFormats[0];
  for (uint32_t i = 0; i < info->stageCount; ++i)
    g_state->stages[i] = info->pStages[i];
  g_state->vertexInput = *info->pVertexInputState;
  g_state->inputAssembly = *info->pInputAssemblyState;
  g_state->raster = *info->pRasterizationState;
  g_state->multisample = *info->pMultisampleState;
  g_state->blend = *info->pColorBlendState;
  g_state->blendAttachment = *info->pColorBlendState->pAttachments;
  g_state->dynamic = *info->pDynamicState;
  g_state->dynamicStates.assign(info->pDynamicState->pDynamicStates,
                                info->pDynamicState->pDynamicStates + info->pDynamicState->dynamicStateCount);
  *pipeline = Pipeline;
  return g_state->pipelineResult;
}
VKAPI_ATTR void VKAPI_CALL DestroyPipeline(VkDevice, VkPipeline, const VkAllocationCallbacks*)
{
  ++g_state->pipelineDestroyCalls;
}

VKAPI_ATTR VkResult VKAPI_CALL CreateDescriptorLayout(
    VkDevice, const VkDescriptorSetLayoutCreateInfo* info, const VkAllocationCallbacks*,
    VkDescriptorSetLayout* layout)
{
  ++g_state->descriptorLayoutCreateCalls;
  g_state->descriptorLayoutInfo = *info;
  g_state->descriptorBindings.assign(info->pBindings, info->pBindings + info->bindingCount);
  *layout = DescriptorLayout;
  return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL DestroyDescriptorLayout(
    VkDevice, VkDescriptorSetLayout, const VkAllocationCallbacks*)
{
  ++g_state->descriptorLayoutDestroyCalls;
}

VulkanGraphicsPipelineNativeApi Api()
{
  return {CreateShader, DestroyShader, CreateLayout, DestroyLayout, CreatePipeline, DestroyPipeline};
}

VulkanDescriptorNativeApi DescriptorApi()
{
  VulkanDescriptorNativeApi api;
  api.createDescriptorSetLayout = CreateDescriptorLayout;
  api.destroyDescriptorSetLayout = DestroyDescriptorLayout;
  return api;
}

VKAPI_ATTR void VKAPI_CALL BeginRendering(VkCommandBuffer, const VkRenderingInfoKHR*) {}
VKAPI_ATTR void VKAPI_CALL EndRendering(VkCommandBuffer) {}

VulkanDevice MakeDevice()
{
  return VulkanDevice(reinterpret_cast<VkInstance>(0x11), reinterpret_cast<VkPhysicalDevice>(0x12),
                      Device, nullptr, 3, 3, Queue, Queue, Identity(),
                      {VK_KHR_SWAPCHAIN_EXTENSION_NAME},
                      UINT64_MAX, {BeginRendering, EndRendering});
}

VulkanGraphicsPipelineRequest Request(GraphicsExecutionContextIdentity identity = Identity(),
                                      VkFormat format = VK_FORMAT_R8G8B8A8_UNORM)
{
  static constexpr uint32_t vertex[] = {0x07230203, 1, 2, 3};
  static constexpr uint32_t fragment[] = {0x07230203, 4, 5, 6};
  return {identity, format, vertex, fragment, {}, {}, {}, {}, {}, false};
}

class VulkanGraphicsPipelineTest : public testing::Test
{
protected:
  State state;
  void SetUp() override { g_state = &state; }
  void TearDown() override { g_state = nullptr; }
};
} // namespace

TEST_F(VulkanGraphicsPipelineTest, PublishesExactDynamicRenderingPipeline)
{
  auto device = MakeDevice();
  auto result = CreateVulkanGraphicsPipeline(device, Request(), Api());
  ASSERT_EQ(result.status, VulkanGraphicsPipelineStatus::SUCCESS);
  ASSERT_TRUE(result.pipeline);
  EXPECT_TRUE(result.pipeline->IsValid());
  EXPECT_EQ(result.pipeline->ExecutionContext(), Identity());
  EXPECT_EQ(result.pipeline->ColorFormat(), VK_FORMAT_R8G8B8A8_UNORM);
  EXPECT_EQ(state.pipelineInfo.renderPass, VK_NULL_HANDLE);
  EXPECT_EQ(state.pipelineInfo.layout, Layout);
  EXPECT_EQ(state.renderingInfo.colorAttachmentCount, 1U);
  EXPECT_EQ(state.renderingColorFormat, VK_FORMAT_R8G8B8A8_UNORM);
  EXPECT_EQ(state.renderingInfo.depthAttachmentFormat, VK_FORMAT_UNDEFINED);
  EXPECT_EQ(state.renderingInfo.stencilAttachmentFormat, VK_FORMAT_UNDEFINED);
}

TEST_F(VulkanGraphicsPipelineTest, ExactShaderStagesAndLayout)
{
  auto device = MakeDevice();
  auto result = CreateVulkanGraphicsPipeline(device, Request(), Api());
  ASSERT_TRUE(result.pipeline);
  EXPECT_EQ(state.shaderInfo[0].codeSize, sizeof(uint32_t) * 4);
  EXPECT_EQ(state.shaderInfo[1].codeSize, sizeof(uint32_t) * 4);
  EXPECT_EQ(state.stages[0].stage, VK_SHADER_STAGE_VERTEX_BIT);
  EXPECT_EQ(state.stages[1].stage, VK_SHADER_STAGE_FRAGMENT_BIT);
  EXPECT_STREQ(state.stages[0].pName, "main");
  EXPECT_STREQ(state.stages[1].pName, "main");
  EXPECT_EQ(state.layoutInfo.setLayoutCount, 0U);
  EXPECT_EQ(state.layoutInfo.pushConstantRangeCount, 0U);
}

TEST_F(VulkanGraphicsPipelineTest, ExactFixedFunctionContract)
{
  auto device = MakeDevice();
  auto result = CreateVulkanGraphicsPipeline(device, Request(), Api());
  ASSERT_TRUE(result.pipeline);
  EXPECT_EQ(state.vertexInput.vertexBindingDescriptionCount, 0U);
  EXPECT_EQ(state.vertexInput.vertexAttributeDescriptionCount, 0U);
  EXPECT_EQ(state.inputAssembly.topology, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
  EXPECT_FALSE(state.inputAssembly.primitiveRestartEnable);
  EXPECT_EQ(state.raster.polygonMode, VK_POLYGON_MODE_FILL);
  EXPECT_EQ(state.raster.cullMode, VK_CULL_MODE_NONE);
  EXPECT_EQ(state.raster.frontFace, VK_FRONT_FACE_COUNTER_CLOCKWISE);
  EXPECT_EQ(state.multisample.rasterizationSamples, VK_SAMPLE_COUNT_1_BIT);
  EXPECT_FALSE(state.multisample.sampleShadingEnable);
  EXPECT_FALSE(state.blendAttachment.blendEnable);
  EXPECT_EQ(state.blend.attachmentCount, 1U);
  EXPECT_EQ(state.blendAttachment.colorWriteMask, VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                                   VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT);
  EXPECT_EQ(state.dynamicStates, (std::vector<VkDynamicState>{VK_DYNAMIC_STATE_VIEWPORT,
                                                               VK_DYNAMIC_STATE_SCISSOR}));
}

TEST_F(VulkanGraphicsPipelineTest, InvalidDomainAndFormatRejectBeforeNativeCalls)
{
  auto device = MakeDevice();
  auto result = CreateVulkanGraphicsPipeline(device, Request(Identity(20)), Api());
  EXPECT_EQ(result.status, VulkanGraphicsPipelineStatus::INVALID_EXECUTION_DOMAIN);
  EXPECT_EQ(state.shaderCreateCalls, 0);
  result = CreateVulkanGraphicsPipeline(device, Request(Identity(), VK_FORMAT_UNDEFINED), Api());
  EXPECT_EQ(result.status, VulkanGraphicsPipelineStatus::INVALID_TARGET_FORMAT);
  EXPECT_EQ(state.shaderCreateCalls, 0);
}

TEST_F(VulkanGraphicsPipelineTest, InvalidShaderCodeAndCapabilityRejectBeforeNativeCalls)
{
  auto device = MakeDevice();
  auto request = Request();
  request.vertexShader = {};
  auto result = CreateVulkanGraphicsPipeline(device, request, Api());
  EXPECT_EQ(result.status, VulkanGraphicsPipelineStatus::INVALID_SHADER_CODE);
  EXPECT_EQ(state.shaderCreateCalls, 0);
  auto noDynamic = VulkanDevice(reinterpret_cast<VkInstance>(0x11), reinterpret_cast<VkPhysicalDevice>(0x12),
                                Device, nullptr, 3, 3, Queue, Queue, Identity(),
                                {VK_KHR_SWAPCHAIN_EXTENSION_NAME}, UINT64_MAX,
                                {});
  result = CreateVulkanGraphicsPipeline(noDynamic, Request(), Api());
  EXPECT_EQ(result.status, VulkanGraphicsPipelineStatus::DYNAMIC_RENDERING_NOT_ENABLED);
  EXPECT_EQ(state.shaderCreateCalls, 0);
}

TEST_F(VulkanGraphicsPipelineTest, FailureAtEachConstructionBoundaryRollsBack)
{
  auto device = MakeDevice();
  state.vertexResult = VK_ERROR_OUT_OF_HOST_MEMORY;
  auto result = CreateVulkanGraphicsPipeline(device, Request(), Api());
  EXPECT_EQ(result.status, VulkanGraphicsPipelineStatus::SHADER_MODULE_CREATION_FAILED);
  EXPECT_EQ(state.shaderDestroyCalls, 0);
  state = {};
  state.fragmentResult = VK_ERROR_OUT_OF_HOST_MEMORY;
  result = CreateVulkanGraphicsPipeline(device, Request(), Api());
  EXPECT_EQ(result.status, VulkanGraphicsPipelineStatus::SHADER_MODULE_CREATION_FAILED);
  EXPECT_EQ(state.shaderDestroyCalls, 1);
  state = {};
  state.layoutResult = VK_ERROR_OUT_OF_HOST_MEMORY;
  result = CreateVulkanGraphicsPipeline(device, Request(), Api());
  EXPECT_EQ(result.status, VulkanGraphicsPipelineStatus::PIPELINE_LAYOUT_CREATION_FAILED);
  EXPECT_EQ(state.shaderDestroyCalls, 2);
  state = {};
  state.pipelineResult = VK_ERROR_OUT_OF_HOST_MEMORY;
  result = CreateVulkanGraphicsPipeline(device, Request(), Api());
  EXPECT_EQ(result.status, VulkanGraphicsPipelineStatus::GRAPHICS_PIPELINE_CREATION_FAILED);
  EXPECT_EQ(state.shaderDestroyCalls, 2);
  EXPECT_EQ(state.layoutDestroyCalls, 1);
}

TEST_F(VulkanGraphicsPipelineTest, MoveAndDestructionAreSingleOwner)
{
  auto device = MakeDevice();
  auto result = CreateVulkanGraphicsPipeline(device, Request(), Api());
  ASSERT_TRUE(result.pipeline);
  {
    VulkanGraphicsPipeline moved(std::move(*result.pipeline));
    EXPECT_TRUE(moved.IsValid());
    EXPECT_FALSE(result.pipeline->IsValid());
    VulkanGraphicsPipeline assigned(std::move(moved));
    EXPECT_TRUE(assigned.IsValid());
    EXPECT_FALSE(moved.IsValid());
    result.pipeline.reset();
    EXPECT_EQ(state.pipelineDestroyCalls, 0);
    EXPECT_EQ(state.layoutDestroyCalls, 0);
  }
  EXPECT_EQ(state.pipelineDestroyCalls, 1);
  EXPECT_EQ(state.layoutDestroyCalls, 1);
}

TEST_F(VulkanGraphicsPipelineTest, FusedPipelineVariantsUseExactInputsAndStayWithinGuaranteedPushSize)
{
  auto device = MakeDevice();
  constexpr std::array<VulkanCompositionMode, 3> modes{
      VulkanCompositionMode::GUI_ONLY, VulkanCompositionMode::VIDEO_ONLY,
      VulkanCompositionMode::VIDEO_GUI};
  constexpr std::array encodings{VulkanFusedOutputEncoding::SDR_BT1886,
                                VulkanFusedOutputEncoding::PQ_ST2084,
                                VulkanFusedOutputEncoding::SDR_LINEAR,
                                VulkanFusedOutputEncoding::HDR_LINEAR};
  for (const auto encoding : encodings)
  {
    for (const auto mode : modes)
    {
      state = {};
      const VkFormat outputFormat = encoding == VulkanFusedOutputEncoding::SDR_BT1886
                                        ? VK_FORMAT_B8G8R8A8_UNORM
                                        : (encoding == VulkanFusedOutputEncoding::SDR_LINEAR ||
                                           encoding == VulkanFusedOutputEncoding::HDR_LINEAR)
                                              ? VK_FORMAT_R16G16B16A16_SFLOAT
                                              : VK_FORMAT_A2B10G10R10_UNORM_PACK32;
      auto result = CreateVulkanFusedOutputPipeline(device, outputFormat, mode, encoding,
                                                    Api(), DescriptorApi());
      ASSERT_NE(result.descriptorLayout, VK_NULL_HANDLE);
      ASSERT_NE(result.pipeline, nullptr);
      EXPECT_EQ(result.pipeline->ColorFormat(), outputFormat);
      ASSERT_EQ(state.layoutInfo.pushConstantRangeCount, 1U);
      ASSERT_EQ(state.pushConstantRanges.size(), 1U);
      EXPECT_EQ(state.pushConstantRanges[0].size, 128U);
      EXPECT_LE(state.pushConstantRanges[0].size, 128U);
      ASSERT_EQ(state.descriptorBindings.size(), mode == VulkanCompositionMode::VIDEO_GUI ? 2U
                                                                                          : 1U);
      if (mode == VulkanCompositionMode::GUI_ONLY)
        EXPECT_EQ(state.descriptorBindings[0].binding, VULKAN_COMPOSITION_GUI_BINDING);
      else if (mode == VulkanCompositionMode::VIDEO_ONLY)
        EXPECT_EQ(state.descriptorBindings[0].binding, VULKAN_COMPOSITION_VIDEO_BINDING);
      else
      {
        EXPECT_EQ(state.descriptorBindings[0].binding, VULKAN_COMPOSITION_VIDEO_BINDING);
        EXPECT_EQ(state.descriptorBindings[1].binding, VULKAN_COMPOSITION_GUI_BINDING);
      }
      result.pipeline.reset();
      DescriptorApi().destroyDescriptorSetLayout(Device, result.descriptorLayout, nullptr);
      result.descriptorLayout = VK_NULL_HANDLE;
    }
  }
  EXPECT_EQ(state.descriptorLayoutCreateCalls, 1);
}

TEST_F(VulkanGraphicsPipelineTest, FusedPipelineRejectsMismatchedPhysicalEncoding)
{
  auto device = MakeDevice();
  const auto sdrFormat = CreateVulkanFusedOutputPipeline(
      device, VK_FORMAT_A2B10G10R10_UNORM_PACK32, VulkanCompositionMode::VIDEO_GUI,
      VulkanFusedOutputEncoding::SDR_BT1886, Api(), DescriptorApi());
  EXPECT_EQ(sdrFormat.pipeline, nullptr);
  EXPECT_EQ(sdrFormat.descriptorLayout, VK_NULL_HANDLE);
  const auto pqFormat = CreateVulkanFusedOutputPipeline(
      device, VK_FORMAT_B8G8R8A8_UNORM, VulkanCompositionMode::GUI_ONLY,
      VulkanFusedOutputEncoding::PQ_ST2084, Api(), DescriptorApi());
  EXPECT_EQ(pqFormat.pipeline, nullptr);
  EXPECT_EQ(pqFormat.descriptorLayout, VK_NULL_HANDLE);
  const auto linearWrong = CreateVulkanFusedOutputPipeline(
      device, VK_FORMAT_B8G8R8A8_UNORM, VulkanCompositionMode::GUI_ONLY,
      VulkanFusedOutputEncoding::SDR_LINEAR, Api(), DescriptorApi());
  EXPECT_EQ(linearWrong.pipeline, nullptr);
  const auto nonlinearWrong = CreateVulkanFusedOutputPipeline(
      device, VK_FORMAT_R16G16B16A16_SFLOAT, VulkanCompositionMode::GUI_ONLY,
      VulkanFusedOutputEncoding::SDR_BT1886, Api(), DescriptorApi());
  EXPECT_EQ(nonlinearWrong.pipeline, nullptr);
  const auto linearHdrWrong = CreateVulkanFusedOutputPipeline(
      device, VK_FORMAT_A2B10G10R10_UNORM_PACK32, VulkanCompositionMode::VIDEO_GUI,
      VulkanFusedOutputEncoding::HDR_LINEAR, Api(), DescriptorApi());
  EXPECT_EQ(linearHdrWrong.pipeline, nullptr);
  EXPECT_EQ(linearHdrWrong.descriptorLayout, VK_NULL_HANDLE);
  EXPECT_EQ(state.descriptorLayoutCreateCalls, 0);
  EXPECT_EQ(state.shaderCreateCalls, 0);
}

TEST_F(VulkanGraphicsPipelineTest, ShaderModulesAreDestroyedAfterPipelineCreation)
{
  auto device = MakeDevice();
  auto result = CreateVulkanGraphicsPipeline(device, Request(), Api());
  ASSERT_TRUE(result.pipeline);
  EXPECT_EQ(state.shaderDestroyCalls, 2);
  EXPECT_EQ(state.pipelineCreateCalls, 1);
}
