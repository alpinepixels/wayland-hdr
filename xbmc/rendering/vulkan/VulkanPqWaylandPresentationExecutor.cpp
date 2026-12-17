#include "VulkanPqWaylandPresentationExecutor.h"
#include "VulkanGuiNavigationTrace.h"

#include "VulkanImageLayout.h"
#include "VulkanRuntimeFrameCoordinator.h"
#include "utils/FlightRecorder.h"

#include <cstdint>
#include <type_traits>

namespace KODI::RENDERING::VULKAN
{
namespace
{
constexpr VkFormat PENDING_COPY_PQ_FORMAT = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
constexpr VkImageLayout SOURCE_LAYOUT = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
template<typename Handle>
uint64_t HandleValue(Handle handle) noexcept
{
  if constexpr (std::is_pointer_v<Handle>)
    return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(handle));
  else
    return static_cast<uint64_t>(handle);
}
void FinishPqPermitIssue(const KODI::VIDEO::VideoPresentationPermit& permit,
                         const KODI::VIDEO::VideoPresentationPermitCallbacks& callbacks,
                         VulkanWaylandFrameStatus present,
                         const VulkanWaylandPresentOperation& presentOperation) noexcept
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
  callbacks.finishIssue(callbacks.context, permit, issueResult, attempt);
}

}

bool IsVulkanPqPresentationCompatible(const VulkanCompletedPqOutput& output,
                                     const VulkanWaylandOutputRealization& realization,
                                     const VulkanWaylandSwapchain& swapchain) noexcept
{
  auto contract = MakeVulkanWaylandPresentationFormatContract(realization);
  contract.requiredImageUsage = swapchain.PresentationContract().requiredImageUsage;
  const auto kodiOwnedColorSpace = KodiOwnedVulkanWaylandColorSpace(realization.wsiColorAuthority);
  // Gamescope's explicitly qualified PQ route signals HDR10 through WSI, not Kodi's image
  // description. Generic WSI-managed colour remains unqualified.
  const bool colorSpaceCompatible =
      realization.wsiColorAuthority == VulkanWaylandWsiColorAuthority::GAMESCOPE_HDR10_PQ
          ? swapchain.ColorSpace() == VK_COLOR_SPACE_HDR10_ST2084_EXT
          : kodiOwnedColorSpace && *kodiOwnedColorSpace == swapchain.ColorSpace();
  // The logical PQ output has two physical storages. Output target, realization and swapchain
  // must carry the same one; the presentation copy never converts between them.
  const VkFormat storage = VulkanHdrOutputFormat(realization.hdrPixelTransfer);
  return output.IsValid() && output.view.format == storage &&
         output.transfer == KODI::VIDEO::OutputColorTransfer::PQ &&
         output.primaries == KODI::VIDEO::OutputColorPrimaries::BT2020 &&
         output.alpha == VulkanPqOutputAlphaContract::OPAQUE &&
         realization.format == storage &&
         realization.surfaceEncoding == KODI::VIDEO::OutputSurfaceEncoding::PQ &&
         realization.primaries == KODI::VIDEO::OutputColorPrimaries::BT2020 &&
         realization.transfer == KODI::VIDEO::OutputColorTransfer::PQ &&
         realization.channelDepth == VulkanHdrOutputChannelDepth(realization.hdrPixelTransfer) &&
         realization.opaqueAlpha &&
         realization.executionContext == output.executionContext && swapchain.IsValid() &&
         swapchain.Format() == storage &&
         colorSpaceCompatible &&
         realization.colorSpace == swapchain.ColorSpace() &&
         swapchain.PresentationContract() == contract &&
         contract.IsValidFor(swapchain.Format(), swapchain.ColorSpace()) &&
         swapchain.CompositeAlpha() == VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR &&
         output.view.extent.width == swapchain.Extent().width &&
         output.view.extent.height == swapchain.Extent().height &&
         output.view.layout == SOURCE_LAYOUT;
}

