#include "VulkanSdrWaylandPresentationCoordinator.h"

namespace KODI::RENDERING::VULKAN
{
bool IsVulkanSdrPresentationCompatible(
    const VulkanWaylandOutputRealization& realization,
    VkFormat completedOutputFormat,
    VkFormat swapchainFormat) noexcept
{
  return realization.surfaceEncoding == KODI::VIDEO::OutputSurfaceEncoding::SDR &&
         realization.primaries == KODI::VIDEO::OutputColorPrimaries::BT709 &&
         realization.transfer == KODI::VIDEO::OutputColorTransfer::SDR &&
         realization.colorSpace == VK_COLOR_SPACE_PASS_THROUGH_EXT &&
         IsVulkanSdrOutputTargetFormat(realization.format) &&
         completedOutputFormat == realization.format &&
         swapchainFormat == VK_FORMAT_B8G8R8A8_UNORM &&
         swapchainFormat == realization.format;
}

VulkanSdrWaylandPresentationCoordinator::VulkanSdrWaylandPresentationCoordinator(
    VulkanWaylandPresentationTarget& target,
    VulkanCommandPool& commandPool,
    VulkanCompletionAuthority& completion,
    VulkanQueueAuthority& queueAuthority,
    VulkanQueueCoordinate presentQueue,
    GraphicsExecutionContextIdentity identity,
    VulkanWaylandPresentationNativeApi api) noexcept
  : m_target(&target),
    m_commandPool(&commandPool),
    m_completion(&completion),
    m_queueAuthority(&queueAuthority),
    m_presentQueue(presentQueue),
    m_identity(identity),
    m_api(api)
{
}

bool VulkanSdrWaylandPresentationCoordinator::ValidateRequest(
    const VulkanSdrWaylandPresentationRequest& request) const noexcept
{
  if (!m_target || !m_commandPool || !m_completion || !m_queueAuthority || !request.IsValid() ||
      !m_target->IsReady() || request.executionContext != m_identity ||
      m_completion->ExecutionContext() != m_identity ||
      m_queueAuthority->ExecutionContext() != m_identity)
    return false;
  const auto& native = m_target->Identity();
  if (native.executionContext != request.executionContext ||
      native.surface != request.surfaceIdentity || native.drawable != request.drawableGeneration ||
      native.presentationGeneration != request.targetGeneration.value ||
      native.swapchainGeneration != m_target->Swapchain()->Generation() ||
      request.targetIdentity.surface.generation != request.surfaceIdentity.generation ||
      request.targetIdentity.drawable.value != request.drawableGeneration.value ||
      request.geometry != m_target->Geometry() ||
      request.geometry.drawableExtent.Width() !=
          static_cast<int>(m_target->Swapchain()->Extent().width) ||
      request.geometry.drawableExtent.Height() !=
          static_cast<int>(m_target->Swapchain()->Extent().height) ||
      request.realization.executionContext != request.executionContext ||
      request.realization.executionContext.contextGeneration !=
          request.executionContext.contextGeneration ||
      request.publication->Current() == std::nullopt)
    return false;
  const auto& output = *request.publication->Current();
  return output.executionContext == request.executionContext &&
         output.realizationGeneration == request.realizationGeneration && output.IsValid() &&
         IsVulkanSdrPresentationCompatible(request.realization, output.view.format,
                                          m_target->Swapchain()->Format());
}

VulkanSdrWaylandPresentationReceipt
VulkanSdrWaylandPresentationCoordinator::MakeReceipt(
    VulkanSdrWaylandPresentationResult result) const noexcept
{
  auto receipt = m_lastReceipt;
  receipt.result = result;
  receipt.successorRequested = result == VulkanSdrWaylandPresentationResult::SUBOPTIMAL ||
                              result == VulkanSdrWaylandPresentationResult::OUT_OF_DATE ||
                              result == VulkanSdrWaylandPresentationResult::SURFACE_LOST;
  return receipt;
}

VulkanSdrWaylandPresentationReceipt VulkanSdrWaylandPresentationCoordinator::Present(
    const VulkanSdrWaylandPresentationRequest& request) noexcept
{
  if (!request.publication || !request.publication->Current())
    return MakeReceipt(VulkanSdrWaylandPresentationResult::STALE_SOURCE);
  if (!ValidateRequest(request))
    return MakeReceipt(VulkanSdrWaylandPresentationResult::STALE_PRESENTATION_TARGET);
  if (m_executor && m_executor->IsPending())
    return MakeReceipt(VulkanSdrWaylandPresentationResult::COMPLETION_PENDING);

  const auto& output = *request.publication->Current();
  m_lastReceipt = {};
  m_lastReceipt.publicationGeneration = output.outputTransformGeneration;
  m_lastReceipt.targetGeneration = request.targetGeneration;
  m_lastReceipt.swapchainGeneration = m_target->Swapchain()->Generation();
  if (!m_executor)
  {
    m_executor = std::make_unique<VulkanWaylandPresentationExecutor>(
        *request.publication, *m_target->Swapchain(), *m_target->Lifecycle(), *m_commandPool,
        *m_completion, *m_queueAuthority, m_presentQueue, m_identity, m_api);
    m_executor->SetCommandOrigin(m_commandOrigin);
  }
  else if (!m_executor->IsWaitingForPresentRelease())
  {
    return MakeReceipt(VulkanSdrWaylandPresentationResult::COMPLETION_PENDING);
  }
  const auto status = m_executor->Execute(request.semaphoreIndex);
  m_lastReceipt.executorStatus = status;
  m_lastReceipt.executorInvalidInput = m_executor->InvalidInputReason();
  m_lastReceipt.executorStatusValid = true;
  m_lastReceipt.acquiredImage = m_executor->AcquiredImage();
  m_lastReceipt.commandBuffer = m_executor->Recording().commandBuffer;
  if (const auto* record = m_target->Lifecycle()->Record(m_lastReceipt.acquiredImage.index))
    m_lastReceipt.renderFinishedSemaphore = record->renderFinishedSemaphore;
  m_lastReceipt.nativeSubmitAttempted = m_commandPool->LastSubmitAttempted();
  m_lastReceipt.nativeSubmitResult = m_commandPool->LastSubmitResult();
  switch (status)
  {
    case VulkanWaylandPresentationStatus::SUCCESS:
      m_lastReceipt.result = VulkanSdrWaylandPresentationResult::PRESENTED;
      m_lastReceipt.imageIndex = m_executor->AcquiredImage().index;
      m_lastReceipt.imageGeneration = m_executor->AcquiredImage().imageGeneration;
      m_lastReceipt.applicationCompletion = m_executor->CompletionToken();
      return m_lastReceipt;
    case VulkanWaylandPresentationStatus::ACQUIRE_NOT_READY:
    case VulkanWaylandPresentationStatus::ACQUIRE_TIMEOUT:
      m_executor.reset();
      return MakeReceipt(VulkanSdrWaylandPresentationResult::PENDING_NO_IMAGE);
    case VulkanWaylandPresentationStatus::ACQUIRE_PRESENT_RELEASE_PENDING:
      // Retain the executor and exact acquired image until its present fence is observed.
      return MakeReceipt(VulkanSdrWaylandPresentationResult::PENDING_NO_IMAGE);
    case VulkanWaylandPresentationStatus::ACQUIRE_PRESENT_RELEASE_READY:
      return MakeReceipt(VulkanSdrWaylandPresentationResult::PENDING_NO_IMAGE);
    case VulkanWaylandPresentationStatus::ACQUIRE_PRESENT_RELEASE_UNSUPPORTED:
    case VulkanWaylandPresentationStatus::ACQUIRE_PRESENT_RELEASE_FAILED:
      m_executor.reset();
      return MakeReceipt(VulkanSdrWaylandPresentationResult::COMPLETION_FAILED);
    case VulkanWaylandPresentationStatus::ACQUIRE_SUBOPTIMAL:
      m_lastReceipt.result = VulkanSdrWaylandPresentationResult::SUBOPTIMAL;
      m_lastReceipt.imageIndex = m_executor->AcquiredImage().index;
      m_lastReceipt.imageGeneration = m_executor->AcquiredImage().imageGeneration;
      m_lastReceipt.applicationCompletion = m_executor->CompletionToken();
      return m_lastReceipt;
    case VulkanWaylandPresentationStatus::PENDING:
      return MakeReceipt(VulkanSdrWaylandPresentationResult::COMPLETION_PENDING);
    case VulkanWaylandPresentationStatus::COMPLETE:
      m_executor.reset();
      return MakeReceipt(VulkanSdrWaylandPresentationResult::PRESENTED);
    case VulkanWaylandPresentationStatus::INVALID_INPUT:
    case VulkanWaylandPresentationStatus::AUTHORIZATION_REJECTED:
      m_executor.reset();
      return MakeReceipt(VulkanSdrWaylandPresentationResult::INVALID_REQUEST);
    case VulkanWaylandPresentationStatus::ACQUIRE_OUT_OF_DATE:
      m_executor.reset();
      return MakeReceipt(VulkanSdrWaylandPresentationResult::OUT_OF_DATE);
    case VulkanWaylandPresentationStatus::ACQUIRE_SURFACE_LOST:
      m_executor.reset();
      return MakeReceipt(VulkanSdrWaylandPresentationResult::SURFACE_LOST);
    case VulkanWaylandPresentationStatus::ACQUIRE_DEVICE_LOST:
      m_executor.reset();
      return MakeReceipt(VulkanSdrWaylandPresentationResult::DEVICE_LOST);
    case VulkanWaylandPresentationStatus::ACQUIRE_FAILED:
      m_executor.reset();
      return MakeReceipt(VulkanSdrWaylandPresentationResult::PENDING_NO_IMAGE);
    case VulkanWaylandPresentationStatus::COMMAND_BEGIN_FAILED:
    case VulkanWaylandPresentationStatus::COMMAND_END_FAILED:
    case VulkanWaylandPresentationStatus::SUBMIT_FAILED:
      m_executor.reset();
      return MakeReceipt(VulkanSdrWaylandPresentationResult::SUBMISSION_FAILED);
    case VulkanWaylandPresentationStatus::PRESENT_FAILED:
      return MakeReceipt(VulkanSdrWaylandPresentationResult::PRESENT_FAILED);
    case VulkanWaylandPresentationStatus::CONTAINED:
    case VulkanWaylandPresentationStatus::COMPLETION_FAILED:
      m_executor.reset();
      return MakeReceipt(VulkanSdrWaylandPresentationResult::COMPLETION_FAILED);
  }
  m_executor.reset();
  return MakeReceipt(VulkanSdrWaylandPresentationResult::INVALID_REQUEST);
}

VulkanSdrWaylandPresentationReceipt
VulkanSdrWaylandPresentationCoordinator::Reconcile() noexcept
{
  if (!m_executor)
    return MakeReceipt(VulkanSdrWaylandPresentationResult::PRESENTED);
  if (m_executor->IsWaitingForPresentRelease())
  {
    const auto status = m_executor->Reconcile();
    if (status == VulkanWaylandPresentationStatus::ACQUIRE_PRESENT_RELEASE_PENDING)
      return MakeReceipt(VulkanSdrWaylandPresentationResult::PENDING_NO_IMAGE);
    if (status == VulkanWaylandPresentationStatus::ACQUIRE_PRESENT_RELEASE_READY)
      return MakeReceipt(VulkanSdrWaylandPresentationResult::PENDING_NO_IMAGE);
    m_executor.reset();
    return MakeReceipt(VulkanSdrWaylandPresentationResult::COMPLETION_FAILED);
  }
  const auto status = m_executor->Reconcile();
  if (status == VulkanWaylandPresentationStatus::PENDING)
    return MakeReceipt(VulkanSdrWaylandPresentationResult::COMPLETION_PENDING);
  if (status == VulkanWaylandPresentationStatus::CONTAINED)
    return MakeReceipt(VulkanSdrWaylandPresentationResult::COMPLETION_FAILED);
  if (status == VulkanWaylandPresentationStatus::COMPLETE)
  {
    m_executor.reset();
    return MakeReceipt(VulkanSdrWaylandPresentationResult::PRESENTED);
  }
  m_executor.reset();
  return MakeReceipt(VulkanSdrWaylandPresentationResult::COMPLETION_FAILED);
}
} // namespace KODI::RENDERING::VULKAN
