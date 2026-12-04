#pragma once

#include "VulkanCompletedPqOutput.h"
#include "VulkanCommandPool.h"
#include "VulkanPqOutputPipeline.h"
#include "VulkanPqOutputSourceBinding.h"

#include <optional>

namespace KODI::RENDERING::VULKAN
{
enum class VulkanPqOutputExecutorStatus
{
  SUCCESS,
  PENDING,
  COMPLETE,
  CONTAINED,
  INVALID_INPUT,
  UNKNOWN_INPUT_ENVELOPE,
  INPUT_OUT_OF_SIGNAL_DOMAIN,
  OUTPUT_NOT_AVAILABLE,
  COMMAND_BEGIN_FAILED,
  COMMAND_END_FAILED,
  SUBMIT_FAILED,
  MARKER_FAILED,
};

[[nodiscard]] inline const char* VulkanPqOutputExecutorStatusName(
    VulkanPqOutputExecutorStatus status) noexcept
{
  switch (status)
  {
    case VulkanPqOutputExecutorStatus::SUCCESS: return "SUCCESS";
    case VulkanPqOutputExecutorStatus::PENDING: return "PENDING";
    case VulkanPqOutputExecutorStatus::COMPLETE: return "COMPLETE";
    case VulkanPqOutputExecutorStatus::CONTAINED: return "CONTAINED";
    case VulkanPqOutputExecutorStatus::INVALID_INPUT: return "INVALID_INPUT";
    case VulkanPqOutputExecutorStatus::UNKNOWN_INPUT_ENVELOPE: return "UNKNOWN_INPUT_ENVELOPE";
    case VulkanPqOutputExecutorStatus::INPUT_OUT_OF_SIGNAL_DOMAIN:
      return "INPUT_OUT_OF_SIGNAL_DOMAIN";
    case VulkanPqOutputExecutorStatus::OUTPUT_NOT_AVAILABLE: return "OUTPUT_NOT_AVAILABLE";
    case VulkanPqOutputExecutorStatus::COMMAND_BEGIN_FAILED: return "COMMAND_BEGIN_FAILED";
    case VulkanPqOutputExecutorStatus::COMMAND_END_FAILED: return "COMMAND_END_FAILED";
    case VulkanPqOutputExecutorStatus::SUBMIT_FAILED: return "SUBMIT_FAILED";
    case VulkanPqOutputExecutorStatus::MARKER_FAILED: return "MARKER_FAILED";
  }
  return "UNKNOWN_STATUS";
}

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

class VulkanPqOutputExecutor final
{
public:
  VulkanPqOutputExecutor(VulkanCompositionTargetPool& sourcePool,
                         VulkanOutputTargetPool& outputPool,
                         VulkanCommandPool& commandPool,
                         VulkanCompletionAuthority& completion,
                         const VulkanGraphicsPipeline& pipeline,
                         GraphicsExecutionContextIdentity executionContext,
                         KODI::VIDEO::OutputOwnerInstanceIdentity candidate,
                         uint64_t runtimeGeneration,
                         VulkanPqOutputNativeApi api = {}) noexcept;
  ~VulkanPqOutputExecutor();

  VulkanPqOutputExecutor(const VulkanPqOutputExecutor&) = delete;
  VulkanPqOutputExecutor& operator=(const VulkanPqOutputExecutor&) = delete;

  [[nodiscard]] VulkanPqOutputExecutorStatus Execute(VulkanPqOutputRequest request) noexcept;
  void SetCommandOrigin(VulkanCommandOrigin origin) noexcept { m_commandOrigin = origin; }
  [[nodiscard]] VulkanPqOutputExecutorStatus Reconcile() noexcept;
  [[nodiscard]] std::optional<VulkanCompletedPqOutput> TakeCompleted() noexcept;
  [[nodiscard]] VulkanPqOutputExecutorStatus State() const noexcept { return m_state; }
  [[nodiscard]] bool HasOutputLease() const noexcept { return m_outputLease.IsValid(); }
  [[nodiscard]] bool HasCompletedResult() const noexcept { return m_completed.has_value(); }
  [[nodiscard]] bool HasPendingSourceRead() const noexcept
  {
    return m_request.pendingSourceRead.IsValid();
  }
  [[nodiscard]] bool OwnsAcceptedDependentRead(
      const VulkanCompositionTargetIdentity& source,
      const VulkanGpuCompletionDependency& producer) const noexcept
  {
    return m_state == VulkanPqOutputExecutorStatus::PENDING && m_outputLease.IsValid() &&
           m_request.pendingSourceRead.IsValid() && producer.IsValid() &&
           m_request.pendingSourceRead.Identity() == source &&
           m_request.sourceView.identity == source &&
           m_request.pendingSourceRead.Dependency() == producer &&
           m_completionDependency.IsValid() && m_completionDependency.Token() == m_token;
  }
  [[nodiscard]] const std::optional<::VideoPictureIdentity>& CurrentSourceIdentity() const noexcept
  {
    return m_request.videoSourceIdentity;
  }
  [[nodiscard]] const std::optional<KODI::VIDEO::VideoPresentationWorkTicket>&
  CurrentWorkTicket() const noexcept
  {
    return m_request.workTicket;
  }
  [[nodiscard]] VulkanCompositionTargetIdentity CurrentSourceTargetIdentity() const noexcept
  {
    return m_request.sourceView.identity;
  }
  [[nodiscard]] VulkanOutputTargetHandle OutputHandle() const noexcept
  {
    return m_outputLease.Handle();
  }
  [[nodiscard]] const VulkanCompletionToken& CompletionToken() const noexcept { return m_token; }
  [[nodiscard]] uint64_t CommandRecordingInstance() const noexcept
  {
    return m_recording.instance.value;
  }

private:
  void ReleasePreIssue() noexcept;
  void ContainIssued() noexcept;
  VulkanCompositionTargetPool* m_sourcePool{};
  VulkanOutputTargetPool* m_outputPool{};
  VulkanCommandPool* m_commandPool{};
  VulkanCompletionAuthority* m_completion{};
  const VulkanGraphicsPipeline* m_pipeline{};
  GraphicsExecutionContextIdentity m_executionContext;
  KODI::VIDEO::OutputOwnerInstanceIdentity m_candidate;
  uint64_t m_runtimeGeneration{};
  VulkanPqOutputNativeApi m_api;
  VulkanPqOutputExecutorStatus m_state{VulkanPqOutputExecutorStatus::COMPLETE};
  VulkanPqOutputRequest m_request;
  VulkanOutputTargetLease m_outputLease;
  VulkanCommandRecording m_recording;
  VulkanCommandOrigin m_commandOrigin;
  VulkanCompletionToken m_token;
  VulkanGpuCompletionDependency m_completionDependency;
  VulkanPqOutputSignalEnvelope m_outputEnvelope;
  std::optional<VulkanCompletedPqOutput> m_completed;
};
} // namespace KODI::RENDERING::VULKAN