VulkanPendingPqNativeCopyResult SubmitPendingPqNativeCopy(
    VulkanRuntimeFrameCoordinator& coordinator,
    const VulkanPendingFusedVideoOutputRead& binding,
    const KODI::VIDEO::VideoPresentationPermit& permit,
    const KODI::VIDEO::VideoPresentationPermitCallbacks& callbacks,
    const VulkanWaylandOutputRealization& realization,
    VulkanWaylandSwapchain& swapchain, VulkanWaylandFrameLifecycle& lifecycle,
    const VulkanWaylandAcquiredImage& acquired, VulkanCommandPool& commands,
    VulkanCompletionAuthority& completion, VulkanWaylandPresentationNativeApi api,
    VulkanCommandOrigin origin) noexcept
{
  VulkanPendingPqNativeCopyResult result;
  const auto& identity = completion.ExecutionContext();
  const auto contract = MakeVulkanWaylandPresentationFormatContract(realization);
  const auto kodiColorSpace = KodiOwnedVulkanWaylandColorSpace(realization.wsiColorAuthority);
  const bool colorSpaceCompatible =
      realization.wsiColorAuthority == VulkanWaylandWsiColorAuthority::GAMESCOPE_HDR10_PQ
          ? swapchain.ColorSpace() == VK_COLOR_SPACE_HDR10_ST2084_EXT
          : kodiColorSpace && *kodiColorSpace == swapchain.ColorSpace();
  if (!binding.pq || !permit.IsValid() || permit.workTicket != binding.ticket ||
      !callbacks.context || !callbacks.validateIssue || !api.cmdPipelineBarrier ||
      !api.cmdCopyImage || !identity.IsValid() || binding.handle.executionContext != identity ||
      realization.executionContext != identity || swapchain.ExecutionContext() != identity ||
      realization.format != PENDING_COPY_PQ_FORMAT || swapchain.Format() != PENDING_COPY_PQ_FORMAT ||
      realization.surfaceEncoding != KODI::VIDEO::OutputSurfaceEncoding::PQ ||
      realization.primaries != KODI::VIDEO::OutputColorPrimaries::BT2020 ||
      realization.transfer != KODI::VIDEO::OutputColorTransfer::PQ ||
      realization.channelDepth != 10 || !realization.opaqueAlpha ||
      !swapchain.IsValid() || !colorSpaceCompatible ||
      realization.colorSpace != swapchain.ColorSpace() ||
      swapchain.PresentationContract() != contract ||
      !contract.IsValidFor(swapchain.Format(), swapchain.ColorSpace()) ||
      swapchain.CompositeAlpha() != VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR ||
      !acquired.IsValid() || acquired.swapchainGeneration != swapchain.Generation() ||
      !callbacks.validateIssue(callbacks.context, permit) ||
      lifecycle.ResumeAcquiredImage(swapchain, acquired) != VulkanWaylandFrameStatus::SUCCESS)
    return result;
  const auto* record = lifecycle.Record(acquired.index);
  const auto destination = swapchain.Image(acquired.index);
  const auto renderFinished = swapchain.RenderFinishedSemaphore(acquired.index);
  VulkanImageLayoutBarrierIntent toCopy{}, toPresent{};
  if (!record || destination == VK_NULL_HANDLE || renderFinished == VK_NULL_HANDLE ||
      !GetVulkanImageLayoutBarrierIntent(record->layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                         toCopy) ||
      !GetVulkanImageLayoutBarrierIntent(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                         VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, toPresent))
    return result;
  const auto oldDestination = record->layout;
  // Retain exact WSI ownership even if queue acceptance evidence is incomplete.
  result.permit = permit;
  result.acquired = acquired;
  VulkanOutputTargetView source;
  if (!coordinator.ReservePendingPqPresentationCopy(binding, permit, source))
    return result;

  // Cancellation is allowed only after the command pool proves non-issue and
  // discards its recording. Unknown or accepted submission is never cancelled.
  const auto rejectOrContain = [&]() noexcept
  {
    if ((!result.recording.IsValid() || commands.DiscardUnsubmitted(result.recording, identity)) &&
        coordinator.CancelUnsubmittedPendingVideoOutputRead(binding))
    {
      result.recording = {};
      return;
    }
    coordinator.ContainPendingVideoOutputReadAfterIssue(binding);
    result.status = VulkanPendingPqNativeCopyStatus::CONTAINED;
  };
  if (!source.IsValid() || source.handle != binding.handle || source.format != PENDING_COPY_PQ_FORMAT ||
      source.layout != SOURCE_LAYOUT || source.image == destination ||
      source.extent.width != swapchain.Extent().width ||
      source.extent.height != swapchain.Extent().height ||
      commands.Begin(result.recording, identity, origin,
                     KODI::UTILS::FlightVulkanCommandStage::NATIVE_PRESENTATION) !=
          VulkanCommandBeginStatus::SUCCESS)
  {
    rejectOrContain();
    return result;
  }
  if (!coordinator.RecordPendingVideoOutputReadBarrier(binding, result.recording,
          SOURCE_LAYOUT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL))
  {
    rejectOrContain();
    return result;
  }
  const auto destinationBarrier = [&](VkImageLayout oldLayout, VkImageLayout newLayout,
                                       const VulkanImageLayoutBarrierIntent& intent) noexcept
  {
    VkImageMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barrier.srcAccessMask = intent.srcAccess;
    barrier.dstAccessMask = intent.dstAccess;
    barrier.oldLayout = oldLayout;
    barrier.newLayout = newLayout;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = destination;
    barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    api.cmdPipelineBarrier(result.recording.commandBuffer, intent.srcStage, intent.dstStage,
                           0, 0, nullptr, 0, nullptr, 1, &barrier);
  };
  destinationBarrier(oldDestination, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, toCopy);
  VkImageCopy region{};
  region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  region.extent = {source.extent.width, source.extent.height, 1};
  api.cmdCopyImage(result.recording.commandBuffer, source.image,
                   VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, destination,
                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
  if (!coordinator.RecordPendingVideoOutputReadBarrier(binding, result.recording,
          VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, SOURCE_LAYOUT))
  {
    rejectOrContain();
    return result;
  }
  destinationBarrier(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                     toPresent);
  if (commands.End(result.recording, identity) != VulkanCommandEndStatus::SUCCESS ||
      !callbacks.validateIssue(callbacks.context, permit))
  {
    rejectOrContain();
    return result;
  }
  const VulkanBinarySemaphoreSignal signal{renderFinished};
  const VulkanBinarySemaphoreWait wait{acquired.acquireSemaphore, VK_PIPELINE_STAGE_TRANSFER_BIT};
  const VulkanCommandSubmitSynchronization sync{
      acquired.acquireSemaphore != VK_NULL_HANDLE ? &wait : nullptr,
      acquired.acquireSemaphore != VK_NULL_HANDLE ? 1U : 0U, &signal, 1};
  if (commands.SubmitTransferContinuation(result.recording, identity, completion,
          binding.producer, sync, result.accepted) != VulkanCommandSubmitStatus::SUCCESS)
  {
    rejectOrContain();
    return result;
  }
  // The source tracks the unmodified GPU marker; only the WSI receipt carries
  // the swapchain generation. Always register both owners after queue acceptance.
  result.presentationCompletion = result.accepted.Consumer().Token();
  result.presentationCompletion.presentationGeneration = swapchain.Generation();
  const bool sourceAccepted = coordinator.MarkPendingPqPresentationCopySubmitted(
      binding, permit, result.accepted);
  const bool destinationAccepted = lifecycle.MarkSubmitted(acquired, result.presentationCompletion) ==
                                   VulkanWaylandFrameStatus::SUCCESS;
  if (!sourceAccepted || !destinationAccepted)
  {
    coordinator.ContainPendingVideoOutputReadAfterIssue(binding);
    result.status = VulkanPendingPqNativeCopyStatus::CONTAINED;
    return result;
  }
  result.status = VulkanPendingPqNativeCopyStatus::SUBMITTED;
  return result;
}

VulkanWaylandPresentationStatus IssuePendingPqNativeCopy(
    VulkanPendingPqNativeCopyResult& copy,
    const KODI::VIDEO::VideoPresentationPermit& permit,
    const KODI::VIDEO::VideoPresentationPermitCallbacks& callbacks,
    VulkanWaylandSwapchain& swapchain, VulkanWaylandFrameLifecycle& lifecycle,
    VulkanQueueAuthority& queueAuthority, VulkanQueueCoordinate presentQueue,
    const VulkanWaylandAcquiredImage& acquired,
    VulkanWaylandPresentOperation& operation,
    const VulkanWaylandNativeFeedbackOwner& feedbackOwner,
    const std::function<bool(const VulkanWaylandPresentOperationIdentity&)>&
        beforeNativePresent) noexcept
{
  operation = {};
  if (copy.status != VulkanPendingPqNativeCopyStatus::SUBMITTED ||
      copy.nativeIssueAttempted || !copy.accepted.IsValid() || !permit.IsValid() ||
      copy.permit != std::optional{permit} || copy.acquired != acquired ||
      !acquired.IsValid() || acquired.swapchainGeneration != swapchain.Generation() ||
      !callbacks.context || !callbacks.beginIssue || !callbacks.finishIssue ||
      !callbacks.validateIssue || !callbacks.cancelIssue ||
      queueAuthority.ExecutionContext() != swapchain.ExecutionContext() ||
      copy.recording.executionContext != swapchain.ExecutionContext())
    return VulkanWaylandPresentationStatus::INVALID_INPUT;
  const auto* record = lifecycle.Record(acquired.index);
  auto expected = copy.accepted.Consumer().Token();
  expected.presentationGeneration = swapchain.Generation();
  if (!record || record->state != VulkanWaylandImageState::SUBMITTED ||
      record->swapchainGeneration != acquired.swapchainGeneration ||
      record->imageGeneration != acquired.imageGeneration ||
      record->presentOperation || record->completion != expected ||
      copy.presentationCompletion != expected ||
      copy.recording.instance != copy.accepted.Recording().instance)
    return VulkanWaylandPresentationStatus::INVALID_INPUT;

  // Once the exact copy is handed to native issue, neither a revoked permit nor
  // an uncertain native result permits another attempt using this receipt.
  // As on the completed route, beginIssue is the authoritative transition.
  copy.nativeIssueAttempted = true;
  if (!callbacks.beginIssue(callbacks.context, permit))
    return VulkanWaylandPresentationStatus::AUTHORIZATION_REJECTED;

  VulkanWaylandPresentOperationIdentity feedbackAttempt;
  bool feedbackCreated{};
  const auto issueHook = [&](const VulkanWaylandPresentOperationIdentity& identity)
  {
    if (feedbackOwner.beginIssue)
    {
      feedbackAttempt = identity;
      if (!feedbackOwner.beginIssue(identity, feedbackCreated))
        return false;
    }
    return !beforeNativePresent || beforeNativePresent(identity);
  };
  const auto present = lifecycle.Present(swapchain, queueAuthority, presentQueue,
                                        acquired, operation,
                                        callbacks.diagnosticWsiDecisionIdentity, issueHook);
  if (feedbackCreated && feedbackOwner.finishIssue)
    feedbackOwner.finishIssue(feedbackAttempt, operation);
  if (feedbackAttempt.IsValid() && feedbackOwner.finishAttempt)
    feedbackOwner.finishAttempt(feedbackAttempt, operation);
  FinishPqPermitIssue(permit, callbacks, present, operation);
  return present == VulkanWaylandFrameStatus::SUCCESS ||
                 present == VulkanWaylandFrameStatus::SUBOPTIMAL
             ? VulkanWaylandPresentationStatus::SUCCESS
             : VulkanWaylandPresentationStatus::PRESENT_FAILED;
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
  if (m_state == VulkanWaylandPresentationStatus::PENDING ||
      m_state == VulkanWaylandPresentationStatus::ACQUIRE_PENDING ||
      m_state == VulkanWaylandPresentationStatus::ACQUIRE_CANCEL_PENDING ||
      m_state == VulkanWaylandPresentationStatus::ACQUIRE_CANCEL_BLOCKED)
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

bool VulkanPqWaylandPresentationExecutor::RetireUnsubmittedOutput() noexcept
{
  if (!m_output)
    return true;
  if (!m_output->lease.IsValid())
    return false;
  // This function is reachable only from the exact pre-submit cancellation transaction. The
  // permit was revoked before it is called, so release the paired retention lease before asking
  // the pool to retire the completed image.
  m_output->presentationOutputRetentionLease.reset();
  if (m_output->lease.RetireComplete() != VulkanOutputTargetPoolStatus::RETIRED)
    return false;
  m_output.reset();
  return true;
}

VulkanWaylandPresentationStatus
VulkanPqWaylandPresentationExecutor::CancelAcquireRequest() noexcept
{
  if (m_state != VulkanWaylandPresentationStatus::ACQUIRE_PENDING &&
      m_state != VulkanWaylandPresentationStatus::ACQUIRE_CANCEL_PENDING &&
      m_state != VulkanWaylandPresentationStatus::ACQUIRE_CANCEL_BLOCKED &&
      m_state != VulkanWaylandPresentationStatus::COMPLETE)
    return m_state;
  if (!CanCancelBeforeNativeSubmission())
    return m_state;
  return BeginAcquireCancellation();
}

bool VulkanPqWaylandPresentationExecutor::CanCancelBeforeNativeSubmission() const noexcept
{
  if (!m_lifecycle || !m_swapchain)
    return false;
  const bool preSubmitState =
      m_state == VulkanWaylandPresentationStatus::COMPLETE ||
      m_state == VulkanWaylandPresentationStatus::ACQUIRE_PENDING ||
      m_state == VulkanWaylandPresentationStatus::ACQUIRE_CANCEL_PENDING ||
      m_state == VulkanWaylandPresentationStatus::ACQUIRE_CANCEL_BLOCKED;
  // A prior present can still own the native image after this acquire succeeded. That WSI
  // ownership does not authorize this executor's presentation intent. The lifecycle predicate
  // proves the exact acquire is unsubmitted and exclusively owned, so revoke the permit now but
  // retain the acquired image and output until the prior present release is observed.
  return preSubmitState && m_lifecycle->CanCancelExactUnsubmittedAcquire(m_acquired);
}

VulkanWaylandPresentationStatus
VulkanPqWaylandPresentationExecutor::BeginAcquireCancellation() noexcept
{
  if (m_permit && !m_permitCancellationNotified)
  {
    if (m_permitCallbacks.cancelIssue)
      m_permitCallbacks.cancelIssue(m_permitCallbacks.context, *m_permit);
    m_permitCancellationNotified = true;
  }
  if (m_acquired.swapchainGeneration == 0)
  {
    if (!RetireUnsubmittedOutput())
    {
      m_state = VulkanWaylandPresentationStatus::ACQUIRE_CANCEL_BLOCKED;
      return m_state;
    }
    m_state = VulkanWaylandPresentationStatus::ACQUIRE_CANCELLED;
    return m_state;
  }
  m_state = VulkanWaylandPresentationStatus::ACQUIRE_CANCEL_PENDING;
  return AdvanceAcquireCancellation();
}

VulkanWaylandPresentationStatus
VulkanPqWaylandPresentationExecutor::AdvanceAcquireCancellation() noexcept
{
  if (m_state != VulkanWaylandPresentationStatus::ACQUIRE_CANCEL_PENDING ||
      !m_lifecycle || !m_swapchain || m_acquired.swapchainGeneration == 0)
    return m_state;
  const auto ready = m_swapchain->PollAcquireReady(m_acquired);
  if (ready == VulkanWaylandAcquireStatus::NOT_READY)
    return m_state;
  if (ready != VulkanWaylandAcquireStatus::ACQUIRED)
  {
    m_state = VulkanWaylandPresentationStatus::ACQUIRE_CANCEL_BLOCKED;
    return m_state;
  }
  const auto released = m_lifecycle->AbandonAcquired(*m_swapchain, m_acquired);
  if (released == VulkanWaylandFrameStatus::PRESENT_RELEASE_PENDING)
    return m_state; // Both the accepted acquire and its preceding native release must settle.
  if (released != VulkanWaylandFrameStatus::SUCCESS)
  {
    // Keep the lifecycle's exact ACQUIRED image record alive. Without the maintenance
    // release authority, releasing or reusing this image would be unsafe.
    m_state = VulkanWaylandPresentationStatus::ACQUIRE_CANCEL_BLOCKED;
    return m_state;
  }
  m_acquired = {};
  m_waitingForPresentRelease = false;
  if (!RetireUnsubmittedOutput())
  {
    m_state = VulkanWaylandPresentationStatus::ACQUIRE_CANCEL_BLOCKED;
    return m_state;
  }
  m_state = VulkanWaylandPresentationStatus::ACQUIRE_CANCELLED;
  return m_state;
}

VulkanWaylandPresentationStatus VulkanPqWaylandPresentationExecutor::Execute(
    uint32_t semaphoreIndex, uint64_t timeout,
    std::optional<VulkanWaylandPresentOperation>* nativePresentOperation,
    const std::function<bool(const VulkanWaylandPresentOperationIdentity&)>&
        beforeNativePresent) noexcept
{
  if (nativePresentOperation)
    nativePresentOperation->reset();
  if (m_state != VulkanWaylandPresentationStatus::COMPLETE &&
      m_state != VulkanWaylandPresentationStatus::ACQUIRE_PENDING)
    return InvalidInput(VulkanWaylandPresentationInvalidInput::STATE);
  if (m_state == VulkanWaylandPresentationStatus::ACQUIRE_PENDING)
  {
    semaphoreIndex = m_pendingSemaphoreIndex;
    timeout = m_pendingAcquireTimeout;
  }
  if (m_state == VulkanWaylandPresentationStatus::ACQUIRE_CANCEL_PENDING)
    return AdvanceAcquireCancellation();
  if (m_state == VulkanWaylandPresentationStatus::ACQUIRE_CANCEL_BLOCKED ||
      m_state == VulkanWaylandPresentationStatus::ACQUIRE_CANCELLED)
    return m_state;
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
        m_permit->output.fieldOutputOperation == m_output->fieldOutputOperation &&
        m_permit->presentationTargetIdentity.IsValid() && m_permit->feedbackId != 0 &&
        m_permitCallbacks.context && m_permitCallbacks.beginIssue &&
        m_permitCallbacks.finishIssue && m_permitCallbacks.validateIssue &&
        m_permitCallbacks.cancelIssue;
    if (!exactPermit)
      return InvalidInput(VulkanWaylandPresentationInvalidInput::SOURCE_EXECUTION_IDENTITY);
    if (!m_permitCallbacks.validateIssue(m_permitCallbacks.context, *m_permit))
      return BeginAcquireCancellation();
  }
  else if (m_permit)
    return InvalidInput(VulkanWaylandPresentationInvalidInput::SOURCE_EXECUTION_IDENTITY);
  if (m_api.cmdPipelineBarrier == nullptr)
    return InvalidInput(VulkanWaylandPresentationInvalidInput::API_PIPELINE_BARRIER);
  if (m_api.cmdCopyImage == nullptr)
    return InvalidInput(VulkanWaylandPresentationInvalidInput::API_COPY_IMAGE);

  // A deferred request owns this exact acquisition, even after its predecessor
  // release is observed. Never fall back to another native acquire on continuation.
  if ((m_state == VulkanWaylandPresentationStatus::ACQUIRE_PENDING ||
       m_waitingForPresentRelease) && !m_acquired.IsValid())
    return InvalidInput(VulkanWaylandPresentationInvalidInput::ACQUIRED_IMAGE);
  const auto acquireStatus = m_acquired.IsValid()
      ? m_lifecycle->ResumeAcquiredImage(*m_swapchain, m_acquired)
      : m_lifecycle->Acquire(*m_swapchain, semaphoreIndex, timeout, m_acquired);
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
        static_cast<void>(BeginAcquireCancellation());
        return VulkanWaylandPresentationStatus::ACQUIRE_OUT_OF_DATE;
      case VulkanWaylandFrameStatus::SURFACE_LOST:
        static_cast<void>(BeginAcquireCancellation());
        return VulkanWaylandPresentationStatus::ACQUIRE_SURFACE_LOST;
      case VulkanWaylandFrameStatus::DEVICE_LOST:
        static_cast<void>(BeginAcquireCancellation());
        return VulkanWaylandPresentationStatus::ACQUIRE_DEVICE_LOST;
      case VulkanWaylandFrameStatus::PRESENT_RELEASE_PENDING:
        m_waitingForPresentRelease = true;
        return VulkanWaylandPresentationStatus::ACQUIRE_PRESENT_RELEASE_PENDING;
      case VulkanWaylandFrameStatus::PRESENT_RELEASE_UNSUPPORTED:
        return VulkanWaylandPresentationStatus::ACQUIRE_PRESENT_RELEASE_UNSUPPORTED;
      case VulkanWaylandFrameStatus::PRESENT_RELEASE_FAILED:
        return VulkanWaylandPresentationStatus::ACQUIRE_PRESENT_RELEASE_FAILED;
      case VulkanWaylandFrameStatus::ACQUIRE_PENDING:
        m_pendingSemaphoreIndex = semaphoreIndex;
        m_pendingAcquireTimeout = timeout;
        m_state = VulkanWaylandPresentationStatus::ACQUIRE_PENDING;
        if (!m_acquireWaitReported && KODI::UTILS::FlightRecorderIsEnabled())
        {
          const auto* source = m_output->videoSourceIdentity
                                   ? &*m_output->videoSourceIdentity
                                   : nullptr;
          const auto& target = m_output->view.handle;
          KODI::UTILS::RecordFlightEvent(
              KODI::UTILS::FlightComponent::WAYLAND_PRESENT,
              KODI::UTILS::FlightEvent::DEFER, 0, 107,
              {source ? source->epoch : 0, source ? source->sequence : 0,
               source ? source->timelineGeneration : 0,
               m_output->workTicket
                   ? m_output->workTicket->identity.authorityGeneration
                   : 0,
               m_output->workTicket ? m_output->workTicket->identity.value : 0,
               target.poolGeneration, target.slot, target.slotGeneration,
               target.targetGeneration, m_permit ? m_permit->identity.value : 0,
               m_permit ? m_permit->feedbackId : 0,
               HandleValue(m_acquired.acquireFence)});
          m_acquireWaitReported = true;
        }
        return VulkanWaylandPresentationStatus::ACQUIRE_PENDING;
      default:
        return VulkanWaylandPresentationStatus::ACQUIRE_FAILED;
    }
  }
  if (m_acquireWaitReported && KODI::UTILS::FlightRecorderIsEnabled())
  {
    const auto* source = m_output->videoSourceIdentity ? &*m_output->videoSourceIdentity : nullptr;
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::COMPLETE,
        0, 108,
        {source ? source->epoch : 0, source ? source->sequence : 0,
         source ? source->timelineGeneration : 0,
         m_output->workTicket ? m_output->workTicket->identity.authorityGeneration : 0,
         m_output->workTicket ? m_output->workTicket->identity.value : 0,
         m_output->view.handle.poolGeneration, m_output->view.handle.slot,
         m_output->view.handle.slotGeneration, m_output->view.handle.targetGeneration,
         m_permit ? m_permit->identity.value : 0,
         m_permit ? m_permit->feedbackId : 0, HandleValue(m_acquired.acquireFence)});
  }
  m_state = VulkanWaylandPresentationStatus::COMPLETE;
  m_acquireWaitReported = false;
  m_waitingForPresentRelease = false;
  if (m_permit &&
      !m_permitCallbacks.validateIssue(m_permitCallbacks.context, *m_permit))
    return BeginAcquireCancellation();
  if (m_swapchain->Image(m_acquired.index) == VK_NULL_HANDLE)
  {
    m_invalidInput = VulkanWaylandPresentationInvalidInput::ACQUIRED_IMAGE;
    Contain(false);
    return VulkanWaylandPresentationStatus::INVALID_INPUT;
  }

  const auto source = m_output->view;
  if (!source.IsValid() || !VulkanHdrPixelTransferForFormat(source.format) ||
      source.format != m_swapchain->Format())
  {
    m_invalidInput = VulkanWaylandPresentationInvalidInput::SOURCE_VIEW_INVALID;
    Contain(false);
    return VulkanWaylandPresentationStatus::INVALID_INPUT;
  }
  if (m_commandPool->Begin(m_recording, m_identity, m_commandOrigin,
                           KODI::UTILS::FlightVulkanCommandStage::NATIVE_PRESENTATION) !=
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
                                          sourceToCopy))
  {
    m_invalidInput = VulkanWaylandPresentationInvalidInput::SOURCE_BARRIER_INTENT;
    static_cast<void>(m_commandPool->Abort(m_recording, m_identity));
    Contain(false);
    return VulkanWaylandPresentationStatus::INVALID_INPUT;
  }
  if (!GetVulkanAcquiredImageCopyBarrierIntent(oldDestination, destinationToCopy))
  {
    m_invalidInput = VulkanWaylandPresentationInvalidInput::DESTINATION_BARRIER_INTENT;
    static_cast<void>(m_commandPool->Abort(m_recording, m_identity));
    Contain(false);
    return VulkanWaylandPresentationStatus::INVALID_INPUT;
  }
  if (!m_output->lease.RecordCompletedReadLayoutBarrier(
          m_recording.commandBuffer, SOURCE_LAYOUT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL))
  {
    m_invalidInput = VulkanWaylandPresentationInvalidInput::SOURCE_READ_BARRIER;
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
  if (KODI::UTILS::FlightRecorderProfileIsEnabled(
          KODI::UTILS::FlightRecorderProfile::FULL))
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::VULKAN_RESOURCE, KODI::UTILS::FlightEvent::STATE, 1,
        static_cast<uint16_t>(KODI::UTILS::FlightVulkanResourceReason::PRESENTATION_BARRIERS),
        {m_recording.instance.value, m_swapchain->Generation(), m_acquired.index,
         source.handle.targetGeneration, source.handle.imageGeneration, 0, 0,
         static_cast<uint64_t>(oldDestination),
         static_cast<uint64_t>(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL),
         static_cast<uint64_t>(source.format), static_cast<uint64_t>(m_swapchain->Format()),
         (static_cast<uint64_t>(source.extent.width) << 32) | source.extent.height});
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
  if (KODI::UTILS::FlightRecorderProfileIsEnabled(
          KODI::UTILS::FlightRecorderProfile::FULL))
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::VULKAN_RESOURCE, KODI::UTILS::FlightEvent::STATE, 1,
        static_cast<uint16_t>(KODI::UTILS::FlightVulkanResourceReason::SWAPCHAIN_COPY),
        {m_recording.instance.value, source.handle.targetGeneration,
         source.handle.imageGeneration, m_swapchain->Generation(), m_acquired.index,
         static_cast<uint64_t>(source.format), static_cast<uint64_t>(m_swapchain->Format()),
         source.extent.width, source.extent.height, m_commandOrigin.ownerIdentity,
         m_commandOrigin.runtimeGeneration, m_identity.contextGeneration});

  VulkanImageLayoutBarrierIntent sourceFromCopy{};
  VulkanImageLayoutBarrierIntent presentIntent{};
  if (!GetVulkanImageLayoutBarrierIntent(VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, SOURCE_LAYOUT,
                                          sourceFromCopy) ||
      !GetVulkanImageLayoutBarrierIntent(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                          VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, presentIntent))
  {
    m_invalidInput = VulkanWaylandPresentationInvalidInput::POST_COPY_BARRIER_INTENT;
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
  const VulkanBinarySemaphoreSignal signal{m_swapchain->RenderFinishedSemaphore(m_acquired.index)};
  const VulkanBinarySemaphoreWait wait{m_acquired.acquireSemaphore,
                                       VULKAN_WSI_COPY_ACQUIRE_WAIT_STAGE};
  const VulkanCommandSubmitSynchronization sync{
      m_acquired.acquireSemaphore != VK_NULL_HANDLE ? &wait : nullptr,
      m_acquired.acquireSemaphore != VK_NULL_HANDLE ? 1U : 0U, &signal, 1};
  if (m_commandPool->Submit(m_recording, m_identity, *m_completion, sync, m_token) !=
      VulkanCommandSubmitStatus::SUCCESS)
  {
    Contain(true);
    return VulkanWaylandPresentationStatus::SUBMIT_FAILED;
  }
  if (KODI::UTILS::FlightRecorderIsEnabled() && m_output->videoSourceIdentity)
  {
    const auto& sourceIdentity = *m_output->videoSourceIdentity;
    const auto& target = m_output->lease.Handle();
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::VULKAN_SUBMISSION,
        KODI::UTILS::FlightEvent::STATE, 0,
        static_cast<uint16_t>(KODI::UTILS::FlightVulkanSubmitReason::SOURCE_BINDING),
        {m_recording.instance.value, sourceIdentity.epoch, sourceIdentity.sequence,
         sourceIdentity.timelineGeneration,
         m_output->workTicket ? m_output->workTicket->identity.authorityGeneration : 0,
         m_output->workTicket ? m_output->workTicket->identity.value : 0,
         target.poolGeneration, target.slot, target.slotGeneration, target.targetGeneration,
         m_token.timelineValue, m_identity.contextGeneration});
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
  // This is the final Kodi-owned observation point before VulkanWaylandFrameLifecycle::Present
  // reaches vkQueuePresentKHR. The first record pair (290/291) carries the activation and
  // policy gates; this record joins that exact decision to the acquired WSI image.
  if (KODI::UTILS::FlightRecorderIsEnabled() && m_output)
  {
    const auto& source = m_output->videoSourceIdentity;
    const auto& ticket = m_output->workTicket;
    const auto& handle = m_output->lease.Handle();
    const uint64_t acquireState =
        static_cast<uint64_t>(m_acquired.acquireFence != VK_NULL_HANDLE) |
        (static_cast<uint64_t>(m_acquired.acquireSemaphore != VK_NULL_HANDLE) << 1U);
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE,
        1, 294,
        {m_permitCallbacks.diagnosticWsiDecisionIdentity,
         m_permit ? m_permit->identity.value : 0,
         m_permit ? m_permit->feedbackId : 0,
         source ? source->epoch : 0,
         source ? source->sequence : 0,
         source ? source->timelineGeneration : 0,
         ticket ? ticket->identity.authorityGeneration : 0,
         ticket ? ticket->identity.value : 0,
         m_output->publicationGeneration, handle.poolGeneration, handle.slot,
         handle.slotGeneration});
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE,
        2, 294,
        {m_permitCallbacks.diagnosticWsiDecisionIdentity,
         handle.targetGeneration, m_acquired.index, m_acquired.swapchainGeneration,
         m_acquired.imageGeneration, m_identity.contextGeneration, m_runtimeGeneration,
         m_candidate.value,
         static_cast<uint64_t>(m_presentQueue.family),
         static_cast<uint64_t>(m_presentQueue.index), acquireState,
         1}); // Native call is next; compositor feedback remains a separate later event.
  }
  VulkanWaylandPresentOperationIdentity feedbackAttempt;
  bool feedbackCreated{};
  const auto issueHook = [&](const VulkanWaylandPresentOperationIdentity& operation)
  {
    if (m_feedbackOwner.beginIssue)
    {
      feedbackAttempt = operation;
      if (!m_feedbackOwner.beginIssue(operation, feedbackCreated))
        return false;
    }
    return !beforeNativePresent || beforeNativePresent(operation);
  };
  const auto present = m_lifecycle->Present(*m_swapchain, *m_queueAuthority, m_presentQueue,
                                            m_acquired, presentOperation, 0,
                                            issueHook);
  m_presentOperation = presentOperation;
  if (feedbackCreated && m_feedbackOwner.finishIssue)
    m_feedbackOwner.finishIssue(feedbackAttempt, presentOperation);
  if (feedbackAttempt.IsValid() && m_feedbackOwner.finishAttempt)
    m_feedbackOwner.finishAttempt(feedbackAttempt, presentOperation);
  if (nativePresentOperation)
    *nativePresentOperation = presentOperation;
  // Bind the source-authorized attempt to the exact WSI image/operation returned by
  // vkQueuePresentKHR. This is a diagnostic join key, not a compositor commit ID: Vulkan does
  // not expose the Wayland wl_surface commit serial created inside the WSI implementation.
  if (KODI::UTILS::FlightRecorderIsEnabled() && m_output->videoSourceIdentity)
  {
    const auto& source = *m_output->videoSourceIdentity;
    const auto& ticket = m_output->workTicket;
    const uint64_t facts11 = static_cast<uint32_t>(presentOperation.result) |
                             (static_cast<uint64_t>(m_acquired.acquireFence != VK_NULL_HANDLE)
                              << 32U) |
                             (static_cast<uint64_t>(m_acquired.acquireSemaphore != VK_NULL_HANDLE)
                              << 33U) |
                             (static_cast<uint64_t>(presentOperation.releaseFenceRequired) << 34U);
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT,
        presentOperation.enqueue == VulkanWaylandPresentEnqueueDisposition::ENQUEUED
            ? KODI::UTILS::FlightEvent::SUBMIT
            : presentOperation.enqueue == VulkanWaylandPresentEnqueueDisposition::NOT_ENQUEUED
                  ? KODI::UTILS::FlightEvent::REJECT
                  : KODI::UTILS::FlightEvent::DEFER,
        static_cast<uint16_t>(presentOperation.result), 112,
        {source.epoch, source.sequence, source.timelineGeneration,
         ticket ? ticket->identity.authorityGeneration : 0,
         ticket ? ticket->identity.value : 0,
         m_permit ? m_permit->feedbackId : 0, presentOperation.identity.serial,
         presentOperation.identity.surfaceGeneration,
         presentOperation.identity.swapchainGeneration, m_acquired.index,
         presentOperation.identity.imageGeneration, facts11});
  }
  if (KODI::UTILS::FlightGuiNavigationSnapshotTraceEnabled() && m_output->guiContentIdentity &&
      m_presentationFeedbackIdentity != 0 &&
      KODI::UTILS::ShouldRecordFlightGuiNavigationSnapshotSample(
          KODI::UTILS::FlightGuiNavigationTraceStage::WSI_PRESENT,
          MakeFlightGuiNavigationSnapshotIdentity(*m_output->guiContentIdentity)))
  {
    const auto& gui = *m_output->guiContentIdentity;
    const auto& target = m_output->lease.Handle();
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT,
        presentOperation.enqueue == VulkanWaylandPresentEnqueueDisposition::ENQUEUED
            ? KODI::UTILS::FlightEvent::SUBMIT
            : presentOperation.enqueue == VulkanWaylandPresentEnqueueDisposition::NOT_ENQUEUED
                  ? KODI::UTILS::FlightEvent::REJECT
                  : KODI::UTILS::FlightEvent::DEFER,
        static_cast<uint16_t>(present),
        static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::GUI_NAVIGATION_WSI_PRESENT),
        {gui.navigationEventWatermark, gui.watermarkInputIdentity,
         gui.watermarkApplicationIteration, m_presentationFeedbackIdentity,
         presentOperation.identity.serial, static_cast<uint64_t>(present),
         target.poolGeneration, target.slot, target.slotGeneration, target.targetGeneration,
         gui.contentGeneration, gui.target.targetGeneration});
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT,
        presentOperation.enqueue == VulkanWaylandPresentEnqueueDisposition::ENQUEUED
            ? KODI::UTILS::FlightEvent::SUBMIT
            : presentOperation.enqueue == VulkanWaylandPresentEnqueueDisposition::NOT_ENQUEUED
                  ? KODI::UTILS::FlightEvent::REJECT
                  : KODI::UTILS::FlightEvent::DEFER,
        static_cast<uint16_t>(presentOperation.enqueue),
        static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::GUI_NAVIGATION_WSI_PRESENT),
        {gui.navigationEventWatermark, m_presentationFeedbackIdentity,
         presentOperation.identity.surfaceGeneration,
         presentOperation.identity.swapchainGeneration, m_acquired.index,
         m_acquired.imageGeneration, gui.imageGeneration,
         static_cast<uint64_t>(m_output->guiContentIdentity.has_value()),
         static_cast<uint64_t>(presentOperation.releaseFenceRequired),
         presentOperation.identity.executionContext.contextGeneration,
         static_cast<uint64_t>(m_candidate.value), m_runtimeGeneration});
    const auto snapshot =
        MakeFlightGuiNavigationSnapshotIdentity(*m_output->guiContentIdentity);
    if (presentOperation.enqueue == VulkanWaylandPresentEnqueueDisposition::ENQUEUED)
      KODI::UTILS::MarkFlightGuiNavigationWsiSubmitted(snapshot);
    if (KODI::UTILS::FlightGuiNavigationSnapshotTraceEnabled())
    {
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE,
          static_cast<uint16_t>(presentOperation.enqueue),
          static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::GUI_NAVIGATION_WSI_SNAPSHOT),
          KODI::UTILS::MakeFlightGuiWsiCorrelationFacts(
              m_presentationFeedbackIdentity, snapshot,
              presentOperation.identity.surfaceGeneration));
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE,
          static_cast<uint16_t>(presentOperation.enqueue),
          static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::GUI_NAVIGATION_WSI_OUTPUT),
          KODI::UTILS::MakeFlightGuiWsiOutputCorrelationFacts(
              m_presentationFeedbackIdentity, presentOperation.identity.surfaceGeneration,
              MakeFlightGuiTargetResourceIdentity(target), presentOperation.identity.serial,
              presentOperation.identity.swapchainGeneration, m_acquired.index,
              presentOperation.identity.imageGeneration));
    }
  }
  if (m_permit)
    FinishPqPermitIssue(*m_permit, m_permitCallbacks, present, presentOperation);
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

