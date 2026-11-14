#include "VulkanGuiPipelineSet.h"

#include "VulkanGuiGeometryBuffer.h"
#include "VulkanGuiDiffuseShaderSet.h"
#include "VulkanGuiShaderSet.h"
#include "VulkanGuiWorkingTargetContract.h"

#include <cstddef>

namespace KODI::RENDERING::VULKAN
{
namespace
{
VulkanGraphicsPipelineResult MakePipeline(const VulkanDevice& device,
                                           const VulkanGuiPipelineSetRequest& request,
                                           VkPipelineColorBlendAttachmentState blend,
                                           bool diffuse = false)
{
  const VkVertexInputBindingDescription binding{0, sizeof(VulkanGuiVertex), VK_VERTEX_INPUT_RATE_VERTEX};
  const VkVertexInputAttributeDescription attributes[3] = {
      {0, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(VulkanGuiVertex, x)},
      {1, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(VulkanGuiVertex, u)},
      {2, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(VulkanGuiVertex, diffuseU)}};
  // Every GUI texture lease is allocated from the one per-texture layout, so a
  // diffuse draw binds the primary lease at set 0 and the diffuse lease at set 1.
  const VkDescriptorSetLayout setLayouts[] = {request.descriptorSetLayout,
                                              request.descriptorSetLayout};
  const VkPushConstantRange push{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 32};
  VulkanGraphicsPipelineRequest pipelineRequest{request.executionContext,
                                                request.colorFormat,
                                                diffuse ? request.diffuseVertexShader : request.vertexShader,
                                                diffuse ? request.diffuseFragmentShader : request.fragmentShader,
                                                std::span<const VkVertexInputBindingDescription>(&binding, 1),
                                                std::span<const VkVertexInputAttributeDescription>(attributes, diffuse ? 3 : 2),
                                                std::span<const VkDescriptorSetLayout>(setLayouts, diffuse ? 2 : 1),
                                                std::span<const VkPushConstantRange>(&push, 1),
                                                blend,
                                                true};
  return CreateVulkanGraphicsPipeline(device, pipelineRequest, request.api);
}
}

VulkanGuiPipelineSetStatus CreateVulkanGuiPipelineSet(
    const VulkanDevice& device,
    const VulkanGuiPipelineSetRequest& request,
    std::unique_ptr<VulkanGuiPipelineSet>& result) noexcept
{
  result.reset();
  if (device.Get() == VK_NULL_HANDLE || request.executionContext != device.ExecutionContext() ||
      request.colorFormat == VK_FORMAT_UNDEFINED || request.descriptorSetLayout == VK_NULL_HANDLE ||
      request.vertexShader.empty() || request.fragmentShader.empty())
    return VulkanGuiPipelineSetStatus::INVALID_REQUEST;
  VkPipelineColorBlendAttachmentState opaque{};
  opaque.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                          VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
  auto first = MakePipeline(device, request, opaque);
  if (first.status != VulkanGraphicsPipelineStatus::SUCCESS || !first.pipeline)
    return VulkanGuiPipelineSetStatus::OPAQUE_PIPELINE_FAILED;
  VkPipelineColorBlendAttachmentState accumulator = opaque;
  accumulator.blendEnable = VK_TRUE;
  accumulator.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
  accumulator.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
  accumulator.colorBlendOp = VK_BLEND_OP_ADD;
  accumulator.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
  accumulator.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
  accumulator.alphaBlendOp = VK_BLEND_OP_ADD;
  auto second = MakePipeline(device, request, accumulator);
  if (second.status != VulkanGraphicsPipelineStatus::SUCCESS || !second.pipeline)
    return VulkanGuiPipelineSetStatus::ACCUMULATOR_PIPELINE_FAILED;
  VkPipelineColorBlendAttachmentState hdrAccumulator = opaque;
  hdrAccumulator.blendEnable = VK_TRUE;
  hdrAccumulator.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
  hdrAccumulator.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
  hdrAccumulator.colorBlendOp = VK_BLEND_OP_ADD;
  // This is OpenGL's HDR-composite GUI alpha contract. Its source alpha is
  // multiplied by itself while the destination is attenuated by source alpha.
  hdrAccumulator.srcAlphaBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
  hdrAccumulator.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
  hdrAccumulator.alphaBlendOp = VK_BLEND_OP_ADD;
  auto third = MakePipeline(device, request, hdrAccumulator);
  if (third.status != VulkanGraphicsPipelineStatus::SUCCESS || !third.pipeline)
    return VulkanGuiPipelineSetStatus::HDR_ACCUMULATOR_PIPELINE_FAILED;
  // The diffuse variants are optional so injected test pipelines keep their
  // exact three-pipeline shape. When requested they are part of the same
  // atomic set: any failure releases everything created so far.
  VulkanGraphicsPipelineResult diffuseOpaque;
  VulkanGraphicsPipelineResult diffuseAccumulator;
  VulkanGraphicsPipelineResult diffuseHdrAccumulator;
  if (!request.diffuseVertexShader.empty() && !request.diffuseFragmentShader.empty())
  {
    diffuseOpaque = MakePipeline(device, request, opaque, true);
    if (diffuseOpaque.status != VulkanGraphicsPipelineStatus::SUCCESS || !diffuseOpaque.pipeline)
      return VulkanGuiPipelineSetStatus::DIFFUSE_PIPELINE_FAILED;
    diffuseAccumulator = MakePipeline(device, request, accumulator, true);
    if (diffuseAccumulator.status != VulkanGraphicsPipelineStatus::SUCCESS ||
        !diffuseAccumulator.pipeline)
      return VulkanGuiPipelineSetStatus::DIFFUSE_PIPELINE_FAILED;
    diffuseHdrAccumulator = MakePipeline(device, request, hdrAccumulator, true);
    if (diffuseHdrAccumulator.status != VulkanGraphicsPipelineStatus::SUCCESS ||
        !diffuseHdrAccumulator.pipeline)
      return VulkanGuiPipelineSetStatus::DIFFUSE_PIPELINE_FAILED;
  }
  result = std::unique_ptr<VulkanGuiPipelineSet>(new VulkanGuiPipelineSet(
      request.executionContext, std::move(first.pipeline), std::move(second.pipeline),
      std::move(third.pipeline), std::move(diffuseOpaque.pipeline),
      std::move(diffuseAccumulator.pipeline), std::move(diffuseHdrAccumulator.pipeline)));
  return VulkanGuiPipelineSetStatus::SUCCESS;
}

VulkanGuiPipelineSetStatus CreateProductionVulkanGuiPipelineSet(
    const VulkanDevice& device,
    VkDescriptorSetLayout descriptorSetLayout,
    const VulkanGraphicsPipelineNativeApi& api,
    std::unique_ptr<VulkanGuiPipelineSet>& result) noexcept
{
  const VulkanGuiPipelineSetRequest request{
      device.ExecutionContext(), VulkanGuiWorkingTargetContract::FORMAT, descriptorSetLayout,
      VulkanGuiShaderSet::Vertex(), VulkanGuiShaderSet::Fragment(), api,
      VulkanGuiDiffuseShaderSet::Vertex(), VulkanGuiDiffuseShaderSet::Fragment()};
  return CreateVulkanGuiPipelineSet(device, request, result);
}

void VulkanGuiPipelineSet::AbandonForDeviceTeardown() noexcept
{
  if (m_opaque)
    m_opaque->AbandonForDeviceTeardown();
  if (m_accumulator)
    m_accumulator->AbandonForDeviceTeardown();
  if (m_hdrAccumulator)
    m_hdrAccumulator->AbandonForDeviceTeardown();
  if (m_diffuseOpaque)
    m_diffuseOpaque->AbandonForDeviceTeardown();
  if (m_diffuseAccumulator)
    m_diffuseAccumulator->AbandonForDeviceTeardown();
  if (m_diffuseHdrAccumulator)
    m_diffuseHdrAccumulator->AbandonForDeviceTeardown();
}
} // namespace KODI::RENDERING::VULKAN
