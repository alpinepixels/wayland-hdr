#include "VulkanWaylandPresentationExecutor.h"

#include "VulkanFusedOutputPrimitive.h"
#include "VulkanCompositionColor.h"
#include "VulkanOutputNumericalPolicy.h"
#include "VulkanImageLayout.h"
#include "VulkanGuiNavigationTrace.h"
#include "utils/FlightRecorder.h"
#include "windowing/wayland/ImageDescriptionPreparation.h"

#include <cstdint>

namespace KODI::RENDERING::VULKAN
{
namespace
{
class ExecutorFlightResult final
{
public:
  ExecutorFlightResult(const VulkanWaylandPresentationExecutor& executor, uint16_t reason) noexcept
    : m_executor(executor), m_reason(reason), m_before(executor.Status())
  {
  }
  ~ExecutorFlightResult()
  {
    if (!KODI::UTILS::FlightRecorderIsEnabled())
      return;
    const auto& image = m_executor.AcquiredImage();
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE,
        static_cast<uint16_t>(m_executor.Status()), m_reason,
        {m_executor.DiagnosticOpportunityIdentity(), static_cast<uint64_t>(m_before),
         static_cast<uint64_t>(m_executor.Status()), m_executor.IsPending(),
         m_executor.IsWaitingForPresentRelease(), image.index, image.imageGeneration,
         m_executor.CompletionToken().timelineValue,
         static_cast<uint64_t>(reinterpret_cast<uintptr_t>(image.acquireSemaphore)),
         static_cast<uint64_t>(reinterpret_cast<uintptr_t>(image.acquireFence)),
         static_cast<uint64_t>(m_executor.InvalidInputReason()),
         static_cast<uint64_t>(m_executor.AcquireAttempted())});
    if (const auto* record = m_executor.DiagnosticImageRecord();
        record && image.imageGeneration != 0)
    {
      const auto& operation = record->presentOperation;
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE,
          static_cast<uint16_t>(record->state), 321,
          {m_executor.DiagnosticOpportunityIdentity(), record->index,
           record->swapchainGeneration, record->imageGeneration,
           static_cast<uint64_t>(record->state), operation ? operation->identity.serial : 0,
           operation ? operation->identity.surfaceGeneration : 0,
           operation ? operation->identity.swapchainGeneration : 0,
           operation ? operation->identity.imageGeneration : 0,
           operation ? static_cast<uint64_t>(operation->releaseFenceRequired) : 0,
           operation ? static_cast<uint64_t>(operation->enqueue) : 0,
           operation ? static_cast<uint64_t>(operation->result) : 0});
    }
  }

private:
  const VulkanWaylandPresentationExecutor& m_executor;
  uint16_t m_reason;
  VulkanWaylandPresentationStatus m_before;
};
} // namespace

std::optional<std::array<uint64_t, 12>> MakeSdrVideoWsiSubmissionFacts(
    const VulkanCompletedSdrOutput& output,
    uint64_t feedbackIdentity,
    const VulkanWaylandAcquiredImage& acquired,
    const VulkanWaylandPresentOperation& operation) noexcept
{
  if (!output.videoSourceIdentity ||
      !output.videoSourceIdentity->IsPresentationAdmissible() || feedbackIdentity == 0 ||
      !acquired.IsValid() || operation.enqueue != VulkanWaylandPresentEnqueueDisposition::ENQUEUED ||
      !operation.identity.IsValid() ||
      operation.identity.swapchainGeneration != acquired.swapchainGeneration ||
      operation.identity.imageGeneration != acquired.imageGeneration)
    return std::nullopt;

  const auto& source = *output.videoSourceIdentity;
  const uint64_t resultAndFenceFacts = static_cast<uint32_t>(operation.result) |
                                       (static_cast<uint64_t>(acquired.acquireFence != VK_NULL_HANDLE)
                                        << 32U) |
                                       (static_cast<uint64_t>(acquired.acquireSemaphore != VK_NULL_HANDLE)
                                        << 33U) |
                                       (static_cast<uint64_t>(operation.releaseFenceRequired) << 34U);
  return std::array<uint64_t, 12>{source.epoch,
                                  source.sequence,
                                  source.timelineGeneration,
                                  output.workTicket ? output.workTicket->identity.authorityGeneration : 0,
                                  output.workTicket ? output.workTicket->identity.value : 0,
                                  feedbackIdentity,
                                  operation.identity.serial,
                                  operation.identity.surfaceGeneration,
                                  operation.identity.swapchainGeneration,
                                  acquired.index,
                                  operation.identity.imageGeneration,
                                  resultAndFenceFacts};
}

std::optional<KODI::VIDEO::VideoPresentationOutputIdentity>
MakeSdrVideoPresentationOutputIdentity(const VulkanCompletedSdrOutput& output) noexcept
{
  if (!output.IsValid() || !output.videoSourceIdentity || !output.workTicket ||
      output.fieldOutputOperation || output.workTicket->source != *output.videoSourceIdentity ||
      output.workTicket->executionContextGeneration != output.executionContext.contextGeneration)
    return std::nullopt;
  const auto& ticket = *output.workTicket;
  const auto& handle = output.view.handle;
  // SDR publications use their transform generation together with the exact output handle
  // and completion token (the same publication identity used by the SDR coordinator).
  KODI::VIDEO::VideoPresentationOutputIdentity identity{
      ticket.identity, ticket.source, output.outputTransformGeneration, handle.poolGeneration,
      static_cast<uint64_t>(handle.slot), handle.slotGeneration, handle.targetGeneration,
      handle.imageGeneration, handle.executionContext.contextGeneration,
      ticket.runtimeOwnerIdentity, ticket.runtimeGeneration, std::nullopt,
      output.completion.timelineValue, output.outputTransformGeneration};
  return identity.IsValid() ? std::optional{identity} : std::nullopt;
}

KODI::VIDEO::VideoPresentationIssueResult ClassifySdrVideoPresentationIssue(
    const VulkanWaylandPresentOperationIdentity& attempted,
    const VulkanWaylandPresentOperation& operation) noexcept
{
  using Result = KODI::VIDEO::VideoPresentationIssueResult;
  // The pre-present hook is the only route to queuePresent. Without it, no native issue occurred.
  if (!attempted.IsValid() ||
      operation.enqueue == VulkanWaylandPresentEnqueueDisposition::NOT_ENQUEUED)
    return Result::DEFINITIVELY_NOT_SUBMITTED;
  if (operation.identity == attempted &&
      operation.enqueue == VulkanWaylandPresentEnqueueDisposition::ENQUEUED &&
      (operation.result == VK_SUCCESS || operation.result == VK_SUBOPTIMAL_KHR))
    return Result::ACCEPTED;
  return Result::UNCERTAIN;
}

