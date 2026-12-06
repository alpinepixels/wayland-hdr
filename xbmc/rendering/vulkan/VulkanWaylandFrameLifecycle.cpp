#include "VulkanWaylandFrameLifecycle.h"
#include "utils/FlightRecorder.h"

#include <algorithm>
#include <iterator>

namespace KODI::RENDERING::VULKAN
{

VulkanWaylandFrameLifecycle::VulkanWaylandFrameLifecycle(
    const VulkanWaylandSwapchain& swapchain) noexcept
  : m_ownerWsiObservations(swapchain.ImageCount()),
    m_generation(swapchain.Generation()),
    m_swapchainIdentity(swapchain.Swapchain()),
    m_surfaceGeneration(swapchain.SurfaceGeneration()),
    m_executionContext(swapchain.ExecutionContext())
{
  m_records.reserve(swapchain.ImageCount());
  for (uint32_t i = 0; i < swapchain.ImageCount(); ++i)
  {
    m_records.push_back({i, VK_NULL_HANDLE, VK_NULL_HANDLE, i,
                         swapchain.RenderFinishedSemaphore(i),
                         swapchain.Generation(), swapchain.ImageGeneration(i),
                         VulkanWaylandImageState::FREE, {}, VK_IMAGE_LAYOUT_UNDEFINED,
                         VulkanWaylandPresentEnqueueDisposition::UNKNOWN, std::nullopt});
  }
}

bool VulkanWaylandFrameLifecycle::MatchesSwapchain(
    const VulkanWaylandSwapchain& swapchain) const noexcept
{
  return swapchain.IsValid() && swapchain.Generation() == m_generation &&
         swapchain.Swapchain() == m_swapchainIdentity &&
         swapchain.SurfaceGeneration() == m_surfaceGeneration &&
         swapchain.ExecutionContext() == m_executionContext;
}

VulkanWaylandFrameStatus VulkanWaylandFrameLifecycle::ResumeAcquiredImage(
    VulkanWaylandSwapchain& swapchain, const VulkanWaylandAcquiredImage& acquired) noexcept
{
  const auto* record = Find(acquired.index);
  if (!MatchesSwapchain(swapchain) || !record ||
      record->state != VulkanWaylandImageState::ACQUIRED ||
      acquired.swapchainGeneration != record->swapchainGeneration ||
      acquired.imageGeneration != record->imageGeneration ||
      acquired.acquireSemaphore != record->acquireSemaphore ||
      acquired.acquireFence != record->acquireFence ||
      acquired.acquireFenceIndex != record->acquireFenceIndex)
    return VulkanWaylandFrameStatus::STALE_GENERATION;
  const auto ready = swapchain.PollAcquireReady(acquired);
  if (ready == VulkanWaylandAcquireStatus::NOT_READY)
    return VulkanWaylandFrameStatus::ACQUIRE_PENDING;
  if (ready != VulkanWaylandAcquireStatus::ACQUIRED)
    return ready == VulkanWaylandAcquireStatus::DEVICE_LOST
               ? VulkanWaylandFrameStatus::DEVICE_LOST
               : VulkanWaylandFrameStatus::INVALID_STATE;
  return PollAcquiredPresentRelease(swapchain, acquired);
}

VulkanWaylandFrameStatus VulkanWaylandFrameLifecycle::Acquire(
    VulkanWaylandSwapchain& swapchain,
    uint32_t semaphoreIndex,
    uint64_t timeout,
    VulkanWaylandAcquiredImage& acquired,
    uint64_t diagnosticOpportunityIdentity) noexcept
{
  acquired = {};
  if (!MatchesSwapchain(swapchain) || semaphoreIndex >= m_records.size())
    return VulkanWaylandFrameStatus::INVALID_REQUEST;
  // A prior call may have acquired an image and then found its exact prior present fence
  // unsignaled. Resume that acquisition; a second vkAcquireNextImageKHR would leak ownership.
  for (auto& record : m_records)
  {
    if (record.state != VulkanWaylandImageState::ACQUIRED)
      continue;
    acquired = {record.index, record.acquireSemaphore, record.swapchainGeneration,
                record.imageGeneration, record.acquireFence, record.acquireFenceIndex};
    return ResumeAcquiredImage(swapchain, acquired);
  }
  const auto status = swapchain.Acquire(semaphoreIndex, VK_NULL_HANDLE, timeout, acquired,
                                        diagnosticOpportunityIdentity);
  switch (status)
  {
    case VulkanWaylandAcquireStatus::ACQUIRED: break;
    case VulkanWaylandAcquireStatus::NOT_READY: return VulkanWaylandFrameStatus::NOT_READY;
    case VulkanWaylandAcquireStatus::TIMEOUT: return VulkanWaylandFrameStatus::TIMEOUT;
    case VulkanWaylandAcquireStatus::SUBOPTIMAL: break;
    case VulkanWaylandAcquireStatus::OUT_OF_DATE: return VulkanWaylandFrameStatus::OUT_OF_DATE;
    case VulkanWaylandAcquireStatus::SURFACE_LOST: return VulkanWaylandFrameStatus::SURFACE_LOST;
    case VulkanWaylandAcquireStatus::DEVICE_LOST: return VulkanWaylandFrameStatus::DEVICE_LOST;
    default: return VulkanWaylandFrameStatus::INVALID_STATE;
  }
  auto* record = Find(acquired.index);
  if (!record || acquired.swapchainGeneration != m_generation ||
      acquired.imageGeneration != record->imageGeneration ||
      (record->state != VulkanWaylandImageState::FREE &&
       record->state != VulkanWaylandImageState::PRESENT_QUEUED &&
       record->state != VulkanWaylandImageState::PRESENT_ENQUEUE_UNKNOWN))
    return VulkanWaylandFrameStatus::STALE_GENERATION;
  record->acquireSemaphore = acquired.acquireSemaphore;
  record->acquireFence = acquired.acquireFence;
  record->acquireFenceIndex = acquired.acquireFenceIndex;
  record->renderFinishedSemaphore = swapchain.RenderFinishedSemaphore(acquired.index);
  const auto priorState = record->state;
  record->state = VulkanWaylandImageState::ACQUIRED;
  if (swapchain.HostObservableAcquireEnabled() || record->presentOperation)
    TrackOwnerWsiObservation(record->index);
  if (priorState == VulkanWaylandImageState::PRESENT_ENQUEUE_UNKNOWN &&
      (!record->presentOperation || !record->presentOperation->releaseFenceRequired))
    return VulkanWaylandFrameStatus::PRESENT_RELEASE_FAILED;
  const auto release = ResumeAcquiredImage(swapchain, acquired);
  if (release != VulkanWaylandFrameStatus::SUCCESS)
    return release;
  return status == VulkanWaylandAcquireStatus::SUBOPTIMAL ? VulkanWaylandFrameStatus::SUBOPTIMAL
                                                            : VulkanWaylandFrameStatus::SUCCESS;
}

VulkanWaylandFrameStatus VulkanWaylandFrameLifecycle::MarkSubmitted(
    const VulkanWaylandAcquiredImage& acquired,
    const VulkanCompletionToken& token) noexcept
{
  auto* record = Find(acquired.index);
  if (!record || acquired.swapchainGeneration != m_generation ||
      acquired.imageGeneration != record->imageGeneration ||
      token.presentationGeneration != m_generation)
    return VulkanWaylandFrameStatus::STALE_GENERATION;
  if (record->state != VulkanWaylandImageState::ACQUIRED || !token.IsValid())
    return VulkanWaylandFrameStatus::INVALID_STATE;
  record->completion = token;
  record->state = VulkanWaylandImageState::SUBMITTED;
  return VulkanWaylandFrameStatus::SUCCESS;
}

VulkanWaylandFrameStatus VulkanWaylandFrameLifecycle::Present(
    VulkanWaylandSwapchain& swapchain,
    VulkanQueueAuthority& queueAuthority,
    VulkanQueueCoordinate presentQueue,
    const VulkanWaylandAcquiredImage& acquired,
    VulkanWaylandPresentOperation& operation,
    uint64_t diagnosticOpportunityIdentity,
    const std::function<bool(const VulkanWaylandPresentOperationIdentity&)>&
        beforeNativePresent) noexcept
{
  bool nativePresentCalled{};
  VulkanWaylandPresentStatus nativePresentResult{VulkanWaylandPresentStatus::FAILED};
  const auto finish = [diagnosticOpportunityIdentity, acquired, presentQueue,
                       &nativePresentCalled, &nativePresentResult](
                          VulkanWaylandFrameStatus status,
                          const VulkanWaylandPresentOperation& op) noexcept {
    if (KODI::UTILS::FlightRecorderIsEnabled())
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE,
          static_cast<uint16_t>(nativePresentResult), 306,
          {diagnosticOpportunityIdentity, static_cast<uint64_t>(status), nativePresentCalled,
           acquired.swapchainGeneration, acquired.index, acquired.imageGeneration,
           presentQueue.family, presentQueue.index, op.identity.serial,
           static_cast<uint64_t>(op.enqueue), static_cast<uint64_t>(op.result),
           op.releaseFenceRequired});
    return status;
  };
  operation = {};
  auto* record = Find(acquired.index);
  if (!record || acquired.swapchainGeneration != m_generation ||
      acquired.imageGeneration != record->imageGeneration)
    return finish(VulkanWaylandFrameStatus::STALE_GENERATION, operation);
  if (record->state != VulkanWaylandImageState::SUBMITTED)
    return finish(VulkanWaylandFrameStatus::INVALID_STATE, operation);
  auto queue = queueAuthority.Queue(presentQueue);
  auto lock = queueAuthority.Acquire(presentQueue);
  if (!queue || !lock || !lock->IsHeld())
    return finish(VulkanWaylandFrameStatus::QUEUE_NOT_REGISTERED, operation);
  nativePresentCalled = true;
  if (KODI::UTILS::FlightRecorderIsEnabled())
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::SUBMIT,
        0, 307,
        {diagnosticOpportunityIdentity, acquired.swapchainGeneration, acquired.index,
         acquired.imageGeneration, presentQueue.family, presentQueue.index,
         static_cast<uint64_t>(reinterpret_cast<uintptr_t>(record->renderFinishedSemaphore)),
         0, 0, 0, 0, 0});
  const auto status = swapchain.Present(
      *queue, acquired.index, record->renderFinishedSemaphore, operation,
      beforeNativePresent);
  nativePresentResult = status;
  record->presentEnqueue = operation.enqueue;
  record->presentOperation = operation;
  if (operation.enqueue == VulkanWaylandPresentEnqueueDisposition::ENQUEUED &&
      operation.releaseFenceRequired)
    TrackOwnerWsiObservation(record->index);
  switch (status)
  {
    case VulkanWaylandPresentStatus::SUCCESS:
      record->state = VulkanWaylandImageState::PRESENT_QUEUED;
      record->layout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
      return finish(VulkanWaylandFrameStatus::SUCCESS, operation);
    case VulkanWaylandPresentStatus::SUBOPTIMAL:
      record->state = VulkanWaylandImageState::PRESENT_QUEUED;
      record->layout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
      return finish(VulkanWaylandFrameStatus::SUBOPTIMAL, operation);
    case VulkanWaylandPresentStatus::OUT_OF_DATE:
      record->state = VulkanWaylandImageState::PRESENT_QUEUED;
      record->layout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
      return finish(VulkanWaylandFrameStatus::OUT_OF_DATE, operation);
    case VulkanWaylandPresentStatus::SURFACE_LOST:
      record->state = VulkanWaylandImageState::PRESENT_QUEUED;
      record->layout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
      return finish(VulkanWaylandFrameStatus::SURFACE_LOST, operation);
    case VulkanWaylandPresentStatus::DEVICE_LOST:
      record->state = VulkanWaylandImageState::PRESENT_ENQUEUE_UNKNOWN;
      return finish(VulkanWaylandFrameStatus::DEVICE_LOST, operation);
    case VulkanWaylandPresentStatus::OUT_OF_MEMORY:
      return finish(VulkanWaylandFrameStatus::PRESENT_FAILED, operation);
    default:
      // An ambiguous native result cannot enter the never-enqueued image release path.
      if (operation.enqueue == VulkanWaylandPresentEnqueueDisposition::UNKNOWN)
        record->state = VulkanWaylandImageState::PRESENT_ENQUEUE_UNKNOWN;
      return finish(VulkanWaylandFrameStatus::PRESENT_FAILED, operation);
  }
}

