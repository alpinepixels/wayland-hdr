#pragma once

#include "VulkanOutputTransformContract.h"
#include "VulkanRuntimeCompositionGraph.h"
#include "cores/VideoPlayer/VideoOutputSemanticTypes.h"

namespace KODI::RENDERING::VULKAN
{
//! Candidate-owned internal PQ signal and representation facts. Presentation and Wayland
//! activation are deliberately not represented by this contract.
struct VulkanRuntimePqOutputContract
{
  KODI::VIDEO::OutputRealizationIntent intent;
  KODI::VIDEO::OutputOwnerInstanceIdentity candidate;
  VulkanLogicalCompositionPreparation input;
  VkFormat outputFormat{VK_FORMAT_UNDEFINED};
  KODI::VIDEO::OutputColorRange range{KODI::VIDEO::OutputColorRange::FULL};
  uint8_t channelDepth{};
  float workingUnitNits{KODI::VIDEO::HdrLinearWorkingScale::NITS_PER_UNIT};
  uint64_t outputPoolGeneration{};
  //! Physical storage of this logical PQ output. Format and depth must agree with it.
  VulkanHdrPixelTransfer hdrPixelTransfer{VulkanHdrPixelTransfer::PQ};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return intent.IsValid() && intent.transfer == KODI::VIDEO::OutputColorTransfer::PQ &&
           intent.outputPrimaries == KODI::VIDEO::OutputColorPrimaries::BT2020 &&
           candidate.IsValid() && input.IsValid() &&
           input.workingDomain.mode == VulkanCompositionWorkingMode::HDR_LINEAR_BT2020 &&
           input.executionContext.physicalDevice.IsValid() &&
           outputFormat == VulkanHdrOutputFormat(hdrPixelTransfer) &&
           range == KODI::VIDEO::OutputColorRange::FULL &&
           channelDepth == VulkanHdrOutputChannelDepth(hdrPixelTransfer) &&
           workingUnitNits == KODI::VIDEO::HdrLinearWorkingScale::NITS_PER_UNIT &&
           outputPoolGeneration != 0;
  }
};

} // namespace KODI::RENDERING::VULKAN
