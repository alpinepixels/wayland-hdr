#pragma once

#include "VulkanDevice.h"
#include "VulkanSdrOutputPipeline.h"

#include <cstdint>
#include <memory>

namespace KODI::RENDERING::VULKAN
{
class VulkanRuntimeSdrOutputDescriptor final
{
public:
  ~VulkanRuntimeSdrOutputDescriptor();
  VulkanRuntimeSdrOutputDescriptor(const VulkanRuntimeSdrOutputDescriptor&) = delete;
  VulkanRuntimeSdrOutputDescriptor& operator=(const VulkanRuntimeSdrOutputDescriptor&) = delete;

  [[nodiscard]] VkDescriptorSet Set() const noexcept { return m_set; }
  [[nodiscard]] VkImageView ImageView() const noexcept { return m_imageView; }
  [[nodiscard]] VkImageLayout ImageLayout() const noexcept { return m_imageLayout; }
  [[nodiscard]] uint64_t SourceGeneration() const noexcept { return m_sourceGeneration; }
  [[nodiscard]] const GraphicsExecutionContextIdentity& ExecutionContext() const noexcept
  {
    return m_executionContext;
  }

  [[nodiscard]] static std::unique_ptr<VulkanRuntimeSdrOutputDescriptor> Create(
      const VulkanDevice& device,
      VkDescriptorSetLayout layout,
      VkImageView imageView,
      VkImageLayout imageLayout,
      uint64_t sourceGeneration,
      const VulkanDescriptorNativeApi& api = {}) noexcept;

private:
  VulkanRuntimeSdrOutputDescriptor(VkDevice device,
                                   VkDescriptorSetLayout layout,
                                   VkDescriptorPool pool,
                                   VkDescriptorSet set,
                                   VkSampler sampler,
                                   VkImageView imageView,
                                   VkImageLayout imageLayout,
                                   uint64_t sourceGeneration,
                                   GraphicsExecutionContextIdentity executionContext,
                                   VulkanDescriptorNativeApi api) noexcept;

  VkDevice m_device{};
  VkDescriptorSetLayout m_layout{};
  VkDescriptorPool m_pool{};
  VkDescriptorSet m_set{};
  VkSampler m_sampler{};
  VkImageView m_imageView{};
  VkImageLayout m_imageLayout{VK_IMAGE_LAYOUT_UNDEFINED};
  uint64_t m_sourceGeneration{};
  GraphicsExecutionContextIdentity m_executionContext;
  VulkanDescriptorNativeApi m_api;
};
} // namespace KODI::RENDERING::VULKAN