VulkanWaylandFrameStatus VulkanWaylandFrameLifecycle::PollPresentRelease(
    VulkanWaylandSwapchain& swapchain,
    const VulkanWaylandPresentOperationIdentity& operation) noexcept
{
  const auto release = swapchain.PollPresentRelease(operation);
  switch (release)
  {
    case VulkanWaylandPresentReleaseStatus::RELEASED: return VulkanWaylandFrameStatus::SUCCESS;
    case VulkanWaylandPresentReleaseStatus::PENDING:
      return VulkanWaylandFrameStatus::PRESENT_RELEASE_PENDING;
    case VulkanWaylandPresentReleaseStatus::UNSUPPORTED:
      return VulkanWaylandFrameStatus::PRESENT_RELEASE_UNSUPPORTED;
    default: return VulkanWaylandFrameStatus::PRESENT_RELEASE_FAILED;
  }
}

VulkanWaylandFrameStatus VulkanWaylandFrameLifecycle::ProgressExactPresentRelease(
    VulkanWaylandSwapchain& swapchain,
    const VulkanWaylandPresentOperationIdentity& operation) noexcept
{
  if (!operation.IsValid() || operation.executionContext != swapchain.ExecutionContext() ||
      operation.swapchainGeneration != swapchain.Generation() ||
      operation.surfaceGeneration != swapchain.SurfaceGeneration())
    return VulkanWaylandFrameStatus::STALE_GENERATION;

  VulkanWaylandFrameRecord* exactRecord{};
  for (auto& record : m_records)
  {
    if (!record.presentOperation || record.presentOperation->identity != operation)
      continue;
    if (exactRecord)
      return VulkanWaylandFrameStatus::INVALID_STATE;
    exactRecord = &record;
  }
  if (!exactRecord)
    return VulkanWaylandFrameStatus::STALE_GENERATION;
  if (exactRecord->state == VulkanWaylandImageState::PRESENT_RELEASED)
    return VulkanWaylandFrameStatus::SUCCESS;
  if (exactRecord->state == VulkanWaylandImageState::ACQUIRED ||
      exactRecord->state == VulkanWaylandImageState::SUBMITTED)
    return VulkanWaylandFrameStatus::PRESENT_RELEASE_PENDING;
  if (exactRecord->state != VulkanWaylandImageState::PRESENT_QUEUED &&
      exactRecord->state != VulkanWaylandImageState::PRESENT_ENQUEUE_UNKNOWN)
    return VulkanWaylandFrameStatus::INVALID_STATE;
  if (!exactRecord->presentOperation->releaseFenceRequired ||
      exactRecord->presentEnqueue == VulkanWaylandPresentEnqueueDisposition::NOT_ENQUEUED)
    return VulkanWaylandFrameStatus::PRESENT_RELEASE_UNSUPPORTED;

  const auto released = swapchain.PollPresentRelease(operation);
  if (released == VulkanWaylandPresentReleaseStatus::PENDING)
    return VulkanWaylandFrameStatus::PRESENT_RELEASE_PENDING;
  if (released == VulkanWaylandPresentReleaseStatus::UNSUPPORTED)
    return VulkanWaylandFrameStatus::PRESENT_RELEASE_UNSUPPORTED;
  if (released != VulkanWaylandPresentReleaseStatus::RELEASED)
    return VulkanWaylandFrameStatus::PRESENT_RELEASE_FAILED;

  exactRecord->state = VulkanWaylandImageState::PRESENT_RELEASED;
  return VulkanWaylandFrameStatus::SUCCESS;
}

