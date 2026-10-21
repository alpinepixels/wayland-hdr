#include "VulkanGuiTextureBinding.h"

#include <utility>

namespace KODI::RENDERING::VULKAN
{
VulkanGuiTextureBinding::~VulkanGuiTextureBinding()
{
  if (m_pool && m_set != VK_NULL_HANDLE)
    static_cast<void>(m_pool->Free(m_set));
  m_set = VK_NULL_HANDLE;
}

void VulkanGuiTextureBinding::AbandonForDeviceTeardown() const noexcept
{
  if (m_resource)
    m_resource->AbandonForDeviceTeardown();
  // Leave the descriptor allocated until the owning pool is destroyed. A
  // possibly in-flight or device-lost command must not observe it freed early.
  m_pool = nullptr;
  m_set = VK_NULL_HANDLE;
}

VulkanGuiTextureBinding::VulkanGuiTextureBinding(VulkanGuiTextureBinding&& other) noexcept
  : m_resource(std::move(other.m_resource)),
    m_pool(std::exchange(other.m_pool, nullptr)),
    m_set(std::exchange(other.m_set, VK_NULL_HANDLE)),
    m_policy(other.m_policy)
{
}

VulkanGuiTextureBinding& VulkanGuiTextureBinding::operator=(VulkanGuiTextureBinding&& other) noexcept
{
  if (this != &other)
  {
    if (m_pool && m_set != VK_NULL_HANDLE)
      static_cast<void>(m_pool->Free(m_set));
    m_resource = std::move(other.m_resource);
    m_pool = std::exchange(other.m_pool, nullptr);
    m_set = std::exchange(other.m_set, VK_NULL_HANDLE);
    m_policy = other.m_policy;
  }
  return *this;
}

VulkanGuiTextureBindingStatus CreateVulkanGuiTextureBinding(
    std::unique_ptr<VulkanGuiTextureResource>& resource,
    VulkanGuiSamplerBank& samplers,
    VulkanGuiDescriptorPool& pool,
    VulkanGuiSamplingPolicy policy,
    std::unique_ptr<VulkanGuiTextureBinding>& binding) noexcept
{
  binding.reset();
  if (!resource || !resource->IsValid() || resource->Format() != VK_FORMAT_R8G8B8A8_UNORM ||
      resource->Layout() != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL ||
      resource->GuiResourceGeneration() == 0 || resource->ImageGeneration() == 0)
    return VulkanGuiTextureBindingStatus::INVALID_RESOURCE;
  if (samplers.ExecutionContext() != resource->ExecutionContext() || !samplers.IsValid())
    return VulkanGuiTextureBindingStatus::INVALID_SAMPLER_BANK;
  if (pool.ExecutionContext() != resource->ExecutionContext() || !pool.IsValid())
    return VulkanGuiTextureBindingStatus::INVALID_DESCRIPTOR_POOL;
  const VkSampler sampler = samplers.Sampler(policy);
  if (sampler == VK_NULL_HANDLE)
    return VulkanGuiTextureBindingStatus::INVALID_SAMPLER_BANK;

  VkDescriptorSet set{};
  const auto allocation = pool.Allocate(set);
  if (allocation.status == VulkanGuiDescriptorAllocateStatus::EXHAUSTED)
    return VulkanGuiTextureBindingStatus::DESCRIPTOR_POOL_EXHAUSTED;
  if (allocation.status != VulkanGuiDescriptorAllocateStatus::SUCCESS)
    return VulkanGuiTextureBindingStatus::DESCRIPTOR_ALLOCATION_FAILED;

  VkDescriptorImageInfo imageInfo{};
  imageInfo.sampler = sampler;
  imageInfo.imageView = resource->ImageView();
  imageInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  VkWriteDescriptorSet write{};
  write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
  write.dstSet = set;
  write.dstBinding = 0;
  write.dstArrayElement = 0;
  write.descriptorCount = 1;
  write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
  write.pImageInfo = &imageInfo;
  pool.Update(write);
  binding = std::unique_ptr<VulkanGuiTextureBinding>(
      new VulkanGuiTextureBinding(std::move(resource), pool, set, policy));
  return VulkanGuiTextureBindingStatus::SUCCESS;
}
} // namespace KODI::RENDERING::VULKAN
