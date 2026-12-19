#pragma once

#include "VulkanWaylandPresentationExecutor.h"
#include "rendering/vulkan/wayland/VulkanWaylandOutputRealization.h"
#include "VulkanWaylandPresentationTarget.h"
#include "windowing/PresentationGeometry.h"
#include "cores/VideoPlayer/PresentationTargetIdentity.h"
#include "windowing/wayland/ImageDescriptionPreparation.h"

#include <cstdint>
#include <functional>
#include <memory>

namespace KODI::RENDERING::VULKAN
{
namespace TEST
{
class VulkanSdrWaylandPresentationCoordinatorTestAccess;
}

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

// Diagnostic classification only. These values identify the exact no-submit branch taken by
// the existing SDR presenter; they never participate in admission or lifetime decisions.
enum class VulkanSdrPresentationBlocker : uint16_t
{
  NONE = 0,
  NO_PUBLICATION = 1,
  REQUEST_INVALID = 2,
  TARGET_OR_RUNTIME_MISMATCH = 3,
  EXECUTOR_PENDING = 4,
  EXECUTOR_NOT_WAITING_FOR_RELEASE = 5,
  ACQUIRE_NOT_READY = 6,
  ACQUIRE_PENDING = 7,
  ACQUIRE_RELEASE_PENDING = 8,
  ACQUIRE_RELEASE_READY = 9,
  ACQUIRE_CANCEL_PENDING = 10,
  ACQUIRE_CANCEL_BLOCKED = 11,
  ACQUIRE_FAILED = 12,
  COMMAND_BEGIN_OR_END_FAILED = 13,
  SUBMIT_FAILED = 14,
  PRESENT_FAILED = 15,
  INVALID_INPUT = 16,
  AUTHORIZATION_REJECTED = 17,
  COMPLETION_PENDING = 18,
  COMPLETION_FAILED = 19,
  STALE_REQUEST = 20,
  TARGET_NOT_READY = 21,
  EXECUTION_CONTEXT_MISMATCH = 22,
  SURFACE_OR_DRAWABLE_MISMATCH = 23,
  SWAPCHAIN_GENERATION_MISMATCH = 24,
  GEOMETRY_MISMATCH = 25,
  REALIZATION_MISMATCH = 26,
  PUBLICATION_CONTRACT_MISMATCH = 27,
  TARGET_IDENTITY_INVALID = 28,
  TARGET_GENERATION_INVALID = 29,
  GEOMETRY_INVALID = 30,
  SURFACE_IDENTITY_INVALID = 31,
  DRAWABLE_GENERATION_INVALID = 32,
  REALIZATION_FORMAT_INVALID = 33,
  REALIZATION_DEPTH_INVALID = 34,
  REALIZATION_CONTEXT_MISMATCH = 35,
  REALIZATION_GENERATION_INVALID = 36,
  COMPLETION_CONTEXT_MISMATCH = 37,
  QUEUE_CONTEXT_MISMATCH = 38,
  NATIVE_SURFACE_MISMATCH = 39,
  NATIVE_DRAWABLE_MISMATCH = 40,
  PRESENTATION_GENERATION_MISMATCH = 41,
  EXTENT_MISMATCH = 42,
  OUTPUT_EXECUTION_MISMATCH = 43,
  OUTPUT_REALIZATION_GENERATION_MISMATCH = 44,
  OUTPUT_INVALID = 45,
  SDR_COMPATIBILITY_MISMATCH = 46,
  ACQUIRE_TIMEOUT = 47,
  ACQUIRE_RELEASE_UNSUPPORTED = 48,
  ACQUIRE_RELEASE_FAILED = 49,
  COMMAND_BEGIN_FAILED = 50,
  COMMAND_END_FAILED = 51,
  ACQUIRE_OUT_OF_DATE = 52,
  ACQUIRE_SURFACE_LOST = 53,
  ACQUIRE_DEVICE_LOST = 54,
  ACQUIRE_AUTHORIZATION_REJECTED = 55,
  PUBLICATION_POINTER_MISSING = 56,
  TARGET_OBJECT_MISSING = 57,
  COMMAND_POOL_MISSING = 58,
  COMPLETION_AUTHORITY_MISSING = 59,
  QUEUE_AUTHORITY_MISSING = 60,
  REQUEST_EXECUTION_CONTEXT_INVALID = 61,
  REALIZATION_EXECUTION_CONTEXT_INVALID = 62,
  OTHER_RETURN = 255,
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
  uint64_t diagnosticOpportunityIdentity{};
  // Diagnostic join to the exact native presentation-feedback request created by the
  // platform owner. This never grants presentation authority.
  uint64_t presentationFeedbackId{};
  std::function<bool(const VulkanWaylandPresentOperationIdentity&)> beforeNativePresent;
  VulkanWaylandNativeFeedbackOwner feedbackOwner;
  std::optional<KODI::VIDEO::VideoPresentationOutputIdentity> videoPermitOutput;
  KODI::VIDEO::VideoPresentationPermitCallbacks videoPermitCallbacks;
  // Existing description owner, not a new surface mutation authority. The native
  // issue callback must independently validate the live surface attachment.
  std::shared_ptr<KODI::WINDOWING::WAYLAND::CWaylandCandidateImageDescriptionOwner>
      linearDescription{};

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
  VulkanSdrPresentationBlocker diagnosticBlocker{VulkanSdrPresentationBlocker::NONE};
  uint64_t diagnosticOpportunityIdentity{};
  // Per-invocation WSI result, independent of the command submission receipt.
  std::optional<VulkanWaylandPresentOperation> nativePresentOperation;
};

//! True only for the existing SDR source/swapchain representation and signal contract.
[[nodiscard]] bool IsVulkanSdrPresentationCompatible(
    const VulkanWaylandOutputRealization& realization,
    VkFormat completedOutputFormat,
    VkFormat swapchainFormat) noexcept;

//! Storage and exact attached description evidence for the linear SDR route.
//! This does not grant a surface mutation or native presentation permit.
[[nodiscard]] bool MatchesVulkanLinearSdrPresentationDescription(
    const VulkanWaylandOutputRealization& realization,
    VkFormat outputFormat,
    VkFormat swapchainFormat,
    float referenceWhiteNits,
    const KODI::VIDEO::PresentationTargetIdentity& target,
    const std::optional<KODI::VIDEO::VideoPresentationWorkTicket>& ticket,
    const KODI::WINDOWING::WAYLAND::WaylandCandidateImageDescriptionSnapshot& description) noexcept;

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
  //! Issue an already accepted direct write using this same presentation owner. The
  //! request must have no pool publication. Until native handoff is accepted, the
  //! acquisition owner retains the exact release/retry obligation. This entry never
  //! acquires a replacement image or converts a written image into a copy destination.
  [[nodiscard]] VulkanSdrWaylandPresentationReceipt PresentDirect(
      const VulkanSdrWaylandPresentationRequest& request,
      const VulkanWaylandAcquiredImage& acquired,
      const VulkanGpuCompletionDependency& writerCompletion,
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
      uint64_t outputTransformGeneration) noexcept;
  //! The existing SDR owner issues exact GUI work without an output publication.
  //! The caller owns an unsubmitted acquisition; accepted/contained work is reconciled here.
  [[nodiscard]] VulkanSdrWaylandPresentationReceipt PresentNativeGui(
      const VulkanSdrWaylandPresentationRequest& request,
      const VulkanWaylandAcquiredImage& acquired,
      VulkanGuiTargetPool& guiPool, VulkanGuiCompletedTargetLease& lease,
      const VulkanGuiCurrentContentIdentity& content,
      const VulkanFusedOutputPipelineResult& pipeline,
      std::unique_ptr<VulkanCompositionDescriptorSet>& descriptor,
      VulkanFusedOutputRecordRequest draw) noexcept;
  [[nodiscard]] VulkanSdrWaylandPresentationReceipt Reconcile(
      uint64_t diagnosticOpportunityIdentity = 0,
      const std::function<bool(const VulkanWaylandPresentOperationIdentity&)>&
          beforeNativePresent = {}) noexcept;
  [[nodiscard]] bool OwnsNativeGuiSubmission() const noexcept
  {
    return m_executor && m_executor->OwnsNativeGuiSubmission();
  }
  [[nodiscard]] bool IsPending() const noexcept
  {
    return m_executor != nullptr;
  }
  //! True only after the executor has acquired the exact publication read lease.
  [[nodiscard]] bool HasSourceReadLease() const noexcept
  {
    return m_executor && m_executor->HasSourceReadLease();
  }