VulkanWaylandFrameStatus VulkanWaylandFrameLifecycle::ProgressPresentedReleases(
    VulkanWaylandSwapchain& swapchain) noexcept
{
  bool pending = false;
  for (auto& record : m_records)
  {
    if (record.state == VulkanWaylandImageState::FREE ||
        record.state == VulkanWaylandImageState::PRESENT_RELEASED)
      continue;
    if (record.state == VulkanWaylandImageState::ACQUIRED ||
        record.state == VulkanWaylandImageState::SUBMITTED)
    {
      pending = true;
      continue;
    }
    if (record.state != VulkanWaylandImageState::PRESENT_QUEUED &&
        record.state != VulkanWaylandImageState::PRESENT_ENQUEUE_UNKNOWN)
      return VulkanWaylandFrameStatus::INVALID_STATE;
    if (!record.presentOperation ||
        record.presentEnqueue == VulkanWaylandPresentEnqueueDisposition::NOT_ENQUEUED ||
        !record.presentOperation->releaseFenceRequired)
      return VulkanWaylandFrameStatus::PRESENT_RELEASE_UNSUPPORTED;

    const auto released = swapchain.PollPresentRelease(record.presentOperation->identity);
    if (released == VulkanWaylandPresentReleaseStatus::PENDING)
    {
      pending = true;
      continue;
    }
    if (released != VulkanWaylandPresentReleaseStatus::RELEASED)
      return released == VulkanWaylandPresentReleaseStatus::UNSUPPORTED
                 ? VulkanWaylandFrameStatus::PRESENT_RELEASE_UNSUPPORTED
                 : VulkanWaylandFrameStatus::PRESENT_RELEASE_FAILED;

    // Keep the exact operation identity as terminal evidence. This is not an image reacquire
    // and does not make the image available for another present; it only ends its WSI consumer.
    record.state = VulkanWaylandImageState::PRESENT_RELEASED;
  }
  return pending ? VulkanWaylandFrameStatus::PRESENT_RELEASE_PENDING
                 : VulkanWaylandFrameStatus::SUCCESS;
}

