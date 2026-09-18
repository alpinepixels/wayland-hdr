#pragma once

#include "VulkanCompositionPrimitive.h"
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
  [[nodiscard]] VkSampler Sampler() const noexcept { return m_sampler; }
  [[nodiscard]] VulkanCompositionDescriptorBinding Binding() const noexcept;

private:
  friend struct VulkanCompositionDescriptorSetResult;
  friend VulkanCompositionDescriptorSetResult CreateVulkanCompositionDescriptorSet(
      const VulkanDevice& device, VkDescriptorSetLayout layout,
      const VulkanCompositionDescriptorImages& images) noexcept;
  VulkanCompositionDescriptorSet(VkDevice device, VkDescriptorSetLayout layout, VkDescriptorPool pool,
                                 VkDescriptorSet set, VkSampler sampler,
                                 GraphicsExecutionContextIdentity identity,
                                 VulkanCompositionDescriptorImages images) noexcept;

  VkDevice m_device{};
  VkDescriptorSetLayout m_layout{};
  VkDescriptorPool m_pool{};
  VkDescriptorSet m_set{};
  VkSampler m_sampler{};
  GraphicsExecutionContextIdentity m_identity;
  VulkanCompositionDescriptorImages m_images;
};

struct VulkanCompositionDescriptorSetResult
{
  std::unique_ptr<VulkanCompositionDescriptorSet> descriptorSet;
};

[[nodiscard]] VulkanCompositionDescriptorSetResult CreateVulkanCompositionDescriptorSet(
    const VulkanDevice& device, VkDescriptorSetLayout layout,
    const VulkanCompositionDescriptorImages& images) noexcept;

struct VulkanCompositionPipelineResult
{
  std::unique_ptr<VulkanGraphicsPipeline> pipeline;
  VkDescriptorSetLayout descriptorLayout{};
};

[[nodiscard]] VulkanCompositionPipelineResult CreateVulkanCompositionPipeline(
    const VulkanDevice& device, const VulkanGraphicsPipelineNativeApi& api = {});
} // namespace KODI::RENDERING::VULKAN
