#include "rendering/vulkan/VulkanGuiGeometryBuffer.h"
#include "rendering/vulkan/VulkanGuiPipelineSet.h"
#include "rendering/vulkan/VulkanGuiShaderSet.h"

#include <vector>

#include "guilib/GUITexture.h"

#include <gtest/gtest.h>

using namespace KODI::RENDERING;
using namespace KODI::RENDERING::VULKAN;

namespace
{
const VkDevice Device = reinterpret_cast<VkDevice>(0x21);
const VkQueue Queue = reinterpret_cast<VkQueue>(0x31);
const VkPipelineLayout Layout = reinterpret_cast<VkPipelineLayout>(0x51);
const VkPipeline Opaque = reinterpret_cast<VkPipeline>(0x61);
const VkPipeline Accumulator = reinterpret_cast<VkPipeline>(0x62);
const VkPipeline HdrAccumulator = reinterpret_cast<VkPipeline>(0x63);
GraphicsExecutionContextIdentity Identity() { return {GraphicsBackendType::VULKAN, {7}, 19}; }
struct State
{
  VkPipelineLayoutCreateInfo layout{}; VkPipelineVertexInputStateCreateInfo vertex{};
  VkVertexInputBindingDescription binding{}; VkVertexInputAttributeDescription attributes[2]{};
  VkPushConstantRange push{}; VkPipelineColorBlendAttachmentState blends[3]{};
  VkDescriptorSetLayout setLayout{}; int pipelines{}; int shaderCalls{}; std::size_t shaderSizes[6]{};
  const void* shaderCode[6]{}; int layoutCreates{}; int layoutDestroys{}; int pipelineDestroys{};
  bool failSecond{}; bool failThird{};
};
State* state{};
VkResult VKAPI_PTR Shader(VkDevice, const VkShaderModuleCreateInfo* info, const VkAllocationCallbacks*, VkShaderModule* out)
{ const auto n = state->shaderCalls++; state->shaderSizes[n] = info->codeSize; state->shaderCode[n] = info->pCode; *out = reinterpret_cast<VkShaderModule>(0x41 + n); return VK_SUCCESS; }
void VKAPI_PTR DestroyShader(VkDevice, VkShaderModule, const VkAllocationCallbacks*) {}
VkResult VKAPI_PTR CreateLayout(VkDevice, const VkPipelineLayoutCreateInfo* i, const VkAllocationCallbacks*, VkPipelineLayout* out)
{ ++state->layoutCreates; state->layout = *i; state->setLayout = *i->pSetLayouts; state->push = *i->pPushConstantRanges; *out = Layout; return VK_SUCCESS; }
void VKAPI_PTR DestroyLayout(VkDevice, VkPipelineLayout, const VkAllocationCallbacks*) { ++state->layoutDestroys; }
VkResult VKAPI_PTR CreatePipeline(VkDevice, VkPipelineCache, uint32_t, const VkGraphicsPipelineCreateInfo* i,
                                  const VkAllocationCallbacks*, VkPipeline* out)
{
  const int n = state->pipelines++;
  state->vertex = *i->pVertexInputState;
  state->binding = *i->pVertexInputState->pVertexBindingDescriptions;
  state->attributes[0] = i->pVertexInputState->pVertexAttributeDescriptions[0];
  state->attributes[1] = i->pVertexInputState->pVertexAttributeDescriptions[1];
  state->blends[n] = *i->pColorBlendState->pAttachments;
  *out = n == 0 ? Opaque : (n == 1 ? Accumulator : HdrAccumulator);
  return (state->failSecond && n == 1) || (state->failThird && n == 2)
             ? VK_ERROR_OUT_OF_HOST_MEMORY
             : VK_SUCCESS;
}
void VKAPI_PTR DestroyPipeline(VkDevice, VkPipeline, const VkAllocationCallbacks*) { ++state->pipelineDestroys; }
VulkanGraphicsPipelineNativeApi Api() { return {Shader, DestroyShader, CreateLayout, DestroyLayout, CreatePipeline, DestroyPipeline}; }
void VKAPI_PTR BeginRendering(VkCommandBuffer, const VkRenderingInfoKHR*) {}
void VKAPI_PTR EndRendering(VkCommandBuffer) {}
VulkanDevice MakeDevice()
{
  return VulkanDevice(reinterpret_cast<VkInstance>(0x11), reinterpret_cast<VkPhysicalDevice>(0x12), Device, nullptr,
                      3, 3, Queue, Queue, Identity(), {VK_KHR_SWAPCHAIN_EXTENSION_NAME}, UINT64_MAX,
                      {BeginRendering, EndRendering});
}
std::vector<uint32_t> ShaderWords() { return {0x07230203, 1, 2, 3}; }
VulkanGuiPipelineSetRequest Request()
{
  static const auto words = ShaderWords();
  return {Identity(), VK_FORMAT_R8G8B8A8_UNORM, reinterpret_cast<VkDescriptorSetLayout>(0x71), words, words, Api()};
}
}