VulkanWaylandPresentReleaseStatus VulkanWaylandFrameLifecycle::WaitForPresentedReleases(
    VulkanWaylandSwapchain& swapchain) noexcept
{
  for (const auto& record : m_records)
  {
    if (record.state == VulkanWaylandImageState::FREE ||
        record.state == VulkanWaylandImageState::PRESENT_RELEASED)
      continue;
    if (record.state == VulkanWaylandImageState::ACQUIRED ||
        record.state == VulkanWaylandImageState::SUBMITTED)
      return VulkanWaylandPresentReleaseStatus::PENDING;
    if (record.state != VulkanWaylandImageState::PRESENT_QUEUED &&
        record.state != VulkanWaylandImageState::PRESENT_ENQUEUE_UNKNOWN)
      return VulkanWaylandPresentReleaseStatus::QUERY_FAILED;
    if (!record.presentOperation ||
        record.presentEnqueue == VulkanWaylandPresentEnqueueDisposition::NOT_ENQUEUED ||
        !record.presentOperation->releaseFenceRequired)
      return VulkanWaylandPresentReleaseStatus::UNSUPPORTED;
    const auto waited = swapchain.WaitPresentRelease(record.presentOperation->identity);
    if (waited != VulkanWaylandPresentReleaseStatus::RELEASED)
      return waited;
  }
  return VulkanWaylandPresentReleaseStatus::RELEASED;
}

