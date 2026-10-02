#pragma once

#include "VulkanCompositionPrimitive.h"
#include "VulkanDescriptorNativeApi.h"
#include "VulkanGraphicsPipeline.h"

#include <memory>

namespace KODI::RENDERING::VULKAN
{
inline constexpr uint32_t VULKAN_COMPOSITION_VIDEO_BINDING = 0;
inline constexpr uint32_t VULKAN_COMPOSITION_GUI_BINDING = 1;

struct VulkanCompositionDescriptorImages
{
  VkImageView videoImageView{};
  VkImageView guiImageView{};
  VkImageLayout videoLayout{VK_IMAGE_LAYOUT_UNDEFINED};
  VkImageLayout guiLayout{VK_IMAGE_LAYOUT_UNDEFINED};
  VulkanCompositionMode mode{VulkanCompositionMode::VIDEO_GUI};
  VulkanCompositionVideoPlacement::SamplingPolicy videoSampling{
      VulkanCompositionVideoPlacement::SamplingPolicy::LINEAR_CLAMP};
};

struct VulkanCompositionDescriptorSetResult;

class VulkanCompositionDescriptorSet final
{
public:
  ~VulkanCompositionDescriptorSet();
  VulkanCompositionDescriptorSet(const VulkanCompositionDescriptorSet&) = delete;
  VulkanCompositionDescriptorSet& operator=(const VulkanCompositionDescriptorSet&) = delete;

  [[nodiscard]] VkDescriptorSet Set() const noexcept { return m_set; }
  [[nodiscard]] VkDescriptorSetLayout Layout() const noexcept { return m_layout; }
  [[nodiscard]] VkSampler VideoSampler() const noexcept { return m_videoSampler; }
  [[nodiscard]] VkSampler GuiSampler() const noexcept { return m_guiSampler; }
  [[nodiscard]] VulkanCompositionDescriptorBinding Binding() const noexcept;

private:
  friend struct VulkanCompositionDescriptorSetResult;
  friend VulkanCompositionDescriptorSetResult CreateVulkanCompositionDescriptorSet(
      const VulkanDevice& device, VkDescriptorSetLayout layout,
      const VulkanCompositionDescriptorImages& images,
      const VulkanDescriptorNativeApi& descriptorApi) noexcept;
  VulkanCompositionDescriptorSet(VkDevice device,
                                 VkDescriptorSetLayout layout,
                                 VkDescriptorPool pool,
                                 VkDescriptorSet set,
                                 VkSampler videoSampler,
                                 VkSampler guiSampler,
                                 GraphicsExecutionContextIdentity identity,
                                 VulkanCompositionDescriptorImages images,
                                 VulkanDescriptorNativeApi api) noexcept;

  VkDevice m_device{};
  VkDescriptorSetLayout m_layout{};
  VkDescriptorPool m_pool{};
  VkDescriptorSet m_set{};
  VkSampler m_videoSampler{};
  VkSampler m_guiSampler{};
  GraphicsExecutionContextIdentity m_identity;
  VulkanCompositionDescriptorImages m_images;
  VulkanDescriptorNativeApi m_api;
};

struct VulkanCompositionDescriptorSetResult
{
  std::unique_ptr<VulkanCompositionDescriptorSet> descriptorSet;
};

[[nodiscard]] VulkanCompositionDescriptorSetResult CreateVulkanCompositionDescriptorSet(
    const VulkanDevice& device, VkDescriptorSetLayout layout,
    const VulkanCompositionDescriptorImages& images,
    const VulkanDescriptorNativeApi& descriptorApi = {}) noexcept;

struct VulkanCompositionPipelineResult
{
  std::unique_ptr<VulkanGraphicsPipeline> pipeline;
  VkDescriptorSetLayout descriptorLayout{};
};

[[nodiscard]] VulkanCompositionPipelineResult CreateVulkanCompositionPipeline(
    const VulkanDevice& device,
    VulkanCompositionMode mode = VulkanCompositionMode::VIDEO_GUI,
    const VulkanGraphicsPipelineNativeApi& api = {},
    const VulkanDescriptorNativeApi& descriptorApi = {});

[[nodiscard]] inline VulkanCompositionPipelineResult CreateVulkanCompositionPipeline(
    const VulkanDevice& device, const VulkanGraphicsPipelineNativeApi& api,
    const VulkanDescriptorNativeApi& descriptorApi = {})
{
  return CreateVulkanCompositionPipeline(device, VulkanCompositionMode::VIDEO_GUI, api,
                                         descriptorApi);
}
} // namespace KODI::RENDERING::VULKAN