TEST(VulkanGuiPipelineSetTest, BuildsExactVertexDescriptorPushAndOpaqueState)
{
  State local; state = &local; auto request = Request(); std::unique_ptr<VulkanGuiPipelineSet> set;
  ASSERT_EQ(CreateVulkanGuiPipelineSet(MakeDevice(), request, set), VulkanGuiPipelineSetStatus::SUCCESS);
  ASSERT_TRUE(set && set->IsValid()); EXPECT_EQ(set->ExecutionContext(), Identity()); EXPECT_NE(set->Opaque().Pipeline(), set->Accumulator().Pipeline());
  EXPECT_EQ(state->vertex.vertexBindingDescriptionCount, 1U); EXPECT_EQ(state->binding.binding, 0U);
  EXPECT_EQ(state->binding.stride, sizeof(VulkanGuiVertex)); EXPECT_EQ(state->binding.inputRate, VK_VERTEX_INPUT_RATE_VERTEX);
  EXPECT_EQ(state->attributes[0].location, 0U); EXPECT_EQ(state->attributes[0].format, VK_FORMAT_R32G32_SFLOAT); EXPECT_EQ(state->attributes[0].offset, 0U);
  EXPECT_EQ(state->attributes[1].location, 1U); EXPECT_EQ(state->attributes[1].format, VK_FORMAT_R32G32_SFLOAT); EXPECT_EQ(state->attributes[1].offset, sizeof(float) * 2);
  EXPECT_EQ(state->layout.setLayoutCount, 1U); EXPECT_EQ(state->setLayout, request.descriptorSetLayout);
  EXPECT_EQ(state->layout.pushConstantRangeCount, 1U); EXPECT_EQ(state->push.offset, 0U); EXPECT_EQ(state->push.size, 32U);
  EXPECT_EQ(state->push.stageFlags, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT);
  EXPECT_FALSE(state->blends[0].blendEnable); EXPECT_EQ(state->blends[0].colorWriteMask, 0xfU);
  EXPECT_TRUE(state->blends[1].blendEnable); EXPECT_EQ(state->blends[1].srcColorBlendFactor, VK_BLEND_FACTOR_SRC_ALPHA);
  EXPECT_EQ(state->blends[1].dstColorBlendFactor, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA);
  EXPECT_EQ(state->blends[1].srcAlphaBlendFactor, VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA);
  EXPECT_EQ(state->blends[1].dstAlphaBlendFactor, VK_BLEND_FACTOR_ONE); EXPECT_EQ(state->blends[1].colorBlendOp, VK_BLEND_OP_ADD);
  EXPECT_EQ(state->blends[1].alphaBlendOp, VK_BLEND_OP_ADD);
  EXPECT_TRUE(state->blends[2].blendEnable);
  EXPECT_EQ(state->blends[2].srcColorBlendFactor, VK_BLEND_FACTOR_SRC_ALPHA);
  EXPECT_EQ(state->blends[2].dstColorBlendFactor, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA);
  EXPECT_EQ(state->blends[2].srcAlphaBlendFactor, VK_BLEND_FACTOR_SRC_ALPHA);
  EXPECT_EQ(state->blends[2].dstAlphaBlendFactor, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA);
  set.reset(); EXPECT_EQ(state->pipelineDestroys, 3); state = nullptr;
}