bool VulkanWaylandFrameLifecycle::HasOutstandingPresentationOwnership() const noexcept
{
  return std::any_of(m_records.begin(), m_records.end(), [](const auto& record) {
    return record.state == VulkanWaylandImageState::ACQUIRED ||
           record.state == VulkanWaylandImageState::SUBMITTED ||
           record.state == VulkanWaylandImageState::PRESENT_QUEUED ||
           record.state == VulkanWaylandImageState::PRESENT_ENQUEUE_UNKNOWN;
  });
}

bool VulkanWaylandFrameLifecycle::CanCancelExactUnsubmittedAcquire(
    const VulkanWaylandAcquiredImage& acquired) const noexcept
{
  if (m_generation == 0)
    return false;

  bool foundExactAcquire = false;
  for (const auto& record : m_records)
  {
    if (record.state == VulkanWaylandImageState::ACQUIRED)
    {
      if (!acquired.IsValid() || foundExactAcquire || record.index != acquired.index ||
          record.swapchainGeneration != acquired.swapchainGeneration ||
          record.imageGeneration != acquired.imageGeneration ||
          acquired.swapchainGeneration != m_generation ||
          acquired.acquireSemaphore != record.acquireSemaphore ||
          acquired.acquireFence != record.acquireFence ||
          acquired.acquireFenceIndex != record.acquireFenceIndex)
        return false;
      foundExactAcquire = true;
      continue;
    }

    // A different, known queued present has its own release authority. It may remain
    // owned by the retained predecessor after this exact unsubmitted acquire is abandoned.
    // Requiring that release here creates a cycle with physical successor activation.
    // Submitted, uncertain or unqualified native ownership remains fail-closed.
    if (record.state != VulkanWaylandImageState::FREE &&
        record.state != VulkanWaylandImageState::PRESENT_RELEASED &&
        !IsKnownQueuedPresentRelease(record, m_generation))
      return false;
  }
  return acquired.IsValid() == foundExactAcquire;
}

bool VulkanWaylandFrameLifecycle::IsKnownQueuedPresentRelease(
    const VulkanWaylandFrameRecord& record, uint64_t swapchainGeneration) noexcept
{
  return swapchainGeneration != 0 && record.swapchainGeneration == swapchainGeneration &&
         record.state == VulkanWaylandImageState::PRESENT_QUEUED &&
         record.presentEnqueue == VulkanWaylandPresentEnqueueDisposition::ENQUEUED &&
         record.presentOperation && record.presentOperation->releaseFenceRequired;
}