VulkanWaylandPresentationExecutor::VulkanWaylandPresentationExecutor(
    VulkanCompletedSdrOutputPublication& publication,
    VulkanWaylandSwapchain& swapchain,
    VulkanWaylandFrameLifecycle& lifecycle,
    VulkanCommandPool& commandPool,
    VulkanCompletionAuthority& completion,
    VulkanQueueAuthority& queueAuthority,
    VulkanQueueCoordinate presentQueue,
    GraphicsExecutionContextIdentity identity,
    VulkanWaylandPresentationNativeApi api) noexcept
  : m_publication(&publication),
    m_swapchain(&swapchain),
    m_lifecycle(&lifecycle),
    m_commandPool(&commandPool),
    m_completion(&completion),
    m_queueAuthority(&queueAuthority),
    m_presentQueue(presentQueue),
    m_identity(identity),
    m_api(api)
{
}

VulkanWaylandPresentationExecutor::VulkanWaylandPresentationExecutor(
    VulkanWaylandSwapchain& swapchain,
    VulkanWaylandFrameLifecycle& lifecycle,
    VulkanCommandPool& commandPool,
    VulkanCompletionAuthority& completion,
    VulkanQueueAuthority& queueAuthority,
    VulkanQueueCoordinate presentQueue,
    GraphicsExecutionContextIdentity identity) noexcept
  : m_swapchain(&swapchain),
    m_lifecycle(&lifecycle),
    m_commandPool(&commandPool),
    m_completion(&completion),
    m_queueAuthority(&queueAuthority),
    m_presentQueue(presentQueue),
    m_identity(identity)
{
}

VulkanWaylandPresentationExecutor::~VulkanWaylandPresentationExecutor()
{
  if (m_state == VulkanWaylandPresentationStatus::PENDING ||
      m_state == VulkanWaylandPresentationStatus::ACQUIRE_PENDING)
    Contain(true);
  // Never recycle a descriptor whose command has not been proved complete.
  if (m_nativeGuiDescriptor)
    m_nativeGuiDescriptor->AbandonForDeviceTeardown();
}

void VulkanWaylandPresentationExecutor::Contain(bool submitted) noexcept
{
  if (submitted)
  {
    m_state = VulkanWaylandPresentationStatus::CONTAINED;
    return;
  }
  if (m_lifecycle && m_swapchain)
    static_cast<void>(m_lifecycle->AbandonAcquired(*m_swapchain, m_acquired));
  m_read.Release();
  m_acquired = {};
  m_token = {};
  m_recording = {};
  m_state = VulkanWaylandPresentationStatus::COMPLETION_FAILED;
}

