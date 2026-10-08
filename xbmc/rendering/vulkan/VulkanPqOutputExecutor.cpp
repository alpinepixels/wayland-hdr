#include "VulkanPqOutputExecutor.h"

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
  m_outputLease = {};
  m_request.sourceLease = {};
}

void VulkanPqOutputExecutor::ContainIssued() noexcept
{
  if (m_outputLease.IsValid())
    static_cast<void>(m_outputLease.RetireComplete());
  m_outputLease = {};
  m_request.sourceLease = {};
  m_state = VulkanPqOutputExecutorStatus::CONTAINED;
}

VulkanPqOutputExecutorStatus VulkanPqOutputExecutor::Execute(
    VulkanPqOutputRequest request) noexcept
{
  const bool stateReady = m_state == VulkanPqOutputExecutorStatus::COMPLETE;
  const bool runtimeIdentityValid = m_candidate.IsValid() && m_runtimeGeneration != 0;
  const bool authoritiesPresent = m_sourcePool && m_outputPool && m_commandPool && m_completion &&
                                  m_pipeline;
  const bool sourceViewValid = request.sourceView.IsValid();
  const auto leasedSourceView = request.sourceLease.IsValid() ? request.sourceLease.View()
                                                               : VulkanCompositionTargetView{};
  const bool sourceLeaseViewMatch = sourceViewValid && leasedSourceView.IsValid() &&
                                    leasedSourceView.identity == request.sourceView.identity &&
                                    leasedSourceView.image == request.sourceView.image &&
                                    leasedSourceView.imageView == request.sourceView.imageView &&
                                    leasedSourceView.format == request.sourceView.format &&
                                    leasedSourceView.extent.width == request.sourceView.extent.width &&
                                    leasedSourceView.extent.height == request.sourceView.extent.height &&
                                    leasedSourceView.layout == request.sourceView.layout;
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
      !request.sourceLease.IsValid() || !sourceViewValid || !sourceLeaseViewMatch ||
      !sourceIdentityMatch ||
      !sourceLayoutValid || !sourceFormatValid || !modeValid || !outputContractValid ||
      !extentMatch || !targetFormatValid || !transformValid || !descriptorValid ||
      !generationsValid || !sourceAuthorityMatch || !outputAuthorityMatch || !pipelineMatch ||
      m_outputLease.IsValid() || m_completed)
    return VulkanPqOutputExecutorStatus::INVALID_INPUT;

  m_request = std::move(request);
  const auto acquired = m_outputPool->Acquire(m_outputLease);
  if (acquired != VulkanOutputTargetPoolStatus::ACQUIRED)
  {
    ReleasePreIssue();
    return VulkanPqOutputExecutorStatus::OUTPUT_NOT_AVAILABLE;
  }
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

  if (m_commandPool->Begin(m_recording, m_executionContext) != VulkanCommandBeginStatus::SUCCESS)
  {
    ReleasePreIssue();
    return VulkanPqOutputExecutorStatus::COMMAND_BEGIN_FAILED;
  }
  const auto output = m_outputLease.View();
  if (!m_sourcePool->RecordLayoutBarrier(m_request.sourceLease, m_recording.commandBuffer,
                                         VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                         VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) ||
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

  if (!m_sourcePool->RecordLayoutBarrier(m_request.sourceLease, m_recording.commandBuffer,
                                         VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                         VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL) ||
      !m_outputPool->RecordLayoutBarrier(m_outputLease, m_recording.commandBuffer,
                                         VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                         VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) ||
      m_commandPool->End(m_recording, m_executionContext) != VulkanCommandEndStatus::SUCCESS)
  {
    ReleasePreIssue();
    return VulkanPqOutputExecutorStatus::COMMAND_END_FAILED;
  }
  if (m_commandPool->Submit(m_recording, m_executionContext, *m_completion, m_token) !=
      VulkanCommandSubmitStatus::SUCCESS)
  {
    ContainIssued();
    return VulkanPqOutputExecutorStatus::SUBMIT_FAILED;
  }
  if (m_outputLease.MarkSubmitted(m_token) != VulkanOutputTargetPoolStatus::PENDING)
  {
    ContainIssued();
    return VulkanPqOutputExecutorStatus::MARKER_FAILED;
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
  auto view = m_outputLease.View();
  view.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  VulkanCompletedPqOutput output{std::move(m_outputLease), view,
                                 m_request.sourceView.identity, m_request.videoSourceIdentity,
                                 m_executionContext,
                                 m_candidate, m_runtimeGeneration,
                                 m_request.transform.transfer, m_request.transform.primaries,
                                 m_request.transform.range,
                                 VulkanPqOutputAlphaContract::OPAQUE, m_outputEnvelope,
                                 m_request.outputTransformGeneration, m_token};
  static_cast<void>(m_request.sourceLease.ReleaseCompleted());
  m_request.sourceLease = {};
  m_completed.emplace(std::move(output));
  m_state = VulkanPqOutputExecutorStatus::COMPLETE;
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
