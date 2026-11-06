#pragma once

#include "VulkanDescriptorSetRecycler.h"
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

  [[nodiscard]] VkDescriptorSet Set() const noexcept { return m_lease.Set(); }
  [[nodiscard]] VkImageView ImageView() const noexcept { return m_imageView; }
  [[nodiscard]] VkImageLayout ImageLayout() const noexcept { return m_imageLayout; }
  [[nodiscard]] uint64_t SourceGeneration() const noexcept { return m_sourceGeneration; }
  [[nodiscard]] const GraphicsExecutionContextIdentity& ExecutionContext() const noexcept
  {
    return m_executionContext;
  }

  //! Standalone construction: one pool and sampler owned by this descriptor alone.
  [[nodiscard]] static std::unique_ptr<VulkanRuntimeSdrOutputDescriptor> Create(
      const VulkanDevice& device,
      VkDescriptorSetLayout layout,
      VkImageView imageView,
      VkImageLayout imageLayout,
      uint64_t sourceGeneration,
      const VulkanDescriptorNativeApi& api = {}) noexcept;
  //! Owner-scoped construction from a graph-lifetime recycler and its cached sampler.
  [[nodiscard]] static std::unique_ptr<VulkanRuntimeSdrOutputDescriptor> Create(
      const VulkanDevice& device,
      VulkanDescriptorSetRecycler& recycler,
      VkImageView imageView,
      VkImageLayout imageLayout,
      uint64_t sourceGeneration,
      const VulkanDescriptorNativeApi& api) noexcept;

private:
  VulkanRuntimeSdrOutputDescriptor(VkDescriptorSetLayout layout,
                                   VulkanDescriptorSetLease lease,
                                   VkImageView imageView,
                                   VkImageLayout imageLayout,
                                   uint64_t sourceGeneration,
                                   GraphicsExecutionContextIdentity executionContext) noexcept;

  VkDescriptorSetLayout m_layout{};
  //! In-flight ownership of the set; destruction is the retirement point.
  VulkanDescriptorSetLease m_lease;
  VkImageView m_imageView{};
  VkImageLayout m_imageLayout{VK_IMAGE_LAYOUT_UNDEFINED};
  uint64_t m_sourceGeneration{};
  GraphicsExecutionContextIdentity m_executionContext;
};
} // namespace KODI::RENDERING::VULKAN