VulkanWaylandPresentationStatus VulkanWaylandPresentationExecutor::Execute(
    uint32_t semaphoreIndex, uint64_t timeout,
    const std::function<bool(const VulkanWaylandPresentOperationIdentity&)>&
        beforeNativePresent,
    std::optional<VulkanWaylandPresentOperation>* nativePresentOperation) noexcept
{
  if (nativePresentOperation)
    nativePresentOperation->reset();
  m_acquireAttempted = false;
  const ExecutorFlightResult flightResult(*this, 304);
  if (m_state != VulkanWaylandPresentationStatus::COMPLETE &&
      m_state != VulkanWaylandPresentationStatus::ACQUIRE_PENDING)
    return InvalidInput(VulkanWaylandPresentationInvalidInput::STATE);
  if (m_state == VulkanWaylandPresentationStatus::ACQUIRE_PENDING)
  {
    semaphoreIndex = m_pendingSemaphoreIndex;
    timeout = m_pendingAcquireTimeout;
  }
  if (!m_publication)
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
      m_queueAuthority->ExecutionContext() != m_identity)
    return InvalidInput(VulkanWaylandPresentationInvalidInput::EXECUTION_IDENTITY);
  // A typed linear transport may use the same bit-preserving native copy. Unlike
  // ordinary SDR it must have an explicit surface-authority issue hook. The
  // caller remains responsible for exact image-description attachment and settlement;
  // this low-level copy does not confer either of those authorities.
  const bool linear = m_swapchain->Format() == VK_FORMAT_R16G16B16A16_SFLOAT;
  if (linear)
  {
    const auto& contract = m_swapchain->PresentationContract();
    const auto& output = m_publication->Current();
    if (contract.signal != VulkanWaylandPresentationSignal::SDR_LINEAR ||
        !contract.IsValidFor(m_swapchain->Format(), m_swapchain->ColorSpace()) ||
        !beforeNativePresent || !output || !output->IsValid() ||
        output->sdrPixelTransfer != VulkanSdrPixelTransfer::LINEAR ||
        output->view.format != m_swapchain->Format())
      return InvalidInput(VulkanWaylandPresentationInvalidInput::SWAPCHAIN_FORMAT);
  }
  else if (m_swapchain->Format() != VK_FORMAT_B8G8R8A8_UNORM)
    return InvalidInput(VulkanWaylandPresentationInvalidInput::SWAPCHAIN_FORMAT);
  if (m_swapchain->Extent().width == 0 || m_swapchain->Extent().height == 0)
    return InvalidInput(VulkanWaylandPresentationInvalidInput::SWAPCHAIN_EXTENT);
  if (m_api.cmdPipelineBarrier == nullptr)
    return InvalidInput(VulkanWaylandPresentationInvalidInput::API_PIPELINE_BARRIER);
  if (m_api.cmdCopyImage == nullptr)
    return InvalidInput(VulkanWaylandPresentationInvalidInput::API_COPY_IMAGE);

  m_acquireAttempted = true;
  if (KODI::UTILS::FlightRecorderIsEnabled())
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::SUBMIT,
        0, 308,
        {m_diagnosticOpportunityIdentity, semaphoreIndex, timeout, m_swapchain->Generation(),
         static_cast<uint64_t>(m_state), static_cast<uint64_t>(m_acquired.IsValid()),
         m_acquired.index, m_acquired.imageGeneration, 0, 0, 0, 0});
  const auto acquireStatus = m_lifecycle->Acquire(*m_swapchain, semaphoreIndex, timeout,
                                                  m_acquired,
                                                  m_diagnosticOpportunityIdentity);
  if (KODI::UTILS::FlightRecorderIsEnabled())
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE,
        static_cast<uint16_t>(acquireStatus), 309,
        {m_diagnosticOpportunityIdentity, static_cast<uint64_t>(acquireStatus),
         m_acquired.swapchainGeneration, m_acquired.index, m_acquired.imageGeneration,
         static_cast<uint64_t>(reinterpret_cast<uintptr_t>(m_acquired.acquireSemaphore)),
         static_cast<uint64_t>(reinterpret_cast<uintptr_t>(m_acquired.acquireFence)),
         m_acquired.acquireFenceIndex, static_cast<uint64_t>(m_acquired.IsValid()),
         static_cast<uint64_t>(m_state), 0, 0});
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
      case VulkanWaylandFrameStatus::ACQUIRE_PENDING:
        m_pendingSemaphoreIndex = semaphoreIndex;
        m_pendingAcquireTimeout = timeout;
        m_state = VulkanWaylandPresentationStatus::ACQUIRE_PENDING;
        return VulkanWaylandPresentationStatus::ACQUIRE_PENDING;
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

  if (!m_publication->AcquireRead(m_read))
  {
    m_invalidInput = VulkanWaylandPresentationInvalidInput::SOURCE_READ;
    Contain(false);
    return VulkanWaylandPresentationStatus::INVALID_INPUT;
  }
  const auto source = m_read.View();
  if (!source.IsValid())
  {
    m_invalidInput = VulkanWaylandPresentationInvalidInput::SOURCE_VIEW_INVALID;
    Contain(false);
    return VulkanWaylandPresentationStatus::INVALID_INPUT;
  }
  const auto& currentOutput = m_publication->Current();
  if (source.format != m_swapchain->Format() ||
      (linear && (!currentOutput || !currentOutput->IsValid() ||
                  currentOutput->view.handle != m_read.Handle() ||
                  currentOutput->sdrPixelTransfer != VulkanSdrPixelTransfer::LINEAR)))
  {
    m_invalidInput = VulkanWaylandPresentationInvalidInput::SOURCE_FORMAT;
    Contain(false);
    return VulkanWaylandPresentationStatus::INVALID_INPUT;
  }
  if (source.extent.width != m_swapchain->Extent().width ||
      source.extent.height != m_swapchain->Extent().height)
  {
    m_invalidInput = VulkanWaylandPresentationInvalidInput::SOURCE_EXTENT;
    Contain(false);
    return VulkanWaylandPresentationStatus::INVALID_INPUT;
  }
  if (source.layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
  {
    m_invalidInput = VulkanWaylandPresentationInvalidInput::SOURCE_LAYOUT;
    Contain(false);
    return VulkanWaylandPresentationStatus::INVALID_INPUT;
  }
  if (source.handle.executionContext != m_identity)
  {
    m_invalidInput = VulkanWaylandPresentationInvalidInput::SOURCE_EXECUTION_IDENTITY;
    Contain(false);
    return VulkanWaylandPresentationStatus::INVALID_INPUT;
  }

  // A deferred acquire must not substitute a newer publication for the one whose feedback
  // identity was reserved by the caller. No permit has been reserved at this point.
  const auto* exactOutput = m_publication->Current() ? &*m_publication->Current() : nullptr;
  if (m_videoPermitOutput &&
      (!exactOutput || exactOutput->view.handle != m_read.Handle() ||
       MakeSdrVideoPresentationOutputIdentity(*exactOutput) != m_videoPermitOutput))
  {
    Contain(false);
    return VulkanWaylandPresentationStatus::AUTHORIZATION_REJECTED;
  }

  if (m_commandPool->Begin(m_recording, m_identity, m_commandOrigin,
                           KODI::UTILS::FlightVulkanCommandStage::NATIVE_PRESENTATION) !=
      VulkanCommandBeginStatus::SUCCESS)
  {
    Contain(false);
    return VulkanWaylandPresentationStatus::COMMAND_BEGIN_FAILED;
  }

  VulkanImageLayoutBarrierIntent sourceIntent{};
  VulkanImageLayoutBarrierIntent destinationIntent{};
  const auto* imageRecord = m_lifecycle->Record(m_acquired.index);
  if (!imageRecord)
  {
    m_invalidInput = VulkanWaylandPresentationInvalidInput::ACQUIRED_RECORD;
    static_cast<void>(m_commandPool->Abort(m_recording, m_identity));
    Contain(false);
    return VulkanWaylandPresentationStatus::INVALID_INPUT;
  }
  const auto oldDestination = imageRecord->layout;
  if (!GetVulkanImageLayoutBarrierIntent(VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                          VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, sourceIntent) ||
      !GetVulkanAcquiredImageCopyBarrierIntent(oldDestination, destinationIntent))
  {
    m_invalidInput = VulkanWaylandPresentationInvalidInput::BARRIER_INTENT;
    static_cast<void>(m_commandPool->Abort(m_recording, m_identity));
    Contain(false);
    return VulkanWaylandPresentationStatus::INVALID_INPUT;
  }
  VkImageMemoryBarrier barriers[2]{};
  barriers[0].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
  barriers[0].srcAccessMask = sourceIntent.srcAccess;
  barriers[0].dstAccessMask = sourceIntent.dstAccess;
  barriers[0].oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  barriers[0].newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
  barriers[0].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barriers[0].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barriers[0].image = source.image;
  barriers[0].subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  barriers[1] = barriers[0];
  barriers[1].srcAccessMask = destinationIntent.srcAccess;
  barriers[1].dstAccessMask = destinationIntent.dstAccess;
  barriers[1].oldLayout = oldDestination;
  barriers[1].newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  barriers[1].image = m_swapchain->Image(m_acquired.index);
  if (KODI::UTILS::FlightRecorderProfileIsEnabled(
          KODI::UTILS::FlightRecorderProfile::FULL))
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::VULKAN_RESOURCE, KODI::UTILS::FlightEvent::STATE, 2,
        static_cast<uint16_t>(KODI::UTILS::FlightVulkanResourceReason::PRESENTATION_BARRIERS),
        {m_recording.instance.value, m_swapchain->Generation(), m_acquired.index,
         source.handle.targetGeneration, source.handle.imageGeneration,
         static_cast<uint64_t>(VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL),
         static_cast<uint64_t>(VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL),
         static_cast<uint64_t>(oldDestination),
         static_cast<uint64_t>(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL),
         static_cast<uint64_t>(source.format), static_cast<uint64_t>(m_swapchain->Format()),
         (static_cast<uint64_t>(source.extent.width) << 32) | source.extent.height});
  m_api.cmdPipelineBarrier(m_recording.commandBuffer,
                           sourceIntent.srcStage | destinationIntent.srcStage,
                           sourceIntent.dstStage | destinationIntent.dstStage, 0, 0, nullptr, 0,
                           nullptr, 2, barriers);

  VkImageCopy region{};
  region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  region.extent = {source.extent.width, source.extent.height, 1};
  m_api.cmdCopyImage(m_recording.commandBuffer, source.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                     m_swapchain->Image(m_acquired.index), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
                     &region);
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

  // Return the source to the shader-read layout its publication records once this submission
  // completes (CommitReadLayout below). Without this barrier the image stays in
  // TRANSFER_SRC_OPTIMAL while every later reader transitions or samples it as
  // SHADER_READ_ONLY_OPTIMAL, so its content is undefined to them. The PQ presenter does the same.
  VulkanImageLayoutBarrierIntent sourceFromCopy{};
  VulkanImageLayoutBarrierIntent presentIntent{};
  if (!GetVulkanImageLayoutBarrierIntent(VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                          VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                          sourceFromCopy) ||
      !GetVulkanImageLayoutBarrierIntent(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                          VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, presentIntent))
  {
    static_cast<void>(m_commandPool->Abort(m_recording, m_identity));
    Contain(false);
    return VulkanWaylandPresentationStatus::INVALID_INPUT;
  }
  barriers[0].srcAccessMask = sourceFromCopy.srcAccess;
  barriers[0].dstAccessMask = sourceFromCopy.dstAccess;
  barriers[0].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
  barriers[0].newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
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
  m_token.presentationGeneration = m_swapchain->Generation();
  if (m_lifecycle->MarkSubmitted(m_acquired, m_token) != VulkanWaylandFrameStatus::SUCCESS)
  {
    Contain(true);
    return VulkanWaylandPresentationStatus::SUBMIT_FAILED;
  }
  VulkanWaylandPresentOperation presentOperation{};
  const auto issue = PresentSubmitted(exactOutput && exactOutput->workTicket
                                         ? &*exactOutput->workTicket : nullptr,
                                     beforeNativePresent, presentOperation);
  if (!issue)
  {
    Contain(true);
    return VulkanWaylandPresentationStatus::PRESENT_FAILED;
  }
  const auto present = *issue;
  if (nativePresentOperation)
    *nativePresentOperation = presentOperation;
  const auto* presentedOutput =
      m_publication && m_publication->Current() ? &*m_publication->Current() : nullptr;
  if (KODI::UTILS::FlightRecorderIsEnabled() && presentedOutput && m_read.IsValid() &&
      presentedOutput->view.handle == m_read.Handle())
  {
    if (const auto facts = MakeSdrVideoWsiSubmissionFacts(
            *presentedOutput, m_presentationFeedbackIdentity, m_acquired, presentOperation))
    {
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::SUBMIT,
          static_cast<uint16_t>(presentOperation.result), 112, *facts);
    }
  }
  if (KODI::UTILS::FlightGuiNavigationSnapshotTraceEnabled() && presentedOutput &&
      presentedOutput->guiContentIdentity && m_presentationFeedbackIdentity != 0 &&
      KODI::UTILS::ShouldRecordFlightGuiNavigationSnapshotSample(
          KODI::UTILS::FlightGuiNavigationTraceStage::WSI_PRESENT,
          MakeFlightGuiNavigationSnapshotIdentity(*presentedOutput->guiContentIdentity)))
  {
    const auto& gui = *presentedOutput->guiContentIdentity;
    const auto& output = presentedOutput->view.handle;
    const auto event = presentOperation.enqueue == VulkanWaylandPresentEnqueueDisposition::ENQUEUED
                           ? KODI::UTILS::FlightEvent::SUBMIT
                       : presentOperation.enqueue == VulkanWaylandPresentEnqueueDisposition::NOT_ENQUEUED
                           ? KODI::UTILS::FlightEvent::REJECT
                           : KODI::UTILS::FlightEvent::DEFER;
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT, event,
        static_cast<uint16_t>(present),
        static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::GUI_NAVIGATION_WSI_PRESENT),
        {gui.navigationEventWatermark, gui.watermarkInputIdentity,
         gui.watermarkApplicationIteration, m_presentationFeedbackIdentity,
         presentOperation.identity.serial, presentOperation.identity.surfaceGeneration,
         presentOperation.identity.swapchainGeneration, m_acquired.index,
         presentOperation.identity.imageGeneration, output.poolGeneration, output.slot,
         output.slotGeneration});
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT, event,
        static_cast<uint16_t>(presentOperation.enqueue),
        static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::GUI_NAVIGATION_WSI_PRESENT),
        {gui.navigationEventWatermark, m_presentationFeedbackIdentity,
         presentedOutput->outputTransformGeneration, output.targetGeneration,
         output.imageGeneration, gui.contentGeneration, gui.target.poolGeneration,
         gui.target.slot, gui.target.slotGeneration, gui.target.targetGeneration,
         gui.imageGeneration, static_cast<uint32_t>(presentOperation.result)});
    const auto snapshot = MakeFlightGuiNavigationSnapshotIdentity(gui);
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
              MakeFlightGuiTargetResourceIdentity(output), presentOperation.identity.serial,
              presentOperation.identity.swapchainGeneration, m_acquired.index,
              presentOperation.identity.imageGeneration));
    }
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

