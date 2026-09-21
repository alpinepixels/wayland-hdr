#include "VulkanRuntimeSdrOutputDescriptor.h"

namespace KODI::RENDERING::VULKAN
{
VulkanRuntimeSdrOutputDescriptor::VulkanRuntimeSdrOutputDescriptor(
    VkDevice device, VkDescriptorSetLayout layout, VkDescriptorPool pool, VkDescriptorSet set,
    VkSampler sampler, VkImageView imageView, VkImageLayout imageLayout, uint64_t sourceGeneration,
    GraphicsExecutionContextIdentity executionContext, VulkanDescriptorNativeApi api) noexcept
  : m_device(device),
    m_layout(layout),
    m_pool(pool),
    m_set(set),
    m_sampler(sampler),
    m_imageView(imageView),
    m_imageLayout(imageLayout),
    m_sourceGeneration(sourceGeneration),
    m_executionContext(executionContext),
    m_api(api)
{
}

VulkanRuntimeSdrOutputDescriptor::~VulkanRuntimeSdrOutputDescriptor()
{
  if (m_sampler != VK_NULL_HANDLE)
    m_api.destroySampler(m_device, m_sampler, nullptr);
  if (m_pool != VK_NULL_HANDLE)
    m_api.destroyDescriptorPool(m_device, m_pool, nullptr);
}

std::unique_ptr<VulkanRuntimeSdrOutputDescriptor> VulkanRuntimeSdrOutputDescriptor::Create(
    const VulkanDevice& device,
    VkDescriptorSetLayout layout,
    VkImageView imageView,
    VkImageLayout imageLayout,
    uint64_t sourceGeneration, const VulkanDescriptorNativeApi& api) noexcept
{
  if (device.Get() == VK_NULL_HANDLE || layout == VK_NULL_HANDLE || imageView == VK_NULL_HANDLE ||
      (imageLayout != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL &&
       imageLayout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) ||
      sourceGeneration == 0)
    return nullptr;

  VkDescriptorPoolSize poolSize{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1};
  VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0,
                                      1, 1, &poolSize};
  VkDescriptorPool pool{};
  if (!api.createDescriptorPool || !api.destroyDescriptorPool || !api.allocateDescriptorSets ||
      !api.createSampler || !api.destroySampler || !api.updateDescriptorSets ||
      api.createDescriptorPool(device.Get(), &poolInfo, nullptr, &pool) != VK_SUCCESS)
    return nullptr;

  VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr,
                                       pool, 1, &layout};
  VkDescriptorSet set{};
  if (api.allocateDescriptorSets(device.Get(), &allocate, &set) != VK_SUCCESS)
  {
    api.destroyDescriptorPool(device.Get(), pool, nullptr);
    return nullptr;
  }

  VkSamplerCreateInfo samplerInfo{};
  samplerInfo.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
  samplerInfo.magFilter = VK_FILTER_NEAREST;
  samplerInfo.minFilter = VK_FILTER_NEAREST;
  samplerInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
  samplerInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  samplerInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  samplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  VkSampler sampler{};
  if (api.createSampler(device.Get(), &samplerInfo, nullptr, &sampler) != VK_SUCCESS)
  {
    api.destroyDescriptorPool(device.Get(), pool, nullptr);
    return nullptr;
  }

  constexpr VkImageLayout descriptorLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  const VkDescriptorImageInfo imageInfo{sampler, imageView, descriptorLayout};
  const VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set,
                                   VULKAN_SDR_OUTPUT_SOURCE_BINDING, 0, 1,
                                   VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &imageInfo, nullptr,
                                   nullptr};
  api.updateDescriptorSets(device.Get(), 1, &write, 0, nullptr);
  return std::unique_ptr<VulkanRuntimeSdrOutputDescriptor>(new VulkanRuntimeSdrOutputDescriptor(
      device.Get(), layout, pool, set, sampler, imageView, descriptorLayout, sourceGeneration,
      device.ExecutionContext(), api));
}
} // namespace KODI::RENDERING::VULKAN