bool VulkanWaylandFrameLifecycle::HasOnlyKnownQueuedPresentReleases() const noexcept
{
  bool hasQueued = false;
  for (const auto& record : m_records)
  {
    if (record.state == VulkanWaylandImageState::FREE ||
        record.state == VulkanWaylandImageState::PRESENT_RELEASED)
      continue;
    if (!IsKnownQueuedPresentRelease(record, m_generation))
      return false; // ACQUIRED, SUBMITTED, UNKNOWN or unproven release.
    hasQueued = true;
  }
  return hasQueued;
}

VulkanWaylandFrameStatus VulkanWaylandFrameLifecycle::PollAcquiredPresentRelease(
    VulkanWaylandSwapchain& swapchain,
    const VulkanWaylandAcquiredImage& acquired) noexcept
{
  auto* record = Find(acquired.index);
  if (!MatchesSwapchain(swapchain) || !record ||
      record->state != VulkanWaylandImageState::ACQUIRED ||
      acquired.swapchainGeneration != record->swapchainGeneration ||
      acquired.imageGeneration != record->imageGeneration ||
      acquired.acquireSemaphore != record->acquireSemaphore ||
      acquired.acquireFence != record->acquireFence ||
      acquired.acquireFenceIndex != record->acquireFenceIndex)
    return VulkanWaylandFrameStatus::STALE_GENERATION;
  if (!record->presentOperation)
    return VulkanWaylandFrameStatus::SUCCESS;
  if (!record->presentOperation->releaseFenceRequired)
  {
    // A successful native reacquisition of this exact image is itself the reusable-image
    // boundary when present-fence support was unavailable. It cannot authorize destruction
    // before reacquisition, and an outcome-unknown present remains fail-closed.
    if (record->presentEnqueue != VulkanWaylandPresentEnqueueDisposition::ENQUEUED)
      return VulkanWaylandFrameStatus::PRESENT_RELEASE_FAILED;
    record->presentOperation.reset();
    return VulkanWaylandFrameStatus::SUCCESS;
  }
  const auto identity = record->presentOperation->identity;
  const auto release = swapchain.PollPresentRelease(identity);
  if (release == VulkanWaylandPresentReleaseStatus::PENDING)
    return VulkanWaylandFrameStatus::PRESENT_RELEASE_PENDING;
  if (release != VulkanWaylandPresentReleaseStatus::RELEASED)
    return release == VulkanWaylandPresentReleaseStatus::UNSUPPORTED
               ? VulkanWaylandFrameStatus::PRESENT_RELEASE_UNSUPPORTED
               : VulkanWaylandFrameStatus::PRESENT_RELEASE_FAILED;
  if (swapchain.ResetPresentFenceForReuse(identity) !=
      VulkanWaylandPresentReleaseStatus::RELEASED)
    return VulkanWaylandFrameStatus::PRESENT_RELEASE_FAILED;
  record->presentOperation.reset();
  return VulkanWaylandFrameStatus::SUCCESS;
}

VulkanWaylandFrameStatus VulkanWaylandFrameLifecycle::RetireOnReacquisition(
    const VulkanWaylandAcquiredImage& acquired) noexcept
{
  auto* record = Find(acquired.index);
  if (!record || acquired.swapchainGeneration != m_generation ||
      acquired.imageGeneration != record->imageGeneration)
    return VulkanWaylandFrameStatus::STALE_GENERATION;
  if (record->state != VulkanWaylandImageState::ACQUIRED)
    return VulkanWaylandFrameStatus::INVALID_STATE;
  record->completion = {};
  record->acquireFence = VK_NULL_HANDLE;
  return VulkanWaylandFrameStatus::SUCCESS;
}