TEST(VulkanGuiPipelineSetTest, HdrOverlappingTranslucentLayersMatchOpenGlAccumulation)
{
  State local; state = &local; std::unique_ptr<VulkanGuiPipelineSet> set;
  ASSERT_EQ(CreateVulkanGuiPipelineSet(MakeDevice(), Request(), set),
            VulkanGuiPipelineSetStatus::SUCCESS);
  ASSERT_TRUE(set && set->IsValid());

  struct Pixel { float r{}, g{}, b{}, a{}; };
  const auto over = [](Pixel dst, Pixel src) {
    const float inverse = 1.0F - src.a;
    return Pixel{src.r * src.a + dst.r * inverse,
                 src.g * src.a + dst.g * inverse,
                 src.b * src.a + dst.b * inverse,
                 src.a * src.a + dst.a * inverse};
  };
  // Two overlapping, partially transparent skin backgrounds. The RGB result
  // remains premultiplied source-over; HDR OpenGL's alpha channel uses the
  // deliberate squared-source-alpha compensation.
  const Pixel first{0.10F, 0.20F, 0.40F, 0.50F};
  const Pixel second{0.40F, 0.15F, 0.05F, 0.40F};
  const auto layered = over(over({}, first), second);
  EXPECT_FLOAT_EQ(layered.r, 0.19F);
  EXPECT_FLOAT_EQ(layered.g, 0.12F);
  EXPECT_FLOAT_EQ(layered.b, 0.14F);
  EXPECT_FLOAT_EQ(layered.a, 0.31F);

  EXPECT_EQ(local.blends[2].srcAlphaBlendFactor, VK_BLEND_FACTOR_SRC_ALPHA);
  EXPECT_EQ(local.blends[2].dstAlphaBlendFactor, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA);
  const auto transparent = over({0.1F, 0.2F, 0.3F, 0.4F}, {0.8F, 0.4F, 0.2F, 0.0F});
  EXPECT_FLOAT_EQ(transparent.r, 0.1F);
  EXPECT_FLOAT_EQ(transparent.g, 0.2F);
  EXPECT_FLOAT_EQ(transparent.b, 0.3F);
  EXPECT_FLOAT_EQ(transparent.a, 0.4F);
  const auto opaque = over({}, {0.8F, 0.4F, 0.2F, 1.0F});
  EXPECT_FLOAT_EQ(opaque.r, 0.8F);
  EXPECT_FLOAT_EQ(opaque.g, 0.4F);
  EXPECT_FLOAT_EQ(opaque.b, 0.2F);
  EXPECT_FLOAT_EQ(opaque.a, 1.0F);

  EXPECT_EQ(ResolveGUITextureBlendPolicy(false, true), GUITextureBlendPolicy::OPAQUE);
  EXPECT_EQ(ResolveGUITextureBlendPolicy(true, false),
            GUITextureBlendPolicy::ACCUMULATOR_SOURCE_OVER);
  EXPECT_EQ(ResolveGUITextureBlendPolicy(true, true), GUITextureBlendPolicy::HDR_SOURCE_OVER);
  set.reset();
  state = nullptr;
}

TEST(VulkanGuiPipelineSetTest, SecondPipelineFailureIsAtomic)
{
  State local; local.failSecond = true; state = &local; std::unique_ptr<VulkanGuiPipelineSet> set;
  EXPECT_EQ(CreateVulkanGuiPipelineSet(MakeDevice(), Request(), set), VulkanGuiPipelineSetStatus::ACCUMULATOR_PIPELINE_FAILED);
  EXPECT_FALSE(set); EXPECT_EQ(state->pipelines, 2); EXPECT_EQ(state->pipelineDestroys, 1); EXPECT_EQ(state->layoutDestroys, 2); state = nullptr;
}

