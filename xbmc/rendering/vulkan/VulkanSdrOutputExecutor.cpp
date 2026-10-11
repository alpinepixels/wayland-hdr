#include "VulkanSdrOutputExecutor.h"
#include "utils/VulkanDiagnosticControl.h"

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
  const bool stateReady = m_state == VulkanSdrOutputExecutorStatus::COMPLETE;
  const bool outputLeaseAvailable = !m_outputLease.IsValid();
  const bool noCompletedOutput = !m_completed.has_value();
  const bool authoritiesPresent = m_sourcePool && m_outputPool && m_commandPool && m_completion &&
                                  m_pipeline;
  const bool executionContextValid = m_executionContext.IsValid();
  const bool sourceLeaseValid = request.sourceLease.IsValid();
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
  const bool sourceAuthorityMatch = authoritiesPresent &&
                                    m_sourcePool->ExecutionContext() == m_executionContext &&
                                    m_sourcePool->CompletionAuthority() == m_completion;
  const bool outputAuthorityMatch = authoritiesPresent &&
                                    m_outputPool->ExecutionContext() == m_executionContext &&
                                    m_outputPool->CompletionAuthority() == m_completion;
  const bool pipelineMatch = authoritiesPresent &&
                             m_pipeline->ExecutionContext() == m_executionContext &&
                             m_pipeline->ColorFormat() == m_outputPool->Format();
  const bool validInput = stateReady && outputLeaseAvailable && noCompletedOutput &&
                          authoritiesPresent && executionContextValid && sourceLeaseValid &&
                          sourceViewValid && sourceViewContextMatch && sourceLayoutValid &&
                          sourceExtentMatch && sourceEnvelopeKnown &&
                          sourceEnvelopeGenerationMatch && transformValid && transformModeValid &&
                          transformEncodingValid && transformDepthValid &&
                          bt1886ParametersValid &&
                          outputTransformGenerationValid && realizationGenerationValid &&
                          descriptorValid && sourceAuthorityMatch && outputAuthorityMatch &&
                          pipelineMatch;
  if (!validInput)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-SDR-OUTPUT EXECUTE_ADMISSION result=INVALID_INPUT(4) state={} stateReady={} "
        "outputLeaseAvailable={} noCompletedOutput={} authoritiesPresent={} "
        "executionContextValid={} sourceLeaseValid={} sourceViewValid={} "
        "sourceViewContextMatch={} sourceLayoutValid={} sourceExtentMatch={} "
        "sourceEnvelopeKnown={} sourceEnvelopeGenerationMatch={} transformValid={} "
        "transformModeValid={} transformEncodingValid={} transformDepthValid={} "
        "bt1886ParametersValid={} "
        "outputTransformGenerationValid={} realizationGenerationValid={} descriptorValid={} "
        "sourceAuthorityMatch={} outputAuthorityMatch={} pipelineMatch={} "
        "sourceTargetGeneration={} sourceImageGeneration={} sourceExtent={}x{} "
        "outputExtent={}x{} sourceLayout={} sourceFormat={} transformMode={} "
        "transformEncoding={} transformDepth={} outputTransformGeneration={} "
        "realizationGeneration={} waitCount=0 signalCount=0",
        static_cast<int>(m_state), stateReady, outputLeaseAvailable, noCompletedOutput,
        authoritiesPresent, executionContextValid, sourceLeaseValid, sourceViewValid,
        sourceViewContextMatch, sourceLayoutValid, sourceExtentMatch, sourceEnvelopeKnown,
        sourceEnvelopeGenerationMatch, transformValid, transformModeValid, transformEncodingValid,
        transformDepthValid, bt1886ParametersValid, outputTransformGenerationValid,
        realizationGenerationValid,
        descriptorValid, sourceAuthorityMatch, outputAuthorityMatch, pipelineMatch,
        request.sourceView.identity.targetGeneration, request.sourceView.identity.imageGeneration,
        request.sourceView.extent.width, request.sourceView.extent.height,
        m_outputPool ? m_outputPool->Extent().width : 0,
        m_outputPool ? m_outputPool->Extent().height : 0,
        static_cast<int>(request.sourceView.layout), static_cast<int>(request.sourceView.format),
        static_cast<int>(request.transform.inputMode), static_cast<int>(request.transform.surfaceEncoding),
        request.transform.channelDepth, request.outputTransformGeneration,
        request.realizationGeneration);
    return VulkanSdrOutputExecutorStatus::INVALID_INPUT;
  }

  m_request = std::move(request);
  const auto outputAcquire = m_outputPool->Acquire(m_outputLease);
  if (outputAcquire != VulkanOutputTargetPoolStatus::ACQUIRED)
  {
    ReleasePreIssue();
    return VulkanSdrOutputExecutorStatus::OUTPUT_NOT_AVAILABLE;
  }

  if (m_commandPool->Begin(m_recording, m_executionContext, m_commandOrigin) !=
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
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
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
              m_request.realizationGeneration,
              m_request.sourceView.identity.targetGeneration,
              m_request.sourceView.identity.imageGeneration,
              static_cast<int>(m_request.sourceView.format),
              static_cast<int>(m_request.sourceView.layout),
              m_request.sourceView.extent.width, m_request.sourceView.extent.height,
              output.handle.poolGeneration, output.handle.slot,
              output.handle.slotGeneration, output.handle.targetGeneration,
              output.handle.imageGeneration, output.extent.width, output.extent.height,
              static_cast<int>(output.format), static_cast<int>(m_request.transform.encoding),
              static_cast<int>(m_request.transform.transfer),
              static_cast<int>(m_request.transform.primaries),
              static_cast<int>(m_request.transform.range), m_request.transform.channelDepth,
              bt1886Parameters->normalizedBlack, bt1886Parameters->normalizedWhite,
              bt1886Parameters->a, bt1886Parameters->b,
              m_request.transform.sdrReferenceWhiteNits,
              reinterpret_cast<uintptr_t>(m_pipeline));
  }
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
                                          0,
                                          bt1886Parameters->a,
                                          bt1886Parameters->b};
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
                                  std::nullopt,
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
