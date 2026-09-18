#include "VulkanWaylandFrameLifecycle.h"

namespace KODI::RENDERING::VULKAN
{

VulkanWaylandFrameLifecycle::VulkanWaylandFrameLifecycle(
    const VulkanWaylandSwapchain& swapchain) noexcept
  : m_generation(swapchain.Generation())
{
  m_records.reserve(swapchain.ImageCount());
  for (uint32_t i = 0; i < swapchain.ImageCount(); ++i)
  {
    m_records.push_back({i, swapchain.AcquireSemaphore(i), swapchain.RenderFinishedSemaphore(i),
                         swapchain.Generation(), swapchain.ImageGeneration(i),
                         VulkanWaylandImageState::FREE, {}, VK_IMAGE_LAYOUT_UNDEFINED});
  }
}

VulkanWaylandFrameStatus VulkanWaylandFrameLifecycle::Acquire(
    VulkanWaylandSwapchain& swapchain,
    uint32_t semaphoreIndex,
    uint64_t timeout,
    VulkanWaylandAcquiredImage& acquired) noexcept
{
  acquired = {};
  if (!swapchain.IsValid() || swapchain.Generation() != m_generation ||
      semaphoreIndex >= m_records.size())
    return VulkanWaylandFrameStatus::INVALID_REQUEST;
  for (const auto& record : m_records)
  {
    if (record.acquireSemaphore == swapchain.AcquireSemaphore(semaphoreIndex) &&
        record.state == VulkanWaylandImageState::ACQUIRED)
      return VulkanWaylandFrameStatus::IMAGE_BUSY;
  }
  const auto status = swapchain.Acquire(semaphoreIndex, VK_NULL_HANDLE, timeout, acquired);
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
       record->state != VulkanWaylandImageState::PRESENTED))
    return VulkanWaylandFrameStatus::STALE_GENERATION;
  record->acquireSemaphore = acquired.acquireSemaphore;
  if (record->state == VulkanWaylandImageState::FREE)
    record->state = VulkanWaylandImageState::ACQUIRED;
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
    const VulkanWaylandAcquiredImage& acquired) noexcept
{
  auto* record = Find(acquired.index);
  if (!record || acquired.swapchainGeneration != m_generation ||
      acquired.imageGeneration != record->imageGeneration)
    return VulkanWaylandFrameStatus::STALE_GENERATION;
  if (record->state != VulkanWaylandImageState::SUBMITTED)
    return VulkanWaylandFrameStatus::INVALID_STATE;
  auto queue = queueAuthority.Queue(presentQueue);
  auto lock = queueAuthority.Acquire(presentQueue);
  if (!queue || !lock || !lock->IsHeld())
    return VulkanWaylandFrameStatus::QUEUE_NOT_REGISTERED;
  const auto status = swapchain.Present(*queue, acquired.index, record->renderFinishedSemaphore);
  switch (status)
  {
    case VulkanWaylandPresentStatus::SUCCESS:
      record->state = VulkanWaylandImageState::PRESENTED;
      record->layout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
      return VulkanWaylandFrameStatus::SUCCESS;
    case VulkanWaylandPresentStatus::SUBOPTIMAL:
      record->state = VulkanWaylandImageState::PRESENTED;
      record->layout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
      return VulkanWaylandFrameStatus::SUBOPTIMAL;
    case VulkanWaylandPresentStatus::OUT_OF_DATE: return VulkanWaylandFrameStatus::OUT_OF_DATE;
    case VulkanWaylandPresentStatus::SURFACE_LOST: return VulkanWaylandFrameStatus::SURFACE_LOST;
    case VulkanWaylandPresentStatus::DEVICE_LOST: return VulkanWaylandFrameStatus::DEVICE_LOST;
    default: return VulkanWaylandFrameStatus::PRESENT_FAILED;
  }
}

VulkanWaylandFrameStatus VulkanWaylandFrameLifecycle::RetireOnReacquisition(
    const VulkanWaylandAcquiredImage& acquired) noexcept
{
  auto* record = Find(acquired.index);
  if (!record || acquired.swapchainGeneration != m_generation ||
      acquired.imageGeneration != record->imageGeneration)
    return VulkanWaylandFrameStatus::STALE_GENERATION;
  if (record->state != VulkanWaylandImageState::PRESENTED)
    return VulkanWaylandFrameStatus::INVALID_STATE;
  record->completion = {};
  record->state = VulkanWaylandImageState::ACQUIRED;
  return VulkanWaylandFrameStatus::SUCCESS;
}

VulkanWaylandFrameStatus VulkanWaylandFrameLifecycle::AbandonAcquired(
    const VulkanWaylandAcquiredImage& acquired) noexcept
{
  auto* record = Find(acquired.index);
  if (!record || acquired.swapchainGeneration != m_generation ||
      acquired.imageGeneration != record->imageGeneration)
    return VulkanWaylandFrameStatus::STALE_GENERATION;
  if (record->state != VulkanWaylandImageState::ACQUIRED)
    return VulkanWaylandFrameStatus::INVALID_STATE;
  record->state = VulkanWaylandImageState::FREE;
  return VulkanWaylandFrameStatus::SUCCESS;
}

VulkanWaylandFrameStatus VulkanWaylandFrameLifecycle::CompleteSubmission(
    const VulkanWaylandAcquiredImage& acquired) noexcept
{
  auto* record = Find(acquired.index);
  if (!record || acquired.swapchainGeneration != m_generation ||
      acquired.imageGeneration != record->imageGeneration)
    return VulkanWaylandFrameStatus::STALE_GENERATION;
  if (record->state != VulkanWaylandImageState::SUBMITTED)
    return VulkanWaylandFrameStatus::INVALID_STATE;
  record->completion = {};
  record->state = VulkanWaylandImageState::FREE;
  return VulkanWaylandFrameStatus::SUCCESS;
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
