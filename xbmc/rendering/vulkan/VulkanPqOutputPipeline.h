#pragma once

#include "VulkanDescriptorNativeApi.h"
#include "VulkanGraphicsPipeline.h"

#include <memory>

namespace KODI::RENDERING::VULKAN
{
inline constexpr uint32_t VULKAN_PQ_OUTPUT_SOURCE_BINDING = 0;

struct VulkanPqOutputPushConstants
{
  float outputExtent[2]{};
  uint32_t limitedRange{};
  uint32_t padding{};
  float nitsPerWorkingUnit{};
  float maximumNits{};
  float m1{};
  float m2{};
  float c1{};
  float c2{};
  float c3{};
};
static_assert(sizeof(VulkanPqOutputPushConstants) == 44);

struct VulkanPqOutputPipelineResult
{
  std::unique_ptr<VulkanGraphicsPipeline> pipeline;
  VkDescriptorSetLayout descriptorLayout{};
};

[[nodiscard]] VulkanPqOutputPipelineResult CreateVulkanPqOutputPipeline(
    const VulkanDevice& device,
    VkFormat outputFormat,
    const VulkanGraphicsPipelineNativeApi& api = {},
    const VulkanDescriptorNativeApi& descriptorApi = {});
} // namespace KODI::RENDERING::VULKAN
