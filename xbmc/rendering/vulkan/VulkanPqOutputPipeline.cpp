#include "VulkanPqOutputPipeline.h"

#include "VulkanPqOutputShaderSet.h"
#include "VulkanOutputTargetPool.h"

namespace KODI::RENDERING::VULKAN
{
VulkanPqOutputPipelineResult CreateVulkanPqOutputPipeline(
    const VulkanDevice& device,
    VkFormat outputFormat,
    const VulkanGraphicsPipelineNativeApi& api,
    const VulkanDescriptorNativeApi& descriptorApi)
{
  VulkanPqOutputPipelineResult result;
  if (device.Get() == VK_NULL_HANDLE ||
      (outputFormat != VK_FORMAT_A2B10G10R10_UNORM_PACK32 &&
       outputFormat != VK_FORMAT_A2R10G10B10_UNORM_PACK32))
    return result;

  const VkDescriptorSetLayoutBinding binding{VULKAN_PQ_OUTPUT_SOURCE_BINDING,
                                            VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1,
                                            VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
  const VkDescriptorSetLayoutCreateInfo layoutInfo{
      VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0, 1, &binding};
  if (!descriptorApi.createDescriptorSetLayout || !descriptorApi.destroyDescriptorSetLayout ||
      descriptorApi.createDescriptorSetLayout(device.Get(), &layoutInfo, nullptr,
                                              &result.descriptorLayout) != VK_SUCCESS)
    return {};

  const VkPushConstantRange push{VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                                 sizeof(VulkanPqOutputPushConstants)};
  const VkDescriptorSetLayout layout = result.descriptorLayout;
  const VulkanGraphicsPipelineRequest request{
      device.ExecutionContext(), outputFormat, VulkanPqOutputShaderSet::Vertex(),
      VulkanPqOutputShaderSet::Fragment(), {}, {}, std::span(&layout, 1), std::span(&push, 1),
      {}, false};
  auto pipeline = CreateVulkanGraphicsPipeline(device, request, api);
  if (!pipeline.pipeline)
  {
    descriptorApi.destroyDescriptorSetLayout(device.Get(), result.descriptorLayout, nullptr);
    return {};
  }
  result.pipeline = std::move(pipeline.pipeline);
  return result;
}
} // namespace KODI::RENDERING::VULKAN
