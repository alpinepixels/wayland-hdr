#include "VulkanSdrOutputExecutor.h"

#include "VulkanGuiNavigationTrace.h"
#include "utils/FlightRecorder.h"
#include "utils/VideoDiagnosticControl.h"
#include "utils/log.h"

#include <atomic>

namespace KODI::RENDERING::VULKAN
{
namespace
{
std::atomic<uint64_t> g_lastSdrRealizationDiagnosticGeneration{0};
}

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
  if (m_request.pendingSourceRead.IsValid())
    static_cast<void>(m_request.pendingSourceRead.ReleaseUnsubmitted());
  if (m_request.sourceLease.IsValid())
    static_cast<void>(m_request.sourceLease.ReleaseCompleted());
  m_outputLease = {};
  m_request.sourceLease = {};
}

void VulkanSdrOutputExecutor::ContainIssued() noexcept
{
  if (m_outputLease.IsValid())
    static_cast<void>(m_outputLease.RetireComplete());
  if (m_request.pendingSourceRead.IsValid())
    m_request.pendingSourceRead.ContainAfterUncertainUse();
  m_outputLease = {};
  m_request.sourceLease = {};
  m_state = VulkanSdrOutputExecutorStatus::CONTAINED;
}

VulkanSdrOutputExecutorStatus VulkanSdrOutputExecutor::Execute(
    VulkanSdrOutputRequest request,
    uint64_t diagnosticOpportunityIdentity) noexcept
{
  m_originOpportunityIdentity = diagnosticOpportunityIdentity
                                    ? diagnosticOpportunityIdentity
                                    : KODI::UTILS::CurrentFlightDiagnosticOpportunityIdentity();
  const bool stateReady = m_state == VulkanSdrOutputExecutorStatus::COMPLETE;
  const bool outputLeaseAvailable = !m_outputLease.IsValid();
  const bool noCompletedOutput = !m_completed.has_value();
  const bool authoritiesPresent = m_sourcePool && m_outputPool && m_commandPool && m_completion &&
                                  m_pipeline;
  const bool executionContextValid = m_executionContext.IsValid();
  const bool sourceLeaseValid = request.sourceLease.IsValid();
  const bool pendingReadValid = request.pendingSourceRead.IsValid();
  const bool sourceViewValid = request.sourceView.IsValid();
  const bool sourceViewContextMatch = sourceViewValid &&
                                      request.sourceView.identity.executionContext == m_executionContext;
  const bool sourceLayoutValid =
      request.sourceView.layout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  const bool sourceExtentMatch = m_outputPool &&
                                 request.sourceView.extent.width == m_outputPool->Extent().width &&
                                 request.sourceView.extent.height == m_outputPool->Extent().height;
  const bool sourceEnvelopeKnown = request.sourceEnvelope.IsKnown();
  const bool sourceEnvelopeGenerationMatch =
      request.sourceEnvelope.IsAssociatedWith(request.sourceView.identity.targetGeneration);
  const bool transformValid = request.transform.IsValid();
  const bool transformSourceMatches = !pendingReadValid ||
      (transformValid && request.transform.inputTarget == request.sourceView.identity &&
       request.transform.inputExecutionContext == m_executionContext &&
       request.transform.inputExtent.width == request.sourceView.extent.width &&
       request.transform.inputExtent.height == request.sourceView.extent.height &&
       request.transform.inputFormat == request.sourceView.format &&
       request.transform.inputLayout == request.sourceView.layout);
  const bool transformModeValid =
      request.transform.inputMode == VulkanCompositionWorkingMode::SDR_LINEAR_BT709;
  const bool transformEncodingValid =
      request.transform.surfaceEncoding == KODI::VIDEO::OutputSurfaceEncoding::SDR;
  const bool transformDepthValid = request.transform.channelDepth == 8;
  const auto bt1886Parameters = ResolveVulkanSdrBt1886Parameters(request.transform);
  const bool bt1886ParametersValid = bt1886Parameters.has_value();
  const bool outputTransformGenerationValid = request.outputTransformGeneration != 0;
  const bool realizationGenerationValid = request.realizationGeneration != 0;
  const bool descriptorValid = request.descriptorSet != VK_NULL_HANDLE;
  const bool sourceIdentityValid =
      !request.videoSourceIdentity || request.videoSourceIdentity->IsPresentationAdmissible();
  const bool workTicketValid =
      !request.workTicket ||
      (request.videoSourceIdentity && request.workTicket->IsValid() &&
       request.workTicket->source == *request.videoSourceIdentity);
  const bool fieldOperationValid =
      !request.fieldOutputOperation ||
      (request.videoSourceIdentity && request.workTicket &&
       request.fieldOutputOperation->IsValid() &&
       request.fieldOutputOperation->source == *request.videoSourceIdentity &&
       request.fieldOutputOperation->runtimeGeneration == request.workTicket->runtimeGeneration &&
       request.fieldOutputOperation->rendererExecutionGeneration ==
           request.workTicket->rendererExecutionGeneration);
  const bool sourceAuthorityMatch = authoritiesPresent &&
                                    m_sourcePool->ExecutionContext() == m_executionContext &&
                                    m_sourcePool->CompletionAuthority() == m_completion;
  const bool sourceOwnershipMatches = authoritiesPresent &&
      sourceLeaseValid != pendingReadValid &&
      (sourceLeaseValid
           ? request.sourceLease.Identity() == request.sourceView.identity &&
                 request.sourceLease.View().image == request.sourceView.image
           : request.pendingSourceRead.Identity() == request.sourceView.identity &&
                 request.pendingSourceRead.Dependency().IsValid() &&
                 request.pendingSourceRead.Dependency().Token().executionContext ==
                     m_executionContext &&
                 request.pendingSourceRead.Dependency().Token().queue ==
                     m_completion->QueueCoordinate() &&
                 request.pendingSourceRead.Dependency().Token().semaphore ==
                     m_completion->Semaphore());
  const bool outputAuthorityMatch = authoritiesPresent &&
                                    m_outputPool->ExecutionContext() == m_executionContext &&
                                    m_outputPool->CompletionAuthority() == m_completion;
  const bool pipelineMatch = authoritiesPresent &&
                             m_pipeline->ExecutionContext() == m_executionContext &&
                             m_pipeline->ColorFormat() == m_outputPool->Format();
  const bool validInput = stateReady && outputLeaseAvailable && noCompletedOutput &&
                          authoritiesPresent && executionContextValid && sourceOwnershipMatches &&
                          sourceViewValid && sourceViewContextMatch && sourceLayoutValid &&
                          sourceExtentMatch && sourceEnvelopeKnown &&
                          sourceEnvelopeGenerationMatch && transformSourceMatches && transformModeValid &&
                          transformEncodingValid && transformDepthValid &&
                          bt1886ParametersValid &&
                          outputTransformGenerationValid && realizationGenerationValid &&
                          descriptorValid && sourceIdentityValid && workTicketValid &&
                          fieldOperationValid && sourceAuthorityMatch && outputAuthorityMatch &&
                          pipelineMatch;
  if (!validInput)
  {
    if (KODI::UTILS::FlightRecorderIsEnabled() &&
        KODI::UTILS::FlightGuiNavigationSnapshotTraceEnabled() &&
        request.guiContentIdentity &&
        KODI::UTILS::ShouldRecordFlightGuiNavigationSnapshotSample(
            KODI::UTILS::FlightGuiNavigationTraceStage::OUTPUT_REJECT,
            MakeFlightGuiNavigationSnapshotIdentity(*request.guiContentIdentity)))
    {
      const auto snapshot = MakeFlightGuiNavigationSnapshotIdentity(*request.guiContentIdentity);
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::VULKAN_OUTPUT, KODI::UTILS::FlightEvent::REJECT,
          static_cast<uint16_t>(VulkanSdrOutputExecutorStatus::INVALID_INPUT),
          static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::
                                    GUI_NAVIGATION_OUTPUT_SUBMIT),
          {snapshot.navigationEventWatermark, snapshot.watermarkInputIdentity,
           snapshot.watermarkApplicationIteration, snapshot.contentGeneration,
           snapshot.targetPoolGeneration, snapshot.targetSlot, snapshot.targetSlotGeneration,
           snapshot.targetGeneration, snapshot.imageGeneration,
           snapshot.executionContextGeneration,
           static_cast<uint64_t>(VulkanSdrOutputExecutorStatus::INVALID_INPUT), 0});
    }
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-SDR-OUTPUT EXECUTE_ADMISSION result=INVALID_INPUT(4) state={} stateReady={} "
        "outputLeaseAvailable={} noCompletedOutput={} authoritiesPresent={} "
        "executionContextValid={} sourceLeaseValid={} pendingReadValid={} "
        "sourceOwnershipMatches={} sourceViewValid={} "
        "sourceViewContextMatch={} sourceLayoutValid={} sourceExtentMatch={} "
        "sourceEnvelopeKnown={} sourceEnvelopeGenerationMatch={} transformValid={} "
        "transformSourceMatches={} "
        "transformModeValid={} transformEncodingValid={} transformDepthValid={} "
        "bt1886ParametersValid={} "
        "outputTransformGenerationValid={} realizationGenerationValid={} descriptorValid={} "
        "sourceAuthorityMatch={} outputAuthorityMatch={} pipelineMatch={} "
        "sourceTargetGeneration={} sourceImageGeneration={} sourceExtent={}x{} "
        "outputExtent={}x{} sourceLayout={} sourceFormat={} transformMode={} "
        "transformEncoding={} transformDepth={} outputTransformGeneration={} "
        "realizationGeneration={} waitCount=0 signalCount=0",
        static_cast<int>(m_state), stateReady, outputLeaseAvailable, noCompletedOutput,
        authoritiesPresent, executionContextValid, sourceLeaseValid, pendingReadValid,
        sourceOwnershipMatches, sourceViewValid, sourceViewContextMatch, sourceLayoutValid,
        sourceExtentMatch, sourceEnvelopeKnown, sourceEnvelopeGenerationMatch, transformValid,
        transformSourceMatches, transformModeValid, transformEncodingValid, transformDepthValid,
        bt1886ParametersValid, outputTransformGenerationValid, realizationGenerationValid,
        descriptorValid, sourceAuthorityMatch, outputAuthorityMatch, pipelineMatch,
        request.sourceView.identity.targetGeneration, request.sourceView.identity.imageGeneration,
        request.sourceView.extent.width, request.sourceView.extent.height,
        m_outputPool ? m_outputPool->Extent().width : 0,
        m_outputPool ? m_outputPool->Extent().height : 0,
        static_cast<int>(request.sourceView.layout), static_cast<int>(request.sourceView.format),
        static_cast<int>(request.transform.inputMode),
        static_cast<int>(request.transform.surfaceEncoding), request.transform.channelDepth,
        request.outputTransformGeneration, request.realizationGeneration);
    if (KODI::UTILS::FlightRecorderIsEnabled())
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::SDR_OUTPUT_LIFECYCLE,
          KODI::UTILS::FlightEvent::REJECT,
          static_cast<uint16_t>(VulkanSdrOutputExecutorStatus::INVALID_INPUT), 11,
          {m_originOpportunityIdentity, diagnosticOpportunityIdentity, 0,
           static_cast<uint64_t>(m_state), static_cast<uint64_t>(m_state),
           request.sourceView.identity.poolGeneration, request.sourceView.identity.slot,
           request.sourceView.identity.slotGeneration,
           request.sourceView.identity.targetGeneration, 0, 0, 0});
    return VulkanSdrOutputExecutorStatus::INVALID_INPUT;
  }

  m_request = std::move(request);
  m_token = {};
  m_completionDependency = {};
  const auto outputAcquire = m_outputPool->Acquire(m_outputLease);
  if (outputAcquire != VulkanOutputTargetPoolStatus::ACQUIRED)
  {
    ReleasePreIssue();
    return VulkanSdrOutputExecutorStatus::OUTPUT_NOT_AVAILABLE;
  }

  if (m_commandPool->Begin(m_recording, m_executionContext, m_commandOrigin,
                           KODI::UTILS::FlightVulkanCommandStage::SDR_OUTPUT) !=
      VulkanCommandBeginStatus::SUCCESS)
  {
    ReleasePreIssue();
    return VulkanSdrOutputExecutorStatus::COMMAND_BEGIN_FAILED;
  }

  const auto output = m_outputLease.View();
  const uint64_t previousRealizationGeneration =
      g_lastSdrRealizationDiagnosticGeneration.exchange(m_request.realizationGeneration,
                                                        std::memory_order_relaxed);
  if (previousRealizationGeneration != m_request.realizationGeneration)
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-SDR-REALIZATION-DIAG realizationGeneration={} sourceTargetGeneration={} "
        "sourceImageGeneration={} sourceFormat={} sourceLayout={} sourceExtent={}x{} "
        "compositionTransfer=LINEAR outputPoolGeneration={} outputSlot={} "
        "outputSlotGeneration={} outputTargetGeneration={} outputImageGeneration={} "
        "outputExtent={}x{} outputVkFormat={} outputEncoding={} outputTransfer={} "
        "outputPrimaries={} outputRange={} outputDepth={} "
        "clamp=MAX_LINEAR_ZERO_then_LEGAL_CODE_RANGE scale=BT1886_DELINEARIZE "
        "bt1886Black={} bt1886White={} bt1886A={} bt1886B={} "
        "referenceWhiteNits={} "
        "dither=ORDERED_2x2_PHASE outputPipeline={} shader=vulkan_sdr_output.frag "
        "swapchainFormat=reported_at_native_presentation_boundary",
        m_request.realizationGeneration, m_request.sourceView.identity.targetGeneration,
        m_request.sourceView.identity.imageGeneration,
        static_cast<int>(m_request.sourceView.format),
        static_cast<int>(m_request.sourceView.layout), m_request.sourceView.extent.width,
        m_request.sourceView.extent.height, output.handle.poolGeneration, output.handle.slot,
        output.handle.slotGeneration, output.handle.targetGeneration, output.handle.imageGeneration,
        output.extent.width, output.extent.height, static_cast<int>(output.format),
        static_cast<int>(m_request.transform.encoding),
        static_cast<int>(m_request.transform.transfer),
        static_cast<int>(m_request.transform.primaries),
        static_cast<int>(m_request.transform.range), m_request.transform.channelDepth,
        bt1886Parameters->normalizedBlack, bt1886Parameters->normalizedWhite, bt1886Parameters->a,
        bt1886Parameters->b, m_request.transform.sdrReferenceWhiteNits,
        reinterpret_cast<uintptr_t>(m_pipeline));
  }
  const bool sourceReadBarrier = pendingReadValid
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
                                          0,
                                          bt1886Parameters->a,
                                          bt1886Parameters->b};
  m_api.pushConstants(m_recording.commandBuffer, m_pipeline->Layout(), VK_SHADER_STAGE_FRAGMENT_BIT,
                      0, sizeof(push), &push);
  m_api.draw(m_recording.commandBuffer, 3, 1, 0, 0);
  m_api.endRendering(m_recording.commandBuffer);

  const bool sourceRestoreBarrier = pendingReadValid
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
    return VulkanSdrOutputExecutorStatus::COMMAND_END_FAILED;
  }

  VulkanTimelineSemaphoreWait timelineWait;
  VulkanCommandSubmitSynchronization synchronization;
  if (pendingReadValid)
  {
    timelineWait = {&m_request.pendingSourceRead.Dependency(),
                    VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT};
    synchronization.timelineWaits = &timelineWait;
    synchronization.timelineWaitCount = 1;
  }
  const auto submitStatus = pendingReadValid
      ? m_commandPool->Submit(m_recording, m_executionContext, *m_completion, synchronization,
                              m_token, m_completionDependency)
      : m_commandPool->Submit(m_recording, m_executionContext, *m_completion, m_token,
                              m_completionDependency);
  if (submitStatus != VulkanCommandSubmitStatus::SUCCESS)
  {
    ContainIssued();
    return VulkanSdrOutputExecutorStatus::SUBMIT_FAILED;
  }
  if (pendingReadValid && m_request.pendingSourceRead.MarkSubmitted(m_completionDependency) !=
                              VulkanCompositionTargetPoolStatus::PENDING)
  {
    ContainIssued();
    return VulkanSdrOutputExecutorStatus::MARKER_FAILED;
  }
  if (pendingReadValid)
  {
    const auto& target = m_request.pendingSourceRead.Identity();
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::VULKAN_OUTPUT, KODI::UTILS::FlightEvent::SUBMIT, 1,
        static_cast<uint16_t>(KODI::UTILS::FlightSdrOutputReason::SUBMITTED_WITH_PENDING_SOURCE),
        {m_recording.instance.value, target.poolGeneration, target.slot,
         target.slotGeneration, target.targetGeneration,
         m_request.pendingSourceRead.Dependency().Token().timelineValue,
         m_token.timelineValue, m_executionContext.contextGeneration,
         m_outputLease.Handle().poolGeneration, m_outputLease.Handle().slot,
         m_outputLease.Handle().slotGeneration, m_outputLease.Handle().targetGeneration});
  }
  if (m_outputLease.MarkSubmitted(m_token) != VulkanOutputTargetPoolStatus::PENDING)
  {
    ContainIssued();
    return VulkanSdrOutputExecutorStatus::MARKER_FAILED;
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
  m_state = VulkanSdrOutputExecutorStatus::PENDING;
  if (KODI::UTILS::FlightRecorderIsEnabled())
  {
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::SDR_OUTPUT_LIFECYCLE,
        KODI::UTILS::FlightEvent::SUBMIT,
        static_cast<uint16_t>(m_state), 11,
        {m_originOpportunityIdentity, diagnosticOpportunityIdentity,
         m_recording.instance.value, static_cast<uint64_t>(stateReady),
         static_cast<uint64_t>(m_state), output.handle.poolGeneration, output.handle.slot,
         output.handle.slotGeneration, output.handle.targetGeneration,
         m_token.timelineValue, m_request.sourceView.identity.targetGeneration,
         static_cast<uint64_t>(m_request.pendingSourceRead.IsValid())});
    const auto& source = m_request.sourceView.identity;
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::SDR_OUTPUT_LIFECYCLE,
        KODI::UTILS::FlightEvent::STATE, 0,
        static_cast<uint16_t>(KODI::UTILS::FlightSdrOutputReason::EXECUTOR_SOURCE_IDENTITY),
        {m_originOpportunityIdentity, diagnosticOpportunityIdentity,
         m_recording.instance.value, source.poolGeneration, source.slot,
         source.slotGeneration, source.targetGeneration, source.imageGeneration,
         source.executionContext.contextGeneration, m_token.timelineValue,
         m_request.outputTransformGeneration,
         static_cast<uint64_t>(m_request.pendingSourceRead.IsValid())});
  }
  return VulkanSdrOutputExecutorStatus::SUCCESS;
}

