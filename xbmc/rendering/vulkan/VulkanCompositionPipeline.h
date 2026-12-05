#pragma once

#include "VulkanCompositionPrimitive.h"
#include "VulkanDescriptorNativeApi.h"
#include "VulkanDescriptorSetRecycler.h"
#include "VulkanDeferredRetirement.h"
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

//! Combined image samplers consumed by one composition descriptor set of the given mode.
[[nodiscard]] constexpr uint32_t VulkanCompositionDescriptorSamplersPerSet(
    VulkanCompositionMode mode) noexcept
{
  return mode == VulkanCompositionMode::VIDEO_GUI ? 2U : 1U;
}

class VulkanCompositionDescriptorSet final : public VulkanDeferredRetirementItem
{
public:
  ~VulkanCompositionDescriptorSet() override;
  void AbandonForDeviceTeardown() noexcept override { m_lease.AbandonForDeviceTeardown(); }
  VulkanCompositionDescriptorSet(const VulkanCompositionDescriptorSet&) = delete;
  VulkanCompositionDescriptorSet& operator=(const VulkanCompositionDescriptorSet&) = delete;

  [[nodiscard]] VkDescriptorSet Set() const noexcept { return m_lease.Set(); }
  [[nodiscard]] VkDescriptorSetLayout Layout() const noexcept { return m_layout; }
  [[nodiscard]] VkSampler VideoSampler() const noexcept { return m_videoSampler; }
  [[nodiscard]] VkSampler GuiSampler() const noexcept { return m_guiSampler; }
  [[nodiscard]] VulkanCompositionDescriptorBinding Binding() const noexcept;

private:
  friend VulkanCompositionDescriptorSetResult CreateVulkanCompositionDescriptorSet(
      const VulkanDevice& device, VulkanDescriptorSetRecycler& recycler,
      const VulkanCompositionDescriptorImages& images,
      const VulkanDescriptorNativeApi& descriptorApi) noexcept;
  VulkanCompositionDescriptorSet(VkDescriptorSetLayout layout,
                                 VulkanDescriptorSetLease lease,
                                 VkSampler videoSampler,
                                 VkSampler guiSampler,
                                 GraphicsExecutionContextIdentity identity,
                                 VulkanCompositionDescriptorImages images) noexcept;

  VkDescriptorSetLayout m_layout{};
  //! In-flight ownership of the set. Destroying this object is the retirement point; the
  //! recycler reuses the set only after the completion authority proves it idle.
  VulkanDescriptorSetLease m_lease;
  VkSampler m_videoSampler{};
  VkSampler m_guiSampler{};
  GraphicsExecutionContextIdentity m_identity;
  VulkanCompositionDescriptorImages m_images;
};

struct VulkanCompositionDescriptorSetResult
{
  std::unique_ptr<VulkanCompositionDescriptorSet> descriptorSet;
};

[[nodiscard]] VulkanCompositionDescriptorSetResult CreateVulkanCompositionDescriptorSet(
    const VulkanDevice& device, VkDescriptorSetLayout layout,
    const VulkanCompositionDescriptorImages& images,
    const VulkanDescriptorNativeApi& descriptorApi = {}) noexcept;

//! Allocates from an owner-scoped recycler; samplers are the recycler's cached samplers.
[[nodiscard]] VulkanCompositionDescriptorSetResult CreateVulkanCompositionDescriptorSet(
    const VulkanDevice& device, VulkanDescriptorSetRecycler& recycler,
    const VulkanCompositionDescriptorImages& images,
    const VulkanDescriptorNativeApi& descriptorApi) noexcept;

//! Creates the mode-specific descriptor contract independently of a graphics pipeline.
[[nodiscard]] VkDescriptorSetLayout CreateVulkanCompositionDescriptorLayout(
    const VulkanDevice& device, VulkanCompositionMode mode,
    const VulkanDescriptorNativeApi& descriptorApi = {});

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
