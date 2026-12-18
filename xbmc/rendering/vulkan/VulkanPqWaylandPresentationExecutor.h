#pragma once

#include "VulkanCompletedPqOutput.h"
#include "VulkanWaylandPresentationExecutor.h"
#include "rendering/vulkan/wayland/VulkanWaylandOutputRealization.h"

#include <optional>

namespace KODI::RENDERING::VULKAN
{
// The caller retains the exact acquired WSI image and the scheduler permit. A
// rejected copy has no issued GPU work; containment must retain the recording
// and image until authoritative recovery. Neither result grants native issue.
class VulkanRuntimeFrameCoordinator;
struct VulkanPendingFusedVideoOutputRead;
enum class VulkanPendingPqNativeCopyStatus
{
  REJECTED,
  SUBMITTED,
  CONTAINED,
};
struct VulkanPendingPqNativeCopyResult
{
  VulkanPendingPqNativeCopyStatus status{VulkanPendingPqNativeCopyStatus::REJECTED};
  VulkanCommandRecording recording;
  VulkanAcceptedTransferContinuation accepted;
  VulkanCompletionToken presentationCompletion;
  std::optional<KODI::VIDEO::VideoPresentationPermit> permit;
  VulkanWaylandAcquiredImage acquired;
  bool nativeIssueAttempted{};
};

//! Owner-serialized copy of a reserved, still-pending PQ producer into an exact
//! ready WSI acquire. Never calls vkQueuePresentKHR or publishes completed pixels.
[[nodiscard]] VulkanPendingPqNativeCopyResult SubmitPendingPqNativeCopy(
    VulkanRuntimeFrameCoordinator& coordinator,
    const VulkanPendingFusedVideoOutputRead& binding,
    const KODI::VIDEO::VideoPresentationPermit& permit,
    const KODI::VIDEO::VideoPresentationPermitCallbacks& callbacks,
    const VulkanWaylandOutputRealization& realization,
    VulkanWaylandSwapchain& swapchain, VulkanWaylandFrameLifecycle& lifecycle,
    const VulkanWaylandAcquiredImage& acquired, VulkanCommandPool& commands,
    VulkanCompletionAuthority& completion, VulkanWaylandPresentationNativeApi api,
    VulkanCommandOrigin origin = {}) noexcept;

//! Issue only the exact already-submitted dependent copy. The scheduler's
//! begin/finish callbacks remain authoritative. The caller owns copy settlement
//! and WSI retirement even when issue is denied or the native result is uncertain.
[[nodiscard]] VulkanWaylandPresentationStatus IssuePendingPqNativeCopy(
    VulkanPendingPqNativeCopyResult& copy,
    const KODI::VIDEO::VideoPresentationPermit& permit,
    const KODI::VIDEO::VideoPresentationPermitCallbacks& callbacks,
    VulkanWaylandSwapchain& swapchain, VulkanWaylandFrameLifecycle& lifecycle,
    VulkanQueueAuthority& queueAuthority, VulkanQueueCoordinate presentQueue,
    const VulkanWaylandAcquiredImage& acquired,
    VulkanWaylandPresentOperation& operation,
    const VulkanWaylandNativeFeedbackOwner& feedbackOwner = {},
    const std::function<bool(const VulkanWaylandPresentOperationIdentity&)>&
        beforeNativePresent = {}) noexcept;

//! The completed PQ image remains owned by this executor until its exact copy submission completes.
//! The copy is representation-preserving; this class performs no color or signal conversion.
class VulkanPqWaylandPresentationExecutor final
{
public:
  VulkanPqWaylandPresentationExecutor(VulkanCompletedPqOutput output,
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
                                      VulkanWaylandPresentationNativeApi api = {},
                                      std::optional<KODI::VIDEO::VideoPresentationPermit> permit = {},
                                      KODI::VIDEO::VideoPresentationPermitCallbacks permitCallbacks = {}) noexcept;
  ~VulkanPqWaylandPresentationExecutor();

  VulkanPqWaylandPresentationExecutor(const VulkanPqWaylandPresentationExecutor&) = delete;
  VulkanPqWaylandPresentationExecutor& operator=(const VulkanPqWaylandPresentationExecutor&) = delete;

