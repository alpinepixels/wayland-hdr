#include "VulkanCompositionPipeline.h"

#include "VulkanCompositionColor.h"
#include "VulkanGuiWorkingTargetContract.h"
#include "VulkanCompositionShaderSet.h"
#include "GuiOnlyCompositionShaderSet.h"
#include "VideoOnlyCompositionShaderSet.h"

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
    VkDevice device,
    VkDescriptorSetLayout layout,
    VkDescriptorPool pool,
    VkDescriptorSet set,
    VkSampler videoSampler,
    VkSampler guiSampler,
    GraphicsExecutionContextIdentity identity,
    VulkanCompositionDescriptorImages images,
    VulkanDescriptorNativeApi api) noexcept
  : m_device(device),
    m_layout(layout),
    m_pool(pool),
    m_set(set),
    m_videoSampler(videoSampler),
    m_guiSampler(guiSampler),
    m_identity(identity),
    m_images(images),
    m_api(api)
{
}

VulkanCompositionDescriptorSet::~VulkanCompositionDescriptorSet()
{
  if (m_videoSampler != VK_NULL_HANDLE)
    m_api.destroySampler(m_device, m_videoSampler, nullptr);
  if (m_guiSampler != VK_NULL_HANDLE)
    m_api.destroySampler(m_device, m_guiSampler, nullptr);
  if (m_pool != VK_NULL_HANDLE)
    m_api.destroyDescriptorPool(m_device, m_pool, nullptr);
}

VulkanCompositionDescriptorBinding VulkanCompositionDescriptorSet::Binding() const noexcept
{
  return {m_set,
          m_images.videoImageView,
          m_images.guiImageView,
          m_images.videoLayout,
          m_images.guiLayout,
          m_identity,
          m_images.mode,
          m_images.videoSampling};
}

VulkanCompositionDescriptorSetResult CreateVulkanCompositionDescriptorSet(
    const VulkanDevice& device, VkDescriptorSetLayout layout,
    const VulkanCompositionDescriptorImages& images,
    const VulkanDescriptorNativeApi& api) noexcept
{
  VulkanCompositionDescriptorSetResult result;
  const bool guiMode = images.mode != VulkanCompositionMode::VIDEO_ONLY;
  const bool videoMode = images.mode != VulkanCompositionMode::GUI_ONLY;
  if (device.Get() == VK_NULL_HANDLE || layout == VK_NULL_HANDLE ||
      (guiMode && (images.guiImageView == VK_NULL_HANDLE ||
                   images.guiLayout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)) ||
      (videoMode && (images.videoImageView == VK_NULL_HANDLE ||
                     images.videoLayout != VK_IMAGE_LAYOUT_GENERAL)))
    return result;

  const uint32_t bindingCount = images.mode == VulkanCompositionMode::VIDEO_GUI ? 2 : 1;
  VkDescriptorPoolSize poolSize{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, bindingCount};
  VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0,
                                      1, 1, &poolSize};
  VkDescriptorPool pool{};
  if (!api.createDescriptorPool || !api.destroyDescriptorPool || !api.allocateDescriptorSets ||
      !api.createSampler || !api.destroySampler || !api.updateDescriptorSets ||
      api.createDescriptorPool(device.Get(), &poolInfo, nullptr, &pool) != VK_SUCCESS)
    return result;
  VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr,
                                       pool, 1, &layout};
  VkDescriptorSet set{};
  if (api.allocateDescriptorSets(device.Get(), &allocate, &set) != VK_SUCCESS)
  {
    api.destroyDescriptorPool(device.Get(), pool, nullptr);
    return result;
  }
  VkSamplerCreateInfo guiSamplerInfo{};
  guiSamplerInfo.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
  guiSamplerInfo.magFilter = VK_FILTER_NEAREST;
  guiSamplerInfo.minFilter = VK_FILTER_NEAREST;
  guiSamplerInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
  guiSamplerInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  guiSamplerInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  guiSamplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  VkSampler guiSampler{};
  if (guiMode && api.createSampler(device.Get(), &guiSamplerInfo, nullptr, &guiSampler) != VK_SUCCESS)
  {
    api.destroyDescriptorPool(device.Get(), pool, nullptr);
    return result;
  }
  VkSampler videoSampler{};
  if (videoMode)
  {
    VkSamplerCreateInfo videoSamplerInfo = guiSamplerInfo;
    videoSamplerInfo.magFilter = VK_FILTER_LINEAR;
    videoSamplerInfo.minFilter = VK_FILTER_LINEAR;
    if (images.videoSampling != VulkanCompositionVideoPlacement::SamplingPolicy::LINEAR_CLAMP ||
        api.createSampler(device.Get(), &videoSamplerInfo, nullptr, &videoSampler) != VK_SUCCESS)
    {
      api.destroySampler(device.Get(), guiSampler, nullptr);
      api.destroyDescriptorPool(device.Get(), pool, nullptr);
      return result;
    }
  }
  std::array<VkDescriptorImageInfo, 2> imagesInfo{
      VkDescriptorImageInfo{videoSampler, images.videoImageView, images.videoLayout},
      VkDescriptorImageInfo{guiSampler, images.guiImageView, images.guiLayout}};
  std::array<VkWriteDescriptorSet, 2> writes{};
  if (images.mode == VulkanCompositionMode::VIDEO_GUI)
  {
    writes[0] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set,
                 VULKAN_COMPOSITION_VIDEO_BINDING, 0, 1,
                 VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &imagesInfo[0], nullptr, nullptr};
    writes[1] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set,
                 VULKAN_COMPOSITION_GUI_BINDING, 0, 1,
                 VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &imagesInfo[1], nullptr, nullptr};
    api.updateDescriptorSets(device.Get(), 2, writes.data(), 0, nullptr);
  }
  else if (images.mode == VulkanCompositionMode::VIDEO_ONLY)
  {
    writes[0] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set,
                 VULKAN_COMPOSITION_VIDEO_BINDING, 0, 1,
                 VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &imagesInfo[0], nullptr, nullptr};
    api.updateDescriptorSets(device.Get(), 1, writes.data(), 0, nullptr);
  }
  else
  {
    writes[0] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set,
                 VULKAN_COMPOSITION_GUI_BINDING, 0, 1,
                 VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &imagesInfo[1], nullptr, nullptr};
    api.updateDescriptorSets(device.Get(), 1, writes.data(), 0, nullptr);
  }
  result.descriptorSet = std::unique_ptr<VulkanCompositionDescriptorSet>(
      new VulkanCompositionDescriptorSet(device.Get(), layout, pool, set, videoSampler, guiSampler,
                                         device.ExecutionContext(), images, api));
  return result;
}

