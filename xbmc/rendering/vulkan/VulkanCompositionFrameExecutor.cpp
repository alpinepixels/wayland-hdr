#include "VulkanCompositionFrameExecutor.h"

#include <utility>

namespace KODI::RENDERING::VULKAN
{
VulkanCompositionFrameExecutor::VulkanCompositionFrameExecutor(
    VulkanCompletedVideoTargetPublication& videoPublication,
    VulkanGuiTargetPool& guiPool,
    VulkanCompositionTargetPool& outputPool,
    VulkanCommandPool& commandPool,
    VulkanCompletionAuthority& completion,
    const VulkanGraphicsPipeline& pipeline,
    GraphicsExecutionContextIdentity executionContext,
    VulkanCompositionNativeApi compositionApi) noexcept
  : m_videoPublication(&videoPublication),
    m_guiPool(&guiPool),
    m_outputPool(&outputPool),
    m_commandPool(&commandPool),
    m_completion(&completion),
    m_pipeline(&pipeline),
    m_executionContext(executionContext),
    m_compositionApi(compositionApi)
{
}

bool VulkanCompositionFrameExecutor::SameAuthority() const noexcept
{
  return m_videoPublication != nullptr && m_guiPool != nullptr && m_outputPool != nullptr &&
         m_commandPool != nullptr && m_completion != nullptr &&
         m_guiPool->ExecutionContext() == m_executionContext &&
         m_outputPool->ExecutionContext() == m_executionContext &&
         m_guiPool->CompletionAuthority() == m_completion &&
         m_outputPool->CompletionAuthority() == m_completion &&
         m_commandPool->QueueCoordinate() == m_completion->QueueCoordinate() &&
         m_commandPool->QueueAuthority() == m_completion->QueueAuthority();
}

VulkanCompositionRequest VulkanCompositionFrameExecutor::MakeRequest() const noexcept
{
  const auto gui = m_guiLease->View();
  const auto output = m_outputLease->View();
  const auto video = m_videoLease->View();
  VulkanCompositionGuiInput guiInput{gui.Image(),
                                     gui.ImageView(),
                                     gui.Format(),
                                     gui.Extent(),
                                     gui.Layout(),
                                     gui.Usage(),
                                     gui.Identity().targetGeneration,
                                     gui.ImageGeneration(),
                                     m_input.guiColor,
                                     m_input.guiReferenceWhiteIsSdr,
                                     m_input.guiPremultipliedAlpha,
                                     m_executionContext,
                                     m_input.guiSignalEnvelope};
  return {video, guiInput, output, m_input.descriptors, m_input.videoPlacement, m_input.mode};
}

void VulkanCompositionFrameExecutor::ReleasePreIssue() noexcept
{
  if (m_outputLease && m_outputLease->IsValid())
    static_cast<void>(m_outputLease->ReleaseUnconsumed());
  if (m_guiLease && m_guiLease->IsValid())
    static_cast<void>(m_guiPool->ReleaseUnconsumed(*m_guiLease));
  if (m_videoLease && m_videoLease->IsValid())
    static_cast<void>(m_videoLease->ReleaseUnconsumed());
  m_outputLease.reset();
  m_guiLease.reset();
  m_videoLease.reset();
}

bool AbortRecording(VulkanCommandPool& commandPool,
                    VulkanCommandRecording& recording,
                    const GraphicsExecutionContextIdentity& identity) noexcept
{
  if (!recording.IsValid())
    return true;
  if (commandPool.Abort(recording, identity) != VulkanCommandAbortStatus::SUCCESS)
    return false;
  recording = {};
  return true;
}

void VulkanCompositionFrameExecutor::ContainIssued() noexcept
{
  if (m_videoLease && m_videoLease->IsValid())
    static_cast<void>(m_videoLease->ContainAfterIssue());
  m_guiLease.reset();
  m_outputLease.reset();
  m_videoLease.reset();
  m_state = VulkanCompositionFrameStatus::CONTAINED;
}

VulkanCompositionFrameStatus VulkanCompositionFrameExecutor::Execute(
    VulkanCompositionFrameInput input) noexcept
{
  if (m_state != VulkanCompositionFrameStatus::SUCCESS || m_recording.IsValid() ||
      m_completed || !m_videoPublication || !m_guiPool || !m_outputPool || !m_commandPool ||
      !m_completion || !m_pipeline || !m_executionContext.IsValid() || !SameAuthority() ||
      !input.source.IsPresentationAdmissible() || !input.guiLease.IsValid() ||
      !input.descriptors.IsValid() || !m_compositionApi.beginRendering ||
      !m_compositionApi.endRendering)
    return VulkanCompositionFrameStatus::INVALID_INPUT;

  m_input = std::move(input);
  m_guiIdentity = m_input.guiLease.Identity();
  m_guiLease.emplace(std::move(m_input.guiLease));

  VulkanCompletedVideoTargetReadLease video;
  if (m_videoPublication->AcquireStableRead(m_executionContext, m_input.source, *m_completion,
                                            video) != VulkanCompletedVideoTargetReadStatus::ACQUIRED)
  {
    ReleasePreIssue();
    m_state = VulkanCompositionFrameStatus::VIDEO_ACQUIRE_FAILED;
    return m_state;
  }
  m_videoLease.emplace(std::move(video));

  VulkanCompositionTargetLease output;
  if (m_outputPool->Acquire(output) != VulkanCompositionTargetPoolStatus::ACQUIRED)
  {
    ReleasePreIssue();
    m_state = VulkanCompositionFrameStatus::OUTPUT_ACQUIRE_FAILED;
    return m_state;
  }
  m_outputLease.emplace(std::move(output));

  const auto outputIdentity = m_outputLease->Identity();
  const auto blend = KODI::VIDEO::LinearSignalBlendContract{
      m_input.mode == VulkanCompositionWorkingMode::SDR_LINEAR_BT709
          ? KODI::VIDEO::GuiCompositionColorDomain{KODI::VIDEO::GuiColorModel::RGB,
                                                   KODI::VIDEO::GuiColorPrimaries::BT709,
                                                   KODI::VIDEO::GuiColorTransfer::LINEAR,
                                                   KODI::VIDEO::GuiColorDomainQualification::QUALIFIED}
          : KODI::VIDEO::GuiCompositionColorDomain{KODI::VIDEO::GuiColorModel::RGB,
                                                   KODI::VIDEO::GuiColorPrimaries::BT2020,
                                                   KODI::VIDEO::GuiColorTransfer::LINEAR,
                                                   KODI::VIDEO::GuiColorDomainQualification::QUALIFIED},
      KODI::VIDEO::GuiBlendOperator::SOURCE_OVER,
      m_input.guiPremultipliedAlpha,
      m_input.guiPremultipliedAlpha,
      0.0F,
      1.0F,
      outputIdentity.targetGeneration};
  const auto envelope = KODI::VIDEO::DeriveCompositionSignalEnvelope(
      m_videoLease->View().signalEnvelope, m_input.guiSignalEnvelope, blend);
  if (envelope.status == KODI::VIDEO::LinearSignalEnvelopeStatus::INVALID_CONTRACT)
  {
    ReleasePreIssue();
    m_state = VulkanCompositionFrameStatus::INVALID_INPUT;
    return m_state;
  }
  m_compositionSignalEnvelope = envelope.envelope;

  if (m_commandPool->Begin(m_recording, m_executionContext) != VulkanCommandBeginStatus::SUCCESS)
  {
    ReleasePreIssue();
    m_state = VulkanCompositionFrameStatus::COMMAND_BEGIN_FAILED;
    return m_state;
  }

  const auto outputView = m_outputLease->View();
  VkRenderingAttachmentInfo attachment{};
  attachment.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
  attachment.imageView = outputView.imageView;
  attachment.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  attachment.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
  attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
  VkRenderingInfo rendering{};
  rendering.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
  rendering.renderArea.extent = outputView.extent;
  rendering.layerCount = 1;
  rendering.colorAttachmentCount = 1;
  rendering.pColorAttachments = &attachment;
  m_compositionApi.beginRendering(m_recording.commandBuffer, &rendering);

  const auto abortAndRelease = [this]() noexcept {
    const bool aborted = AbortRecording(*m_commandPool, m_recording, m_executionContext);
    if (!aborted)
      ContainIssued();
    else
      ReleasePreIssue();
    return aborted;
  };

  const auto compositionStatus = RecordVulkanComposition(
      m_recording.commandBuffer, *m_pipeline, MakeRequest(), m_compositionApi);
  if (compositionStatus != VulkanCompositionRecordStatus::SUCCESS)
  {
    m_compositionApi.endRendering(m_recording.commandBuffer);
    abortAndRelease();
    m_state = VulkanCompositionFrameStatus::COMPOSITION_RECORD_FAILED;
    return m_state;
  }
  ++m_recordCount;

  m_compositionApi.endRendering(m_recording.commandBuffer);

  if (m_commandPool->End(m_recording, m_executionContext) != VulkanCommandEndStatus::SUCCESS)
  {
    abortAndRelease();
    m_state = VulkanCompositionFrameStatus::COMMAND_END_FAILED;
    return m_state;
  }

  const auto submit = m_commandPool->Submit(m_recording, m_executionContext, *m_completion, m_token);
  if (submit != VulkanCommandSubmitStatus::SUCCESS)
  {
    if (submit == VulkanCommandSubmitStatus::COMPLETION_MARKER_FAILED)
      ContainIssued();
    else
    {
      ReleasePreIssue();
      m_state = VulkanCompositionFrameStatus::SUBMIT_FAILED;
    }
    return m_state;
  }
  ++m_submissionCount;

  if (m_videoLease->MarkReadPending(m_token) != VulkanCompletedVideoTargetReadStatus::ACQUIRED)
  {
    ContainIssued();
    return VulkanCompositionFrameStatus::MARKER_ATTACHMENT_FAILED;
  }
  ++m_markerAttachmentCount;
  if (m_guiPool->MarkConsumerPending(*m_guiLease, m_token) !=
      VulkanGuiTargetPoolStatus::ACQUIRED)
  {
    ContainIssued();
    return VulkanCompositionFrameStatus::MARKER_ATTACHMENT_FAILED;
  }
  ++m_markerAttachmentCount;
  if (m_outputLease->MarkPending(m_token) != VulkanCompositionTargetPoolStatus::PENDING)
  {
    ContainIssued();
    return VulkanCompositionFrameStatus::MARKER_ATTACHMENT_FAILED;
  }
  ++m_markerAttachmentCount;
  m_state = VulkanCompositionFrameStatus::PENDING;
  return VulkanCompositionFrameStatus::SUCCESS;
}

VulkanCompositionFrameStatus VulkanCompositionFrameExecutor::Reconcile() noexcept
{
  if (m_state == VulkanCompositionFrameStatus::COMPLETE)
    return m_state;
  if (m_state != VulkanCompositionFrameStatus::PENDING || !m_outputLease || !m_token.IsValid())
    return m_state == VulkanCompositionFrameStatus::CONTAINED
               ? m_state
               : VulkanCompositionFrameStatus::INVALID_STATE;

  const auto command = m_commandPool->Poll(m_recording, m_executionContext);
  if (command == VulkanCommandPollStatus::PENDING)
    return m_state;
  if (command != VulkanCommandPollStatus::COMPLETE)
  {
    ContainIssued();
    return m_state;
  }

  if (m_videoPublication->PollReadCompletions() == VulkanCompletedVideoTargetReadStatus::CONTAINED ||
      m_outputPool->Poll() == VulkanCompositionTargetPoolStatus::CONTAINED)
  {
    ContainIssued();
    return m_state;
  }
  static_cast<void>(m_guiPool->Poll());
  if (m_guiPool->State(m_guiIdentity.slot) == VulkanGuiTargetSlotState::CONTAINED)
  {
    ContainIssued();
    return m_state;
  }
  if (m_outputPool->State(m_outputLease->Identity().slot) !=
      VulkanCompositionTargetSlotState::COMPLETE)
  {
    ContainIssued();
    return m_state;
  }

  const auto view = m_outputLease->View();
  m_completed.emplace(VulkanCompletedCompositionTarget{std::move(*m_outputLease), view,
                                                       m_executionContext, m_input.mode, true,
                                                       true, m_compositionSignalEnvelope});
  m_outputLease.reset();
  m_guiLease.reset();
  m_videoLease.reset();
  m_state = VulkanCompositionFrameStatus::COMPLETE;
  return m_state;
}

std::optional<VulkanCompletedCompositionTarget> VulkanCompositionFrameExecutor::TakeCompleted() noexcept
{
  if (!m_completed)
    return std::nullopt;
  auto result = std::move(m_completed);
  m_completed.reset();
  return result;
}
} // namespace KODI::RENDERING::VULKAN