VulkanWaylandPresentationStatus VulkanPqWaylandPresentationExecutor::Reconcile(
    const std::function<bool(const VulkanWaylandPresentOperationIdentity&)>&
        beforeNativePresent,
    std::optional<VulkanWaylandPresentOperation>* nativePresentOperation) noexcept
{
  if (nativePresentOperation)
    nativePresentOperation->reset();
  if (m_state == VulkanWaylandPresentationStatus::ACQUIRE_CANCEL_PENDING)
    return AdvanceAcquireCancellation();
  if (m_state == VulkanWaylandPresentationStatus::ACQUIRE_CANCEL_BLOCKED ||
      m_state == VulkanWaylandPresentationStatus::ACQUIRE_CANCELLED)
    return m_state;
  if (m_state == VulkanWaylandPresentationStatus::ACQUIRE_PENDING)
  {
    const auto status = Execute(m_pendingSemaphoreIndex, m_pendingAcquireTimeout,
                                nativePresentOperation, beforeNativePresent);
    if (status == VulkanWaylandPresentationStatus::ACQUIRE_NOT_READY ||
        status == VulkanWaylandPresentationStatus::ACQUIRE_TIMEOUT)
      return status;
    if (status == VulkanWaylandPresentationStatus::SUCCESS ||
        status == VulkanWaylandPresentationStatus::ACQUIRE_SUBOPTIMAL)
      return m_state;
    return status;
  }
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
  // The source target and command recording have independent completion observations.
  // Polling the command consumes its recording on COMPLETE, so settle the exact target first.
  const auto sourcePoll = m_output ? m_output->lease.Poll()
                                   : VulkanOutputTargetPoolStatus::INVALID_HANDLE;
  if (sourcePoll == VulkanOutputTargetPoolStatus::PENDING)
    return m_state;
  const auto poll = m_commandPool->Poll(m_recording, m_identity);
  if (poll == VulkanCommandPollStatus::PENDING)
    return m_state;
  if (poll != VulkanCommandPollStatus::COMPLETE || !m_output)
  {
    Contain(true);
    return m_state;
  }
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
    // The copy into the acquired image completed but the image was never presented (for example
    // its permit was revoked at issue by a seek). Give the image back to the WSI. Only an exact
    // release ends this executor's ownership; a failed release keeps the image owned.
    const auto released = m_lifecycle->CompleteSubmission(*m_swapchain, m_acquired);
    m_token = {};
    m_recording = {};
    m_state = VulkanWaylandPresentationStatus::COMPLETION_FAILED;
    if (released == VulkanWaylandFrameStatus::SUCCESS)
    {
      m_acquired = {};
      m_ownershipReleased = true;
    }
    return m_state;
  }
  m_token = {};
  m_recording = {};
  m_state = VulkanWaylandPresentationStatus::COMPLETE;
  return m_state;
}
} // namespace KODI::RENDERING::VULKAN