  [[nodiscard]] VulkanWaylandPresentationStatus Execute(uint32_t semaphoreIndex,
      uint64_t timeout = 0,
      std::optional<VulkanWaylandPresentOperation>* nativePresentOperation = nullptr,
      const std::function<bool(const VulkanWaylandPresentOperationIdentity&)>&
          beforeNativePresent = {}) noexcept;
  //! A deferred acquire can issue native presentation. Hooks belong to this call only.
  [[nodiscard]] VulkanWaylandPresentationStatus Reconcile(
      const std::function<bool(const VulkanWaylandPresentOperationIdentity&)>&
          beforeNativePresent = {},
      std::optional<VulkanWaylandPresentOperation>* nativePresentOperation = nullptr) noexcept;
  [[nodiscard]] bool HasCompletedSource() const noexcept { return m_output.has_value(); }
  [[nodiscard]] const VulkanCompletedPqOutput* CompletedSource() const noexcept
  {
    return m_output ? &*m_output : nullptr;
  }
  [[nodiscard]] const VulkanWaylandAcquiredImage& AcquiredImage() const noexcept
  {
    return m_acquired;
  }
  [[nodiscard]] const std::optional<VulkanWaylandPresentOperation>& PresentOperation() const noexcept
  {
    return m_presentOperation;
  }
  [[nodiscard]] const VulkanCompletionToken& CompletionToken() const noexcept { return m_token; }
  [[nodiscard]] const std::optional<KODI::VIDEO::VideoPresentationPermit>& Permit() const noexcept
  {
    return m_permit;
  }
  [[nodiscard]] const VulkanCommandRecording& Recording() const noexcept { return m_recording; }
  void SetCommandOrigin(VulkanCommandOrigin origin) noexcept { m_commandOrigin = origin; }
  [[nodiscard]] bool HasNativeFeedbackOwner() const noexcept
  {
    return static_cast<bool>(m_feedbackOwner.beginIssue);
  }
  void SetNativeFeedbackOwner(const VulkanWaylandNativeFeedbackOwner& owner)
  {
    m_feedbackOwner = owner;
  }
  void SetPresentationFeedbackIdentity(uint64_t identity) noexcept
  {
    m_presentationFeedbackIdentity = identity;
  }
  [[nodiscard]] VulkanWaylandPresentationStatus State() const noexcept { return m_state; }
  [[nodiscard]] bool IsWaitingForPresentRelease() const noexcept
  {
    return m_waitingForPresentRelease;
  }
  [[nodiscard]] bool IsPending() const noexcept
  {
    return m_state == VulkanWaylandPresentationStatus::PENDING ||
           m_state == VulkanWaylandPresentationStatus::ACQUIRE_PENDING ||
           m_state == VulkanWaylandPresentationStatus::ACQUIRE_CANCEL_PENDING ||
           m_state == VulkanWaylandPresentationStatus::ACQUIRE_CANCEL_BLOCKED ||
           m_state == VulkanWaylandPresentationStatus::CONTAINED ||
           m_waitingForPresentRelease;
  }
  //! True only after a contained request has given back everything it owned: its presentation
  //! copy completed, its PQ source lease retired and its acquired swapchain image was released
  //! to the WSI. The executor is then an inert terminal record; its graph owner must drop it so a
  //! later publication can be presented. A failed image release keeps this false (fail-closed).
  [[nodiscard]] bool HasReleasedOwnership() const noexcept { return m_ownershipReleased; }
  //! Safe only before queue submission and with exact lifecycle qualification. Independent
  //! known queued presents retain their own release authority. The owned output/permit remain
  //! alive until cancellation completes.
  [[nodiscard]] bool CanCancelBeforeNativeSubmission() const noexcept;
  //! Revoke an unsubmitted request; acquired WSI state remains owned until exact release.
  [[nodiscard]] VulkanWaylandPresentationStatus CancelAcquireRequest() noexcept;
  [[nodiscard]] VulkanWaylandPresentationInvalidInput InvalidInputReason() const noexcept
  {
    return m_invalidInput;
  }

private:
  [[nodiscard]] VulkanWaylandPresentationStatus InvalidInput(
      VulkanWaylandPresentationInvalidInput reason) noexcept
  {
    m_invalidInput = reason;
    return m_state = VulkanWaylandPresentationStatus::INVALID_INPUT;
  }
  void Contain(bool submitted) noexcept;
  [[nodiscard]] bool RetireUnsubmittedOutput() noexcept;
  [[nodiscard]] VulkanWaylandPresentationStatus BeginAcquireCancellation() noexcept;
  [[nodiscard]] VulkanWaylandPresentationStatus AdvanceAcquireCancellation() noexcept;

  std::optional<VulkanCompletedPqOutput> m_output;
  VulkanWaylandOutputRealization m_realization;
  VulkanWaylandSwapchain* m_swapchain{};
  VulkanWaylandFrameLifecycle* m_lifecycle{};
  VulkanCommandPool* m_commandPool{};
  VulkanCompletionAuthority* m_completion{};
  VulkanQueueAuthority* m_queueAuthority{};
  VulkanQueueCoordinate m_presentQueue;
  GraphicsExecutionContextIdentity m_identity;
  KODI::VIDEO::OutputOwnerInstanceIdentity m_candidate;
  uint64_t m_runtimeGeneration{};
  VulkanWaylandPresentationNativeApi m_api;
  std::optional<KODI::VIDEO::VideoPresentationPermit> m_permit;
  KODI::VIDEO::VideoPresentationPermitCallbacks m_permitCallbacks;
  VulkanWaylandAcquiredImage m_acquired;
  std::optional<VulkanWaylandPresentOperation> m_presentOperation;
  VulkanCompletionToken m_token;
  VulkanCommandRecording m_recording;
  VulkanCommandOrigin m_commandOrigin;
  uint64_t m_presentationFeedbackIdentity{};
  VulkanWaylandNativeFeedbackOwner m_feedbackOwner;
  VulkanWaylandPresentationInvalidInput m_invalidInput{
      VulkanWaylandPresentationInvalidInput::NONE};
  VulkanWaylandPresentationStatus m_state{VulkanWaylandPresentationStatus::COMPLETE};
  bool m_waitingForPresentRelease{};
  uint32_t m_pendingSemaphoreIndex{};
  uint64_t m_pendingAcquireTimeout{};
  bool m_acquireWaitReported{};
  bool m_permitCancellationNotified{};
  bool m_ownershipReleased{};
};

[[nodiscard]] bool IsVulkanPqPresentationCompatible(
    const VulkanCompletedPqOutput& output,
    const VulkanWaylandOutputRealization& realization,
    const VulkanWaylandSwapchain& swapchain) noexcept;
} // namespace KODI::RENDERING::VULKAN
