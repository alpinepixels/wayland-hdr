#include "VulkanCompositionPipeline.h"

#include "VulkanCompositionColor.h"
#include "VulkanGuiWorkingTargetContract.h"
#include "VulkanCompositionShaderSet.h"

#include <array>

namespace KODI::RENDERING::VULKAN
{
namespace
{
constexpr std::array<VkDescriptorSetLayoutBinding, 2> DescriptorBindings{
    VkDescriptorSetLayoutBinding{VULKAN_COMPOSITION_VIDEO_BINDING,
                                 VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1,
                                 VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
    VkDescriptorSetLayoutBinding{VULKAN_COMPOSITION_GUI_BINDING,
                                 VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1,
                                 VK_SHADER_STAGE_FRAGMENT_BIT, nullptr}};
}

VulkanCompositionDescriptorSet::VulkanCompositionDescriptorSet(
    VkDevice device, VkDescriptorSetLayout layout, VkDescriptorPool pool, VkDescriptorSet set,
    VkSampler sampler, GraphicsExecutionContextIdentity identity,
    VulkanCompositionDescriptorImages images) noexcept
  : m_device(device),
    m_layout(layout),
    m_pool(pool),
    m_set(set),
    m_sampler(sampler),
    m_identity(identity),
    m_images(images)
{
}

VulkanCompositionDescriptorSet::~VulkanCompositionDescriptorSet()
{
  if (m_sampler != VK_NULL_HANDLE)
    vkDestroySampler(m_device, m_sampler, nullptr);
  if (m_pool != VK_NULL_HANDLE)
    vkDestroyDescriptorPool(m_device, m_pool, nullptr);
  if (m_layout != VK_NULL_HANDLE)
    vkDestroyDescriptorSetLayout(m_device, m_layout, nullptr);
}

VulkanCompositionDescriptorBinding VulkanCompositionDescriptorSet::Binding() const noexcept
{
  return {m_set, m_images.videoImageView, m_images.guiImageView, m_images.videoLayout,
          m_images.guiLayout, m_identity};
}

VulkanCompositionDescriptorSetResult CreateVulkanCompositionDescriptorSet(
    const VulkanDevice& device, VkDescriptorSetLayout layout,
    const VulkanCompositionDescriptorImages& images) noexcept
{
  VulkanCompositionDescriptorSetResult result;
  if (device.Get() == VK_NULL_HANDLE || layout == VK_NULL_HANDLE ||
      images.videoImageView == VK_NULL_HANDLE || images.guiImageView == VK_NULL_HANDLE ||
      images.videoLayout != VK_IMAGE_LAYOUT_GENERAL ||
      images.guiLayout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
    return result;

  VkDescriptorPoolSize poolSize{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2};
  VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0,
                                      1, 1, &poolSize};
  VkDescriptorPool pool{};
  if (vkCreateDescriptorPool(device.Get(), &poolInfo, nullptr, &pool) != VK_SUCCESS)
    return result;
  VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr,
                                       pool, 1, &layout};
  VkDescriptorSet set{};
  if (vkAllocateDescriptorSets(device.Get(), &allocate, &set) != VK_SUCCESS)
  {
    vkDestroyDescriptorPool(device.Get(), pool, nullptr);
    return result;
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
    return result;
  }
  std::array<VkDescriptorImageInfo, 2> imagesInfo{
      VkDescriptorImageInfo{sampler, images.videoImageView, images.videoLayout},
      VkDescriptorImageInfo{sampler, images.guiImageView, images.guiLayout}};
  std::array<VkWriteDescriptorSet, 2> writes{
      VkWriteDescriptorSet{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set,
                           VULKAN_COMPOSITION_VIDEO_BINDING, 0, 1,
                           VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &imagesInfo[0], nullptr,
                           nullptr},
      VkWriteDescriptorSet{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set,
                           VULKAN_COMPOSITION_GUI_BINDING, 0, 1,
                           VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &imagesInfo[1], nullptr,
                           nullptr}};
  vkUpdateDescriptorSets(device.Get(), writes.size(), writes.data(), 0, nullptr);
  result.descriptorSet = std::unique_ptr<VulkanCompositionDescriptorSet>(
      new VulkanCompositionDescriptorSet(device.Get(), layout, pool, set, sampler,
                                         device.ExecutionContext(), images));
  return result;
}

VulkanCompositionPipelineResult CreateVulkanCompositionPipeline(
    const VulkanDevice& device, const VulkanGraphicsPipelineNativeApi& api)
{
  VulkanCompositionPipelineResult result;
  VkDescriptorSetLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                             nullptr, 0, DescriptorBindings.size(),
                                             DescriptorBindings.data()};
  if (vkCreateDescriptorSetLayout(device.Get(), &layoutInfo, nullptr, &result.descriptorLayout) !=
      VK_SUCCESS)
    return {};
  const VkDescriptorSetLayout layout = result.descriptorLayout;
  const VkPushConstantRange push{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                                 sizeof(VulkanCompositionPushConstants)};
  const VulkanGraphicsPipelineRequest request{
      device.ExecutionContext(), VulkanGuiWorkingTargetContract::FORMAT,
      VulkanCompositionShaderSet::Vertex(), VulkanCompositionShaderSet::Fragment(), {}, {},
      std::span(&layout, 1), std::span(&push, 1), {}, false};
  auto pipeline = CreateVulkanGraphicsPipeline(device, request, api);
  if (!pipeline.pipeline)
  {
    vkDestroyDescriptorSetLayout(device.Get(), result.descriptorLayout, nullptr);
    return {};
  }
  result.pipeline = std::move(pipeline.pipeline);
  return result;
}
} // namespace KODI::RENDERING::VULKAN
