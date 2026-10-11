#pragma once

#include "VulkanWaylandPresentationExecutor.h"
#include "VulkanWaylandOutputRealization.h"
#include "VulkanWaylandPresentationTarget.h"
#include "windowing/PresentationGeometry.h"
#include "cores/VideoPlayer/PresentationTargetIdentity.h"

#include <cstdint>
#include <memory>

namespace KODI::RENDERING::VULKAN
{

enum class VulkanSdrWaylandPresentationResult
{
  // The native queue-present operation returned VK_SUCCESS. This is submission
  // acceptance only; compositor presentation is reported independently through
  // Wayland wp_presentation_feedback when that protocol is available.
  PRESENTED,
  PENDING,
  PENDING_NO_IMAGE,
  SUBOPTIMAL,
  OUT_OF_DATE,
  SURFACE_LOST,
  DEVICE_LOST,
  STALE_SOURCE,
  STALE_PRESENTATION_TARGET,
  INVALID_REQUEST,
  SUBMISSION_FAILED,
  PRESENT_FAILED,
  COMPLETION_PENDING,
  COMPLETION_FAILED,
};

struct VulkanSdrWaylandPresentationRequest
{
  VulkanCompletedSdrOutputPublication* publication{};
  KODI::VIDEO::PresentationTargetIdentity targetIdentity;
  KODI::VIDEO::PresentationTargetGeneration targetGeneration;
  KODI::WINDOWING::PresentationGeometry geometry;
  KODI::WINDOWING::PresentationSurfaceIdentity surfaceIdentity;
  KODI::WINDOWING::PresentationDrawableGeneration drawableGeneration;
  VulkanWaylandOutputRealization realization;
  GraphicsExecutionContextIdentity executionContext;
  uint64_t realizationGeneration{};
  uint32_t semaphoreIndex{};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return publication != nullptr && targetIdentity.IsValid() && targetGeneration.IsValid() &&
           geometry.IsValid() && surfaceIdentity.IsValid() && drawableGeneration.IsValid() &&
           realization.format != VK_FORMAT_UNDEFINED && realization.channelDepth != 0 &&
           realization.executionContext.IsValid() && executionContext.IsValid() &&
           realizationGeneration != 0;
  }
};

struct VulkanSdrWaylandPresentationReceipt
{
  VulkanSdrWaylandPresentationResult result{
      VulkanSdrWaylandPresentationResult::INVALID_REQUEST};
  uint64_t publicationGeneration{};
  KODI::VIDEO::PresentationTargetGeneration targetGeneration;
  uint64_t swapchainGeneration{};
  uint32_t imageIndex{};
  uint64_t imageGeneration{};
  VulkanCompletionToken applicationCompletion;
  VulkanWaylandPresentationStatus executorStatus{
      VulkanWaylandPresentationStatus::COMPLETE};
  VulkanWaylandPresentationInvalidInput executorInvalidInput{
      VulkanWaylandPresentationInvalidInput::NONE};
  bool executorStatusValid{};
  VulkanWaylandAcquiredImage acquiredImage;
  VkSemaphore renderFinishedSemaphore{};
  VkCommandBuffer commandBuffer{};
  bool nativeSubmitAttempted{};
  VkResult nativeSubmitResult{VK_SUCCESS};
  bool successorRequested{};
};

//! True only for the existing SDR source/swapchain representation and signal contract.
[[nodiscard]] bool IsVulkanSdrPresentationCompatible(
    const VulkanWaylandOutputRealization& realization,
    VkFormat completedOutputFormat,
    VkFormat swapchainFormat) noexcept;

//! The production boundary between the completed SDR publication and native WSI.
class VulkanSdrWaylandPresentationCoordinator final
{
public:
  VulkanSdrWaylandPresentationCoordinator(VulkanWaylandPresentationTarget& target,
                                           VulkanCommandPool& commandPool,
                                           VulkanCompletionAuthority& completion,
                                           VulkanQueueAuthority& queueAuthority,
                                           VulkanQueueCoordinate presentQueue,
                                           GraphicsExecutionContextIdentity identity,
                                           VulkanWaylandPresentationNativeApi api = {}) noexcept;

  [[nodiscard]] VulkanSdrWaylandPresentationReceipt Present(
      const VulkanSdrWaylandPresentationRequest& request) noexcept;
  [[nodiscard]] VulkanSdrWaylandPresentationReceipt Reconcile() noexcept;
  [[nodiscard]] bool IsPending() const noexcept
  {
    return m_executor != nullptr;
  }
  void SetCommandOrigin(VulkanCommandOrigin origin) noexcept
  {
    m_commandOrigin = origin;
    if (m_executor)
      m_executor->SetCommandOrigin(origin);
  }

private:
  [[nodiscard]] bool ValidateRequest(const VulkanSdrWaylandPresentationRequest& request) const noexcept;
  [[nodiscard]] VulkanSdrWaylandPresentationReceipt MakeReceipt(
      VulkanSdrWaylandPresentationResult result) const noexcept;
  VulkanWaylandPresentationTarget* m_target{};
  VulkanCommandPool* m_commandPool{};
  VulkanCompletionAuthority* m_completion{};
  VulkanQueueAuthority* m_queueAuthority{};
  VulkanQueueCoordinate m_presentQueue;
  GraphicsExecutionContextIdentity m_identity;
  VulkanWaylandPresentationNativeApi m_api;
  VulkanCommandOrigin m_commandOrigin;
  std::unique_ptr<VulkanWaylandPresentationExecutor> m_executor;
  VulkanSdrWaylandPresentationReceipt m_lastReceipt;
};

} // namespace KODI::RENDERING::VULKAN
