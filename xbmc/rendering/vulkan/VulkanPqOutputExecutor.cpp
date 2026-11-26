#include "VulkanPqOutputExecutor.h"
#include "VulkanGuiNavigationTrace.h"
#include "utils/FlightRecorder.h"

#include "VulkanGuiWorkingTargetContract.h"

namespace KODI::RENDERING::VULKAN
{
namespace
{
bool IsPackedTenBit(VkFormat format) noexcept
{
  return format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 ||
         format == VK_FORMAT_A2R10G10B10_UNORM_PACK32;
}
} // namespace

VulkanPqOutputExecutor::VulkanPqOutputExecutor(
    VulkanCompositionTargetPool& sourcePool,
    VulkanOutputTargetPool& outputPool,
    VulkanCommandPool& commandPool,
    VulkanCompletionAuthority& completion,
    const VulkanGraphicsPipeline& pipeline,
    GraphicsExecutionContextIdentity executionContext,
    KODI::VIDEO::OutputOwnerInstanceIdentity candidate,
    uint64_t runtimeGeneration,
    VulkanPqOutputNativeApi api) noexcept
  : m_sourcePool(&sourcePool),
    m_outputPool(&outputPool),
    m_commandPool(&commandPool),
    m_completion(&completion),
    m_pipeline(&pipeline),
    m_executionContext(executionContext),
    m_candidate(candidate),
    m_runtimeGeneration(runtimeGeneration),
    m_api(api)
{
}

VulkanPqOutputExecutor::~VulkanPqOutputExecutor()
{
  if (m_state == VulkanPqOutputExecutorStatus::PENDING)
    ContainIssued();
  else
    ReleasePreIssue();
}

void VulkanPqOutputExecutor::ReleasePreIssue() noexcept
{
  if (m_outputLease.IsValid())
    static_cast<void>(m_outputLease.ReleaseAcquired());
  if (m_request.sourceLease.IsValid())
    static_cast<void>(m_request.sourceLease.ReleaseCompleted());
  if (m_request.pendingSourceRead.IsValid())
    static_cast<void>(m_request.pendingSourceRead.ReleaseUnsubmitted());
  m_outputLease = {};
  m_request.sourceLease = {};
}

void VulkanPqOutputExecutor::ContainIssued() noexcept
{
  if (m_outputLease.IsValid())
    static_cast<void>(m_outputLease.RetireComplete());
  if (m_request.pendingSourceRead.IsValid())
    m_request.pendingSourceRead.ContainAfterUncertainUse();
  m_outputLease = {};
  m_request.sourceLease = {};
  m_state = VulkanPqOutputExecutorStatus::CONTAINED;
}

VulkanPqOutputExecutorStatus VulkanPqOutputExecutor::Execute(
    VulkanPqOutputRequest request) noexcept
{
  const auto* const ticket = request.workTicket ? &*request.workTicket : nullptr;
  const auto* const videoSource = request.videoSourceIdentity ? &*request.videoSourceIdentity : nullptr;
  KODI::UTILS::FlightVideoWorkIdentity traceIdentity{
      videoSource ? videoSource->epoch : 0,
      videoSource ? videoSource->sequence : 0,
      videoSource ? videoSource->timelineGeneration : 0,
      ticket ? ticket->identity.authorityGeneration : 0,
      ticket ? ticket->identity.value : 0,
      ticket ? static_cast<uint64_t>(ticket->handle.index) : 0,
      ticket ? ticket->handle.generation : 0,
      ticket ? ticket->rendererExecutionGeneration : 0,
      m_runtimeGeneration,
      m_executionContext.contextGeneration,
      request.sourceView.identity.targetGeneration,
      0};
  const bool stateReady = m_state == VulkanPqOutputExecutorStatus::COMPLETE;
  const bool runtimeIdentityValid = m_candidate.IsValid() && m_runtimeGeneration != 0;
  const bool authoritiesPresent = m_sourcePool && m_outputPool && m_commandPool && m_completion &&
                                  m_pipeline;
  const bool sourceViewValid = request.sourceView.IsValid();
  const auto leasedSourceView = request.sourceLease.IsValid() ? request.sourceLease.View()
                                                               : VulkanCompositionTargetView{};
  const bool hasCompletedLease = request.sourceLease.IsValid();
  const bool hasPendingRead = request.pendingSourceRead.IsValid();
  const bool sourceLeaseViewMatch =
      sourceViewValid && (hasCompletedLease != hasPendingRead) &&
      (hasCompletedLease
           ? leasedSourceView.IsValid() && leasedSourceView.identity == request.sourceView.identity &&
                 leasedSourceView.image == request.sourceView.image &&
                 leasedSourceView.imageView == request.sourceView.imageView &&
                 leasedSourceView.format == request.sourceView.format &&
                 leasedSourceView.extent.width == request.sourceView.extent.width &&
                 leasedSourceView.extent.height == request.sourceView.extent.height &&
                 leasedSourceView.layout == request.sourceView.layout
           : request.pendingSourceRead.Identity() == request.sourceView.identity &&
                 request.pendingSourceRead.Dependency().IsValid());
  const bool sourceIdentityMatch = sourceViewValid && request.sourceView.identity.executionContext ==
                                                         m_executionContext &&
                                   request.transform.inputTarget == request.sourceView.identity;
  const bool sourceLayoutValid =
      request.sourceView.layout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  const bool sourceFormatValid = request.sourceView.format == VulkanGuiWorkingTargetContract::FORMAT;
  const bool modeValid = request.transform.inputMode == VulkanCompositionWorkingMode::HDR_LINEAR_BT2020;
  const bool outputContractValid = request.transform.surfaceEncoding ==
                                       KODI::VIDEO::OutputSurfaceEncoding::PQ &&
                                   request.transform.transfer ==
                                       KODI::VIDEO::OutputColorTransfer::PQ &&
                                   request.transform.primaries ==
                                       KODI::VIDEO::OutputColorPrimaries::BT2020 &&
                                   request.transform.encoding == KODI::VIDEO::OutputEncoding::PQ_BT2020 &&
                                   request.transform.channelDepth == 10;
  const bool extentMatch = authoritiesPresent && request.sourceView.extent.width != 0 &&
                           request.sourceView.extent.height != 0 &&
                           request.sourceView.extent.width == m_outputPool->Extent().width &&
                           request.sourceView.extent.height == m_outputPool->Extent().height &&
                           request.transform.outputWidth == m_outputPool->Extent().width &&
                           request.transform.outputHeight == m_outputPool->Extent().height;
  const bool targetFormatValid = authoritiesPresent && IsPackedTenBit(m_outputPool->Format());
  const bool transformValid = request.transform.IsValid() &&
                              request.transform.inputMode == VulkanCompositionWorkingMode::HDR_LINEAR_BT2020 &&
                              request.transform.inputExtent.width == request.sourceView.extent.width &&
                              request.transform.inputExtent.height == request.sourceView.extent.height &&
                              request.transform.inputFormat == request.sourceView.format &&
                              request.transform.inputLayout == request.sourceView.layout;
  const bool descriptorValid = request.sourceBinding.IsValidFor(request.sourceView);
  const bool generationsValid = request.outputTransformGeneration != 0;
  const bool workTicketValid =
      !request.workTicket ||
      (request.videoSourceIdentity && request.workTicket->IsValid() &&
       request.workTicket->source == *request.videoSourceIdentity &&
       request.workTicket->runtimeGeneration == m_runtimeGeneration &&
       request.workTicket->executionContextGeneration == m_executionContext.contextGeneration);
  const bool fieldOperationValid =
      !request.fieldOutputOperation ||
      (request.videoSourceIdentity && request.workTicket &&
       request.fieldOutputOperation->IsValid() &&
       request.fieldOutputOperation->source == *request.videoSourceIdentity &&
       request.fieldOutputOperation->runtimeGeneration == m_runtimeGeneration &&
       request.fieldOutputOperation->rendererExecutionGeneration ==
           request.workTicket->rendererExecutionGeneration);
  const bool sourceAuthorityMatch = authoritiesPresent &&
                                    m_sourcePool->ExecutionContext() == m_executionContext &&
                                    m_sourcePool->CompletionAuthority() == m_completion;
  const bool outputAuthorityMatch = authoritiesPresent &&
                                    m_outputPool->ExecutionContext() == m_executionContext &&
                                    m_outputPool->CompletionAuthority() == m_completion;
  const bool pipelineMatch = authoritiesPresent &&
                             m_pipeline->ExecutionContext() == m_executionContext &&
                             m_pipeline->ColorFormat() == m_outputPool->Format();
  if (!stateReady || !runtimeIdentityValid || !authoritiesPresent || !m_executionContext.IsValid() ||
      (!hasCompletedLease && !hasPendingRead) || !sourceViewValid || !sourceLeaseViewMatch ||
      !sourceIdentityMatch ||
      !sourceLayoutValid || !sourceFormatValid || !modeValid || !outputContractValid ||
      !extentMatch || !targetFormatValid || !transformValid || !descriptorValid ||
      !generationsValid || !workTicketValid || !fieldOperationValid ||
      !request.HasConsistentVideoEvidence() || !sourceAuthorityMatch ||
      !outputAuthorityMatch || !pipelineMatch ||
      m_outputLease.IsValid() || m_completed)
  {
    const uint16_t reason =
        !stateReady ? 1 : !runtimeIdentityValid ? 2 : !authoritiesPresent ? 3
        : !m_executionContext.IsValid() ? 4
        : (!hasCompletedLease && !hasPendingRead) ? 5
        : !sourceViewValid ? 6 : !sourceLeaseViewMatch ? 7 : !sourceIdentityMatch ? 8
        : !sourceLayoutValid ? 9 : !sourceFormatValid ? 10 : !modeValid ? 11
        : !outputContractValid ? 12 : !extentMatch ? 13 : !targetFormatValid ? 14
        : !transformValid ? 15 : !descriptorValid ? 16 : !generationsValid ? 17
        : !workTicketValid ? 23 : !fieldOperationValid ? 24
        : !request.HasConsistentVideoEvidence() ? 25
        : !sourceAuthorityMatch ? 18 : !outputAuthorityMatch ? 19 : !pipelineMatch ? 20
        : m_outputLease.IsValid() ? 21 : 22;
    if (KODI::UTILS::FlightGuiNavigationSnapshotTraceEnabled() &&
        request.guiContentIdentity &&
        KODI::UTILS::ShouldRecordFlightGuiNavigationSnapshotSample(
            KODI::UTILS::FlightGuiNavigationTraceStage::OUTPUT_REJECT,
            MakeFlightGuiNavigationSnapshotIdentity(*request.guiContentIdentity)))
    {
      const auto snapshot = MakeFlightGuiNavigationSnapshotIdentity(*request.guiContentIdentity);
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::VULKAN_OUTPUT, KODI::UTILS::FlightEvent::REJECT,
          static_cast<uint16_t>(VulkanPqOutputExecutorStatus::INVALID_INPUT),
          static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::
                                    GUI_NAVIGATION_OUTPUT_SUBMIT),
          {snapshot.navigationEventWatermark, snapshot.watermarkInputIdentity,
           snapshot.watermarkApplicationIteration, snapshot.contentGeneration,
           snapshot.targetPoolGeneration, snapshot.targetSlot, snapshot.targetSlotGeneration,
           snapshot.targetGeneration, snapshot.imageGeneration,
           snapshot.executionContextGeneration, static_cast<uint64_t>(reason), 0});
    }
    const auto& source = request.sourceView.identity;
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::OUTPUT_SLOT,
        KODI::UTILS::FlightEvent::REJECT,
        static_cast<uint16_t>(VulkanPqOutputExecutorStatus::INVALID_INPUT), 200,
        {request.videoSourceIdentity ? request.videoSourceIdentity->epoch : 0,
         request.videoSourceIdentity ? request.videoSourceIdentity->sequence : 0,
         request.videoSourceIdentity ? request.videoSourceIdentity->timelineGeneration : 0,
         source.targetGeneration, source.slot, m_candidate.value, m_runtimeGeneration,
         m_executionContext.contextGeneration, m_state == VulkanPqOutputExecutorStatus::COMPLETE,
         m_outputLease.IsValid(), m_completed.has_value(), reason});
    return VulkanPqOutputExecutorStatus::INVALID_INPUT;
  }

  m_request = std::move(request);
  m_token = {};
  m_completionDependency = {};
  const auto acquired = m_outputPool->Acquire(m_outputLease);
  if (acquired != VulkanOutputTargetPoolStatus::ACQUIRED)
  {
    const auto& source = m_request.sourceView.identity;
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::OUTPUT_SLOT,
        KODI::UTILS::FlightEvent::DEFER, static_cast<uint16_t>(acquired), 201,
        {m_request.videoSourceIdentity ? m_request.videoSourceIdentity->epoch : 0,
         m_request.videoSourceIdentity ? m_request.videoSourceIdentity->sequence : 0,
         m_request.videoSourceIdentity ? m_request.videoSourceIdentity->timelineGeneration : 0,
         source.targetGeneration, source.slot, m_candidate.value, m_runtimeGeneration,
         m_executionContext.contextGeneration, 0, 0, 0,
         static_cast<uint64_t>(acquired)});
    ReleasePreIssue();
    return VulkanPqOutputExecutorStatus::OUTPUT_NOT_AVAILABLE;
  }
  const auto acquiredHandle = m_outputLease.Handle();
  const auto& source = m_request.sourceView.identity;
  if (KODI::UTILS::FlightRecorderIsEnabled())
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::VULKAN_OUTPUT,
        KODI::UTILS::FlightEvent::ADMIT,
        1, 278,
        {m_request.videoSourceIdentity ? m_request.videoSourceIdentity->epoch : 0,
         m_request.videoSourceIdentity ? m_request.videoSourceIdentity->sequence : 0,
         m_request.videoSourceIdentity ? m_request.videoSourceIdentity->timelineGeneration : 0,
         m_request.workTicket ? m_request.workTicket->identity.authorityGeneration : 0,
         m_request.workTicket ? m_request.workTicket->identity.value : 0,
         acquiredHandle.poolGeneration, acquiredHandle.slot, acquiredHandle.slotGeneration,
         acquiredHandle.targetGeneration, m_candidate.value, m_runtimeGeneration,
         m_executionContext.contextGeneration});
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::OUTPUT_SLOT,
      KODI::UTILS::FlightEvent::ADMIT,
      static_cast<uint16_t>(VulkanOutputTargetPoolStatus::ACQUIRED), 10,
      {m_request.videoSourceIdentity ? m_request.videoSourceIdentity->epoch : 0,
       m_request.videoSourceIdentity ? m_request.videoSourceIdentity->sequence : 0,
       m_request.videoSourceIdentity ? m_request.videoSourceIdentity->timelineGeneration : 0,
       source.targetGeneration, source.slot, acquiredHandle.poolGeneration,
       acquiredHandle.slot, acquiredHandle.slotGeneration, acquiredHandle.targetGeneration,
       m_candidate.value, m_runtimeGeneration, m_executionContext.contextGeneration});
  const auto qualification = QualifyVulkanPqInputEnvelope(
      m_request.transform, m_request.sourceEnvelope,
      m_request.sourceView.identity.targetGeneration,
      m_outputLease.Handle().targetGeneration);
  if (qualification.status == VulkanPqEnvelopeQualificationStatus::UNKNOWN)
  {
    ReleasePreIssue();
    return VulkanPqOutputExecutorStatus::UNKNOWN_INPUT_ENVELOPE;
  }
  if (!qualification.IsValid())
  {
    ReleasePreIssue();
    return VulkanPqOutputExecutorStatus::INPUT_OUT_OF_SIGNAL_DOMAIN;
  }
  m_outputEnvelope = qualification.outputEnvelope;

  KODI::UTILS::FlightVideoSpan commandRecordSpan{
      KODI::UTILS::FlightVideoStage::PQ_COMMAND_RECORD, traceIdentity};
  if (m_commandPool->Begin(m_recording, m_executionContext, m_commandOrigin,
                           KODI::UTILS::FlightVulkanCommandStage::PQ_OUTPUT) !=
      VulkanCommandBeginStatus::SUCCESS)
  {
    ReleasePreIssue();
    return VulkanPqOutputExecutorStatus::COMMAND_BEGIN_FAILED;
  }
  const auto output = m_outputLease.View();
  const bool sourceReadBarrier = m_request.pendingSourceRead.IsValid()
      ? m_request.pendingSourceRead.RecordLayoutBarrier(
            m_recording.commandBuffer, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
      : m_sourcePool->RecordLayoutBarrier(m_request.sourceLease, m_recording.commandBuffer,
                                          VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                          VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  if (!sourceReadBarrier ||
      !m_outputPool->RecordLayoutBarrier(m_outputLease, m_recording.commandBuffer, output.layout,
                                         VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL))
  {
    ReleasePreIssue();
    return VulkanPqOutputExecutorStatus::INVALID_INPUT;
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
                           m_pipeline->Layout(), 0, 1, &m_request.sourceBinding.set, 0, nullptr);
  const auto constants = GetVulkanPqOetfConstants();
  const VulkanPqOutputPushConstants push{
      {static_cast<float>(output.extent.width), static_cast<float>(output.extent.height)},
      m_request.transform.range == KODI::VIDEO::OutputColorRange::LIMITED ? 1U : 0U,
      0,
      constants.nitsPerWorkingUnit,
      constants.maximumNits,
      constants.m1,
      constants.m2,
      constants.c1,
      constants.c2,
      constants.c3};
  m_api.pushConstants(m_recording.commandBuffer, m_pipeline->Layout(),
                      VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);
  m_api.draw(m_recording.commandBuffer, 3, 1, 0, 0);
  m_api.endRendering(m_recording.commandBuffer);

  const bool sourceRestoreBarrier = m_request.pendingSourceRead.IsValid()
      ? m_request.pendingSourceRead.RecordLayoutBarrier(
            m_recording.commandBuffer, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL)
      : m_sourcePool->RecordLayoutBarrier(m_request.sourceLease, m_recording.commandBuffer,
                                          VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                          VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
  if (!sourceRestoreBarrier ||
      !m_outputPool->RecordLayoutBarrier(m_outputLease, m_recording.commandBuffer,
                                         VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                         VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) ||
      m_commandPool->End(m_recording, m_executionContext) != VulkanCommandEndStatus::SUCCESS)
  {
    ReleasePreIssue();
    return VulkanPqOutputExecutorStatus::COMMAND_END_FAILED;
  }
  commandRecordSpan.SetResult(1);
  commandRecordSpan.Finish();
  KODI::UTILS::FlightVideoSpan submitSpan{
      KODI::UTILS::FlightVideoStage::PQ_VULKAN_QUEUE_SUBMIT, traceIdentity};
  VulkanTimelineSemaphoreWait timelineWait;
  VulkanCommandSubmitSynchronization synchronization;
  if (m_request.pendingSourceRead.IsValid())
  {
    timelineWait = {&m_request.pendingSourceRead.Dependency(), VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT};
    synchronization.timelineWaits = &timelineWait;
    synchronization.timelineWaitCount = 1;
  }
  const auto submitStatus = m_commandPool->Submit(m_recording, m_executionContext, *m_completion,
                                                  synchronization, m_token,
                                                  m_completionDependency);
  submitSpan.SetResult(static_cast<uint16_t>(submitStatus));
  submitSpan.Finish();
  if (submitStatus != VulkanCommandSubmitStatus::SUCCESS)
  {
    ContainIssued();
    return VulkanPqOutputExecutorStatus::SUBMIT_FAILED;
  }
  if (KODI::UTILS::FlightRecorderIsEnabled() && m_request.videoSourceIdentity)
  {
    const auto& sourceIdentity = *m_request.videoSourceIdentity;
    const auto& target = m_outputLease.Handle();
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::VULKAN_SUBMISSION,
        KODI::UTILS::FlightEvent::STATE, 0,
        static_cast<uint16_t>(KODI::UTILS::FlightVulkanSubmitReason::SOURCE_BINDING),
        {m_recording.instance.value, sourceIdentity.epoch, sourceIdentity.sequence,
         sourceIdentity.timelineGeneration,
         m_request.workTicket ? m_request.workTicket->identity.authorityGeneration : 0,
         m_request.workTicket ? m_request.workTicket->identity.value : 0,
         target.poolGeneration, target.slot, target.slotGeneration, target.targetGeneration,
         m_token.timelineValue, m_executionContext.contextGeneration});
  }
  if (m_request.pendingSourceRead.IsValid() &&
      m_request.pendingSourceRead.MarkSubmitted(m_completionDependency) !=
          VulkanCompositionTargetPoolStatus::PENDING)
  {
    ContainIssued();
    return VulkanPqOutputExecutorStatus::MARKER_FAILED;
  }
  if (m_outputLease.MarkSubmitted(m_token) != VulkanOutputTargetPoolStatus::PENDING)
  {
    ContainIssued();
    return VulkanPqOutputExecutorStatus::MARKER_FAILED;
  }
  if (KODI::UTILS::FlightGuiNavigationSnapshotTraceEnabled() && m_request.guiContentIdentity &&
      KODI::UTILS::ShouldRecordFlightGuiNavigationSnapshotSample(
          KODI::UTILS::FlightGuiNavigationTraceStage::OUTPUT_SUBMIT,
          MakeFlightGuiNavigationSnapshotIdentity(*m_request.guiContentIdentity)))
  {
    const auto& gui = *m_request.guiContentIdentity;
    const auto& output = m_outputLease.Handle();
    KODI::UTILS::MarkFlightGuiNavigationOutputSubmitted(
        MakeFlightGuiNavigationSnapshotIdentity(gui));
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::VULKAN_OUTPUT, KODI::UTILS::FlightEvent::SUBMIT,
        static_cast<uint16_t>(submitStatus),
        static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::GUI_NAVIGATION_OUTPUT_SUBMIT),
        {gui.navigationEventWatermark, gui.watermarkInputIdentity,
         gui.watermarkApplicationIteration, m_recording.instance.value,
         m_token.timelineValue, output.poolGeneration, output.slot, output.slotGeneration,
         output.targetGeneration, gui.contentGeneration, gui.target.targetGeneration,
         gui.imageGeneration});
    if (KODI::UTILS::FlightGuiNavigationSnapshotTraceEnabled())
    {
      const auto source = MakeFlightGuiTargetResourceIdentity(m_request.sourceView.identity);
      const auto outputIdentity = MakeFlightGuiTargetResourceIdentity(output);
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::VULKAN_OUTPUT, KODI::UTILS::FlightEvent::STATE,
          static_cast<uint16_t>(submitStatus),
          static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::GUI_NAVIGATION_OUTPUT_SOURCE),
          KODI::UTILS::MakeFlightGuiOutputSourceCorrelationFacts(
              gui.navigationEventWatermark, m_recording.instance.value, source, outputIdentity));
      const auto snapshot = MakeFlightGuiNavigationSnapshotIdentity(gui);
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::VULKAN_OUTPUT, KODI::UTILS::FlightEvent::STATE,
          static_cast<uint16_t>(submitStatus),
          static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::GUI_NAVIGATION_OUTPUT_SNAPSHOT),
          {gui.navigationEventWatermark, gui.watermarkInputIdentity,
           gui.watermarkApplicationIteration, m_recording.instance.value,
           snapshot.contentGeneration, snapshot.targetPoolGeneration, snapshot.targetSlot,
           snapshot.targetSlotGeneration, snapshot.targetGeneration, snapshot.imageGeneration,
           snapshot.executionContextGeneration, m_token.timelineValue});
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::VULKAN_OUTPUT, KODI::UTILS::FlightEvent::STATE,
          static_cast<uint16_t>(submitStatus),
          static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::GUI_NAVIGATION_OUTPUT_TARGET),
          KODI::UTILS::MakeFlightGuiOutputTargetCorrelationFacts(
              gui.navigationEventWatermark, m_recording.instance.value,
              m_token.timelineValue, outputIdentity));
    }
  }
  m_state = VulkanPqOutputExecutorStatus::PENDING;
  return VulkanPqOutputExecutorStatus::SUCCESS;
}

