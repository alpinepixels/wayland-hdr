#pragma once

#include "VulkanCompletedSdrOutput.h"
#include "VulkanOutputNumericalPolicy.h"
#include "VulkanOutputTransformContract.h"
#include "VulkanSdrOutputPipeline.h"

#include <optional>

namespace KODI::RENDERING::VULKAN
{
enum class VulkanSdrOutputExecutorStatus
{
  SUCCESS,
  PENDING,
  COMPLETE,
  CONTAINED,
  INVALID_INPUT,
  SOURCE_NOT_READY,
  OUTPUT_NOT_AVAILABLE,
  COMMAND_BEGIN_FAILED,
  COMMAND_END_FAILED,
  SUBMIT_FAILED,
  MARKER_FAILED,
};

struct VulkanSdrOutputRequest
{
  VulkanCompositionTargetLease sourceLease;
  VulkanCompositionTargetView sourceView;
  KODI::VIDEO::LinearSignalEnvelope sourceEnvelope;
  VulkanOutputTransformContract transform;
  uint64_t outputTransformGeneration{};
  uint64_t realizationGeneration{};
  VkDescriptorSet descriptorSet{};
};

struct VulkanSdrOutputNativeApi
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

class VulkanSdrOutputExecutor final
{
public:
  VulkanSdrOutputExecutor(VulkanCompositionTargetPool& sourcePool,
                          VulkanOutputTargetPool& outputPool,
                          VulkanCommandPool& commandPool,
                          VulkanCompletionAuthority& completion,
                          const VulkanGraphicsPipeline& pipeline,
                          GraphicsExecutionContextIdentity executionContext,
                          VulkanSdrOutputNativeApi api = {}) noexcept;
  ~VulkanSdrOutputExecutor();

  VulkanSdrOutputExecutor(const VulkanSdrOutputExecutor&) = delete;
  VulkanSdrOutputExecutor& operator=(const VulkanSdrOutputExecutor&) = delete;

  [[nodiscard]] VulkanSdrOutputExecutorStatus Execute(
      VulkanSdrOutputRequest request) noexcept;
  void SetCommandOrigin(VulkanCommandOrigin origin) noexcept { m_commandOrigin = origin; }
  [[nodiscard]] VulkanSdrOutputExecutorStatus Reconcile() noexcept;
  [[nodiscard]] std::optional<VulkanCompletedSdrOutput> TakeCompleted() noexcept;
  [[nodiscard]] VulkanSdrOutputExecutorStatus State() const noexcept { return m_state; }
  [[nodiscard]] bool HasOutputLease() const noexcept { return m_outputLease.IsValid(); }
  [[nodiscard]] bool HasCompletedResult() const noexcept { return m_completed.has_value(); }
  [[nodiscard]] VulkanOutputTargetHandle OutputLeaseHandle() const noexcept
  {
    return m_outputLease.Handle();
  }
  //! Identifies an output target still owned by this executor for diagnostics,
  //! whether pending under a lease or complete in the retained result.
  [[nodiscard]] VulkanOutputTargetHandle DiagnosticTargetHandle() const noexcept
  {
    if (m_outputLease.IsValid())
      return m_outputLease.Handle();
    return m_completed ? m_completed->view.handle : VulkanOutputTargetHandle{};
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
  VulkanSdrOutputNativeApi m_api;
  VulkanSdrOutputExecutorStatus m_state{VulkanSdrOutputExecutorStatus::COMPLETE};
  VulkanSdrOutputRequest m_request;
  VulkanOutputTargetLease m_outputLease;
  VulkanCommandRecording m_recording;
  VulkanCommandOrigin m_commandOrigin;
  VulkanCompletionToken m_token;
  std::optional<VulkanCompletedSdrOutput> m_completed;
};
} // namespace KODI::RENDERING::VULKAN
