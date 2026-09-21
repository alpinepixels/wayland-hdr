#include "VulkanSdrOutputExecutor.h"

namespace KODI::RENDERING::VULKAN
{
VulkanSdrOutputExecutor::VulkanSdrOutputExecutor(
    VulkanCompositionTargetPool& sourcePool,
    VulkanOutputTargetPool& outputPool,
    VulkanCommandPool& commandPool,
    VulkanCompletionAuthority& completion,
    const VulkanGraphicsPipeline& pipeline,
    GraphicsExecutionContextIdentity executionContext,
    VulkanSdrOutputNativeApi api) noexcept
  : m_sourcePool(&sourcePool),
    m_outputPool(&outputPool),
    m_commandPool(&commandPool),
    m_completion(&completion),
    m_pipeline(&pipeline),
    m_executionContext(executionContext),
    m_api(api)
{
}

VulkanSdrOutputExecutor::~VulkanSdrOutputExecutor()
{
  if (m_state == VulkanSdrOutputExecutorStatus::PENDING)
    ContainIssued();
  else
    ReleasePreIssue();
}

void VulkanSdrOutputExecutor::ReleasePreIssue() noexcept
{
  if (m_outputLease.IsValid())
    static_cast<void>(m_outputLease.ReleaseAcquired());
  if (m_request.sourceLease.IsValid())
    static_cast<void>(m_request.sourceLease.ReleaseCompleted());
  m_outputLease = {};
  m_request.sourceLease = {};
}

void VulkanSdrOutputExecutor::ContainIssued() noexcept
{
  if (m_outputLease.IsValid())
    static_cast<void>(m_outputLease.RetireComplete());
  m_outputLease = {};
  m_request.sourceLease = {};
  m_state = VulkanSdrOutputExecutorStatus::CONTAINED;
}

VulkanSdrOutputExecutorStatus VulkanSdrOutputExecutor::Execute(
    VulkanSdrOutputRequest request) noexcept
{
  if (m_state != VulkanSdrOutputExecutorStatus::COMPLETE || m_outputLease.IsValid() ||
      m_completed || !m_sourcePool || !m_outputPool || !m_commandPool || !m_completion ||
      !m_pipeline || !m_executionContext.IsValid() ||
      request.sourceLease.IsValid() == false || !request.sourceView.IsValid() ||
      request.sourceView.identity.executionContext != m_executionContext ||
      request.sourceView.layout != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL ||
      request.sourceView.extent.width != m_outputPool->Extent().width ||
      request.sourceView.extent.height != m_outputPool->Extent().height ||
      !request.sourceEnvelope.IsKnown() ||
      !request.sourceEnvelope.IsAssociatedWith(request.sourceView.identity.targetGeneration) ||
      !request.transform.IsValid() ||
      request.transform.inputMode != VulkanCompositionWorkingMode::SDR_LINEAR_BT709 ||
      request.transform.surfaceEncoding != KODI::VIDEO::OutputSurfaceEncoding::SDR ||
      request.transform.channelDepth != 8 || request.outputTransformGeneration == 0 ||
      request.realizationGeneration == 0 || request.descriptorSet == VK_NULL_HANDLE ||
      m_sourcePool->ExecutionContext() != m_executionContext ||
      m_outputPool->ExecutionContext() != m_executionContext ||
      m_sourcePool->CompletionAuthority() != m_completion ||
      m_outputPool->CompletionAuthority() != m_completion ||
      m_pipeline->ExecutionContext() != m_executionContext ||
      m_pipeline->ColorFormat() != m_outputPool->Format())
    return VulkanSdrOutputExecutorStatus::INVALID_INPUT;

  m_request = std::move(request);
  const auto outputAcquire = m_outputPool->Acquire(m_outputLease);
  if (outputAcquire != VulkanOutputTargetPoolStatus::ACQUIRED)
  {
    ReleasePreIssue();
    return VulkanSdrOutputExecutorStatus::OUTPUT_NOT_AVAILABLE;
  }

  if (m_commandPool->Begin(m_recording, m_executionContext) != VulkanCommandBeginStatus::SUCCESS)
  {
    ReleasePreIssue();
    return VulkanSdrOutputExecutorStatus::COMMAND_BEGIN_FAILED;
  }

  const auto output = m_outputLease.View();
  if (!m_sourcePool->RecordLayoutBarrier(m_request.sourceLease, m_recording.commandBuffer,
                                         VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                         VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) ||
      !m_outputPool->RecordLayoutBarrier(m_outputLease, m_recording.commandBuffer, output.layout,
                                         VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL))
  {
    ReleasePreIssue();
    return VulkanSdrOutputExecutorStatus::INVALID_INPUT;
  }

  VkRenderingAttachmentInfo attachment{};
  attachment.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
  attachment.imageView = output.imageView;
  attachment.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  attachment.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
  attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
  VkRenderingInfo rendering{};
  rendering.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
  rendering.renderArea.extent = output.extent;
  rendering.layerCount = 1;
  rendering.colorAttachmentCount = 1;
  rendering.pColorAttachments = &attachment;
  m_api.beginRendering(m_recording.commandBuffer, &rendering);
  m_api.bindPipeline(m_recording.commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                     m_pipeline->Pipeline());
  const VkViewport viewport{0.0F, static_cast<float>(output.extent.height),
                            static_cast<float>(output.extent.width),
                            -static_cast<float>(output.extent.height), 0.0F, 1.0F};
  m_api.setViewport(m_recording.commandBuffer, 0, 1, &viewport);
  const VkRect2D scissor{{0, 0}, output.extent};
  m_api.setScissor(m_recording.commandBuffer, 0, 1, &scissor);
  m_api.bindDescriptorSets(m_recording.commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                           m_pipeline->Layout(), 0, 1, &m_request.descriptorSet, 0, nullptr);
  const VulkanSdrOutputPushConstants push{{static_cast<float>(output.extent.width),
                                           static_cast<float>(output.extent.height)},
                                          m_request.transform.range == KODI::VIDEO::OutputColorRange::LIMITED ? 1U : 0U,
                                          0};
  m_api.pushConstants(m_recording.commandBuffer, m_pipeline->Layout(), VK_SHADER_STAGE_FRAGMENT_BIT,
                      0, sizeof(push), &push);
  m_api.draw(m_recording.commandBuffer, 3, 1, 0, 0);
  m_api.endRendering(m_recording.commandBuffer);

  if (!m_sourcePool->RecordLayoutBarrier(m_request.sourceLease, m_recording.commandBuffer,
                                         VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                         VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL) ||
      !m_outputPool->RecordLayoutBarrier(m_outputLease, m_recording.commandBuffer,
                                         VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                         VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) ||
      m_commandPool->End(m_recording, m_executionContext) != VulkanCommandEndStatus::SUCCESS)
  {
    ReleasePreIssue();
    return VulkanSdrOutputExecutorStatus::COMMAND_END_FAILED;
  }

  if (m_commandPool->Submit(m_recording, m_executionContext, *m_completion, m_token) !=
      VulkanCommandSubmitStatus::SUCCESS)
  {
    ContainIssued();
    return VulkanSdrOutputExecutorStatus::SUBMIT_FAILED;
  }
  if (m_outputLease.MarkSubmitted(m_token) != VulkanOutputTargetPoolStatus::PENDING)
  {
    ContainIssued();
    return VulkanSdrOutputExecutorStatus::MARKER_FAILED;
  }
  m_state = VulkanSdrOutputExecutorStatus::PENDING;
  return VulkanSdrOutputExecutorStatus::SUCCESS;
}

VulkanSdrOutputExecutorStatus VulkanSdrOutputExecutor::Reconcile() noexcept
{
  if (m_state != VulkanSdrOutputExecutorStatus::PENDING)
    return m_state;
  const auto command = m_commandPool->Poll(m_recording, m_executionContext);
  if (command == VulkanCommandPollStatus::PENDING)
    return m_state;
  if (command != VulkanCommandPollStatus::COMPLETE ||
      m_outputPool->Poll(m_outputLease.Handle()) != VulkanOutputTargetPoolStatus::COMPLETE ||
      !m_sourcePool->CommitLayout(m_request.sourceLease,
                                   VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                   VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL) ||
      !m_outputPool->CommitLayout(m_outputLease, m_outputLease.View().layout,
                                  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL))
  {
    ContainIssued();
    return m_state;
  }
  const auto completedView = m_outputLease.View();
  auto publishedView = completedView;
  publishedView.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  VulkanCompletedSdrOutput output{std::move(m_outputLease),
                                  publishedView,
                                  m_request.sourceView.identity,
                                  m_executionContext,
                                  m_request.outputTransformGeneration,
                                  m_request.realizationGeneration,
                                  m_token};
  static_cast<void>(m_request.sourceLease.ReleaseCompleted());
  m_request.sourceLease = {};
  m_completed.emplace(std::move(output));
  m_state = VulkanSdrOutputExecutorStatus::COMPLETE;
  return m_state;
}

std::optional<VulkanCompletedSdrOutput> VulkanSdrOutputExecutor::TakeCompleted() noexcept
{
  if (!m_completed)
    return std::nullopt;
  auto result = std::move(m_completed);
  m_completed.reset();
  return result;
}
} // namespace KODI::RENDERING::VULKAN
