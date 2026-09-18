#pragma once

#include "VulkanCompletedSdrOutput.h"
#include "VulkanCommandPool.h"
#include "VulkanWaylandFrameLifecycle.h"

namespace KODI::RENDERING::VULKAN
{

enum class VulkanWaylandPresentationStatus
{
  SUCCESS,
  PENDING,
  COMPLETE,
  INVALID_INPUT,
  ACQUIRE_FAILED,
  COMMAND_BEGIN_FAILED,
  COMMAND_END_FAILED,
  SUBMIT_FAILED,
  PRESENT_FAILED,
  ACQUIRE_NOT_READY,
  ACQUIRE_TIMEOUT,
  ACQUIRE_SUBOPTIMAL,
  ACQUIRE_OUT_OF_DATE,
  ACQUIRE_SURFACE_LOST,
  ACQUIRE_DEVICE_LOST,
  CONTAINED,
  COMPLETION_FAILED,
};

struct VulkanWaylandPresentationNativeApi
{
  PFN_vkCmdPipelineBarrier cmdPipelineBarrier{vkCmdPipelineBarrier};
  PFN_vkCmdCopyImage cmdCopyImage{vkCmdCopyImage};
};

//! Exact encoded-output copy and presentation transaction for one WSI image.
class VulkanWaylandPresentationExecutor final
{
public:
  VulkanWaylandPresentationExecutor(VulkanCompletedSdrOutputPublication& publication,
                                    VulkanWaylandSwapchain& swapchain,
                                    VulkanWaylandFrameLifecycle& lifecycle,
                                    VulkanCommandPool& commandPool,
                                    VulkanCompletionAuthority& completion,
                                    VulkanQueueAuthority& queueAuthority,
                                    VulkanQueueCoordinate presentQueue,
                                    GraphicsExecutionContextIdentity identity,
                                    VulkanWaylandPresentationNativeApi api = {}) noexcept;
  ~VulkanWaylandPresentationExecutor();

  [[nodiscard]] VulkanWaylandPresentationStatus Execute(uint32_t semaphoreIndex,
                                                        uint64_t timeout = 0) noexcept;
  [[nodiscard]] VulkanWaylandPresentationStatus Reconcile() noexcept;
  [[nodiscard]] bool IsPending() const noexcept
  {
    return m_state == VulkanWaylandPresentationStatus::PENDING;
  }
  [[nodiscard]] const VulkanWaylandAcquiredImage& AcquiredImage() const noexcept
  {
    return m_acquired;
  }
  [[nodiscard]] const VulkanCompletionToken& CompletionToken() const noexcept { return m_token; }

private:
  void Contain(bool submitted) noexcept;
  VulkanCompletedSdrOutputPublication* m_publication{};
  VulkanWaylandSwapchain* m_swapchain{};
  VulkanWaylandFrameLifecycle* m_lifecycle{};
  VulkanCommandPool* m_commandPool{};
  VulkanCompletionAuthority* m_completion{};
  VulkanQueueAuthority* m_queueAuthority{};
  VulkanQueueCoordinate m_presentQueue;
  GraphicsExecutionContextIdentity m_identity;
  VulkanWaylandPresentationNativeApi m_api;
  VulkanCompletedSdrOutputReadLease m_read;
  VulkanWaylandAcquiredImage m_acquired;
  VulkanCompletionToken m_token;
  VulkanCommandRecording m_recording;
  VulkanWaylandPresentationStatus m_state{VulkanWaylandPresentationStatus::COMPLETE};
};

} // namespace KODI::RENDERING::VULKAN
