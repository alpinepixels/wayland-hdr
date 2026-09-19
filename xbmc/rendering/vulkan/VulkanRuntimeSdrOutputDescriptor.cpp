#include "VulkanRuntimeSdrOutputDescriptor.h"

namespace KODI::RENDERING::VULKAN
{
VulkanRuntimeSdrOutputDescriptor::VulkanRuntimeSdrOutputDescriptor(
    VkDevice device, VkDescriptorSetLayout layout, VkDescriptorPool pool, VkDescriptorSet set,
    VkSampler sampler, VkImageView imageView, VkImageLayout imageLayout, uint64_t sourceGeneration,
    GraphicsExecutionContextIdentity executionContext) noexcept
  : m_device(device),
    m_layout(layout),
    m_pool(pool),
    m_set(set),
    m_sampler(sampler),
    m_imageView(imageView),
    m_imageLayout(imageLayout),
    m_sourceGeneration(sourceGeneration),
    m_executionContext(executionContext)
{
}

VulkanRuntimeSdrOutputDescriptor::~VulkanRuntimeSdrOutputDescriptor()
{
  if (m_sampler != VK_NULL_HANDLE)
    vkDestroySampler(m_device, m_sampler, nullptr);
  if (m_pool != VK_NULL_HANDLE)
    vkDestroyDescriptorPool(m_device, m_pool, nullptr);
  if (m_layout != VK_NULL_HANDLE)
    vkDestroyDescriptorSetLayout(m_device, m_layout, nullptr);
}

std::unique_ptr<VulkanRuntimeSdrOutputDescriptor> VulkanRuntimeSdrOutputDescriptor::Create(
    const VulkanDevice& device,
    VkDescriptorSetLayout layout,
    VkImageView imageView,
    VkImageLayout imageLayout,
    uint64_t sourceGeneration) noexcept
{
  if (device.Get() == VK_NULL_HANDLE || layout == VK_NULL_HANDLE || imageView == VK_NULL_HANDLE ||
      imageLayout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL || sourceGeneration == 0)
    return nullptr;

  VkDescriptorPoolSize poolSize{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1};
  VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0,
                                      1, 1, &poolSize};
  VkDescriptorPool pool{};
  if (vkCreateDescriptorPool(device.Get(), &poolInfo, nullptr, &pool) != VK_SUCCESS)
    return nullptr;

  VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr,
                                       pool, 1, &layout};
  VkDescriptorSet set{};
  if (vkAllocateDescriptorSets(device.Get(), &allocate, &set) != VK_SUCCESS)
  {
    vkDestroyDescriptorPool(device.Get(), pool, nullptr);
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
  if (vkCreateSampler(device.Get(), &samplerInfo, nullptr, &sampler) != VK_SUCCESS)
  {
    vkDestroyDescriptorPool(device.Get(), pool, nullptr);
    return nullptr;
  }

  const VkDescriptorImageInfo imageInfo{sampler, imageView, imageLayout};
  const VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set,
                                   VULKAN_SDR_OUTPUT_SOURCE_BINDING, 0, 1,
                                   VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &imageInfo, nullptr,
                                   nullptr};
  vkUpdateDescriptorSets(device.Get(), 1, &write, 0, nullptr);
  return std::unique_ptr<VulkanRuntimeSdrOutputDescriptor>(new VulkanRuntimeSdrOutputDescriptor(
      device.Get(), layout, pool, set, sampler, imageView, imageLayout, sourceGeneration,
      device.ExecutionContext()));
}
} // namespace KODI::RENDERING::VULKAN
