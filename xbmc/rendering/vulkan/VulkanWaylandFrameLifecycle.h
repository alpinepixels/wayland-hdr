#pragma once

#include "VulkanCompletionAuthority.h"
#include "VulkanWaylandSwapchain.h"

#include <cstdint>
#include <vector>

namespace KODI::RENDERING::VULKAN
{

enum class VulkanWaylandImageState
{
  FREE,
  ACQUIRED,
  SUBMITTED,
  PRESENTED,
};

enum class VulkanWaylandFrameStatus
{
  SUCCESS,
  INVALID_REQUEST,
  NOT_READY,
  TIMEOUT,
  SUBOPTIMAL,
  OUT_OF_DATE,
  SURFACE_LOST,
  DEVICE_LOST,
  IMAGE_BUSY,
  STALE_GENERATION,
  INVALID_STATE,
  QUEUE_NOT_REGISTERED,
  PRESENT_FAILED,
};

struct VulkanWaylandFrameRecord
{
  uint32_t index{};
  VkSemaphore acquireSemaphore{};
  VkSemaphore renderFinishedSemaphore{};
  uint64_t swapchainGeneration{};
  uint64_t imageGeneration{};
  VulkanWaylandImageState state{VulkanWaylandImageState::FREE};
  VulkanCompletionToken completion;
  VkImageLayout layout{VK_IMAGE_LAYOUT_UNDEFINED};
};

//! Owns the nonblocking application/presentation state of one swapchain generation.
class VulkanWaylandFrameLifecycle final
{
public:
  VulkanWaylandFrameLifecycle() = default;
  explicit VulkanWaylandFrameLifecycle(const VulkanWaylandSwapchain& swapchain) noexcept;

  [[nodiscard]] VulkanWaylandFrameStatus Acquire(
      VulkanWaylandSwapchain& swapchain,
      uint32_t semaphoreIndex,
      uint64_t timeout,
      VulkanWaylandAcquiredImage& acquired) noexcept;
  [[nodiscard]] VulkanWaylandFrameStatus MarkSubmitted(
      const VulkanWaylandAcquiredImage& acquired,
      const VulkanCompletionToken& token) noexcept;
  [[nodiscard]] VulkanWaylandFrameStatus Present(
      VulkanWaylandSwapchain& swapchain,
      VulkanQueueAuthority& queueAuthority,
      VulkanQueueCoordinate presentQueue,
      const VulkanWaylandAcquiredImage& acquired) noexcept;
  [[nodiscard]] VulkanWaylandFrameStatus RetireOnReacquisition(
      const VulkanWaylandAcquiredImage& acquired) noexcept;
  [[nodiscard]] VulkanWaylandFrameStatus AbandonAcquired(
      const VulkanWaylandAcquiredImage& acquired) noexcept;
  [[nodiscard]] VulkanWaylandFrameStatus CompleteSubmission(
      const VulkanWaylandAcquiredImage& acquired) noexcept;

  [[nodiscard]] VulkanWaylandImageState State(uint32_t index) const noexcept;
  [[nodiscard]] const VulkanWaylandFrameRecord* Record(uint32_t index) const noexcept;

private:
  [[nodiscard]] VulkanWaylandFrameRecord* Find(uint32_t index) noexcept;
  [[nodiscard]] const VulkanWaylandFrameRecord* Find(uint32_t index) const noexcept;
  std::vector<VulkanWaylandFrameRecord> m_records;
  uint64_t m_generation{};
};

} // namespace KODI::RENDERING::VULKAN