std::optional<VulkanWaylandFrameStatus> VulkanWaylandPresentationExecutor::PresentSubmitted(
    const KODI::VIDEO::VideoPresentationWorkTicket* ticket,
    const std::function<bool(const VulkanWaylandPresentOperationIdentity&)>& beforeNativePresent,
    VulkanWaylandPresentOperation& presentOperation) noexcept
{
  std::optional<KODI::VIDEO::VideoPresentationPermit> videoPermit;
  if (m_videoPermitOutput)
  {
    const auto& callbacks = m_videoPermitCallbacks;
    // Reserve and begin outside the native queue lock, just as the PQ executor does.
    // All acquire and copy failures above this edge have no permit to settle.
    if (callbacks.reserveIssue && callbacks.beginIssue && callbacks.finishIssue &&
        callbacks.cancelIssue && ticket &&
        m_presentationFeedbackIdentity != 0 && m_feedbackOwner.beginIssue)
      videoPermit = callbacks.reserveIssue(callbacks.context, *ticket,
                                           *m_videoPermitOutput, m_presentationFeedbackIdentity);
    if (!ticket || !videoPermit || !videoPermit->IsValid() ||
        videoPermit->workTicket != *ticket ||
        videoPermit->output != *m_videoPermitOutput ||
        videoPermit->feedbackId != m_presentationFeedbackIdentity ||
        !callbacks.beginIssue(callbacks.context, *videoPermit))
    {
      if (videoPermit && callbacks.cancelIssue)
        callbacks.cancelIssue(callbacks.context, *videoPermit);
      // GPU work was already accepted. Keep the WSI image owned until settlement.
      return std::nullopt;
    }
  }
  VulkanWaylandPresentOperationIdentity feedbackAttempt;
  bool feedbackCreated{};
  const auto issueHook = [&](const VulkanWaylandPresentOperationIdentity& operation)
  {
    if (videoPermit || m_feedbackOwner.beginIssue)
      feedbackAttempt = operation;
    if (m_feedbackOwner.beginIssue)
    {
      if (!m_feedbackOwner.beginIssue(operation, feedbackCreated))
        return false;
    }
    return !beforeNativePresent || beforeNativePresent(operation);
  };
  const auto present = m_lifecycle->Present(*m_swapchain, *m_queueAuthority, m_presentQueue,
                                            m_acquired, presentOperation,
                                            m_diagnosticOpportunityIdentity,
                                            issueHook);
  if (videoPermit)
  {
    const auto issueResult = ClassifySdrVideoPresentationIssue(feedbackAttempt, presentOperation);
    const KODI::VIDEO::VideoPresentationNativeAttemptIdentity attempt{
        feedbackAttempt.executionContext.contextGeneration, feedbackAttempt.surfaceGeneration,
        feedbackAttempt.swapchainGeneration, feedbackAttempt.imageGeneration, feedbackAttempt.serial};
    m_videoPermitCallbacks.finishIssue(m_videoPermitCallbacks.context, *videoPermit,
                                      issueResult, attempt);
  }
  if (feedbackCreated && m_feedbackOwner.finishIssue)
    m_feedbackOwner.finishIssue(feedbackAttempt, presentOperation);
  if (feedbackAttempt.IsValid() && m_feedbackOwner.finishAttempt)
    m_feedbackOwner.finishAttempt(feedbackAttempt, presentOperation);
  return present;
}

