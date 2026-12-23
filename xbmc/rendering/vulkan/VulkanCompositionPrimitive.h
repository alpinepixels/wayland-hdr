#pragma once

#include "VulkanCompletedVideoTarget.h"
#include "VulkanCompositionTargetPool.h"
#include "VulkanGraphicsPipeline.h"
#include "VulkanGuiTargetPool.h"
#include "VulkanGuiWorkingTargetContract.h"
#include "cores/VideoPlayer/VideoPresentationGeometry.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace KODI::RENDERING::VULKAN
{
enum class VulkanCompositionMode
{
  GUI_ONLY,
  VIDEO_GUI,
  //! Diagnostic video-only linear conversion. It samples the exact producer T into the normal
  //! composition target but has no GUI descriptor, lease, content generation or readiness input.
  VIDEO_ONLY,
};

[[nodiscard]] constexpr bool IsVideoCompositionMode(VulkanCompositionMode mode) noexcept
{
  return mode == VulkanCompositionMode::VIDEO_GUI || mode == VulkanCompositionMode::VIDEO_ONLY;
}

[[nodiscard]] constexpr bool HasGuiCompositionInput(VulkanCompositionMode mode) noexcept
{
  return mode == VulkanCompositionMode::GUI_ONLY || mode == VulkanCompositionMode::VIDEO_GUI;
}

struct VulkanCompositionVideoPlacement
{
  struct Rect
  {
    float x{};
    float y{};
    float width{};
    float height{};

    friend bool operator==(const Rect&, const Rect&) = default;
  };

  enum class SamplingPolicy : uint32_t
  {
    LINEAR_CLAMP,
  };

  VulkanCompositionVideoPlacement() = default;
  VulkanCompositionVideoPlacement(float x, float y, float width, float height) noexcept
    : source{0.0F, 0.0F, width, height},
      destination{x, y, width, height}
  {
  }

  Rect source;
  Rect destination;
  uint32_t orientationDegrees{};
  SamplingPolicy sampling{SamplingPolicy::LINEAR_CLAMP};
  std::optional<KODI::VIDEO::ResolvedPresentationGeometry> canonicalGeometry;

  [[nodiscard]] bool IsStructurallyValid() const noexcept;
  [[nodiscard]] bool IsValidFor(VkExtent2D sourceExtent, VkExtent2D outputExtent) const noexcept;

  friend bool operator==(const VulkanCompositionVideoPlacement&,
                         const VulkanCompositionVideoPlacement&) = default;
};

[[nodiscard]] std::optional<VulkanCompositionVideoPlacement> MakeVulkanCompositionVideoPlacement(
    const KODI::VIDEO::ResolvedPresentationGeometry& geometry,
    VkExtent2D outputExtent) noexcept;

struct VulkanCompositionDescriptorBinding
{
  VkDescriptorSet descriptorSet{};
  VkImageView videoImageView{};
  VkImageView guiImageView{};
  VkImageLayout videoLayout{VK_IMAGE_LAYOUT_UNDEFINED};
  VkImageLayout guiLayout{VK_IMAGE_LAYOUT_UNDEFINED};
  GraphicsExecutionContextIdentity executionContext;
  VulkanCompositionMode mode{VulkanCompositionMode::VIDEO_GUI};
  VulkanCompositionVideoPlacement::SamplingPolicy videoSampling{
      VulkanCompositionVideoPlacement::SamplingPolicy::LINEAR_CLAMP};

  [[nodiscard]] bool IsValid(VulkanCompositionMode expected = VulkanCompositionMode::VIDEO_GUI) const noexcept
  {
    return descriptorSet != VK_NULL_HANDLE && executionContext.IsValid() && mode == expected &&
           (expected == VulkanCompositionMode::GUI_ONLY
                ? guiImageView != VK_NULL_HANDLE
            : expected == VulkanCompositionMode::VIDEO_ONLY
                ? videoImageView != VK_NULL_HANDLE &&
                      videoSampling == VulkanCompositionVideoPlacement::SamplingPolicy::LINEAR_CLAMP
                : videoImageView != VK_NULL_HANDLE && guiImageView != VK_NULL_HANDLE &&
                      videoSampling == VulkanCompositionVideoPlacement::SamplingPolicy::LINEAR_CLAMP);
  }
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
  // The final output contract, not the FP16 intermediate format, authorizes the
  // classic skin colours transform. Default false preserves every caller.
  bool linearFp16Output{false};
};

struct VulkanCompositionPushConstants
{
  float videoRect[4]{};
  float sourceRect[4]{};
  float videoExtent[2]{};
  float outputExtent[2]{};
  float guiToWorking[9]{};
  // Bit 0: HDR linear BT.2020; bit 1: classic skin colours.
  uint32_t hdrMode{};
  float guiWhiteScale{1.0F};
  uint32_t padding[2]{};
  float bt1886A{};
  float bt1886B{};
};

static_assert(offsetof(VulkanCompositionPushConstants, videoRect) == 0);
static_assert(offsetof(VulkanCompositionPushConstants, sourceRect) == 16);
static_assert(offsetof(VulkanCompositionPushConstants, videoExtent) == 32);
static_assert(offsetof(VulkanCompositionPushConstants, outputExtent) == 40);
static_assert(offsetof(VulkanCompositionPushConstants, guiToWorking) == 48);
static_assert(offsetof(VulkanCompositionPushConstants, hdrMode) == 84);
static_assert(offsetof(VulkanCompositionPushConstants, guiWhiteScale) == 88);
static_assert(offsetof(VulkanCompositionPushConstants, padding) == 92);
static_assert(offsetof(VulkanCompositionPushConstants, bt1886A) == 100);
static_assert(offsetof(VulkanCompositionPushConstants, bt1886B) == 104);
static_assert(sizeof(VulkanCompositionPushConstants) == 108);
static_assert(sizeof(VulkanCompositionPushConstants) <= 128);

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