VulkanSdrOutputExecutorStatus VulkanSdrOutputExecutor::Reconcile(
    uint64_t diagnosticOpportunityIdentity) noexcept
{
  const auto before = m_state;
  const auto target = DiagnosticTargetHandle();
  const bool dependentReadBefore = m_request.pendingSourceRead.IsValid();
  const auto sourceIdentity = dependentReadBefore ? m_request.pendingSourceRead.Identity()
                                                  : m_request.sourceView.identity;
  const auto sourceStateBefore = m_sourcePool && sourceIdentity.IsValid()
                                     ? m_sourcePool->State(sourceIdentity.slot)
                                     : VulkanCompositionTargetSlotState::FREE;
  const auto readCountBefore = m_sourcePool && sourceIdentity.IsValid()
                                   ? m_sourcePool->DependentReadCount(sourceIdentity)
                                   : std::nullopt;
  bool pollAttempted = false;
  VulkanCommandPollStatus command = VulkanCommandPollStatus::INVALID_COMMAND;
  const auto emit = [&](VulkanSdrOutputExecutorStatus result,
                        VulkanCommandPollStatus pollResult) noexcept {
    if (KODI::UTILS::FlightRecorderIsEnabled())
    {
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::SDR_OUTPUT_LIFECYCLE,
          result == VulkanSdrOutputExecutorStatus::PENDING
              ? KODI::UTILS::FlightEvent::DEFER : KODI::UTILS::FlightEvent::STATE,
          static_cast<uint16_t>(result),
          static_cast<uint16_t>(KODI::UTILS::FlightSdrOutputReason::EXECUTOR_RECONCILE),
          {m_originOpportunityIdentity, diagnosticOpportunityIdentity,
           m_recording.instance.value, static_cast<uint64_t>(before),
           static_cast<uint64_t>(pollAttempted), static_cast<uint64_t>(pollResult),
           static_cast<uint64_t>(m_state), m_token.timelineValue,
           target.poolGeneration, target.slot, target.slotGeneration,
           target.targetGeneration});
      const auto sourceStateAfter = m_sourcePool && sourceIdentity.IsValid()
                                        ? m_sourcePool->State(sourceIdentity.slot)
                                        : VulkanCompositionTargetSlotState::FREE;
      const auto readCountAfter = m_sourcePool && sourceIdentity.IsValid()
                                      ? m_sourcePool->DependentReadCount(sourceIdentity)
                                      : std::nullopt;
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::SDR_OUTPUT_LIFECYCLE,
          KODI::UTILS::FlightEvent::STATE,
          static_cast<uint16_t>(m_request.pendingSourceRead.IsValid()),
          static_cast<uint16_t>(KODI::UTILS::FlightSdrOutputReason::DEPENDENT_READ_STATE),
          {m_originOpportunityIdentity, diagnosticOpportunityIdentity,
           sourceIdentity.poolGeneration, sourceIdentity.slot,
           sourceIdentity.slotGeneration, sourceIdentity.targetGeneration,
           static_cast<uint64_t>(sourceStateBefore), static_cast<uint64_t>(sourceStateAfter),
           readCountBefore ? *readCountBefore : UINT64_MAX,
           readCountAfter ? *readCountAfter : UINT64_MAX,
           static_cast<uint64_t>(dependentReadBefore),
           static_cast<uint64_t>(m_request.pendingSourceRead.IsValid())});
    }
  };
  if (m_state != VulkanSdrOutputExecutorStatus::PENDING)
  {
    emit(m_state, VulkanCommandPollStatus::INVALID_COMMAND);
    return m_state;
  }
  // Both the dependent source read and output target have independent completion
  // obligations. Inspect them before consuming the command-pool slot: Poll() of a
  // COMPLETE command releases that slot exactly once. A transient PENDING result
  // from either target must not turn a submitted, owned command into CONTAINED or
  // leave the executor retrying an already-released command identity.
  const bool dependentRead = m_request.pendingSourceRead.IsValid();
  const auto sourcePoll = dependentRead ? m_sourcePool->Poll()
                                        : VulkanCompositionTargetPoolStatus::COMPLETE;
  const auto sourceState = dependentRead
      ? m_sourcePool->State(m_request.pendingSourceRead.Identity().slot)
      : VulkanCompositionTargetSlotState::COMPLETE;
  const bool sourceComplete = !dependentRead ||
      (sourcePoll != VulkanCompositionTargetPoolStatus::CONTAINED &&
       sourceState == VulkanCompositionTargetSlotState::COMPLETE);

  const auto outputHandle = m_outputLease.Handle();
  const bool outputHandleCurrent = m_outputPool->IsExactHandleCurrent(outputHandle);
  const auto outputState = outputHandleCurrent
      ? m_outputPool->State(outputHandle.slot) : VulkanOutputTargetState::RETIRING;
  // A target may have reached COMPLETE on an earlier owner observation while the
  // command slot itself was still PENDING. Treat that exact COMPLETE target as
  // complete without polling a non-PENDING target a second time.
  const auto outputPoll = !outputHandleCurrent ? VulkanOutputTargetPoolStatus::INVALID_HANDLE
      : outputState == VulkanOutputTargetState::COMPLETE ? VulkanOutputTargetPoolStatus::COMPLETE
      : outputState == VulkanOutputTargetState::PENDING ? m_outputPool->Poll(outputHandle)
                                                      : VulkanOutputTargetPoolStatus::INVALID_HANDLE;
  const bool sourceFault = dependentRead &&
      (sourcePoll == VulkanCompositionTargetPoolStatus::CONTAINED ||
       (sourceState != VulkanCompositionTargetSlotState::PENDING &&
        sourceState != VulkanCompositionTargetSlotState::COMPLETE));
  const bool outputFault = outputPoll != VulkanOutputTargetPoolStatus::PENDING &&
                           outputPoll != VulkanOutputTargetPoolStatus::COMPLETE;
  if (!sourceFault && !outputFault &&
      ((dependentRead && sourceState == VulkanCompositionTargetSlotState::PENDING) ||
       outputPoll == VulkanOutputTargetPoolStatus::PENDING))
  {
    // No command slot has been polled/released. Reconcile when its exact
    // prerequisite completion changes, not by manufacturing new submissions.
    emit(m_state, VulkanCommandPollStatus::PENDING);
    return m_state;
  }

  pollAttempted = true;
  command = m_commandPool->Poll(m_recording, m_executionContext);
  if (command == VulkanCommandPollStatus::PENDING)
  {
    emit(m_state, command);
    return m_state;
  }
  const bool committedSource = dependentRead ||
      (command == VulkanCommandPollStatus::COMPLETE &&
       m_sourcePool->CommitLayout(m_request.sourceLease,
                                  VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                  VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL));
  const bool committedOutput = command == VulkanCommandPollStatus::COMPLETE && sourceComplete &&
      outputPoll == VulkanOutputTargetPoolStatus::COMPLETE && committedSource &&
      m_outputPool->CommitLayout(m_outputLease, m_outputLease.View().layout,
                                 VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  if (command != VulkanCommandPollStatus::COMPLETE || !sourceComplete ||
      outputPoll != VulkanOutputTargetPoolStatus::COMPLETE || !committedSource ||
      !committedOutput)
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGERROR,
        "VULKAN-SDR-OUTPUT reconcile=TERMINAL reason=EXACT_DEPENDENCY_REJECTED "
        "command={} dependentRead={} sourcePoll={} sourceState={} sourceComplete={} "
        "outputPoll={} outputState={} outputHandleCurrent={} "
        "sourceLayoutCommitted={} outputLayoutCommitted={} token={} target={}:{}:{}:{}",
        static_cast<int>(command), dependentRead, static_cast<int>(sourcePoll),
        static_cast<int>(sourceState), sourceComplete, static_cast<int>(outputPoll),
        static_cast<int>(outputState), outputHandleCurrent, committedSource, committedOutput,
        m_token.timelineValue, outputHandle.poolGeneration, outputHandle.slot,
        outputHandle.slotGeneration, outputHandle.targetGeneration);
    ContainIssued();
    emit(m_state, command);
    return m_state;
  }
  // Prove the dependent read released before transferring the output lease.
  // A failed read release must not destroy a moved output and contain its pool slot.
  if (m_request.pendingSourceRead.IsValid())
  {
    const auto target = m_request.pendingSourceRead.Identity();
    if (!m_request.pendingSourceRead.ReleaseCompleted())
    {
      KODI_VIDEO_DIAGNOSTIC_LOG(
          LOGERROR,
          "VULKAN-SDR-OUTPUT reconcile=TERMINAL reason=DEPENDENT_READ_RELEASE_REJECTED "
          "token={} source={}:{}:{}:{} sourceState={}",
          m_token.timelineValue, target.poolGeneration, target.slot, target.slotGeneration,
          target.targetGeneration, static_cast<int>(m_sourcePool->State(target.slot)));
      ContainIssued();
      emit(m_state, command);
      return m_state;
    }
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::VULKAN_OUTPUT, KODI::UTILS::FlightEvent::TRANSFER, 1,
        static_cast<uint16_t>(KODI::UTILS::FlightSdrOutputReason::DEPENDENT_READ_RELEASED),
        {m_recording.instance.value, target.poolGeneration, target.slot,
         target.slotGeneration, target.targetGeneration,
         m_token.timelineValue, m_executionContext.contextGeneration, 0, 0, 0, 0, 0});
  }
  else
  {
    static_cast<void>(m_request.sourceLease.ReleaseCompleted());
    m_request.sourceLease = {};
  }
  const auto completedView = m_outputLease.View();
  auto publishedView = completedView;
  publishedView.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  VulkanCompletedSdrOutput output{std::move(m_outputLease),
                                  publishedView,
                                  m_request.sourceView.identity,
                                  m_request.videoSourceIdentity,
                                  m_executionContext,
                                  m_request.outputTransformGeneration,
                                  m_request.realizationGeneration,
                                  m_token,
                                  m_request.guiContentIdentity,
                                  m_request.workTicket,
                                  m_request.fieldOutputOperation, {}};
  output.logicalComposition = VulkanLogicalCompositionContract{
      m_executionContext, m_request.transform.inputExtent, m_request.transform.inputFormat,
      m_request.transform.inputMode, m_request.transform.inputReferenceWhiteIsSdr,
      m_request.transform.inputPremultipliedAlpha};
  m_completed.emplace(std::move(output));
  m_state = VulkanSdrOutputExecutorStatus::COMPLETE;
  if (KODI::UTILS::FlightGuiNavigationSnapshotTraceEnabled() &&
      m_completed->guiContentIdentity &&
      KODI::UTILS::ShouldRecordFlightGuiNavigationSnapshotSample(
          KODI::UTILS::FlightGuiNavigationTraceStage::OUTPUT_COMPLETE,
          MakeFlightGuiNavigationSnapshotIdentity(*m_completed->guiContentIdentity)))
  {
    const auto& gui = *m_completed->guiContentIdentity;
    const auto& handle = m_completed->view.handle;
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::VULKAN_OUTPUT, KODI::UTILS::FlightEvent::COMPLETE,
        1,
        static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::GUI_NAVIGATION_OUTPUT_COMPLETE),
        {gui.navigationEventWatermark, gui.watermarkInputIdentity,
         gui.watermarkApplicationIteration, m_completed->completion.timelineValue,
         handle.poolGeneration, handle.slot, handle.slotGeneration, handle.targetGeneration,
         gui.contentGeneration, gui.target.targetGeneration, gui.imageGeneration,
         m_request.realizationGeneration});
    if (KODI::UTILS::FlightGuiNavigationSnapshotTraceEnabled())
    {
        const auto outputIdentity = MakeFlightGuiTargetResourceIdentity(handle);
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::VULKAN_OUTPUT, KODI::UTILS::FlightEvent::STATE,
          1,
          static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::GUI_NAVIGATION_OUTPUT_COMPLETE),
          {gui.navigationEventWatermark, m_recording.instance.value,
           m_completed->completion.timelineValue, outputIdentity.poolGeneration,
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
              m_completed->completion.timelineValue, outputIdentity));
      const auto snapshot = MakeFlightGuiNavigationSnapshotIdentity(gui);
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::VULKAN_OUTPUT, KODI::UTILS::FlightEvent::STATE,
          1,
          static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::
                                    GUI_NAVIGATION_OUTPUT_SNAPSHOT_COMPLETE),
          {snapshot.navigationEventWatermark, m_recording.instance.value,
           m_completed->completion.timelineValue, snapshot.watermarkInputIdentity,
           snapshot.watermarkApplicationIteration, snapshot.contentGeneration,
           snapshot.targetPoolGeneration, snapshot.targetSlot,
           snapshot.targetSlotGeneration, snapshot.targetGeneration,
           snapshot.imageGeneration, snapshot.executionContextGeneration});
    }
  }
  emit(m_state, command);
  return m_state;
}