VulkanPqOutputExecutorStatus VulkanPqOutputExecutor::Reconcile() noexcept
{
  if (m_state != VulkanPqOutputExecutorStatus::PENDING)
    return m_state;
  const auto command = m_commandPool->Poll(m_recording, m_executionContext);
  if (command == VulkanCommandPollStatus::PENDING)
    return m_state;
  const auto pendingSourceStatus = m_request.pendingSourceRead.IsValid()
      ? m_sourcePool->Poll()
      : VulkanCompositionTargetPoolStatus::COMPLETE;
  const bool sourceComplete = m_request.pendingSourceRead.IsValid()
      ? pendingSourceStatus != VulkanCompositionTargetPoolStatus::CONTAINED &&
            m_sourcePool->State(m_request.pendingSourceRead.Identity().slot) ==
                VulkanCompositionTargetSlotState::COMPLETE
      : m_sourcePool->CommitLayout(m_request.sourceLease,
                                   VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                   VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
  if (command != VulkanCommandPollStatus::COMPLETE ||
      m_outputPool->Poll(m_outputLease.Handle()) != VulkanOutputTargetPoolStatus::COMPLETE ||
      !sourceComplete ||
      !m_outputPool->CommitLayout(m_outputLease, m_outputLease.View().layout,
                                  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL))
  {
    ContainIssued();
    return m_state;
  }
  auto view = m_outputLease.View();
  view.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  VulkanCompletedPqOutput output{std::move(m_outputLease), view,
                                 m_request.sourceView.identity, m_request.videoSourceIdentity,
                                 m_executionContext,
                                 m_candidate, m_runtimeGeneration,
                                 m_request.transform.transfer, m_request.transform.primaries,
                                 m_request.transform.range,
                                 VulkanPqOutputAlphaContract::OPAQUE, m_outputEnvelope,
                                 m_request.outputTransformGeneration, m_token,
                                 m_request.workTicket, 0,
                                 m_request.guiContentIdentity,
                                 m_request.fieldOutputOperation,
                                 m_request.videoPublicationKey,
                                 m_request.qualifiedRpuRenderInputAttached};
  if (m_request.pendingSourceRead.IsValid())
  {
    if (!m_request.pendingSourceRead.ReleaseCompleted())
    {
      ContainIssued();
      return m_state;
    }
  }
  else
  {
    static_cast<void>(m_request.sourceLease.ReleaseCompleted());
    m_request.sourceLease = {};
  }
  m_completed.emplace(std::move(output));
  m_state = VulkanPqOutputExecutorStatus::COMPLETE;
  if (KODI::UTILS::FlightRecorderIsEnabled())
  {
    const auto& completed = *m_completed;
    const auto& handle = completed.view.handle;
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::VULKAN_OUTPUT,
        KODI::UTILS::FlightEvent::COMPLETE, 1, 279,
        {completed.videoSourceIdentity ? completed.videoSourceIdentity->epoch : 0,
         completed.videoSourceIdentity ? completed.videoSourceIdentity->sequence : 0,
         completed.videoSourceIdentity ? completed.videoSourceIdentity->timelineGeneration : 0,
         completed.workTicket ? completed.workTicket->identity.authorityGeneration : 0,
         completed.workTicket ? completed.workTicket->identity.value : 0,
         handle.poolGeneration, handle.slot, handle.slotGeneration, handle.targetGeneration,
         completed.completion.timelineValue, completed.candidate.value,
         completed.runtimeGeneration});
    if (KODI::UTILS::FlightGuiNavigationSnapshotTraceEnabled() && completed.guiContentIdentity &&
        KODI::UTILS::ShouldRecordFlightGuiNavigationSnapshotSample(
            KODI::UTILS::FlightGuiNavigationTraceStage::OUTPUT_COMPLETE,
            MakeFlightGuiNavigationSnapshotIdentity(*completed.guiContentIdentity)))
    {
      const auto& gui = *completed.guiContentIdentity;
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::VULKAN_OUTPUT, KODI::UTILS::FlightEvent::COMPLETE,
          1,
          static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::GUI_NAVIGATION_OUTPUT_COMPLETE),
          {gui.navigationEventWatermark, gui.watermarkInputIdentity,
           gui.watermarkApplicationIteration, completed.completion.timelineValue,
           handle.poolGeneration, handle.slot, handle.slotGeneration, handle.targetGeneration,
           gui.contentGeneration, gui.target.targetGeneration, gui.imageGeneration,
           completed.runtimeGeneration});
      if (KODI::UTILS::FlightGuiNavigationSnapshotTraceEnabled())
      {
        const auto outputIdentity = MakeFlightGuiTargetResourceIdentity(handle);
        KODI::UTILS::RecordFlightEvent(
            KODI::UTILS::FlightComponent::VULKAN_OUTPUT, KODI::UTILS::FlightEvent::STATE,
            1,
            static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::
                                      GUI_NAVIGATION_OUTPUT_TARGET_COMPLETE),
            {gui.navigationEventWatermark, m_recording.instance.value,
             completed.completion.timelineValue, outputIdentity.poolGeneration,
             outputIdentity.slot, outputIdentity.slotGeneration,
             outputIdentity.targetGeneration, outputIdentity.imageGeneration,
             outputIdentity.executionContextGeneration, gui.contentGeneration,
             gui.target.targetGeneration, gui.imageGeneration});
        KODI::UTILS::RecordFlightEvent(
            KODI::UTILS::FlightComponent::VULKAN_OUTPUT, KODI::UTILS::FlightEvent::STATE,
            1,
            static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::
                                      GUI_NAVIGATION_OUTPUT_TARGET_COMPLETE),
            KODI::UTILS::MakeFlightGuiOutputTargetCorrelationFacts(
                gui.navigationEventWatermark, m_recording.instance.value,
                completed.completion.timelineValue, outputIdentity));
        const auto snapshot = MakeFlightGuiNavigationSnapshotIdentity(gui);
        KODI::UTILS::RecordFlightEvent(
            KODI::UTILS::FlightComponent::VULKAN_OUTPUT, KODI::UTILS::FlightEvent::STATE,
            1,
            static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::
                                      GUI_NAVIGATION_OUTPUT_SNAPSHOT_COMPLETE),
            {snapshot.navigationEventWatermark, m_recording.instance.value,
             completed.completion.timelineValue, snapshot.watermarkInputIdentity,
             snapshot.watermarkApplicationIteration, snapshot.contentGeneration,
             snapshot.targetPoolGeneration, snapshot.targetSlot,
             snapshot.targetSlotGeneration, snapshot.targetGeneration,
             snapshot.imageGeneration, snapshot.executionContextGeneration});
      }
    }
  }
  return m_state;
}

std::optional<VulkanCompletedPqOutput> VulkanPqOutputExecutor::TakeCompleted() noexcept
{
  if (!m_completed)
    return std::nullopt;
  auto result = std::move(m_completed);
  m_completed.reset();
  return result;
}
} // namespace KODI::RENDERING::VULKAN
