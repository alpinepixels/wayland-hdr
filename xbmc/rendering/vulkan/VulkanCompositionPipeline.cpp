#include "VulkanCompositionPipeline.h"

#include "VulkanCompositionColor.h"
#include "VulkanGuiWorkingTargetContract.h"
#include "VulkanCompositionShaderSet.h"
#include "GuiOnlyCompositionShaderSet.h"
#include "VideoOnlyCompositionShaderSet.h"

#include <array>
#include <utility>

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
    VkDescriptorSetLayout layout,
    VulkanDescriptorSetLease lease,
    VkSampler videoSampler,
    VkSampler guiSampler,
    GraphicsExecutionContextIdentity identity,
    VulkanCompositionDescriptorImages images) noexcept
  : m_layout(layout),
    m_lease(std::move(lease)),
    m_videoSampler(videoSampler),
    m_guiSampler(guiSampler),
    m_identity(identity),
    m_images(images)
{
}

// Samplers are owned by the recycler state and the set returns to it through the lease;
// neither is destroyed per descriptor instance.
VulkanCompositionDescriptorSet::~VulkanCompositionDescriptorSet() = default;

VulkanCompositionDescriptorBinding VulkanCompositionDescriptorSet::Binding() const noexcept
{
  return {m_lease.Set(),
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
  // Standalone construction keeps the historical one-pool-per-set lifetime: the private
  // recycler has no completion authority, so its pool and samplers are destroyed with the
  // returned descriptor.
  VulkanDescriptorSetRecycler recycler(
      device.Get(), layout, nullptr,
      VulkanDescriptorSetRecycler::StandaloneConfig(
          VulkanCompositionDescriptorSamplersPerSet(images.mode)),
      api);
  return CreateVulkanCompositionDescriptorSet(device, recycler, images, api);
}

VulkanCompositionDescriptorSetResult CreateVulkanCompositionDescriptorSet(
    const VulkanDevice& device, VulkanDescriptorSetRecycler& recycler,
    const VulkanCompositionDescriptorImages& images,
    const VulkanDescriptorNativeApi& api) noexcept
{
  VulkanCompositionDescriptorSetResult result;
  const bool guiMode = images.mode != VulkanCompositionMode::VIDEO_ONLY;
  const bool videoMode = images.mode != VulkanCompositionMode::GUI_ONLY;
  const VkDescriptorSetLayout layout = recycler.Layout();
  if ((!IsVideoCompositionMode(images.mode) && !HasGuiCompositionInput(images.mode)) ||
      device.Get() == VK_NULL_HANDLE || layout == VK_NULL_HANDLE ||
      recycler.Device() != device.Get() ||
      (guiMode && (images.guiImageView == VK_NULL_HANDLE ||
                   images.guiLayout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)) ||
      (videoMode && (images.videoImageView == VK_NULL_HANDLE ||
                     images.videoLayout != VK_IMAGE_LAYOUT_GENERAL)))
    return result;
  if (videoMode &&
      images.videoSampling != VulkanCompositionVideoPlacement::SamplingPolicy::LINEAR_CLAMP)
    return result;
  if (!api.createDescriptorPool || !api.destroyDescriptorPool || !api.allocateDescriptorSets ||
      !api.createSampler || !api.destroySampler || !api.updateDescriptorSets)
    return result;

  auto lease = recycler.Acquire();
  if (!lease.IsValid())
    return result;
  const VkSampler guiSampler =
      guiMode ? recycler.Sampler(VulkanDescriptorSamplerKind::NEAREST_CLAMP) : VK_NULL_HANDLE;
  if (guiMode && guiSampler == VK_NULL_HANDLE)
    return result;
  const VkSampler videoSampler =
      videoMode ? recycler.Sampler(VulkanDescriptorSamplerKind::LINEAR_CLAMP) : VK_NULL_HANDLE;
  if (videoMode && videoSampler == VK_NULL_HANDLE)
    return result;

  const VkDescriptorSet set = lease.Set();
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
  try
  {
    result.descriptorSet = std::unique_ptr<VulkanCompositionDescriptorSet>(
        new VulkanCompositionDescriptorSet(layout, std::move(lease), videoSampler, guiSampler,
                                           device.ExecutionContext(), images));
  }
  catch (...)
  {
    result.descriptorSet.reset();
  }
  return result;
}

VkDescriptorSetLayout CreateVulkanCompositionDescriptorLayout(
    const VulkanDevice& device, VulkanCompositionMode mode,
    const VulkanDescriptorNativeApi& descriptorApi)
{
  if (device.Get() == VK_NULL_HANDLE || !device.ExecutionContext().IsValid() ||
      (!IsVideoCompositionMode(mode) && !HasGuiCompositionInput(mode)))
    return VK_NULL_HANDLE;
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
  VkDescriptorSetLayout layout{};
  if (!descriptorApi.createDescriptorSetLayout || !descriptorApi.destroyDescriptorSetLayout ||
      descriptorApi.createDescriptorSetLayout(device.Get(), &layoutInfo, nullptr, &layout) !=
          VK_SUCCESS)
    return VK_NULL_HANDLE;
  return layout;
}

VulkanCompositionPipelineResult CreateVulkanCompositionPipeline(
    const VulkanDevice& device, VulkanCompositionMode mode,
    const VulkanGraphicsPipelineNativeApi& api,
    const VulkanDescriptorNativeApi& descriptorApi)
{
  VulkanCompositionPipelineResult result;
  result.descriptorLayout = CreateVulkanCompositionDescriptorLayout(device, mode, descriptorApi);
  if (result.descriptorLayout == VK_NULL_HANDLE)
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
