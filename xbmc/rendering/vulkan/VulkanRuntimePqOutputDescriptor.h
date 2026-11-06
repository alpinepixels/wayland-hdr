#pragma once

#include "VulkanDescriptorSetRecycler.h"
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

  [[nodiscard]] VkDescriptorSet Set() const noexcept { return m_lease.Set(); }
  [[nodiscard]] const VulkanCompositionTargetIdentity& Source() const noexcept { return m_source; }
  [[nodiscard]] VulkanPqOutputSourceBinding Binding() const noexcept
  {
    return {m_lease.Set(), m_source, m_imageView, m_imageLayout};
  }

  //! Standalone construction: one pool and sampler owned by this descriptor alone.
  [[nodiscard]] static std::unique_ptr<VulkanRuntimePqOutputDescriptor> Create(
      const VulkanDevice& device,
      VkDescriptorSetLayout layout,
      const VulkanCompositionTargetView& source,
      const VulkanDescriptorNativeApi& api = {}) noexcept;
  //! Owner-scoped construction from a graph-lifetime recycler and its cached sampler.
  [[nodiscard]] static std::unique_ptr<VulkanRuntimePqOutputDescriptor> Create(
      const VulkanDevice& device,
      VulkanDescriptorSetRecycler& recycler,
      const VulkanCompositionTargetView& source,
      const VulkanDescriptorNativeApi& api) noexcept;

private:
  VulkanRuntimePqOutputDescriptor(VulkanDescriptorSetLease lease,
                                  const VulkanCompositionTargetView& source) noexcept;

  //! In-flight ownership of the set; destruction is the retirement point.
  VulkanDescriptorSetLease m_lease;
  VulkanCompositionTargetIdentity m_source;
  VkImageView m_imageView{};
  VkImageLayout m_imageLayout{VK_IMAGE_LAYOUT_UNDEFINED};
};
} // namespace KODI::RENDERING::VULKAN