  //! An accepted WSI copy is distinct from an acquired image awaiting native issue.
  [[nodiscard]] std::optional<VulkanCompletionToken> ObserveSubmittedCopyCompletion() const noexcept
  {
    if (!m_executor || m_executor->IsDirect() ||
        m_executor->Status() != VulkanWaylandPresentationStatus::PENDING ||
        m_executor->IsWaitingForPresentRelease() || !m_executor->CompletionToken().IsValid())
      return std::nullopt;
    return m_executor->CompletionToken();
  }
  //! Exact accepted handoff of a direct-written swapchain image: the submission that waits for
  //! the writer and signals render-finished. Like the copy token, it settles only through the
  //! executor's own reconciliation and grants no presentation authority.
  [[nodiscard]] std::optional<VulkanCompletionToken> ObserveSubmittedDirectHandoffCompletion()
      const noexcept
  {
    if (!m_executor || !m_executor->IsDirect() ||
        m_executor->Status() != VulkanWaylandPresentationStatus::PENDING ||
        m_executor->IsWaitingForPresentRelease() || !m_executor->CompletionToken().IsValid())
      return std::nullopt;
    return m_executor->CompletionToken();
  }
  void SetCommandOrigin(VulkanCommandOrigin origin) noexcept
  {
    m_commandOrigin = origin;
    if (m_executor)
      m_executor->SetCommandOrigin(origin);
  }

private:
  friend class TEST::VulkanSdrWaylandPresentationCoordinatorTestAccess;
  [[nodiscard]] bool ValidateRequest(const VulkanSdrWaylandPresentationRequest& request,
                                     VulkanSdrPresentationBlocker& blocker) const noexcept;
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
  // Only immutable attempt facts and a weak reference to the existing owner.
  // Never retain the host's per-call native issue callback across owner passes.
  struct LinearDescriptionAttempt
  {
    std::weak_ptr<KODI::WINDOWING::WAYLAND::CWaylandCandidateImageDescriptionOwner> owner;
    KODI::WINDOWING::WAYLAND::WaylandCandidateImageDescriptionIdentity descriptionIdentity;
    uint64_t resourceGeneration{};
    uint64_t presentationGeneration{};
    VulkanCompletedSdrOutputPublication* publication{};
    KODI::VIDEO::PresentationTargetIdentity target;
    VulkanWaylandOutputRealization realization;
    VkFormat swapchainFormat{VK_FORMAT_UNDEFINED};
    VulkanOutputTargetHandle handle;
    uint64_t transformGeneration{};
    uint64_t realizationGeneration{};
    std::optional<KODI::VIDEO::VideoPresentationWorkTicket> ticket;
  };
  std::optional<LinearDescriptionAttempt> m_linearDescriptionAttempt;
  [[nodiscard]] bool LinearDescriptionCurrent() const noexcept;
  VulkanSdrWaylandPresentationReceipt m_lastReceipt;
  uint64_t m_lastDiagnosticOpportunityIdentity{};
};

} // namespace KODI::RENDERING::VULKAN
