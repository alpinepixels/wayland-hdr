#include "VulkanPqWaylandPresentationExecutor.h"

#include "VulkanImageLayout.h"

namespace KODI::RENDERING::VULKAN
{
namespace
{
constexpr VkFormat PQ_FORMAT = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
constexpr VkImageLayout SOURCE_LAYOUT = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
}

bool IsVulkanPqPresentationCompatible(const VulkanCompletedPqOutput& output,
                                     const VulkanWaylandOutputRealization& realization,
                                     const VulkanWaylandSwapchain& swapchain) noexcept
{
  const auto contract = MakeVulkanWaylandPresentationFormatContract(realization);
  return output.IsValid() && output.view.format == PQ_FORMAT &&
         output.transfer == KODI::VIDEO::OutputColorTransfer::PQ &&
         output.primaries == KODI::VIDEO::OutputColorPrimaries::BT2020 &&
         output.alpha == VulkanPqOutputAlphaContract::OPAQUE &&
         realization.format == PQ_FORMAT &&
         realization.surfaceEncoding == KODI::VIDEO::OutputSurfaceEncoding::PQ &&
         realization.primaries == KODI::VIDEO::OutputColorPrimaries::BT2020 &&
         realization.transfer == KODI::VIDEO::OutputColorTransfer::PQ &&
         realization.channelDepth == 10 && realization.opaqueAlpha &&
         realization.executionContext == output.executionContext && swapchain.IsValid() &&
         swapchain.Format() == PQ_FORMAT &&
         swapchain.ColorSpace() == VK_COLOR_SPACE_PASS_THROUGH_EXT &&
         swapchain.PresentationContract() == contract &&
         contract.IsValidFor(swapchain.Format(), swapchain.ColorSpace()) &&
         swapchain.CompositeAlpha() == VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR &&
         output.view.extent.width == swapchain.Extent().width &&
         output.view.extent.height == swapchain.Extent().height &&
         output.view.layout == SOURCE_LAYOUT;
}

VulkanPqWaylandPresentationExecutor::VulkanPqWaylandPresentationExecutor(
    VulkanCompletedPqOutput output,
    VulkanWaylandOutputRealization realization,
    VulkanWaylandSwapchain& swapchain,
    VulkanWaylandFrameLifecycle& lifecycle,
    VulkanCommandPool& commandPool,
    VulkanCompletionAuthority& completion,
    VulkanQueueAuthority& queueAuthority,
    VulkanQueueCoordinate presentQueue,
    GraphicsExecutionContextIdentity identity,
    KODI::VIDEO::OutputOwnerInstanceIdentity candidate,
    uint64_t runtimeGeneration,
    VulkanWaylandPresentationNativeApi api,
    std::optional<KODI::VIDEO::VideoPresentationPermit> permit,
    KODI::VIDEO::VideoPresentationPermitCallbacks permitCallbacks) noexcept
  : m_output(std::move(output)),
    m_realization(std::move(realization)),
    m_swapchain(&swapchain),
    m_lifecycle(&lifecycle),
    m_commandPool(&commandPool),
    m_completion(&completion),
    m_queueAuthority(&queueAuthority),
    m_presentQueue(presentQueue),
    m_identity(identity),
    m_candidate(candidate),
    m_runtimeGeneration(runtimeGeneration),
    m_api(api),
    m_permit(std::move(permit)),
    m_permitCallbacks(permitCallbacks)
{
}

VulkanPqWaylandPresentationExecutor::~VulkanPqWaylandPresentationExecutor()
{
  if (m_state == VulkanWaylandPresentationStatus::PENDING)
    Contain(true);
}

void VulkanPqWaylandPresentationExecutor::Contain(bool submitted) noexcept
{
  if (submitted)
  {
    m_state = VulkanWaylandPresentationStatus::CONTAINED;
    return;
  }
  if (m_lifecycle && m_acquired.swapchainGeneration != 0)
    if (m_swapchain)
      static_cast<void>(m_lifecycle->AbandonAcquired(*m_swapchain, m_acquired));
  m_acquired = {};
  m_token = {};
  m_recording = {};
  m_state = VulkanWaylandPresentationStatus::COMPLETION_FAILED;
}

VulkanWaylandPresentationStatus VulkanPqWaylandPresentationExecutor::Execute(
    uint32_t semaphoreIndex, uint64_t timeout) noexcept
{
  if (m_state != VulkanWaylandPresentationStatus::COMPLETE)
    return InvalidInput(VulkanWaylandPresentationInvalidInput::STATE);
  if (!m_output)
    return InvalidInput(VulkanWaylandPresentationInvalidInput::MISSING_PUBLICATION);
  if (!m_swapchain)
    return InvalidInput(VulkanWaylandPresentationInvalidInput::MISSING_SWAPCHAIN);
  if (!m_lifecycle)
    return InvalidInput(VulkanWaylandPresentationInvalidInput::MISSING_LIFECYCLE);
  if (!m_commandPool)
    return InvalidInput(VulkanWaylandPresentationInvalidInput::MISSING_COMMAND_POOL);
  if (!m_completion)
    return InvalidInput(VulkanWaylandPresentationInvalidInput::MISSING_COMPLETION);
  if (!m_queueAuthority)
    return InvalidInput(VulkanWaylandPresentationInvalidInput::MISSING_QUEUE_AUTHORITY);
  if (!m_identity.IsValid() || m_completion->ExecutionContext() != m_identity ||
      m_queueAuthority->ExecutionContext() != m_identity ||
      m_swapchain->ExecutionContext() != m_identity ||
      !m_candidate.IsValid() || m_runtimeGeneration == 0 || !m_output->IsValid() ||
      m_output->candidate != m_candidate ||
      m_output->runtimeGeneration != m_runtimeGeneration ||
      !IsVulkanPqPresentationCompatible(*m_output, m_realization, *m_swapchain))
    return InvalidInput(VulkanWaylandPresentationInvalidInput::SOURCE_FORMAT);
  if (m_output->videoSourceIdentity)
  {
    const auto& handle = m_output->view.handle;
    const bool exactPermit = m_permit && m_permit->IsValid() && m_output->workTicket &&
        *m_output->workTicket == m_permit->workTicket &&
        m_output->workTicket->identity == m_permit->workTicketIdentity &&
        m_output->workTicket->source == *m_output->videoSourceIdentity &&
        m_permit->source == *m_output->videoSourceIdentity &&
        m_permit->output.publicationGeneration == m_output->publicationGeneration &&
        m_permit->output.poolGeneration == handle.poolGeneration &&
        m_permit->output.slot == handle.slot &&
        m_permit->output.slotGeneration == handle.slotGeneration &&
        m_permit->output.targetGeneration == handle.targetGeneration &&
        m_permit->output.imageGeneration == handle.imageGeneration &&
        m_permit->output.executionContextGeneration == m_identity.contextGeneration &&
        m_permit->output.runtimeOwnerIdentity == m_candidate.value &&
        m_permit->output.runtimeGeneration == m_runtimeGeneration &&
        m_permit->presentationTargetIdentity.IsValid() && m_permit->feedbackId != 0 &&
        m_permitCallbacks.context && m_permitCallbacks.beginIssue &&
        m_permitCallbacks.finishIssue;
    if (!exactPermit)
      return InvalidInput(VulkanWaylandPresentationInvalidInput::SOURCE_EXECUTION_IDENTITY);
  }
  else if (m_permit)
    return InvalidInput(VulkanWaylandPresentationInvalidInput::SOURCE_EXECUTION_IDENTITY);
  if (m_api.cmdPipelineBarrier == nullptr)
    return InvalidInput(VulkanWaylandPresentationInvalidInput::API_PIPELINE_BARRIER);
  if (m_api.cmdCopyImage == nullptr)
    return InvalidInput(VulkanWaylandPresentationInvalidInput::API_COPY_IMAGE);

  const auto acquireStatus = m_lifecycle->Acquire(*m_swapchain, semaphoreIndex, timeout, m_acquired);
  if (acquireStatus != VulkanWaylandFrameStatus::SUCCESS &&
      acquireStatus != VulkanWaylandFrameStatus::SUBOPTIMAL)
  {
    switch (acquireStatus)
    {
      case VulkanWaylandFrameStatus::NOT_READY:
        return VulkanWaylandPresentationStatus::ACQUIRE_NOT_READY;
      case VulkanWaylandFrameStatus::TIMEOUT:
        return VulkanWaylandPresentationStatus::ACQUIRE_TIMEOUT;
      case VulkanWaylandFrameStatus::OUT_OF_DATE:
        return VulkanWaylandPresentationStatus::ACQUIRE_OUT_OF_DATE;
      case VulkanWaylandFrameStatus::SURFACE_LOST:
        return VulkanWaylandPresentationStatus::ACQUIRE_SURFACE_LOST;
      case VulkanWaylandFrameStatus::DEVICE_LOST:
        return VulkanWaylandPresentationStatus::ACQUIRE_DEVICE_LOST;
      case VulkanWaylandFrameStatus::PRESENT_RELEASE_PENDING:
        m_waitingForPresentRelease = true;
        return VulkanWaylandPresentationStatus::ACQUIRE_PRESENT_RELEASE_PENDING;
      case VulkanWaylandFrameStatus::PRESENT_RELEASE_UNSUPPORTED:
        return VulkanWaylandPresentationStatus::ACQUIRE_PRESENT_RELEASE_UNSUPPORTED;
      case VulkanWaylandFrameStatus::PRESENT_RELEASE_FAILED:
        return VulkanWaylandPresentationStatus::ACQUIRE_PRESENT_RELEASE_FAILED;
      default:
        return VulkanWaylandPresentationStatus::ACQUIRE_FAILED;
    }
  }
  m_waitingForPresentRelease = false;
  if (m_swapchain->Image(m_acquired.index) == VK_NULL_HANDLE)
  {
    m_invalidInput = VulkanWaylandPresentationInvalidInput::ACQUIRED_IMAGE;
    Contain(false);
    return VulkanWaylandPresentationStatus::INVALID_INPUT;
  }

  const auto source = m_output->view;
  if (!source.IsValid() || source.format != PQ_FORMAT)
  {
    m_invalidInput = VulkanWaylandPresentationInvalidInput::SOURCE_VIEW_INVALID;
    Contain(false);
    return VulkanWaylandPresentationStatus::INVALID_INPUT;
  }
  if (m_commandPool->Begin(m_recording, m_identity, m_commandOrigin) !=
      VulkanCommandBeginStatus::SUCCESS)
  {
    Contain(false);
    return VulkanWaylandPresentationStatus::COMMAND_BEGIN_FAILED;
  }

  const auto* imageRecord = m_lifecycle->Record(m_acquired.index);
  if (!imageRecord)
  {
    m_invalidInput = VulkanWaylandPresentationInvalidInput::ACQUIRED_RECORD;
    static_cast<void>(m_commandPool->Abort(m_recording, m_identity));
    Contain(false);
    return VulkanWaylandPresentationStatus::INVALID_INPUT;
  }
  const auto oldDestination = imageRecord->layout;
  VulkanImageLayoutBarrierIntent sourceToCopy{};
  VulkanImageLayoutBarrierIntent destinationToCopy{};
  if (!GetVulkanImageLayoutBarrierIntent(SOURCE_LAYOUT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                          sourceToCopy) ||
      !GetVulkanImageLayoutBarrierIntent(oldDestination, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                          destinationToCopy) ||
      !m_output->lease.RecordCompletedReadLayoutBarrier(
          m_recording.commandBuffer, SOURCE_LAYOUT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL))
  {
    m_invalidInput = VulkanWaylandPresentationInvalidInput::BARRIER_INTENT;
    static_cast<void>(m_commandPool->Abort(m_recording, m_identity));
    Contain(false);
    return VulkanWaylandPresentationStatus::INVALID_INPUT;
  }

  // RecordCompletedReadLayoutBarrier above owns the source-image transition.
  // Only the acquired swapchain destination is transitioned here.
  VkImageMemoryBarrier destinationBarrier{};
  destinationBarrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
  destinationBarrier.srcAccessMask = destinationToCopy.srcAccess;
  destinationBarrier.dstAccessMask = destinationToCopy.dstAccess;
  destinationBarrier.oldLayout = oldDestination;
  destinationBarrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  destinationBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  destinationBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  destinationBarrier.image = m_swapchain->Image(m_acquired.index);
  destinationBarrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  m_api.cmdPipelineBarrier(m_recording.commandBuffer,
                           destinationToCopy.srcStage, destinationToCopy.dstStage, 0, 0, nullptr,
                           0, nullptr, 1, &destinationBarrier);

  VkImageCopy region{};
  region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  region.extent = {source.extent.width, source.extent.height, 1};
  m_api.cmdCopyImage(m_recording.commandBuffer, source.image,
                     VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                     m_swapchain->Image(m_acquired.index),
                     VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

  VulkanImageLayoutBarrierIntent sourceFromCopy{};
  VulkanImageLayoutBarrierIntent presentIntent{};
  if (!GetVulkanImageLayoutBarrierIntent(VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, SOURCE_LAYOUT,
                                          sourceFromCopy) ||
      !GetVulkanImageLayoutBarrierIntent(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                          VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, presentIntent))
  {
    static_cast<void>(m_commandPool->Abort(m_recording, m_identity));
    Contain(false);
    return VulkanWaylandPresentationStatus::INVALID_INPUT;
  }
  VkImageMemoryBarrier barriers[2]{};
  barriers[0].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
  barriers[0].srcAccessMask = sourceFromCopy.srcAccess;
  barriers[0].dstAccessMask = sourceFromCopy.dstAccess;
  barriers[0].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
  barriers[0].newLayout = SOURCE_LAYOUT;
  barriers[0].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barriers[0].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barriers[0].image = source.image;
  barriers[0].subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  barriers[1].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
  barriers[1].srcAccessMask = presentIntent.srcAccess;
  barriers[1].dstAccessMask = presentIntent.dstAccess;
  barriers[1].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  barriers[1].newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
  barriers[1].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barriers[1].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barriers[1].image = m_swapchain->Image(m_acquired.index);
  barriers[1].subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  m_api.cmdPipelineBarrier(m_recording.commandBuffer,
                           sourceFromCopy.srcStage | presentIntent.srcStage,
                           sourceFromCopy.dstStage | presentIntent.dstStage, 0, 0, nullptr, 0,
                           nullptr, 2, barriers);

  if (m_commandPool->End(m_recording, m_identity) != VulkanCommandEndStatus::SUCCESS)
  {
    Contain(false);
    return VulkanWaylandPresentationStatus::COMMAND_END_FAILED;
  }
  const VulkanBinarySemaphoreWait wait{m_acquired.acquireSemaphore,
                                       VK_PIPELINE_STAGE_TRANSFER_BIT};
  const VulkanBinarySemaphoreSignal signal{m_swapchain->RenderFinishedSemaphore(m_acquired.index)};
  const VulkanCommandSubmitSynchronization sync{&wait, 1, &signal, 1};
  if (m_commandPool->Submit(m_recording, m_identity, *m_completion, sync, m_token) !=
      VulkanCommandSubmitStatus::SUCCESS)
  {
    Contain(true);
    return VulkanWaylandPresentationStatus::SUBMIT_FAILED;
  }
  m_token.presentationGeneration = m_swapchain->Generation();
  if (m_output->lease.MarkCompletedReadSubmitted(m_token) !=
      VulkanOutputTargetPoolStatus::PENDING)
  {
    Contain(true);
    return VulkanWaylandPresentationStatus::SUBMIT_FAILED;
  }
  if (m_lifecycle->MarkSubmitted(m_acquired, m_token) != VulkanWaylandFrameStatus::SUCCESS)
  {
    Contain(true);
    return VulkanWaylandPresentationStatus::SUBMIT_FAILED;
  }
  VulkanWaylandPresentOperation presentOperation{};
  if (m_permit &&
      !m_permitCallbacks.beginIssue(m_permitCallbacks.context, *m_permit))
  {
    Contain(true);
    return VulkanWaylandPresentationStatus::AUTHORIZATION_REJECTED;
  }
  const auto present = m_lifecycle->Present(*m_swapchain, *m_queueAuthority, m_presentQueue,
                                            m_acquired, presentOperation);
  if (m_permit)
  {
    const auto& identity = presentOperation.identity;
    const KODI::VIDEO::VideoPresentationNativeAttemptIdentity attempt{
        identity.executionContext.contextGeneration, identity.surfaceGeneration,
        identity.swapchainGeneration, identity.imageGeneration, identity.serial};
    const bool presentAccepted = present == VulkanWaylandFrameStatus::SUCCESS ||
                                 present == VulkanWaylandFrameStatus::SUBOPTIMAL;
    const auto issueResult =
        presentAccepted && attempt.IsValid()
            ? KODI::VIDEO::VideoPresentationIssueResult::ACCEPTED
            : presentAccepted
                  ? KODI::VIDEO::VideoPresentationIssueResult::UNCERTAIN
            : !attempt.IsValid() ||
                      presentOperation.enqueue == VulkanWaylandPresentEnqueueDisposition::NOT_ENQUEUED
                  ? KODI::VIDEO::VideoPresentationIssueResult::DEFINITIVELY_NOT_SUBMITTED
                  : KODI::VIDEO::VideoPresentationIssueResult::UNCERTAIN;
    m_permitCallbacks.finishIssue(m_permitCallbacks.context, *m_permit, issueResult, attempt);
  }
  if (present != VulkanWaylandFrameStatus::SUCCESS &&
      present != VulkanWaylandFrameStatus::SUBOPTIMAL)
  {
    Contain(true);
    return VulkanWaylandPresentationStatus::PRESENT_FAILED;
  }
  m_state = VulkanWaylandPresentationStatus::PENDING;
  return acquireStatus == VulkanWaylandFrameStatus::SUBOPTIMAL
             ? VulkanWaylandPresentationStatus::ACQUIRE_SUBOPTIMAL
             : VulkanWaylandPresentationStatus::SUCCESS;
}

VulkanWaylandPresentationStatus VulkanPqWaylandPresentationExecutor::Reconcile() noexcept
{
  if (m_state == VulkanWaylandPresentationStatus::COMPLETE && m_waitingForPresentRelease)
  {
    const auto status = m_lifecycle->PollAcquiredPresentRelease(*m_swapchain, m_acquired);
    if (status == VulkanWaylandFrameStatus::PRESENT_RELEASE_PENDING)
      return VulkanWaylandPresentationStatus::ACQUIRE_PRESENT_RELEASE_PENDING;
    if (status == VulkanWaylandFrameStatus::SUCCESS)
    {
      m_waitingForPresentRelease = false;
      return VulkanWaylandPresentationStatus::ACQUIRE_PRESENT_RELEASE_READY;
    }
    return status == VulkanWaylandFrameStatus::PRESENT_RELEASE_UNSUPPORTED
               ? VulkanWaylandPresentationStatus::ACQUIRE_PRESENT_RELEASE_UNSUPPORTED
               : VulkanWaylandPresentationStatus::ACQUIRE_PRESENT_RELEASE_FAILED;
  }
  if (m_state != VulkanWaylandPresentationStatus::PENDING &&
      m_state != VulkanWaylandPresentationStatus::CONTAINED)
    return m_state;
  const auto poll = m_commandPool->Poll(m_recording, m_identity);
  if (poll == VulkanCommandPollStatus::PENDING)
    return m_state;
  if (poll != VulkanCommandPollStatus::COMPLETE || !m_output)
  {
    Contain(true);
    return m_state;
  }
  const auto sourcePoll = m_output->lease.Poll();
  if (sourcePoll == VulkanOutputTargetPoolStatus::PENDING)
    return m_state;
  if (sourcePoll != VulkanOutputTargetPoolStatus::COMPLETE ||
      !m_output->lease.CommitCompletedReadLayout(SOURCE_LAYOUT,
                                                  VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL) ||
      !m_output->lease.CommitCompletedReadLayout(VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                                  SOURCE_LAYOUT))
  {
    Contain(true);
    return m_state;
  }
  m_output->view.layout = SOURCE_LAYOUT;
  if (m_output->lease.RetireComplete() != VulkanOutputTargetPoolStatus::RETIRED)
  {
    Contain(true);
    return m_state;
  }
  m_output.reset();
  if (m_state == VulkanWaylandPresentationStatus::CONTAINED)
  {
    static_cast<void>(m_lifecycle->CompleteSubmission(*m_swapchain, m_acquired));
    m_token = {};
    m_recording = {};
    m_state = VulkanWaylandPresentationStatus::COMPLETION_FAILED;
    return m_state;
  }
  m_token = {};
  m_recording = {};
  m_state = VulkanWaylandPresentationStatus::COMPLETE;
  return m_state;
}
} // namespace KODI::RENDERING::VULKAN
