#pragma once

#include "VulkanCompletedSdrOutput.h"
#include "VulkanCommandPool.h"
#include "VulkanCompositionPipeline.h"
#include "VulkanGuiTargetPool.h"
#include "VulkanWaylandFrameLifecycle.h"

#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <utility>

namespace KODI::WINDOWING::WAYLAND
{
class CWaylandCandidateImageDescriptionOwner;
}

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
//! Ticket fields are zero only for publications without a work ticket. A null result means
//! the operation cannot
//! establish an exact source-correlated native submission.
[[nodiscard]] std::optional<std::array<uint64_t, 12>> MakeSdrVideoWsiSubmissionFacts(
    const VulkanCompletedSdrOutput& output,
    uint64_t feedbackIdentity,
    const VulkanWaylandAcquiredImage& acquired,
    const VulkanWaylandPresentOperation& operation) noexcept;

//! Exact identity of a progressive SDR publication; no reservation or ownership transfer.
[[nodiscard]] std::optional<KODI::VIDEO::VideoPresentationOutputIdentity>
MakeSdrVideoPresentationOutputIdentity(const VulkanCompletedSdrOutput& output) noexcept;

//! Classify an actual native issue receipt, not a GPU copy or an acquire result.
[[nodiscard]] KODI::VIDEO::VideoPresentationIssueResult ClassifySdrVideoPresentationIssue(
    const VulkanWaylandPresentOperationIdentity& attempted,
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
  //! Direct transport has no completed SDR output-pool publication or read lease.
  VulkanWaylandPresentationExecutor(VulkanWaylandSwapchain& swapchain,
                                    VulkanWaylandFrameLifecycle& lifecycle,
                                    VulkanCommandPool& commandPool,
                                    VulkanCompletionAuthority& completion,
                                    VulkanQueueAuthority& queueAuthority,
                                    VulkanQueueCoordinate presentQueue,
                                    GraphicsExecutionContextIdentity identity) noexcept;
  ~VulkanWaylandPresentationExecutor();

  //! Issue the exact accepted producer write. The caller retains wrapper/return semaphore
  //! until completion and wrapper readiness. For video, supply the selected work ticket and
  //! transform generation plus the existing video permit callbacks and feedback owner.
  //! Direct video always requires a selected ticket; there is no permit-free entry.
  [[nodiscard]] VulkanWaylandPresentationStatus ExecuteDirect(
      const VulkanWaylandAcquiredImage& acquired,
      const VulkanGpuCompletionDependency& writerCompletion,
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
      uint64_t outputTransformGeneration,
      const std::function<bool(const VulkanWaylandPresentOperationIdentity&)>& beforeNativePresent,
      std::optional<VulkanWaylandPresentOperation>* nativePresentOperation = nullptr,
      const std::shared_ptr<KODI::WINDOWING::WAYLAND::CWaylandCandidateImageDescriptionOwner>&
          linearHdrDescription = {}) noexcept;

  //! Draw an exact current retained GUI reader into an already-ready native SDR or HDR image.
  //! Before issue, the caller retains its acquisition and lease. After accepted issue,
  //! this executor and the GUI pool own their completion obligations. The caller must
  //! retain the pipeline until Reconcile settles this command. The descriptor transfers
  //! only after accepted or uncertain issue, and retires with exact GPU completion.
  [[nodiscard]] VulkanWaylandPresentationStatus ExecuteNativeGui(
      const VulkanWaylandAcquiredImage& acquired,
      VulkanGuiTargetPool& guiPool,
      VulkanGuiCompletedTargetLease& lease,
      const VulkanGuiCurrentContentIdentity& content,
      const VulkanFusedOutputPipelineResult& pipeline,
      std::unique_ptr<VulkanCompositionDescriptorSet>& descriptor,
      VulkanFusedOutputRecordRequest draw,
      const std::function<bool(const VulkanWaylandPresentOperationIdentity&)>& beforeNativePresent,
      std::optional<VulkanWaylandPresentOperation>* nativePresentOperation = nullptr,
      const std::shared_ptr<KODI::WINDOWING::WAYLAND::CWaylandCandidateImageDescriptionOwner>&
          hdrDescription = {}) noexcept;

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
           m_state == VulkanWaylandPresentationStatus::ACQUIRE_CANCEL_BLOCKED ||
           (!m_publication && m_state == VulkanWaylandPresentationStatus::CONTAINED);
  }
  [[nodiscard]] bool IsDirect() const noexcept { return m_publication == nullptr; }
  [[nodiscard]] bool OwnsNativeGuiSubmission() const noexcept { return m_nativeGuiPool != nullptr; }
  //! Only an accepted direct native issue has a submitted output identity.
  [[nodiscard]] const KODI::VIDEO::VideoPresentationOutputIdentity*
  SubmittedDirectVideoOutput() const noexcept
  {
    return IsDirect() && m_state == VulkanWaylandPresentationStatus::PENDING &&
                   m_videoPermitOutput && m_videoPermitOutput->directOutput
               ? &*m_videoPermitOutput : nullptr;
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
  void SetVideoPresentationAuthority(
      std::optional<KODI::VIDEO::VideoPresentationOutputIdentity> output,
      KODI::VIDEO::VideoPresentationPermitCallbacks callbacks) noexcept
  {
    m_videoPermitOutput = std::move(output);
    m_videoPermitCallbacks = callbacks;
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
  [[nodiscard]] std::optional<VulkanWaylandFrameStatus> PresentSubmitted(
      const KODI::VIDEO::VideoPresentationWorkTicket* ticket,
      const std::function<bool(const VulkanWaylandPresentOperationIdentity&)>& beforeNativePresent,
      VulkanWaylandPresentOperation& presentOperation) noexcept;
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
  std::optional<KODI::VIDEO::VideoPresentationOutputIdentity> m_videoPermitOutput;
  KODI::VIDEO::VideoPresentationPermitCallbacks m_videoPermitCallbacks;
  bool m_acquireAttempted{};
  bool m_directCommandComplete{};
  VulkanGuiTargetPool* m_nativeGuiPool{};
  std::unique_ptr<VulkanCompositionDescriptorSet> m_nativeGuiDescriptor;
  VulkanWaylandPresentationInvalidInput m_invalidInput{
      VulkanWaylandPresentationInvalidInput::NONE};
  VulkanWaylandPresentationStatus m_state{VulkanWaylandPresentationStatus::COMPLETE};
  bool m_waitingForPresentRelease{};
  uint32_t m_pendingSemaphoreIndex{};
  uint64_t m_pendingAcquireTimeout{};
};

} // namespace KODI::RENDERING::VULKAN
