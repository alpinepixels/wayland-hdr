#pragma once

#include "VulkanCompositionTargetPool.h"
#include "cores/VideoPlayer/VideoOutputSemanticTypes.h"

namespace KODI::RENDERING::VULKAN
{
//! Candidate-owned internal PQ signal and representation facts. Presentation and Wayland
//! activation are deliberately not represented by this contract.
struct VulkanRuntimePqOutputContract
{
  KODI::VIDEO::OutputRealizationIntent intent;
  KODI::VIDEO::OutputOwnerInstanceIdentity candidate;
  VulkanCompositionTargetPreparation input;
  VkFormat outputFormat{VK_FORMAT_UNDEFINED};
  KODI::VIDEO::OutputColorRange range{KODI::VIDEO::OutputColorRange::FULL};
  uint8_t channelDepth{};
  float workingUnitNits{KODI::VIDEO::HdrLinearWorkingScale::NITS_PER_UNIT};
  uint64_t outputPoolGeneration{};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return intent.IsValid() && intent.transfer == KODI::VIDEO::OutputColorTransfer::PQ &&
           intent.outputPrimaries == KODI::VIDEO::OutputColorPrimaries::BT2020 &&
           candidate.IsValid() && input.IsValid() &&
           input.mode == VulkanCompositionWorkingMode::HDR_LINEAR_BT2020 &&
           input.format == VulkanGuiWorkingTargetContract::FORMAT &&
           input.executionContext.physicalDevice.IsValid() &&
           outputFormat == VK_FORMAT_A2B10G10R10_UNORM_PACK32 &&
           range == KODI::VIDEO::OutputColorRange::FULL && channelDepth == 10 &&
           workingUnitNits == KODI::VIDEO::HdrLinearWorkingScale::NITS_PER_UNIT &&
           outputPoolGeneration != 0;
  }
};

} // namespace KODI::RENDERING::VULKAN
