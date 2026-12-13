#include "VulkanFusedOutputPipeline.h"

#include "VulkanCompositionPipeline.h"
#include "VulkanOutputTargetPool.h"
#include "VulkanSdrOutputShaderSet.h"
#include "VulkanFusedGuiOnlySdrShaderSet.h"
#include "VulkanFusedVideoOnlySdrShaderSet.h"
#include "VulkanFusedVideoGuiSdrShaderSet.h"
#include "VulkanFusedGuiOnlyPqShaderSet.h"
#include "VulkanFusedVideoOnlyPqShaderSet.h"
#include "VulkanFusedVideoGuiPqShaderSet.h"
#include "VulkanFusedGuiOnlyLinearSdrShaderSet.h"
#include "VulkanFusedVideoOnlyLinearSdrShaderSet.h"
#include "VulkanFusedVideoGuiLinearSdrShaderSet.h"
#include "VulkanFusedGuiOnlyLinearHdrShaderSet.h"
#include "VulkanFusedVideoOnlyLinearHdrShaderSet.h"
#include "VulkanFusedVideoGuiLinearHdrShaderSet.h"

#include <array>
#include <span>

namespace KODI::RENDERING::VULKAN
{
VulkanFusedOutputPipelineResult CreateVulkanFusedOutputPipeline(
    const VulkanDevice& device,
    VkFormat outputFormat,
    VulkanCompositionMode compositionMode,
    VulkanFusedOutputEncoding encoding,
    const VulkanGraphicsPipelineNativeApi& pipelineApi,
    const VulkanDescriptorNativeApi& descriptorApi)
{
  VulkanFusedOutputPipelineResult result;
  const bool validFormat =
      encoding == VulkanFusedOutputEncoding::SDR_BT1886
          ? IsVulkanSdrOutputTargetFormat(outputFormat)
          : encoding == VulkanFusedOutputEncoding::SDR_LINEAR ||
                    encoding == VulkanFusedOutputEncoding::HDR_LINEAR
                ? outputFormat == VK_FORMAT_R16G16B16A16_SFLOAT
                : encoding == VulkanFusedOutputEncoding::PQ_ST2084 &&
                      (outputFormat == VK_FORMAT_A2B10G10R10_UNORM_PACK32 ||
                       outputFormat == VK_FORMAT_A2R10G10B10_UNORM_PACK32);
  if (device.Get() == VK_NULL_HANDLE || !validFormat ||
      (compositionMode != VulkanCompositionMode::GUI_ONLY &&
       compositionMode != VulkanCompositionMode::VIDEO_ONLY &&
       compositionMode != VulkanCompositionMode::VIDEO_GUI))
    return result;

  result.descriptorLayout =
      CreateVulkanCompositionDescriptorLayout(device, compositionMode, descriptorApi);
  if (result.descriptorLayout == VK_NULL_HANDLE)
    return {};

  std::span<const uint32_t> fragment;
  if (encoding == VulkanFusedOutputEncoding::SDR_BT1886)
  {
    switch (compositionMode)
    {
      case VulkanCompositionMode::GUI_ONLY:
        fragment = VulkanFusedGuiOnlySdrShaderSet::Fragment();
        break;
      case VulkanCompositionMode::VIDEO_ONLY:
        fragment = VulkanFusedVideoOnlySdrShaderSet::Fragment();
        break;
      case VulkanCompositionMode::VIDEO_GUI:
        fragment = VulkanFusedVideoGuiSdrShaderSet::Fragment();
        break;
    }
  }
  else if (encoding == VulkanFusedOutputEncoding::SDR_LINEAR)
  {
    switch (compositionMode)
    {
      case VulkanCompositionMode::GUI_ONLY:
        fragment = VulkanFusedGuiOnlyLinearSdrShaderSet::Fragment();
        break;
      case VulkanCompositionMode::VIDEO_ONLY:
        fragment = VulkanFusedVideoOnlyLinearSdrShaderSet::Fragment();
        break;
      case VulkanCompositionMode::VIDEO_GUI:
        fragment = VulkanFusedVideoGuiLinearSdrShaderSet::Fragment();
        break;
    }
  }
  else if (encoding == VulkanFusedOutputEncoding::HDR_LINEAR)
  {
    switch (compositionMode)
    {
      case VulkanCompositionMode::GUI_ONLY:
        fragment = VulkanFusedGuiOnlyLinearHdrShaderSet::Fragment();
        break;
      case VulkanCompositionMode::VIDEO_ONLY:
        fragment = VulkanFusedVideoOnlyLinearHdrShaderSet::Fragment();
        break;
      case VulkanCompositionMode::VIDEO_GUI:
        fragment = VulkanFusedVideoGuiLinearHdrShaderSet::Fragment();
        break;
    }
  }
  else
  {
    switch (compositionMode)
    {
      case VulkanCompositionMode::GUI_ONLY:
        fragment = VulkanFusedGuiOnlyPqShaderSet::Fragment();
        break;
      case VulkanCompositionMode::VIDEO_ONLY:
        fragment = VulkanFusedVideoOnlyPqShaderSet::Fragment();
        break;
      case VulkanCompositionMode::VIDEO_GUI:
        fragment = VulkanFusedVideoGuiPqShaderSet::Fragment();
        break;
    }
  }
  if (fragment.empty())
  {
    descriptorApi.destroyDescriptorSetLayout(device.Get(), result.descriptorLayout, nullptr);
    return {};
  }

  const VkPushConstantRange push{VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                                 sizeof(VulkanFusedOutputPushConstants)};
  const VkDescriptorSetLayout layout = result.descriptorLayout;
  const VulkanGraphicsPipelineRequest request{
      device.ExecutionContext(), outputFormat, VulkanSdrOutputShaderSet::Vertex(), fragment, {}, {},
      std::span(&layout, 1), std::span(&push, 1), {}, false};
  auto pipeline = CreateVulkanGraphicsPipeline(device, request, pipelineApi);
  if (!pipeline.pipeline)
  {
    descriptorApi.destroyDescriptorSetLayout(device.Get(), result.descriptorLayout, nullptr);
    return {};
  }
  result.pipeline = std::move(pipeline.pipeline);
  result.compositionMode = compositionMode;
  result.encoding = encoding;
  return result;
}

bool CreateVulkanFusedOutputPipelineSet(
    const VulkanDevice& device,
    VkFormat outputFormat,
    VulkanFusedOutputEncoding encoding,
    VulkanFusedOutputPipelineSet& pipelines,
    const VulkanGraphicsPipelineNativeApi& pipelineApi,
    const VulkanDescriptorNativeApi& descriptorApi)
{
  // VulkanCompositionMode is also the executor's pipeline-array index. Keep this list in
  // enum order so a VIDEO_GUI request cannot accidentally select the VIDEO_ONLY pipeline.
  constexpr std::array modes{VulkanCompositionMode::GUI_ONLY,
                             VulkanCompositionMode::VIDEO_GUI,
                             VulkanCompositionMode::VIDEO_ONLY};
  for (std::size_t i = 0; i < modes.size(); ++i)
  {
    pipelines[i] = CreateVulkanFusedOutputPipeline(device, outputFormat, modes[i], encoding,
                                                    pipelineApi, descriptorApi);
    if (!pipelines[i].pipeline)
    {
      DestroyVulkanFusedOutputPipelineSet(device, pipelines, descriptorApi);
      return false;
    }
  }
  return true;
}

void DestroyVulkanFusedOutputPipelineSet(const VulkanDevice& device,
                                        VulkanFusedOutputPipelineSet& pipelines,
                                        const VulkanDescriptorNativeApi& descriptorApi) noexcept
{
  for (auto& pipeline : pipelines)
  {
    pipeline.pipeline.reset();
    if (pipeline.descriptorLayout != VK_NULL_HANDLE && device.Get() &&
        descriptorApi.destroyDescriptorSetLayout)
      descriptorApi.destroyDescriptorSetLayout(device.Get(), pipeline.descriptorLayout, nullptr);
    pipeline.descriptorLayout = VK_NULL_HANDLE;
  }
}
} // namespace KODI::RENDERING::VULKAN