VulkanWaylandPresentationStatus VulkanWaylandPresentationExecutor::ExecuteDirect(
    const VulkanWaylandAcquiredImage& acquired,
    const VulkanGpuCompletionDependency& writerCompletion,
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
    uint64_t outputTransformGeneration,
    const std::function<bool(const VulkanWaylandPresentOperationIdentity&)>& beforeNativePresent,
    std::optional<VulkanWaylandPresentOperation>* nativePresentOperation,
    const std::shared_ptr<KODI::WINDOWING::WAYLAND::CWaylandCandidateImageDescriptionOwner>&
        linearHdrDescription) noexcept
{
  using namespace KODI::VIDEO;
  using namespace KODI::WINDOWING::WAYLAND;
  if (nativePresentOperation)
    nativePresentOperation->reset();
  const ExecutorFlightResult flightResult(*this, 304);
  if (m_publication || m_state != VulkanWaylandPresentationStatus::COMPLETE ||
      m_recording.IsValid() || m_token.IsValid() || m_read.IsValid())
    return InvalidInput(VulkanWaylandPresentationInvalidInput::STATE);
  if (!m_swapchain || !m_lifecycle || !m_commandPool || !m_completion || !m_queueAuthority ||
      !m_identity.IsValid() || m_completion->ExecutionContext() != m_identity ||
      m_queueAuthority->ExecutionContext() != m_identity ||
      m_swapchain->ExecutionContext() != m_identity)
    return InvalidInput(VulkanWaylandPresentationInvalidInput::EXECUTION_IDENTITY);
  const auto& contract = m_swapchain->PresentationContract();
  const bool linearHdr = contract.signal == VulkanWaylandPresentationSignal::HDR_LINEAR;
  const bool hdr = contract.IsDirectHdrStorage(m_swapchain->Format(), m_swapchain->ColorSpace());
  if (!beforeNativePresent ||
      (hdr ? !linearHdrDescription :
             (linearHdrDescription || contract.signal != VulkanWaylandPresentationSignal::SDR_LINEAR)) ||
      contract.requiredImageUsage != VULKAN_WAYLAND_RENDERABLE_IMAGE_USAGE ||
      !contract.IsValidFor(m_swapchain->Format(), m_swapchain->ColorSpace()))
    return InvalidInput(VulkanWaylandPresentationInvalidInput::SWAPCHAIN_FORMAT);
  // A logical PQ ticket is not sufficient: the actual HDR description
  // must belong to this runtime, policy and drawable, and be attached already.
  // The owner hook still authorizes the exact native issue on this call.
  const auto description = linearHdrDescription ?
      std::optional{linearHdrDescription->GetSnapshot()} : std::nullopt;
  const auto descriptionCurrent = [&]() {
    if (!hdr)
      return true;
    const auto live = linearHdrDescription->GetSnapshot();
    const auto& identity = live.identity;
    const auto& target = ticket.presentationTargetIdentity;
    return identity.IsValid() && identity == description->identity &&
           live.preparedResourceGeneration == description->preparedResourceGeneration &&
           live.preparedResourceGeneration != 0 && live.physicalCompletionCount == 0 &&
           live.state == WaylandCandidateImageDescriptionState::READY &&
           live.createStatus == WaylandImageDescriptionPreparationCreateStatus::CREATED &&
           live.attachmentState == WaylandCandidateImageDescriptionAttachmentState::MARSHALLED &&
           live.parameters &&
           (linearHdr ? live.parameters->IsLinearHdrDescription() :
               (!live.parameters->linearHdrBt2020 && !live.parameters->linearSdrReferenceWhiteNits &&
                live.parameters->encoding == contract.surfaceEncoding &&
                live.parameters->primaries == contract.primaries &&
                live.parameters->transfer == contract.transfer &&
                live.parameters->range == contract.range &&
                live.parameters->staticMetadata.IsStructurallyValid())) &&
           identity.runtimeCandidate.value == ticket.runtimeOwnerIdentity &&
           identity.runtimeGeneration == ticket.runtimeGeneration &&
           identity.outputPolicy == OutputPolicyGenerationIdentity{
               ticket.outputPolicyAuthorityIdentity, ticket.outputPolicyGeneration} &&
           identity.surface == target.surface && identity.drawable == target.drawable &&
           identity.surface.generation == m_swapchain->SurfaceGeneration() &&
           target.output.surfaceEncoding == contract.surfaceEncoding &&
           target.output.primaries == contract.primaries && target.output.transfer == contract.transfer &&
           target.output.range == contract.range && target.output.targetEncoding == OutputEncoding::PQ_BT2020;
  };
  if (!descriptionCurrent())
    return InvalidInput(VulkanWaylandPresentationInvalidInput::SWAPCHAIN_FORMAT);
  if (!acquired.IsValid() || !acquired.acquireSerial ||
      acquired.swapchainGeneration != m_swapchain->Generation())
    return InvalidInput(VulkanWaylandPresentationInvalidInput::ACQUIRED_IMAGE);
  const auto* record = m_lifecycle->Record(acquired.index);
  if (!record || record->state != VulkanWaylandImageState::ACQUIRED ||
      record->acquireSerial != acquired.acquireSerial ||
      record->imageGeneration != acquired.imageGeneration || !record->directWriteClaimed ||
      record->directHandoffAttempted || record->directWriteContained ||
      record->directProducerCompletion != writerCompletion.Token())
    return InvalidInput(VulkanWaylandPresentationInvalidInput::ACQUIRED_RECORD);
  {
    VideoPresentationOutputIdentity output{};
    output.workTicketIdentity = ticket.identity;
    output.source = ticket.source;
    output.targetGeneration = ticket.presentationTargetGeneration;
    output.imageGeneration = acquired.imageGeneration;
    output.executionContextGeneration = m_identity.contextGeneration;
    output.runtimeOwnerIdentity = ticket.runtimeOwnerIdentity;
    output.runtimeGeneration = ticket.runtimeGeneration;
    output.completionTimelineValue = writerCompletion.Token().timelineValue;
    output.outputTransformGeneration = outputTransformGeneration;
    output.directOutput = VideoPresentationDirectOutputIdentity{m_swapchain->SurfaceGeneration(),
        acquired.swapchainGeneration, acquired.index, acquired.imageGeneration, acquired.acquireSerial};
    const auto& callbacks = m_videoPermitCallbacks;
    if (!ticket.IsValid() || ticket.executionContextGeneration != m_identity.contextGeneration ||
        ticket.presentationTargetIdentity.output.surfaceEncoding != contract.surfaceEncoding ||
        !output.IsValid() || (m_videoPermitOutput && *m_videoPermitOutput != output) ||
        !callbacks.reserveIssue || !callbacks.beginIssue || !callbacks.finishIssue ||
        !callbacks.cancelIssue || !m_presentationFeedbackIdentity || !m_feedbackOwner.beginIssue)
      return InvalidInput(VulkanWaylandPresentationInvalidInput::ACQUIRED_RECORD);
    m_videoPermitOutput = output;
  }
  m_acquired = acquired;
  m_directCommandComplete = false;
  const auto handoff = m_lifecycle->SubmitDirectWriteHandoff(*m_swapchain, acquired,
      writerCompletion, *m_commandPool, *m_completion, m_commandOrigin, m_recording, m_token);
  if (handoff != VulkanWaylandFrameStatus::SUCCESS)
  {
    // A capacity miss before command issue leaves the exact claim retryable. After an
    // attempted submit, no copy or replacement acquire is allowed by the lifecycle.
    if (record->directHandoffAttempted)
      Contain(true);
    return handoff == VulkanWaylandFrameStatus::NOT_READY
               ? VulkanWaylandPresentationStatus::COMMAND_BEGIN_FAILED
               : VulkanWaylandPresentationStatus::SUBMIT_FAILED;
  }
  m_token.presentationGeneration = acquired.swapchainGeneration;
  VulkanWaylandPresentOperation operation{};
  const auto issue = [&](const VulkanWaylandPresentOperationIdentity& identity) {
    return descriptionCurrent() && beforeNativePresent(identity);
  };
  const auto present = PresentSubmitted(&ticket, issue, operation);
  if (nativePresentOperation && present)
    *nativePresentOperation = operation;
  if (present != VulkanWaylandFrameStatus::SUCCESS && present != VulkanWaylandFrameStatus::SUBOPTIMAL)
  {
    Contain(true);
    return VulkanWaylandPresentationStatus::PRESENT_FAILED;
  }
  m_state = VulkanWaylandPresentationStatus::PENDING;
  return present == VulkanWaylandFrameStatus::SUBOPTIMAL
             ? VulkanWaylandPresentationStatus::ACQUIRE_SUBOPTIMAL
             : VulkanWaylandPresentationStatus::SUCCESS;
}