VulkanWaylandFrameStatus VulkanWaylandFrameLifecycle::AbandonAcquired(
    VulkanWaylandSwapchain& swapchain,
    const VulkanWaylandAcquiredImage& acquired) noexcept
{
  auto* record = Find(acquired.index);
  if (!record || acquired.swapchainGeneration != m_generation ||
      acquired.imageGeneration != record->imageGeneration)
    return VulkanWaylandFrameStatus::STALE_GENERATION;
  if (record->state != VulkanWaylandImageState::ACQUIRED)
    return VulkanWaylandFrameStatus::INVALID_STATE;
  // An unsubmitted acquire has no queue wait that could consume a binary semaphore.
  // Host acquire readiness alone also cannot release a preceding native present.
  if (!MatchesSwapchain(swapchain) || acquired.acquireSemaphore != record->acquireSemaphore ||
      acquired.acquireFence != record->acquireFence ||
      acquired.acquireFenceIndex != record->acquireFenceIndex)
    return VulkanWaylandFrameStatus::STALE_GENERATION;
  if (acquired.acquireSemaphore != VK_NULL_HANDLE)
    return VulkanWaylandFrameStatus::IMAGE_RELEASE_FAILED;
  if (record->presentOperation)
  {
    const auto readiness = ResumeAcquiredImage(swapchain, acquired);
    if (readiness == VulkanWaylandFrameStatus::PRESENT_RELEASE_PENDING)
      return readiness;
    if (readiness != VulkanWaylandFrameStatus::SUCCESS)
      return VulkanWaylandFrameStatus::IMAGE_RELEASE_FAILED;
  }
  const auto released = swapchain.ReleaseAcquiredImage(acquired, false, false);
  if (released != VulkanWaylandAcquiredReleaseStatus::RELEASED)
    return VulkanWaylandFrameStatus::IMAGE_RELEASE_FAILED;
  record->renderFinishedSemaphore = swapchain.RenderFinishedSemaphore(acquired.index);
  record->state = VulkanWaylandImageState::FREE;
  return VulkanWaylandFrameStatus::SUCCESS;
}

VulkanWaylandFrameStatus VulkanWaylandFrameLifecycle::CompleteSubmission(
    VulkanWaylandSwapchain& swapchain,
    const VulkanWaylandAcquiredImage& acquired) noexcept
{
  auto* record = Find(acquired.index);
  if (!record || acquired.swapchainGeneration != m_generation ||
      acquired.imageGeneration != record->imageGeneration)
    return VulkanWaylandFrameStatus::STALE_GENERATION;
  if (record->state == VulkanWaylandImageState::PRESENT_QUEUED)
  {
    record->completion = {};
    return VulkanWaylandFrameStatus::SUCCESS;
  }
  if (record->state == VulkanWaylandImageState::PRESENT_ENQUEUE_UNKNOWN)
  {
    record->completion = {};
    return VulkanWaylandFrameStatus::SUCCESS;
  }
  if (record->state != VulkanWaylandImageState::SUBMITTED)
    return VulkanWaylandFrameStatus::INVALID_STATE;
  if (record->presentOperation &&
      record->presentOperation->enqueue != VulkanWaylandPresentEnqueueDisposition::NOT_ENQUEUED)
    return VulkanWaylandFrameStatus::PRESENT_RELEASE_FAILED;
  const auto released = swapchain.ReleaseAcquiredImage(acquired, true, false);
  if (released != VulkanWaylandAcquiredReleaseStatus::RELEASED)
    return VulkanWaylandFrameStatus::IMAGE_RELEASE_FAILED;
  // The completed copy and exact native image release terminate the never-enqueued attempt.
  // Do not carry its operation into the next acquisition: it has no present fence to poll.
  // ReleaseAcquiredImage also replaces the unconsumed render-finished semaphore.
  record->completion = {};
  record->presentOperation.reset();
  record->presentEnqueue = VulkanWaylandPresentEnqueueDisposition::UNKNOWN;
  record->renderFinishedSemaphore = swapchain.RenderFinishedSemaphore(acquired.index);
  record->acquireSemaphore = VK_NULL_HANDLE;
  record->acquireFence = VK_NULL_HANDLE;
  // A future copy overwrites the entire image; its old contents are not preserved.
  record->layout = VK_IMAGE_LAYOUT_UNDEFINED;
  record->state = VulkanWaylandImageState::FREE;
  return VulkanWaylandFrameStatus::SUCCESS;
}

void VulkanWaylandFrameLifecycle::TrackOwnerWsiObservation(uint32_t index) noexcept
{
  if (index >= m_records.size() || m_ownerWsiObservationCount >= m_ownerWsiObservations.size())
    return;
  const auto end = m_ownerWsiObservations.begin() + m_ownerWsiObservationCount;
  if (std::find(m_ownerWsiObservations.begin(), end, index) == end)
    m_ownerWsiObservations[m_ownerWsiObservationCount++] = index;
}

