#pragma once

#include "VulkanGuiOffscreenDraw.h"

namespace KODI::RENDERING::VULKAN
{
enum class VulkanGuiDrawRecordStatus
{
  SUCCESS,
  INVALID_REQUEST,
  EMPTY_CLIP,
  GEOMETRY_CREATION_FAILED,
};

VulkanGuiDrawRecordStatus RecordVulkanGuiDraw(
    VkPhysicalDevice physicalDevice,
    VkDevice device,
    VkCommandBuffer commandBuffer,
    VkExtent2D extent,
    const VulkanGuiDrawRequest& request,
    const VulkanGuiTextureBindingLease& lease,
    const VulkanGuiPipelineSet& pipelines,
    const VulkanGuiGeometryNativeApi& geometryApi,
    const VulkanGuiOffscreenDrawNativeApi& api,
    std::unique_ptr<VulkanGuiGeometryBuffer>& geometry) noexcept;
} // namespace KODI::RENDERING::VULKAN
