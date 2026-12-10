#pragma once

#include "VulkanGuiDescriptorPool.h"
#include "VulkanGuiTextureResource.h"

#include <memory>

namespace KODI::RENDERING::VULKAN
{
enum class VulkanGuiTextureBindingStatus
{
  SUCCESS,
  INVALID_RESOURCE,
  INVALID_EXECUTION_DOMAIN,
  INVALID_SAMPLER_BANK,
  INVALID_DESCRIPTOR_POOL,
  DESCRIPTOR_POOL_EXHAUSTED,
  DESCRIPTOR_ALLOCATION_FAILED,
  DESCRIPTOR_UPDATE_FAILED,
};

class VulkanGuiTextureBinding
{
public:
  ~VulkanGuiTextureBinding();
  VulkanGuiTextureBinding(const VulkanGuiTextureBinding&) = delete;
  VulkanGuiTextureBinding& operator=(const VulkanGuiTextureBinding&) = delete;
  VulkanGuiTextureBinding(VulkanGuiTextureBinding&& other) noexcept;
  VulkanGuiTextureBinding& operator=(VulkanGuiTextureBinding&& other) noexcept;

  [[nodiscard]] const GraphicsExecutionContextIdentity& ExecutionContext() const noexcept
  {
    return m_resource->ExecutionContext();
  }
  [[nodiscard]] uint64_t GuiResourceGeneration() const noexcept
  {
    return m_resource->GuiResourceGeneration();
  }
  [[nodiscard]] uint64_t ImageGeneration() const noexcept { return m_resource->ImageGeneration(); }
  [[nodiscard]] VkFormat Format() const noexcept { return m_resource->Format(); }
  [[nodiscard]] VkExtent2D Extent() const noexcept { return m_resource->Extent(); }
  [[nodiscard]] VkImageView ImageView() const noexcept { return m_resource->ImageView(); }
  [[nodiscard]] VkImageLayout ImageLayout() const noexcept { return m_resource->Layout(); }
  [[nodiscard]] VulkanGuiSamplingPolicy SamplingPolicy() const noexcept { return m_policy; }
  [[nodiscard]] VkDescriptorSet DescriptorSet() const noexcept { return m_set; }
  [[nodiscard]] bool IsValid() const noexcept { return m_resource && m_resource->IsValid() && m_set != VK_NULL_HANDLE; }
  void AbandonForDeviceTeardown() const noexcept;

private:
  friend class VulkanGuiTextureResolver;
  // Only the resolver may retain a completed image across lease-free descriptor eviction.
  [[nodiscard]] std::unique_ptr<VulkanGuiTextureResource> RetainCompletedResource() const
  {
    return std::unique_ptr<VulkanGuiTextureResource>(new VulkanGuiTextureResource(
        m_resource->m_image, m_resource->ExecutionContext(), m_resource->GuiResourceGeneration()));
  }
  friend VulkanGuiTextureBindingStatus CreateVulkanGuiTextureBinding(
      std::unique_ptr<VulkanGuiTextureResource>&,
      VulkanGuiSamplerBank&,
      VulkanGuiDescriptorPool&,
      VulkanGuiSamplingPolicy,
      std::unique_ptr<VulkanGuiTextureBinding>&) noexcept;
  VulkanGuiTextureBinding(std::unique_ptr<VulkanGuiTextureResource> resource,
                          VulkanGuiDescriptorPool& pool,
                          VkDescriptorSet set,
                          VulkanGuiSamplingPolicy policy) noexcept
    : m_resource(std::move(resource)), m_pool(&pool), m_set(set), m_policy(policy)
  {
  }

  std::unique_ptr<VulkanGuiTextureResource> m_resource;
  mutable VulkanGuiDescriptorPool* m_pool{};
  mutable VkDescriptorSet m_set{};
  VulkanGuiSamplingPolicy m_policy{VulkanGuiSamplingPolicy::LINEAR_CLAMP};
};

VulkanGuiTextureBindingStatus CreateVulkanGuiTextureBinding(
    std::unique_ptr<VulkanGuiTextureResource>& resource,
    VulkanGuiSamplerBank& samplers,
    VulkanGuiDescriptorPool& pool,
    VulkanGuiSamplingPolicy policy,
    std::unique_ptr<VulkanGuiTextureBinding>& binding) noexcept;
} // namespace KODI::RENDERING::VULKAN