VulkanCompositionPipelineResult CreateVulkanCompositionPipeline(
    const VulkanDevice& device, VulkanCompositionMode mode,
    const VulkanGraphicsPipelineNativeApi& api,
    const VulkanDescriptorNativeApi& descriptorApi)
{
  VulkanCompositionPipelineResult result;
  const auto* bindings = DescriptorBindings.data();
  uint32_t bindingCount = DescriptorBindings.size();
  VkDescriptorSetLayoutBinding guiOnlyBinding{VULKAN_COMPOSITION_GUI_BINDING,
                                              VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1,
                                              VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
  VkDescriptorSetLayoutBinding videoOnlyBinding{VULKAN_COMPOSITION_VIDEO_BINDING,
                                                VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1,
                                                VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
  if (mode == VulkanCompositionMode::GUI_ONLY)
  {
    bindings = &guiOnlyBinding;
    bindingCount = 1;
  }
  else if (mode == VulkanCompositionMode::VIDEO_ONLY)
  {
    bindings = &videoOnlyBinding;
    bindingCount = 1;
  }
  VkDescriptorSetLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                             nullptr, 0, bindingCount, bindings};
  if (!descriptorApi.createDescriptorSetLayout || !descriptorApi.destroyDescriptorSetLayout ||
      descriptorApi.createDescriptorSetLayout(device.Get(), &layoutInfo, nullptr, &result.descriptorLayout) !=
      VK_SUCCESS)
    return {};
  const VkDescriptorSetLayout layout = result.descriptorLayout;
  const VkPushConstantRange push{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                                 sizeof(VulkanCompositionPushConstants)};
  const auto vertex = VulkanCompositionShaderSet::Vertex();
  const auto fragment = mode == VulkanCompositionMode::GUI_ONLY
                            ? GuiOnlyCompositionShaderSet::Fragment()
                        : mode == VulkanCompositionMode::VIDEO_ONLY
                            ? VideoOnlyCompositionShaderSet::Fragment()
                            : VulkanCompositionShaderSet::Fragment();
  const VulkanGraphicsPipelineRequest request{
      device.ExecutionContext(), VulkanGuiWorkingTargetContract::FORMAT,
      vertex, fragment, {}, {},
      std::span(&layout, 1), std::span(&push, 1), {}, false};
  auto pipeline = CreateVulkanGraphicsPipeline(device, request, api);
  if (!pipeline.pipeline)
  {
    descriptorApi.destroyDescriptorSetLayout(device.Get(), result.descriptorLayout, nullptr);
    return {};
  }
  result.pipeline = std::move(pipeline.pipeline);
  return result;
}
} // namespace KODI::RENDERING::VULKAN
