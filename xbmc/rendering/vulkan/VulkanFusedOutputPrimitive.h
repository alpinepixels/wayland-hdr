#pragma once

#include "VulkanCompositionPrimitive.h"
#include "VulkanFusedOutputPipeline.h"
#include "VulkanOutputTargetPool.h"
#include "VulkanOutputTransformContract.h"

namespace KODI::RENDERING::VULKAN
{
//! Call-scoped rendering attachment. Storage ownership and layout transitions belong
//! to the caller; this is not an output publication or a native presentation permit.
struct VulkanFusedOutputAttachment
{
  VkImageView imageView{};
  VkFormat format{VK_FORMAT_UNDEFINED};
  VkExtent2D extent{};
  GraphicsExecutionContextIdentity executionContext;

  [[nodiscard]] bool IsValid() const noexcept
  {
    return imageView != VK_NULL_HANDLE && IsVulkanOutputTargetFormat(format) &&
           extent.width != 0 && extent.height != 0 && executionContext.IsValid();
  }

  [[nodiscard]] static VulkanFusedOutputAttachment FromPool(
      const VulkanOutputTargetView& view) noexcept
  {
    if (!view.IsValid())
      return {};
    return {view.imageView, view.format, view.extent, view.handle.executionContext};
  }
};

struct VulkanFusedOutputRecordRequest
{
  VulkanCompletedVideoTargetView video;
  VulkanCompositionGuiInput gui;
  VulkanFusedOutputAttachment output;
  VulkanCompositionDescriptorBinding descriptors;
  VulkanCompositionVideoPlacement videoPlacement;
  VulkanCompositionWorkingMode workingMode{VulkanCompositionWorkingMode::SDR_LINEAR_BT709};
  VulkanCompositionMode compositionMode{VulkanCompositionMode::VIDEO_GUI};
  std::optional<float> guiReferenceWhiteNits;
  VulkanOutputTransformContract transform;
};

enum class VulkanFusedOutputRecordStatus
{
  SUCCESS,
  INVALID_REQUEST,
  INVALID_EXECUTION_DOMAIN,
  INVALID_PIPELINE,
  INVALID_DESCRIPTOR_BINDING,
  INVALID_VIDEO_CONTRACT,
  INVALID_GUI_CONTRACT,
  INVALID_OUTPUT_CONTRACT,
  INVALID_GEOMETRY,
  INCOMPATIBLE_COLOR_DOMAIN,
  UNSUPPORTED_WORKING_MODE,
  UNSUPPORTED_OUTPUT_ENCODING,
};

struct VulkanFusedOutputNativeApi
{
  PFN_vkCmdBeginRendering beginRendering{vkCmdBeginRendering};
  PFN_vkCmdEndRendering endRendering{vkCmdEndRendering};
  PFN_vkCmdBindPipeline bindPipeline{vkCmdBindPipeline};
  PFN_vkCmdSetViewport setViewport{vkCmdSetViewport};
  PFN_vkCmdSetScissor setScissor{vkCmdSetScissor};
  PFN_vkCmdBindDescriptorSets bindDescriptorSets{vkCmdBindDescriptorSets};
  PFN_vkCmdPushConstants pushConstants{vkCmdPushConstants};
  PFN_vkCmdDraw draw{vkCmdDraw};
};

[[nodiscard]] VulkanFusedOutputRecordStatus RecordVulkanFusedOutput(
    VkCommandBuffer commandBuffer,
    const VulkanFusedOutputPipelineResult& pipeline,
    VulkanFusedOutputEncoding encoding,
    const VulkanFusedOutputRecordRequest& request,
    const VulkanFusedOutputNativeApi& api = {}) noexcept;
} // namespace KODI::RENDERING::VULKAN
