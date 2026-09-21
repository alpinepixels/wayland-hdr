#include "VulkanSdrOutputPipeline.h"

#include "VulkanSdrOutputShaderSet.h"

namespace KODI::RENDERING::VULKAN
{
VulkanSdrOutputPipelineResult CreateVulkanSdrOutputPipeline(
    const VulkanDevice& device,
    VkFormat outputFormat,
    const VulkanGraphicsPipelineNativeApi& api,
    const VulkanDescriptorNativeApi& descriptorApi)
{
  VulkanSdrOutputPipelineResult result;
  if (device.Get() == VK_NULL_HANDLE ||
      (outputFormat != VK_FORMAT_B8G8R8A8_UNORM && outputFormat != VK_FORMAT_R8G8B8A8_UNORM))
    return result;

  const VkDescriptorSetLayoutBinding binding{VULKAN_SDR_OUTPUT_SOURCE_BINDING,
                                            VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1,
                                            VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
  const VkDescriptorSetLayoutCreateInfo layoutInfo{
      VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0, 1, &binding};
  if (!descriptorApi.createDescriptorSetLayout || !descriptorApi.destroyDescriptorSetLayout ||
      descriptorApi.createDescriptorSetLayout(device.Get(), &layoutInfo, nullptr, &result.descriptorLayout) !=
      VK_SUCCESS)
    return {};

  const VkPushConstantRange push{VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                                 sizeof(VulkanSdrOutputPushConstants)};
  const VkDescriptorSetLayout layout = result.descriptorLayout;
  const VulkanGraphicsPipelineRequest request{
      device.ExecutionContext(), outputFormat, VulkanSdrOutputShaderSet::Vertex(),
      VulkanSdrOutputShaderSet::Fragment(), {}, {}, std::span(&layout, 1), std::span(&push, 1),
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
