#pragma once

#include "VulkanCompositionPrimitive.h"
#include "VulkanGraphicsPipeline.h"
#include "VulkanDescriptorNativeApi.h"

#include <cstddef>
#include <cstdint>
#include <array>
#include <memory>

namespace KODI::RENDERING::VULKAN
{
enum class VulkanFusedOutputEncoding : uint8_t
{
  SDR_BT1886,
  PQ_ST2084,
  SDR_LINEAR,
  //! The logical PQ signal stored as absolute FP16 linear BT.2020 (1.0 = 10000 cd/m2).
  HDR_LINEAR,
};

[[nodiscard]] constexpr bool IsVulkanFusedHdrOutputEncoding(VulkanFusedOutputEncoding encoding) noexcept
{
  return encoding == VulkanFusedOutputEncoding::PQ_ST2084 ||
         encoding == VulkanFusedOutputEncoding::HDR_LINEAR;
}

//! One mode/encoding specialization of the common linear-compose and output-encode shader.
struct VulkanFusedOutputPipelineResult
{
  std::unique_ptr<VulkanGraphicsPipeline> pipeline;
  VkDescriptorSetLayout descriptorLayout{};
  VulkanCompositionMode compositionMode{VulkanCompositionMode::VIDEO_GUI};
  VulkanFusedOutputEncoding encoding{VulkanFusedOutputEncoding::SDR_BT1886};
};

using VulkanFusedOutputPipelineSet = std::array<VulkanFusedOutputPipelineResult, 3>;

struct VulkanFusedOutputPushConstants
{
  float videoRect[4]{};
  float sourceRect[4]{};
  float guiToWorking[9]{};
  // Bit 0: HDR linear BT.2020; bit 1: classic skin colours.
  uint32_t hdrMode{};
  float guiWhiteScale{1.0F};
  uint32_t rotationDegrees{};
  uint32_t limitedRange{};
  uint32_t outputWidth{};
  float bt1886A{};
  float bt1886B{};
  float nitsPerWorkingUnit{};
  float maximumNits{};
  float m1{};
  float m2{};
  float c1{};
  float c2{};
  float c3{};
  uint32_t outputHeight{};
};

static_assert(offsetof(VulkanFusedOutputPushConstants, videoRect) == 0);
static_assert(offsetof(VulkanFusedOutputPushConstants, sourceRect) == 16);
static_assert(offsetof(VulkanFusedOutputPushConstants, guiToWorking) == 32);
static_assert(offsetof(VulkanFusedOutputPushConstants, hdrMode) == 68);
static_assert(offsetof(VulkanFusedOutputPushConstants, guiWhiteScale) == 72);
static_assert(offsetof(VulkanFusedOutputPushConstants, rotationDegrees) == 76);
static_assert(offsetof(VulkanFusedOutputPushConstants, limitedRange) == 80);
static_assert(offsetof(VulkanFusedOutputPushConstants, outputWidth) == 84);
static_assert(offsetof(VulkanFusedOutputPushConstants, bt1886A) == 88);
static_assert(offsetof(VulkanFusedOutputPushConstants, c3) == 120);
static_assert(offsetof(VulkanFusedOutputPushConstants, outputHeight) == 124);
static_assert(sizeof(VulkanFusedOutputPushConstants) == 128);
static_assert(sizeof(VulkanFusedOutputPushConstants) <= 128);

[[nodiscard]] VulkanFusedOutputPipelineResult CreateVulkanFusedOutputPipeline(
    const VulkanDevice& device,
    VkFormat outputFormat,
    VulkanCompositionMode compositionMode,
    VulkanFusedOutputEncoding encoding,
    const VulkanGraphicsPipelineNativeApi& pipelineApi = {},
    const VulkanDescriptorNativeApi& descriptorApi = {});
[[nodiscard]] bool CreateVulkanFusedOutputPipelineSet(
    const VulkanDevice& device,
    VkFormat outputFormat,
    VulkanFusedOutputEncoding encoding,
    VulkanFusedOutputPipelineSet& pipelines,
    const VulkanGraphicsPipelineNativeApi& pipelineApi = {},
    const VulkanDescriptorNativeApi& descriptorApi = {});
void DestroyVulkanFusedOutputPipelineSet(const VulkanDevice& device,
                                         VulkanFusedOutputPipelineSet& pipelines,
                                         const VulkanDescriptorNativeApi& descriptorApi) noexcept;
} // namespace KODI::RENDERING::VULKAN