TEST(VulkanGuiPipelineSetTest, ThirdPipelineFailureIsAtomic)
{
  State local; local.failThird = true; state = &local; std::unique_ptr<VulkanGuiPipelineSet> set;
  EXPECT_EQ(CreateVulkanGuiPipelineSet(MakeDevice(), Request(), set),
            VulkanGuiPipelineSetStatus::HDR_ACCUMULATOR_PIPELINE_FAILED);
  EXPECT_FALSE(set); EXPECT_EQ(state->pipelines, 3);
  EXPECT_EQ(state->pipelineDestroys, 2); EXPECT_EQ(state->layoutDestroys, 3); state = nullptr;
}

TEST(VulkanGuiPipelineSetTest, InvalidRequestFailsBeforeNativeCalls)
{
  State local; state = &local; auto request = Request(); request.descriptorSetLayout = VK_NULL_HANDLE; std::unique_ptr<VulkanGuiPipelineSet> set;
  EXPECT_EQ(CreateVulkanGuiPipelineSet(MakeDevice(), request, set), VulkanGuiPipelineSetStatus::INVALID_REQUEST);
  EXPECT_FALSE(set); EXPECT_EQ(state->pipelines, 0); state = nullptr;
}

TEST(VulkanGuiPipelineSetTest, ProductionPathUsesCanonicalModernShadersAndFp16)
{
  State local; state = &local; std::unique_ptr<VulkanGuiPipelineSet> set;
  ASSERT_EQ(CreateProductionVulkanGuiPipelineSet(
                MakeDevice(), reinterpret_cast<VkDescriptorSetLayout>(0x71), Api(), set),
            VulkanGuiPipelineSetStatus::SUCCESS);
  ASSERT_TRUE(set && set->IsValid());
  EXPECT_EQ(set->Opaque().ColorFormat(), VK_FORMAT_R16G16B16A16_SFLOAT);
  EXPECT_EQ(set->Accumulator().ColorFormat(), VK_FORMAT_R16G16B16A16_SFLOAT);
  ASSERT_EQ(local.shaderCalls, 6);
  EXPECT_EQ(local.shaderCode[0], static_cast<const void*>(VulkanGuiShaderSet::Vertex().data()));
  EXPECT_EQ(local.shaderCode[1], static_cast<const void*>(VulkanGuiShaderSet::Fragment().data()));
  EXPECT_EQ(local.shaderCode[2], static_cast<const void*>(VulkanGuiShaderSet::Vertex().data()));
  EXPECT_EQ(local.shaderCode[3], static_cast<const void*>(VulkanGuiShaderSet::Fragment().data()));
  EXPECT_EQ(local.shaderCode[4], static_cast<const void*>(VulkanGuiShaderSet::Vertex().data()));
  EXPECT_EQ(local.shaderCode[5], static_cast<const void*>(VulkanGuiShaderSet::Fragment().data()));
  EXPECT_EQ(local.shaderSizes[1], VulkanGuiShaderSet::Fragment().size_bytes());
  EXPECT_EQ(local.shaderSizes[5], VulkanGuiShaderSet::Fragment().size_bytes());
  EXPECT_TRUE(local.blends[1].blendEnable);
  EXPECT_EQ(local.blends[1].srcColorBlendFactor, VK_BLEND_FACTOR_SRC_ALPHA);
  EXPECT_EQ(local.blends[1].dstColorBlendFactor, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA);
  EXPECT_EQ(local.blends[2].srcAlphaBlendFactor, VK_BLEND_FACTOR_SRC_ALPHA);
  EXPECT_EQ(local.blends[2].dstAlphaBlendFactor, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA);
  set.reset(); state = nullptr;
}
