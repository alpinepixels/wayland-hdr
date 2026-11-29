#pragma once

#include "VulkanCompletedSdrOutput.h"
#include "VulkanCommandPool.h"
#include "VulkanWaylandFrameLifecycle.h"

#include <array>
#include <functional>
#include <optional>

namespace KODI::RENDERING::VULKAN
{

enum class VulkanWaylandPresentationStatus
{
  SUCCESS,
  PENDING,
  COMPLETE,
  INVALID_INPUT,
  ACQUIRE_FAILED,
  ACQUIRE_PENDING,
  ACQUIRE_CANCEL_PENDING,
  ACQUIRE_CANCELLED,
  ACQUIRE_CANCEL_BLOCKED,
  COMMAND_BEGIN_FAILED,
  COMMAND_END_FAILED,
  SUBMIT_FAILED,
  PRESENT_FAILED,
  AUTHORIZATION_REJECTED,
  ACQUIRE_NOT_READY,
  ACQUIRE_TIMEOUT,
  ACQUIRE_SUBOPTIMAL,
  ACQUIRE_OUT_OF_DATE,
  ACQUIRE_SURFACE_LOST,
  ACQUIRE_DEVICE_LOST,
  ACQUIRE_PRESENT_RELEASE_PENDING,
  ACQUIRE_PRESENT_RELEASE_READY,
  ACQUIRE_PRESENT_RELEASE_UNSUPPORTED,
  ACQUIRE_PRESENT_RELEASE_FAILED,
  CONTAINED,
  COMPLETION_FAILED,
};

enum class VulkanWaylandPresentationInvalidInput
{
  NONE,
  STATE,
  MISSING_PUBLICATION,
  MISSING_SWAPCHAIN,
  MISSING_LIFECYCLE,
  MISSING_COMMAND_POOL,
  MISSING_COMPLETION,
  MISSING_QUEUE_AUTHORITY,
  EXECUTION_IDENTITY,
  SWAPCHAIN_FORMAT,
  SWAPCHAIN_EXTENT,
  API_PIPELINE_BARRIER,
  API_COPY_IMAGE,
  ACQUIRED_IMAGE,
  SOURCE_READ,
  SOURCE_VIEW_INVALID,
  SOURCE_FORMAT,
  SOURCE_EXTENT,
  SOURCE_LAYOUT,
  SOURCE_EXECUTION_IDENTITY,
  ACQUIRED_RECORD,
  BARRIER_INTENT,
  SOURCE_BARRIER_INTENT,
  DESTINATION_BARRIER_INTENT,
  SOURCE_READ_BARRIER,
  POST_COPY_BARRIER_INTENT,
};

struct VulkanWaylandPresentationNativeApi
{
  PFN_vkCmdPipelineBarrier cmdPipelineBarrier{vkCmdPipelineBarrier};
  PFN_vkCmdCopyImage cmdCopyImage{vkCmdCopyImage};
};

//! Build the reason-112 source-to-WSI facts for the generic SDR presenter.
//! The completed SDR publication has exact source identity but does not carry a work ticket;
//! ticket fields are therefore intentionally zero. A null result means the operation cannot
//! establish an exact source-correlated native submission.
[[nodiscard]] std::optional<std::array<uint64_t, 12>> MakeSdrVideoWsiSubmissionFacts(
    const VulkanCompletedSdrOutput& output,
    uint64_t feedbackIdentity,
    const VulkanWaylandAcquiredImage& acquired,
    const VulkanWaylandPresentOperation& operation) noexcept;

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
                                                        uint64_t timeout = 0,
      const std::function<bool(const VulkanWaylandPresentOperationIdentity&)>&
          beforeNativePresent = {},
      std::optional<VulkanWaylandPresentOperation>* nativePresentOperation = nullptr) noexcept;
  //! A deferred acquire can issue native presentation. Hooks belong to this call only.
  [[nodiscard]] VulkanWaylandPresentationStatus Reconcile(
      const std::function<bool(const VulkanWaylandPresentOperationIdentity&)>&
          beforeNativePresent = {},
      std::optional<VulkanWaylandPresentOperation>* nativePresentOperation = nullptr) noexcept;
  [[nodiscard]] bool IsPending() const noexcept
  {
    return m_state == VulkanWaylandPresentationStatus::PENDING ||
           m_state == VulkanWaylandPresentationStatus::ACQUIRE_PENDING ||
           m_state == VulkanWaylandPresentationStatus::ACQUIRE_CANCEL_PENDING ||
           m_state == VulkanWaylandPresentationStatus::ACQUIRE_CANCEL_BLOCKED;
  }
  [[nodiscard]] bool HasSourceReadLease() const noexcept { return m_read.IsValid(); }
  [[nodiscard]] VulkanWaylandPresentationStatus Status() const noexcept { return m_state; }
  [[nodiscard]] uint64_t DiagnosticOpportunityIdentity() const noexcept
  {
    return m_diagnosticOpportunityIdentity;
  }
  [[nodiscard]] bool AcquireAttempted() const noexcept { return m_acquireAttempted; }
  [[nodiscard]] bool IsWaitingForPresentRelease() const noexcept
  {
    return m_waitingForPresentRelease;
  }
  [[nodiscard]] const VulkanWaylandAcquiredImage& AcquiredImage() const noexcept
  {
    return m_acquired;
  }
  [[nodiscard]] const VulkanWaylandFrameRecord* DiagnosticImageRecord() const noexcept
  {
    return m_lifecycle ? m_lifecycle->Record(m_acquired.index) : nullptr;
  }
  [[nodiscard]] const VulkanCommandRecording& Recording() const noexcept { return m_recording; }
  void SetCommandOrigin(VulkanCommandOrigin origin) noexcept { m_commandOrigin = origin; }
  void SetDiagnosticOpportunityIdentity(uint64_t identity) noexcept
  {
    m_diagnosticOpportunityIdentity = identity;
  }
  void SetNativeFeedbackOwner(const VulkanWaylandNativeFeedbackOwner& owner)
  {
    m_feedbackOwner = owner;
  }
  void SetPresentationFeedbackIdentity(uint64_t identity) noexcept
  {
    m_presentationFeedbackIdentity = identity;
  }
  [[nodiscard]] const VulkanCompletionToken& CompletionToken() const noexcept { return m_token; }
  [[nodiscard]] VulkanWaylandPresentationInvalidInput InvalidInputReason() const noexcept
  {
    return m_invalidInput;
  }

private:
  [[nodiscard]] VulkanWaylandPresentationStatus InvalidInput(
      VulkanWaylandPresentationInvalidInput reason) noexcept
  {
    m_invalidInput = reason;
    return VulkanWaylandPresentationStatus::INVALID_INPUT;
  }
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
  VulkanCommandOrigin m_commandOrigin;
  uint64_t m_diagnosticOpportunityIdentity{};
  uint64_t m_presentationFeedbackIdentity{};
  VulkanWaylandNativeFeedbackOwner m_feedbackOwner;
  bool m_acquireAttempted{};
  VulkanWaylandPresentationInvalidInput m_invalidInput{
      VulkanWaylandPresentationInvalidInput::NONE};
  VulkanWaylandPresentationStatus m_state{VulkanWaylandPresentationStatus::COMPLETE};
  bool m_waitingForPresentRelease{};
  uint32_t m_pendingSemaphoreIndex{};
  uint64_t m_pendingAcquireTimeout{};
};

} // namespace KODI::RENDERING::VULKAN