void VulkanWaylandFrameLifecycle::ProgressAcceptedWsi(
    VulkanWaylandSwapchain& swapchain) noexcept
{
  if (!MatchesSwapchain(swapchain) || !HasOwnerWsiObservationWork())
    return;

  // Work is registered by accepted operations, not rediscovered by scanning the
  // image registry. Remove observations only when their work has settled; a
  // queued present still owns its image until the normal release boundary.
  const auto end = m_ownerWsiObservations.begin() + m_ownerWsiObservationCount;
  const auto remaining = std::remove_if(
      m_ownerWsiObservations.begin(), end, [&](uint32_t index) {
        auto& record = m_records[index];
        if (record.swapchainGeneration != m_generation ||
            swapchain.ImageGeneration(record.index) != record.imageGeneration)
          return false; // preserve unresolved identity; never authorize release
        const bool acquired = record.state == VulkanWaylandImageState::ACQUIRED;
        const bool knownPresent =
            (acquired || record.state == VulkanWaylandImageState::PRESENT_QUEUED) &&
            record.presentEnqueue == VulkanWaylandPresentEnqueueDisposition::ENQUEUED &&
            record.presentOperation && record.presentOperation->releaseFenceRequired &&
            record.presentOperation->enqueue == VulkanWaylandPresentEnqueueDisposition::ENQUEUED &&
            record.presentOperation->identity.imageGeneration == record.imageGeneration &&
            record.presentOperation->identity.swapchainGeneration == m_generation &&
            record.presentOperation->identity.surfaceGeneration == m_surfaceGeneration &&
            record.presentOperation->identity.executionContext == m_executionContext;
        bool acquireSettled = true;
        if (acquired && swapchain.HostObservableAcquireEnabled() &&
            record.acquireFence != VK_NULL_HANDLE)
        {
          const VulkanWaylandAcquiredImage image{
              record.index, record.acquireSemaphore, record.swapchainGeneration,
              record.imageGeneration, record.acquireFence, record.acquireFenceIndex};
          if (!record.completion.IsValid() && (!record.presentOperation || knownPresent))
          {
            const auto status = ResumeAcquiredImage(swapchain, image);
            if (status != VulkanWaylandFrameStatus::ACQUIRE_PENDING)
              return status == VulkanWaylandFrameStatus::SUCCESS;
            acquireSettled = false;
          }
          else
          {
            acquireSettled = swapchain.PollAcquireReady(image) ==
                             VulkanWaylandAcquireStatus::ACQUIRED;
          }
        }
        if (knownPresent)
        {
          const auto released = swapchain.PollPresentRelease(record.presentOperation->identity);
          // A reacquired image with a predecessor needs the ordinary resume
          // transaction even if both individual fence signals are now cached.
          return released == VulkanWaylandPresentReleaseStatus::RELEASED &&
                 (!acquired || !swapchain.HostObservableAcquireEnabled() ||
                  record.acquireFence == VK_NULL_HANDLE);
        }
        return acquireSettled;
      });
  m_ownerWsiObservationCount = static_cast<std::size_t>(
      std::distance(m_ownerWsiObservations.begin(), remaining));
}

bool VulkanWaylandFrameLifecycle::CanDestroyForDestructiveActivation(
    VulkanWaylandSwapchain& swapchain) noexcept
{
  if (!swapchain.IsValid() || swapchain.Generation() != m_generation)
    return false;
  for (const auto& record : m_records)
  {
    switch (record.state)
    {
      case VulkanWaylandImageState::FREE:
      case VulkanWaylandImageState::PRESENT_RELEASED: break;
      case VulkanWaylandImageState::PRESENT_QUEUED:
      case VulkanWaylandImageState::PRESENT_ENQUEUE_UNKNOWN:
        if (!record.presentOperation || !record.presentOperation->releaseFenceRequired ||
            PollPresentRelease(swapchain, record.presentOperation->identity) !=
                VulkanWaylandFrameStatus::SUCCESS)
          return false;
        break;
      case VulkanWaylandImageState::ACQUIRED:
      case VulkanWaylandImageState::SUBMITTED: return false;
    }
  }
  return true;
}

VulkanWaylandImageState VulkanWaylandFrameLifecycle::State(uint32_t index) const noexcept
{
  const auto* record = Find(index);
  return record ? record->state : VulkanWaylandImageState::FREE;
}

const VulkanWaylandFrameRecord* VulkanWaylandFrameLifecycle::Record(uint32_t index) const noexcept
{
  return Find(index);
}

VulkanWaylandFrameRecord* VulkanWaylandFrameLifecycle::Find(uint32_t index) noexcept
{
  return index < m_records.size() ? &m_records[index] : nullptr;
}

const VulkanWaylandFrameRecord* VulkanWaylandFrameLifecycle::Find(uint32_t index) const noexcept
{
  return index < m_records.size() ? &m_records[index] : nullptr;
}

} // namespace KODI::RENDERING::VULKAN
