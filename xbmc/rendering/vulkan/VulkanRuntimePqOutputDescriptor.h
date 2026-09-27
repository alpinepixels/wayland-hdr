#pragma once

#include "VulkanDevice.h"
#include "VulkanPqOutputPipeline.h"
#include "VulkanPqOutputSourceBinding.h"
#include "VulkanCompositionTargetPool.h"

#include <memory>

namespace KODI::RENDERING::VULKAN
{
class VulkanRuntimePqOutputDescriptor final
{
public:
  ~VulkanRuntimePqOutputDescriptor();
  VulkanRuntimePqOutputDescriptor(const VulkanRuntimePqOutputDescriptor&) = delete;
  VulkanRuntimePqOutputDescriptor& operator=(const VulkanRuntimePqOutputDescriptor&) = delete;

  [[nodiscard]] VkDescriptorSet Set() const noexcept { return m_set; }
  [[nodiscard]] const VulkanCompositionTargetIdentity& Source() const noexcept { return m_source; }
  [[nodiscard]] VulkanPqOutputSourceBinding Binding() const noexcept
  {
    return {m_set, m_source, m_imageView, m_imageLayout};
  }

  [[nodiscard]] static std::unique_ptr<VulkanRuntimePqOutputDescriptor> Create(
      const VulkanDevice& device,
      VkDescriptorSetLayout layout,
      const VulkanCompositionTargetView& source,
      const VulkanDescriptorNativeApi& api = {}) noexcept;

private:
  VulkanRuntimePqOutputDescriptor(VkDevice device,
                                  VkDescriptorPool pool,
                                  VkDescriptorSet set,
                                  VkSampler sampler,
                                  const VulkanCompositionTargetView& source,
                                  VulkanDescriptorNativeApi api) noexcept;

  VkDevice m_device{};
  VkDescriptorPool m_pool{};
  VkDescriptorSet m_set{};
  VkSampler m_sampler{};
  VulkanCompositionTargetIdentity m_source;
  VkImageView m_imageView{};
  VkImageLayout m_imageLayout{VK_IMAGE_LAYOUT_UNDEFINED};
  VulkanDescriptorNativeApi m_api;
};
} // namespace KODI::RENDERING::VULKAN
