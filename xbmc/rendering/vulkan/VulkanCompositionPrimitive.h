#pragma once

#include "VulkanCompletedVideoTarget.h"
#include "VulkanCompositionTargetPool.h"
#include "VulkanGraphicsPipeline.h"
#include "VulkanGuiTargetPool.h"
#include "VulkanGuiWorkingTargetContract.h"

#include <array>
#include <cstddef>
#include <cstdint>

namespace KODI::RENDERING::VULKAN
{
enum class VulkanCompositionMode
{
  GUI_ONLY,
  VIDEO_GUI,
};

struct VulkanCompositionDescriptorBinding
{
  VkDescriptorSet descriptorSet{};
  VkImageView videoImageView{};
  VkImageView guiImageView{};
  VkImageLayout videoLayout{VK_IMAGE_LAYOUT_UNDEFINED};
  VkImageLayout guiLayout{VK_IMAGE_LAYOUT_UNDEFINED};
  GraphicsExecutionContextIdentity executionContext;
  VulkanCompositionMode mode{VulkanCompositionMode::VIDEO_GUI};

  [[nodiscard]] bool IsValid(VulkanCompositionMode expected = VulkanCompositionMode::VIDEO_GUI) const noexcept
  {
    return descriptorSet != VK_NULL_HANDLE && guiImageView != VK_NULL_HANDLE &&
           executionContext.IsValid() && mode == expected &&
           (expected == VulkanCompositionMode::GUI_ONLY || videoImageView != VK_NULL_HANDLE);
  }
};

struct VulkanCompositionVideoPlacement
{
  int32_t x{};
  int32_t y{};
  uint32_t width{};
  uint32_t height{};
};

struct VulkanCompositionGuiInput
{
  VkImage image{};
  VkImageView imageView{};
  VkFormat format{VK_FORMAT_UNDEFINED};
  VkExtent2D extent{};
  VkImageLayout layout{VK_IMAGE_LAYOUT_UNDEFINED};
  VkImageUsageFlags usage{};
  uint64_t targetGeneration{};
  uint64_t imageGeneration{};
  KODI::VIDEO::GuiCompositionColorDomain color;
  bool referenceWhiteIsSdr{false};
  bool premultipliedAlpha{false};
  GraphicsExecutionContextIdentity executionContext;
  KODI::VIDEO::LinearSignalEnvelope signalEnvelope;

  [[nodiscard]] bool IsValid() const noexcept
  {
    return image != VK_NULL_HANDLE && imageView != VK_NULL_HANDLE &&
           format == VulkanGuiWorkingTargetContract::FORMAT && extent.width != 0 &&
           extent.height != 0 && (usage & VK_IMAGE_USAGE_SAMPLED_BIT) != 0 &&
           targetGeneration != 0 && imageGeneration != 0 && executionContext.IsValid() &&
           color.model == KODI::VIDEO::GuiColorModel::RGB &&
           color.primaries == KODI::VIDEO::GuiColorPrimaries::BT709 &&
           color.transfer == KODI::VIDEO::GuiColorTransfer::LINEAR &&
           color.qualification == KODI::VIDEO::GuiColorDomainQualification::QUALIFIED &&
           referenceWhiteIsSdr && premultipliedAlpha;
  }
};

struct VulkanCompositionRequest
{
  VulkanCompletedVideoTargetView video;
  VulkanCompositionGuiInput gui;
  VulkanCompositionTargetView output;
  VulkanCompositionDescriptorBinding descriptors;
  VulkanCompositionVideoPlacement videoPlacement;
  VulkanCompositionWorkingMode mode{VulkanCompositionWorkingMode::SDR_LINEAR_BT709};
  VulkanCompositionMode compositionMode{VulkanCompositionMode::VIDEO_GUI};
  std::optional<float> guiReferenceWhiteNits;
};

struct VulkanCompositionPushConstants
{
  float videoRect[4]{};
  float videoExtent[2]{};
  float outputExtent[2]{};
  float guiToWorking[9]{};
  uint32_t hdrMode{};
  float guiWhiteScale{1.0F};
  uint32_t padding[2]{};
};

static_assert(offsetof(VulkanCompositionPushConstants, videoRect) == 0);
static_assert(offsetof(VulkanCompositionPushConstants, videoExtent) == 16);
static_assert(offsetof(VulkanCompositionPushConstants, outputExtent) == 24);
static_assert(offsetof(VulkanCompositionPushConstants, guiToWorking) == 32);
static_assert(offsetof(VulkanCompositionPushConstants, hdrMode) == 68);
static_assert(offsetof(VulkanCompositionPushConstants, guiWhiteScale) == 72);
static_assert(offsetof(VulkanCompositionPushConstants, padding) == 76);
static_assert(sizeof(VulkanCompositionPushConstants) == 84);

enum class VulkanCompositionRecordStatus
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
};

struct VulkanCompositionNativeApi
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

[[nodiscard]] VulkanCompositionRecordStatus RecordVulkanComposition(
    VkCommandBuffer commandBuffer,
    const VulkanGraphicsPipeline& pipeline,
    const VulkanCompositionRequest& request,
    const VulkanCompositionNativeApi& api = {}) noexcept;
} // namespace KODI::RENDERING::VULKAN
