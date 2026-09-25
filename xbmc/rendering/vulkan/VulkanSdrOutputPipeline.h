#pragma once

#include "VulkanGraphicsPipeline.h"
#include "VulkanDescriptorNativeApi.h"

#include <cstdint>
#include <memory>

namespace KODI::RENDERING::VULKAN
{
inline constexpr uint32_t VULKAN_SDR_OUTPUT_SOURCE_BINDING = 0;

struct VulkanSdrOutputPushConstants
{
  float outputExtent[2]{};
  uint32_t limitedRange{};
  uint32_t padding{};
  float bt1886A{};
  float bt1886B{};
};
static_assert(sizeof(VulkanSdrOutputPushConstants) == 24);

struct VulkanSdrOutputPipelineResult
{
  std::unique_ptr<VulkanGraphicsPipeline> pipeline;
  VkDescriptorSetLayout descriptorLayout{};
};

[[nodiscard]] VulkanSdrOutputPipelineResult CreateVulkanSdrOutputPipeline(
    const VulkanDevice& device,
    VkFormat outputFormat,
    const VulkanGraphicsPipelineNativeApi& api = {},
    const VulkanDescriptorNativeApi& descriptorApi = {});
} // namespace KODI::RENDERING::VULKAN