VulkanWaylandPresentationStatus VulkanWaylandPresentationExecutor::ExecuteNativeGui(
    const VulkanWaylandAcquiredImage& acquired,
    VulkanGuiTargetPool& guiPool,
    VulkanGuiCompletedTargetLease& lease,
    const VulkanGuiCurrentContentIdentity& content,
    const VulkanFusedOutputPipelineResult& pipeline,
    std::unique_ptr<VulkanCompositionDescriptorSet>& descriptor,
    VulkanFusedOutputRecordRequest draw,
    const std::function<bool(const VulkanWaylandPresentOperationIdentity&)>& beforeNativePresent,
    std::optional<VulkanWaylandPresentOperation>* nativePresentOperation,
    const std::shared_ptr<KODI::WINDOWING::WAYLAND::CWaylandCandidateImageDescriptionOwner>&
        hdrDescription) noexcept
{
  using Status = VulkanWaylandPresentationStatus;
  using namespace KODI::WINDOWING::WAYLAND;
  if (nativePresentOperation)
    nativePresentOperation->reset();
  if (m_publication || m_state != Status::COMPLETE || m_recording.IsValid() ||
      m_token.IsValid() || m_read.IsValid() || m_nativeGuiPool || m_nativeGuiDescriptor ||
      m_videoPermitOutput ||
      !beforeNativePresent)
    return InvalidInput(VulkanWaylandPresentationInvalidInput::STATE);
  if (!m_swapchain || !m_lifecycle || !m_commandPool || !m_completion || !m_queueAuthority ||
      !m_identity.IsValid() || m_completion->ExecutionContext() != m_identity ||
      m_queueAuthority->ExecutionContext() != m_identity ||
      m_swapchain->ExecutionContext() != m_identity || guiPool.ExecutionContext() != m_identity)
    return InvalidInput(VulkanWaylandPresentationInvalidInput::EXECUTION_IDENTITY);
  if (!acquired.IsValid() || !lease.IsValid() || !content.IsValid() ||
      content.target.poolGeneration != guiPool.PoolGeneration() ||
      lease.Identity() != content.target || !guiPool.HasQualifiedGuiOnlyContent() ||
      guiPool.CurrentContentIdentity() != std::optional{content})
    return InvalidInput(VulkanWaylandPresentationInvalidInput::SOURCE_READ);
  const auto& contract = m_swapchain->PresentationContract();
  const auto encoding = ResolveVulkanNativeGuiOutputEncoding(
      contract, m_swapchain->Format(), m_swapchain->ColorSpace(), draw);
  if (!encoding || !draw.transform.IsValid())
    return InvalidInput(VulkanWaylandPresentationInvalidInput::SWAPCHAIN_FORMAT);
  const bool hdr = *encoding != VulkanFusedOutputEncoding::SDR_LINEAR;
  if (hdr ? (!hdrDescription || !draw.transform.nativePqPolicy ||
             draw.transform.runtimeOutputRequest || draw.transform.videoProvenance ||
             draw.guiReferenceWhiteNits != std::optional{draw.transform.sdrReferenceWhiteNits} ||
             !m_presentationFeedbackIdentity || !m_feedbackOwner.beginIssue)
          : (hdrDescription || !draw.transform.runtimeOutputRequest ||
             draw.transform.runtimeOutputRequest->participants !=
                 KODI::WINDOWING::RuntimeOutputParticipants::GUI_ONLY))
    return InvalidInput(VulkanWaylandPresentationInvalidInput::SOURCE_READ);
  const auto description = hdrDescription ? std::optional{hdrDescription->GetSnapshot()}
                                          : std::nullopt;
  const auto descriptionCurrent = [&]() {
    if (!hdr)
      return true;
    const auto live = hdrDescription->GetSnapshot();
    return live.identity.IsValid() && live.identity == description->identity &&
           live.identity.outputPolicy == *draw.transform.nativePqPolicy &&
           live.identity.surface.generation == m_swapchain->SurfaceGeneration() &&
           live.preparedResourceGeneration != 0 &&
           live.preparedResourceGeneration == description->preparedResourceGeneration &&
           live.physicalCompletionCount == 0 &&
           live.state == WaylandCandidateImageDescriptionState::READY &&
           live.createStatus == WaylandImageDescriptionPreparationCreateStatus::CREATED &&
           live.attachmentState == WaylandCandidateImageDescriptionAttachmentState::MARSHALLED &&
           live.parameters && live.parameters->encoding == contract.surfaceEncoding &&
           live.parameters->primaries == contract.primaries &&
           live.parameters->transfer == contract.transfer && live.parameters->range == contract.range &&
           !live.parameters->linearSdrReferenceWhiteNits &&
           (contract.signal == VulkanWaylandPresentationSignal::HDR_LINEAR
                ? live.parameters->IsLinearHdrDescription()
                : !live.parameters->linearHdrBt2020 &&
                      live.parameters->staticMetadata.IsStructurallyValid());
  };
  if (!descriptionCurrent())
    return InvalidInput(VulkanWaylandPresentationInvalidInput::SWAPCHAIN_FORMAT);
  const auto view = lease.View();
  const VulkanGuiCurrentContentIdentity actual{lease.Identity(), view.ContentGeneration(),
      view.ImageGeneration(), view.NavigationMutationIdentity(), view.InputIdentity(),
      view.ApplicationIteration(), view.NavigationEventWatermark(), view.WatermarkInputIdentity(),
      view.WatermarkApplicationIteration()};
  if (!view.IsValid() || actual != content || draw.gui.image != view.Image() ||
      draw.gui.imageView != view.ImageView() || draw.gui.format != view.Format() ||
      draw.gui.extent.width != view.Extent().width || draw.gui.extent.height != view.Extent().height ||
      draw.gui.layout != view.Layout() || draw.gui.usage != view.Usage() ||
      draw.gui.targetGeneration != view.Identity().targetGeneration ||
      draw.gui.imageGeneration != view.ImageGeneration() ||
      draw.gui.premultipliedAlpha != view.PremultipliedAlpha() ||
      m_lifecycle->ResolveNativeColorAttachment(*m_swapchain, acquired) == VK_NULL_HANDLE)
    return InvalidInput(VulkanWaylandPresentationInvalidInput::ACQUIRED_RECORD);
  if (!descriptor || !descriptor->Binding().IsValid(VulkanCompositionMode::GUI_ONLY))
    return InvalidInput(VulkanWaylandPresentationInvalidInput::SOURCE_READ);
  draw.descriptors = descriptor->Binding();
  // The exact lease, not a caller-provided numerical envelope, supplies the GUI input.
  draw.gui.signalEnvelope = view.SignalEnvelope();
  if (hdr)
  {
    // Use the same numerical qualification as the conventional fused PQ producer.
    // Associate the mapped envelope with this exact native destination, not a pool image.
    const auto mapped = MapGuiSignalEnvelopeToHdrWorking(draw.gui.signalEnvelope,
        *draw.guiReferenceWhiteNits, content.target.targetGeneration, acquired.imageGeneration);
    if (!mapped || !QualifyVulkanPqInputEnvelope(draw.transform, *mapped,
                      acquired.imageGeneration, acquired.imageGeneration).IsValid())
      return InvalidInput(VulkanWaylandPresentationInvalidInput::SOURCE_READ);
  }
  m_acquired = acquired;
  m_directCommandComplete = false;
  m_invalidInput = VulkanWaylandPresentationInvalidInput::NONE;
  if (m_commandPool->Begin(m_recording, m_identity, m_commandOrigin,
                          KODI::UTILS::FlightVulkanCommandStage::FUSED_COMPOSITION_OUTPUT) !=
      VulkanCommandBeginStatus::SUCCESS)
    return Status::COMMAND_BEGIN_FAILED;
  const auto contain = [&]() noexcept {
    if (descriptor)
      m_nativeGuiDescriptor = std::move(descriptor);
    m_nativeGuiPool = &guiPool;
    if (lease.IsValid())
      static_cast<void>(guiPool.ContainConsumerAfterIssue(lease));
    m_lifecycle->ContainUncertainNativeGuiSubmission(acquired);
    Contain(true);
  };
  if (RecordVulkanNativeGuiOutput(m_recording.commandBuffer, *m_lifecycle, *m_swapchain,
                                 acquired, pipeline, draw) != VulkanFusedOutputRecordStatus::SUCCESS ||
      m_commandPool->End(m_recording, m_identity) != VulkanCommandEndStatus::SUCCESS)
  {
    if (m_commandPool->Abort(m_recording, m_identity) == VulkanCommandAbortStatus::SUCCESS)
      m_recording = {};
    else
      contain();
    return Status::COMMAND_END_FAILED;
  }
  const VulkanBinarySemaphoreSignal signal{m_swapchain->RenderFinishedSemaphore(acquired.index)};
  const VulkanCommandSubmitSynchronization sync{nullptr, 0, &signal, 1};
  if (m_commandPool->Submit(m_recording, m_identity, *m_completion, sync, m_token) !=
      VulkanCommandSubmitStatus::SUCCESS)
  {
    // Do not let a failed issue attempt fall back to a copy or release the GUI reader.
    contain();
    return Status::SUBMIT_FAILED;
  }
  m_nativeGuiDescriptor = std::move(descriptor);
  m_nativeGuiPool = &guiPool;
  m_token.presentationGeneration = acquired.swapchainGeneration;
  const auto native = m_lifecycle->MarkSubmitted(acquired, m_token);
  const auto gui = guiPool.MarkConsumerPending(lease, m_token);
  if (native != VulkanWaylandFrameStatus::SUCCESS || gui != VulkanGuiTargetPoolStatus::ACQUIRED)
  {
    contain();
    return Status::SUBMIT_FAILED;
  }
  VulkanWaylandPresentOperation operation{};
  const auto authorize = [&](const VulkanWaylandPresentOperationIdentity& identity) {
    return guiPool.CurrentContentIdentity() == std::optional{content} &&
           descriptionCurrent() && beforeNativePresent(identity);
  };
  const auto present = PresentSubmitted(nullptr, authorize, operation);
  if (nativePresentOperation && present)
    *nativePresentOperation = operation;
  if (present != VulkanWaylandFrameStatus::SUCCESS && present != VulkanWaylandFrameStatus::SUBOPTIMAL)
  {
    Contain(true); // a known submitted command can still settle without presenting
    return Status::PRESENT_FAILED;
  }
  m_state = Status::PENDING;
  return present == VulkanWaylandFrameStatus::SUBOPTIMAL ? Status::ACQUIRE_SUBOPTIMAL : Status::SUCCESS;
}

