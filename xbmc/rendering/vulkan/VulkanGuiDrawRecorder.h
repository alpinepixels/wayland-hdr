#pragma once

#include "VulkanGuiOffscreenDraw.h"
#include "VulkanGuiGeometryArena.h"
#include "VulkanGuiTexturePendingDependencyLease.h"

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

VulkanGuiDrawRecordStatus RecordVulkanGuiDraw(
    VkCommandBuffer commandBuffer,
    VkExtent2D extent,
    const VulkanGuiDrawRequest& request,
    const VulkanGuiTextureBindingLease& lease,
    const VulkanGuiPipelineSet& pipelines,
    VulkanGuiGeometryAllocation& geometry,
    const VulkanGuiOffscreenDrawNativeApi& api) noexcept;

//! Records one GUI quad. A request with hasDiffuse must supply the diffuse
//! lease's descriptor set; it is bound at set 1 of the diffuse pipelines.
VulkanGuiDrawRecordStatus RecordVulkanGuiDrawDescriptor(
    VkCommandBuffer commandBuffer, VkExtent2D extent, const VulkanGuiDrawRequest& request,
    VkDescriptorSet descriptorSet, bool validLease, const VulkanGuiPipelineSet& pipelines,
    VulkanGuiGeometryAllocation& geometry, const VulkanGuiOffscreenDrawNativeApi& api,
    VkDescriptorSet diffuseDescriptorSet = VK_NULL_HANDLE) noexcept;

VulkanGuiDrawRecordStatus RecordVulkanGuiDraw(
    VkCommandBuffer commandBuffer,
    VkExtent2D extent,
    const VulkanGuiDrawRequest& request,
    const VulkanGuiTexturePendingDependencyLease& lease,
    const VulkanGuiPipelineSet& pipelines,
    VulkanGuiGeometryAllocation& geometry,
    const VulkanGuiOffscreenDrawNativeApi& api) noexcept;
} // namespace KODI::RENDERING::VULKAN