std::optional<VulkanCompletedSdrOutput> VulkanSdrOutputExecutor::TakeCompleted(
    uint64_t diagnosticOpportunityIdentity) noexcept
{
  const auto before = m_state;
  const bool present = m_completed.has_value();
  const auto handle = present ? m_completed->view.handle : VulkanOutputTargetHandle{};
  if (!m_completed)
  {
    if (KODI::UTILS::FlightRecorderIsEnabled())
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::SDR_OUTPUT_LIFECYCLE,
          KODI::UTILS::FlightEvent::DEFER,
          static_cast<uint16_t>(m_state),
          static_cast<uint16_t>(KODI::UTILS::FlightSdrOutputReason::EXECUTOR_TAKE_COMPLETED),
          {m_originOpportunityIdentity, diagnosticOpportunityIdentity,
           m_recording.instance.value, static_cast<uint64_t>(before), 0, 0,
           static_cast<uint64_t>(m_state), handle.poolGeneration, handle.slot,
           handle.slotGeneration, handle.targetGeneration, m_token.timelineValue});
    return std::nullopt;
  }
  auto result = std::move(m_completed);
  m_completed.reset();
  if (KODI::UTILS::FlightRecorderIsEnabled())
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::SDR_OUTPUT_LIFECYCLE,
        KODI::UTILS::FlightEvent::TRANSFER, 1,
        static_cast<uint16_t>(KODI::UTILS::FlightSdrOutputReason::EXECUTOR_TAKE_COMPLETED),
        {m_originOpportunityIdentity, diagnosticOpportunityIdentity,
         m_recording.instance.value, static_cast<uint64_t>(before), 1,
         static_cast<uint64_t>(m_state), handle.poolGeneration, handle.slot,
         handle.slotGeneration, handle.targetGeneration, m_token.timelineValue,
         static_cast<uint64_t>(m_completed.has_value())});
  return result;
}
} // namespace KODI::RENDERING::VULKAN