VulkanWaylandPresentationStatus VulkanWaylandPresentationExecutor::Reconcile(
    const std::function<bool(const VulkanWaylandPresentOperationIdentity&)>&
        beforeNativePresent,
    std::optional<VulkanWaylandPresentOperation>* nativePresentOperation) noexcept
{
  if (nativePresentOperation)
    nativePresentOperation->reset();
  const ExecutorFlightResult flightResult(*this, 305);
  if (m_state == VulkanWaylandPresentationStatus::ACQUIRE_PENDING)
  {
    const auto status = Execute(m_pendingSemaphoreIndex, m_pendingAcquireTimeout,
                                beforeNativePresent, nativePresentOperation);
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
  if (m_nativeGuiPool)
  {
    const auto* record = m_lifecycle->Record(m_acquired.index);
    if (!record || record->nativeGuiSubmissionUncertain ||
        record->acquireSerial != m_acquired.acquireSerial ||
        record->imageGeneration != m_acquired.imageGeneration ||
        record->completion != m_token)
    {
      Contain(true);
      return m_state;
    }
    if (!m_directCommandComplete)
    {
      const auto poll = m_commandPool->Poll(m_recording, m_identity);
      if (poll == VulkanCommandPollStatus::PENDING)
        return m_state;
      if (poll != VulkanCommandPollStatus::COMPLETE)
      {
        m_lifecycle->ContainUncertainNativeGuiSubmission(m_acquired);
        Contain(true);
        return m_state;
      }
      m_directCommandComplete = true;
      m_recording = {};
    }
    if (m_nativeGuiPool->Poll() == VulkanGuiTargetPoolStatus::CONTAINED ||
        m_lifecycle->CompleteSubmission(*m_swapchain, m_acquired) != VulkanWaylandFrameStatus::SUCCESS)
    {
      Contain(true);
      return m_state;
    }
    const bool contained = m_state == VulkanWaylandPresentationStatus::CONTAINED;
    m_nativeGuiPool = nullptr;
    m_nativeGuiDescriptor.reset();
    m_token = {};
    m_state = contained ? VulkanWaylandPresentationStatus::COMPLETION_FAILED
                        : VulkanWaylandPresentationStatus::COMPLETE;
    return m_state;
  }
  if (!m_publication)
  {
    if (!m_directCommandComplete)
    {
      if (!m_recording.IsValid() || !m_token.IsValid())
        return m_state; // uncertain issue, never invent completion
      const auto poll = m_commandPool->Poll(m_recording, m_identity);
      if (poll == VulkanCommandPollStatus::PENDING)
        return m_state;
      if (poll != VulkanCommandPollStatus::COMPLETE)
      {
        m_lifecycle->ContainUncertainDirectHandoff(m_acquired, m_token);
        Contain(true);
        return m_state;
      }
      m_directCommandComplete = true;
      m_recording = {};
    }
    if (!m_lifecycle->ObserveDirectWrapperCompletion(*m_swapchain, m_acquired, *m_completion))
      return m_state;
    // Retire the exact completed handoff on both success and containment. Native
    // presentation release remains independently owned by the WSI lifecycle.
    if (m_lifecycle->CompleteSubmission(*m_swapchain, m_acquired) !=
        VulkanWaylandFrameStatus::SUCCESS)
      return m_state;
    const bool contained = m_state == VulkanWaylandPresentationStatus::CONTAINED;
    m_token = {};
    m_state = contained ? VulkanWaylandPresentationStatus::COMPLETION_FAILED
                        : VulkanWaylandPresentationStatus::COMPLETE;
    return m_state;
  }
  const auto poll = m_commandPool->Poll(m_recording, m_identity);
  if (poll == VulkanCommandPollStatus::PENDING)
    return m_state;
  if (poll != VulkanCommandPollStatus::COMPLETE ||
      !m_publication->CommitReadLayout(m_read, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                       VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL) ||
      !m_publication->CommitReadLayout(m_read, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                       VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL))
  {
    Contain(true);
    return m_state;
  }
  if (m_state == VulkanWaylandPresentationStatus::CONTAINED)
  {
    static_cast<void>(m_lifecycle->CompleteSubmission(*m_swapchain, m_acquired));
    m_read.Release();
    m_token = {};
    m_recording = {};
    m_state = VulkanWaylandPresentationStatus::COMPLETION_FAILED;
    return m_state;
  }
  m_read.Release();
  m_token = {};
  m_recording = {};
  m_state = VulkanWaylandPresentationStatus::COMPLETE;
  return m_state;
}
} // namespace KODI::RENDERING::VULKAN
