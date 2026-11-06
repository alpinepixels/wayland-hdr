#include "VulkanRuntimeSdrOutputDescriptor.h"

#include <utility>

namespace KODI::RENDERING::VULKAN
{
VulkanRuntimeSdrOutputDescriptor::VulkanRuntimeSdrOutputDescriptor(
    VkDescriptorSetLayout layout, VulkanDescriptorSetLease lease, VkImageView imageView,
    VkImageLayout imageLayout, uint64_t sourceGeneration,
    GraphicsExecutionContextIdentity executionContext) noexcept
  : m_layout(layout),
    m_lease(std::move(lease)),
    m_imageView(imageView),
    m_imageLayout(imageLayout),
    m_sourceGeneration(sourceGeneration),
    m_executionContext(executionContext)
{
}

// The set returns to its recycler through the lease; the sampler belongs to the recycler.
VulkanRuntimeSdrOutputDescriptor::~VulkanRuntimeSdrOutputDescriptor() = default;

std::unique_ptr<VulkanRuntimeSdrOutputDescriptor> VulkanRuntimeSdrOutputDescriptor::Create(
    const VulkanDevice& device,
    VkDescriptorSetLayout layout,
    VkImageView imageView,
    VkImageLayout imageLayout,
    uint64_t sourceGeneration, const VulkanDescriptorNativeApi& api) noexcept
{
  VulkanDescriptorSetRecycler recycler(device.Get(), layout, nullptr,
                                       VulkanDescriptorSetRecycler::StandaloneConfig(1), api);
  return Create(device, recycler, imageView, imageLayout, sourceGeneration, api);
}

std::unique_ptr<VulkanRuntimeSdrOutputDescriptor> VulkanRuntimeSdrOutputDescriptor::Create(
    const VulkanDevice& device,
    VulkanDescriptorSetRecycler& recycler,
    VkImageView imageView,
    VkImageLayout imageLayout,
    uint64_t sourceGeneration, const VulkanDescriptorNativeApi& api) noexcept
{
  const VkDescriptorSetLayout layout = recycler.Layout();
  if (device.Get() == VK_NULL_HANDLE || layout == VK_NULL_HANDLE ||
      recycler.Device() != device.Get() || imageView == VK_NULL_HANDLE ||
      (imageLayout != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL &&
       imageLayout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) ||
      sourceGeneration == 0)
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
  const VkDescriptorImageInfo imageInfo{sampler, imageView, descriptorLayout};
  const VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, lease.Set(),
                                   VULKAN_SDR_OUTPUT_SOURCE_BINDING, 0, 1,
                                   VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &imageInfo, nullptr,
                                   nullptr};
  api.updateDescriptorSets(device.Get(), 1, &write, 0, nullptr);
  try
  {
    return std::unique_ptr<VulkanRuntimeSdrOutputDescriptor>(new VulkanRuntimeSdrOutputDescriptor(
        layout, std::move(lease), imageView, descriptorLayout, sourceGeneration,
        device.ExecutionContext()));
  }
  catch (...)
  {
    return nullptr;
  }
}
} // namespace KODI::RENDERING::VULKAN
