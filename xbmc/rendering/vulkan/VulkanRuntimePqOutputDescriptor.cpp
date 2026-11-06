#include "VulkanRuntimePqOutputDescriptor.h"

#include <utility>

namespace KODI::RENDERING::VULKAN
{
VulkanRuntimePqOutputDescriptor::VulkanRuntimePqOutputDescriptor(
    VulkanDescriptorSetLease lease, const VulkanCompositionTargetView& source) noexcept
  : m_lease(std::move(lease)),
    m_source(source.identity),
    m_imageView(source.imageView),
    m_imageLayout(VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
{
}

// The set returns to its recycler through the lease; the sampler belongs to the recycler.
VulkanRuntimePqOutputDescriptor::~VulkanRuntimePqOutputDescriptor() = default;

std::unique_ptr<VulkanRuntimePqOutputDescriptor> VulkanRuntimePqOutputDescriptor::Create(
    const VulkanDevice& device,
    VkDescriptorSetLayout layout,
    const VulkanCompositionTargetView& source,
    const VulkanDescriptorNativeApi& api) noexcept
{
  VulkanDescriptorSetRecycler recycler(device.Get(), layout, nullptr,
                                       VulkanDescriptorSetRecycler::StandaloneConfig(1), api);
  return Create(device, recycler, source, api);
}

std::unique_ptr<VulkanRuntimePqOutputDescriptor> VulkanRuntimePqOutputDescriptor::Create(
    const VulkanDevice& device,
    VulkanDescriptorSetRecycler& recycler,
    const VulkanCompositionTargetView& source,
    const VulkanDescriptorNativeApi& api) noexcept
{
  if (device.Get() == VK_NULL_HANDLE || recycler.Layout() == VK_NULL_HANDLE ||
      recycler.Device() != device.Get() || !source.IsValid() ||
      source.mode != VulkanCompositionWorkingMode::HDR_LINEAR_BT2020 ||
      source.identity.executionContext != device.ExecutionContext())
    return nullptr;
  if (!api.createDescriptorPool || !api.destroyDescriptorPool || !api.allocateDescriptorSets ||
      !api.createSampler || !api.destroySampler || !api.updateDescriptorSets)
    return nullptr;

  auto lease = recycler.Acquire();
  if (!lease.IsValid())
    return nullptr;
  const VkSampler sampler = recycler.Sampler(VulkanDescriptorSamplerKind::NEAREST_CLAMP);
  if (sampler == VK_NULL_HANDLE)
    return nullptr;

  constexpr VkImageLayout descriptorLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  const VkDescriptorImageInfo imageInfo{sampler, source.imageView, descriptorLayout};
  const VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, lease.Set(),
                                   VULKAN_PQ_OUTPUT_SOURCE_BINDING, 0, 1,
                                   VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &imageInfo, nullptr,
                                   nullptr};
  api.updateDescriptorSets(device.Get(), 1, &write, 0, nullptr);
  try
  {
    return std::unique_ptr<VulkanRuntimePqOutputDescriptor>(
        new VulkanRuntimePqOutputDescriptor(std::move(lease), source));
  }
  catch (...)
  {
    return nullptr;
  }
}
} // namespace KODI::RENDERING::VULKAN
