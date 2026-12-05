#pragma once

#include "VulkanCompletedPqOutput.h"
#include "VulkanCommandPool.h"
#include "VulkanPqOutputPipeline.h"
#include "VulkanPqOutputSourceBinding.h"

#include <optional>

namespace KODI::RENDERING::VULKAN
{
struct VulkanPqOutputRequest
{
  VulkanCompositionTargetLease sourceLease;
  VulkanCompositionTargetView sourceView;
  KODI::VIDEO::LinearSignalEnvelope sourceEnvelope;
  VulkanOutputTransformContract transform;
  uint64_t outputTransformGeneration{};
  VulkanPqOutputSourceBinding sourceBinding;
  std::optional<::VideoPictureIdentity> videoSourceIdentity;
  std::optional<KODI::VIDEO::VideoPresentationWorkTicket> workTicket{};
  VulkanCompositionTargetReadLease pendingSourceRead;
  std::optional<VulkanGuiCurrentContentIdentity> guiContentIdentity;
  std::optional<KODI::VIDEO::VideoFieldOutputOperationIdentity> fieldOutputOperation;
  // Value-only execution evidence from the exact composition input. This is not
  // proof of physical presentation or of native Dolby Vision output signalling.
  std::optional<VulkanCompletedVideoTargetPublicationKey> videoPublicationKey{};
  std::optional<bool> qualifiedRpuRenderInputAttached{};
  //! Exact runtime output realization used to admit this encoding operation.
  uint64_t realizationGeneration{};

  [[nodiscard]] bool HasConsistentVideoEvidence() const noexcept
  {
    return (!qualifiedRpuRenderInputAttached || (videoSourceIdentity && workTicket)) &&
           (!videoPublicationKey ||
            (videoPublicationKey->IsValid() && videoSourceIdentity && workTicket &&
             videoPublicationKey->source == *videoSourceIdentity &&
             videoPublicationKey->workTicket == workTicket &&
             videoPublicationKey->fieldOutputOperation == fieldOutputOperation &&
             videoPublicationKey->executionContext == sourceView.identity.executionContext));
  }
};

struct VulkanPqOutputNativeApi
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

} // namespace KODI::RENDERING::VULKAN
