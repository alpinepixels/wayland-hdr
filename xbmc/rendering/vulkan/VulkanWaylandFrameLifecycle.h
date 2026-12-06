#pragma once

#include "VulkanCompletionAuthority.h"
#include "VulkanWaylandSwapchain.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

namespace KODI::RENDERING::VULKAN
{

enum class VulkanWaylandImageState
{
  FREE,
  ACQUIRED,
  SUBMITTED,
  PRESENT_QUEUED,
  PRESENT_ENQUEUE_UNKNOWN,
  PRESENT_RELEASED,
};

enum class VulkanWaylandFrameStatus
{
  SUCCESS,
  INVALID_REQUEST,
  NOT_READY,
  ACQUIRE_PENDING,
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
  PRESENT_RELEASE_PENDING,
  PRESENT_RELEASE_UNSUPPORTED,
  PRESENT_RELEASE_FAILED,
  IMAGE_RELEASE_FAILED,
};

struct VulkanWaylandFrameRecord
{
  uint32_t index{};
  VkSemaphore acquireSemaphore{};
  VkFence acquireFence{};
  uint32_t acquireFenceIndex{};
  VkSemaphore renderFinishedSemaphore{};
  uint64_t swapchainGeneration{};
  uint64_t imageGeneration{};
  VulkanWaylandImageState state{VulkanWaylandImageState::FREE};
  VulkanCompletionToken completion;
  VkImageLayout layout{VK_IMAGE_LAYOUT_UNDEFINED};
  VulkanWaylandPresentEnqueueDisposition presentEnqueue{
      VulkanWaylandPresentEnqueueDisposition::UNKNOWN};
  std::optional<VulkanWaylandPresentOperation> presentOperation;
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
      VulkanWaylandAcquiredImage& acquired,
      uint64_t diagnosticOpportunityIdentity = 0) noexcept;
  //! Observe and settle only the named already-acquired image; never acquire another.
  [[nodiscard]] VulkanWaylandFrameStatus ResumeAcquiredImage(
      VulkanWaylandSwapchain& swapchain, const VulkanWaylandAcquiredImage& acquired) noexcept;
  [[nodiscard]] VulkanWaylandFrameStatus MarkSubmitted(
      const VulkanWaylandAcquiredImage& acquired,
      const VulkanCompletionToken& token) noexcept;
  [[nodiscard]] VulkanWaylandFrameStatus Present(
      VulkanWaylandSwapchain& swapchain,
      VulkanQueueAuthority& queueAuthority,
      VulkanQueueCoordinate presentQueue,
      const VulkanWaylandAcquiredImage& acquired,
      VulkanWaylandPresentOperation& operation,
      uint64_t diagnosticOpportunityIdentity = 0,
      const std::function<bool(const VulkanWaylandPresentOperationIdentity&)>&
          beforeNativePresent = {}) noexcept;
  [[nodiscard]] VulkanWaylandFrameStatus PollPresentRelease(
      VulkanWaylandSwapchain& swapchain,
      const VulkanWaylandPresentOperationIdentity& operation) noexcept;
  //! Progress only the exact present operation retained by a candidate transaction.
  [[nodiscard]] VulkanWaylandFrameStatus ProgressExactPresentRelease(
      VulkanWaylandSwapchain& swapchain,
      const VulkanWaylandPresentOperationIdentity& operation) noexcept;
  [[nodiscard]] VulkanWaylandFrameStatus PollAcquiredPresentRelease(
      VulkanWaylandSwapchain& swapchain,
      const VulkanWaylandAcquiredImage& acquired) noexcept;
  [[nodiscard]] VulkanWaylandFrameStatus RetireOnReacquisition(
      const VulkanWaylandAcquiredImage& acquired) noexcept;
  [[nodiscard]] VulkanWaylandFrameStatus AbandonAcquired(
      VulkanWaylandSwapchain& swapchain,
      const VulkanWaylandAcquiredImage& acquired) noexcept;
  [[nodiscard]] VulkanWaylandFrameStatus CompleteSubmission(
      VulkanWaylandSwapchain& swapchain,
      const VulkanWaylandAcquiredImage& acquired) noexcept;

  //! Owner-only nonblocking progression of already accepted WSI operations.
  //! Settle a reacquired image's preceding release only after both exact fences prove
  //! readiness. A queued present retains its ownership until reacquisition or terminal drain.
  //! Never acquire another image or grant a native presentation permit here.
  void ProgressAcceptedWsi(VulkanWaylandSwapchain& swapchain) noexcept;
  [[nodiscard]] bool HasOwnerWsiObservationWork() const noexcept
  {
    return m_ownerWsiObservationCount != 0 &&
           m_ownerWsiObservationCount <= m_ownerWsiObservations.size();
  }

  [[nodiscard]] bool CanDestroyForDestructiveActivation(
      VulkanWaylandSwapchain& swapchain) noexcept;
  //! Consume only exact present-fence release evidence during an owner-controlled drain.
  [[nodiscard]] VulkanWaylandFrameStatus ProgressPresentedReleases(
      VulkanWaylandSwapchain& swapchain) noexcept;
  //! Wait only on exact, already-enqueued present fences; never wait on GPU copy completion.
  [[nodiscard]] VulkanWaylandPresentReleaseStatus WaitForPresentedReleases(
      VulkanWaylandSwapchain& swapchain) noexcept;
  [[nodiscard]] bool HasOutstandingPresentationOwnership() const noexcept;
  //! Qualify the exact unsubmitted acquire (or a request with no acquired image).
  //! Independent, known queued presents retain their own release obligations and do not
  //! prevent cancellation. Submitted or uncertain work and unrelated acquired images do.
  //! This predicate does not release any image or qualify destructive retirement.
  [[nodiscard]] bool CanCancelExactUnsubmittedAcquire(
      const VulkanWaylandAcquiredImage& acquired) const noexcept;
  // Predicate over one immutable native record; reusable in fail-closed tests.
  [[nodiscard]] static bool IsKnownQueuedPresentRelease(
      const VulkanWaylandFrameRecord& record, uint64_t swapchainGeneration) noexcept;
  // True only when at least one recorded present is awaiting its release fence
  // and every other record is FREE or PRESENT_RELEASED.
  [[nodiscard]] bool HasOnlyKnownQueuedPresentReleases() const noexcept;

  [[nodiscard]] VulkanWaylandImageState State(uint32_t index) const noexcept;
  [[nodiscard]] const VulkanWaylandFrameRecord* Record(uint32_t index) const noexcept;

private:
  [[nodiscard]] bool MatchesSwapchain(const VulkanWaylandSwapchain& swapchain) const noexcept;
  [[nodiscard]] VulkanWaylandFrameRecord* Find(uint32_t index) noexcept;
  [[nodiscard]] const VulkanWaylandFrameRecord* Find(uint32_t index) const noexcept;
  void TrackOwnerWsiObservation(uint32_t index) noexcept;
  std::vector<VulkanWaylandFrameRecord> m_records;
  // One entry per live image, populated only by accepted acquire/present operations.
  // Fixed storage avoids allocation at the native submission boundary. The record
  // remains the exact authority; this list only identifies work to observe.
  std::vector<uint32_t> m_ownerWsiObservations;
  std::size_t m_ownerWsiObservationCount{};
  uint64_t m_generation{};
  VkSwapchainKHR m_swapchainIdentity{};
  uint64_t m_surfaceGeneration{};
  GraphicsExecutionContextIdentity m_executionContext;
};

} // namespace KODI::RENDERING::VULKAN
