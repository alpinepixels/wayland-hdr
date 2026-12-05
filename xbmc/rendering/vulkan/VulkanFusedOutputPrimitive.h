#pragma once

#include "VulkanCompositionPrimitive.h"
#include "VulkanFusedOutputPipeline.h"
#include "VulkanOutputTargetPool.h"
#include "VulkanOutputTransformContract.h"

namespace KODI::RENDERING::VULKAN
{
struct VulkanFusedOutputRecordRequest
{
  VulkanCompletedVideoTargetView video;
  VulkanCompositionGuiInput gui;
  VulkanOutputTargetView output;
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
