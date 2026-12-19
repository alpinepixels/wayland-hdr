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
  uint64_t acquireSerial{};
  bool nativeGuiSubmissionUncertain{};
  bool directWriteClaimed{};
  bool directWriteWithdrawn{};
  bool directHandoffAttempted{};
  bool directWriteContained{};
  bool directProducerStarted{};
  VulkanCompletionToken directProducerCompletion{};
  VulkanCompletionWait directOwnershipReturn{};
  VkSemaphore directCompletionSemaphore{};
  uint64_t directCompletionFloor{};
};

//! Call-scoped native destination facts, borrowed from the existing WSI owner.
//! Not an output-pool handle or a presentation permit.
struct VulkanWaylandDirectWriteTarget
{
  VulkanWaylandAcquiredImage acquired;
  GraphicsExecutionContextIdentity executionContext;
  VkImage image{};
  VkFormat format{VK_FORMAT_UNDEFINED};
  VkExtent2D extent{};
  VkImageUsageFlags usage{};
  VkImageLayout priorLayout{VK_IMAGE_LAYOUT_UNDEFINED};
  VkSemaphore renderFinishedSemaphore{};
  VulkanCompletionWait ownershipReturn{};
};

class VulkanCommandPool;
struct VulkanCommandOrigin;
struct VulkanCommandRecording;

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
  //! Early direct preparation may fall back to copy before issue. Track the exact
  //! host-observable acquire so a revoked fallback cannot strand WSI ownership.
  [[nodiscard]] VulkanWaylandFrameStatus AcquireForDirectPreparation(
      VulkanWaylandSwapchain& swapchain, VulkanWaylandAcquiredImage& acquired) noexcept;
  [[nodiscard]] VulkanWaylandFrameStatus RetireUnissuedDirectPreparation(
      VulkanWaylandSwapchain& swapchain) noexcept;
  //! Observe and settle only the named already-acquired image; never acquire another.
  [[nodiscard]] VulkanWaylandFrameStatus ResumeAcquiredImage(
      VulkanWaylandSwapchain& swapchain, const VulkanWaylandAcquiredImage& acquired) noexcept;
  //! Borrow a generation-owned native color view for a ready, unclaimed acquisition.
  //! Does not claim, transition, submit, or authorize presentation. The caller must
  //! retain the exact acquisition through recording and use the existing native submit owner.
  [[nodiscard]] VkImageView ResolveNativeColorAttachment(
      VulkanWaylandSwapchain& swapchain, const VulkanWaylandAcquiredImage& acquired) noexcept;
  //! Once claimed, ordinary acquire/resume, copy submission and cancellation are blocked.
  //! Call only after producer readiness and target identity have been established.
  //! The swapchain owner reserves its own timeline and strictly increasing acquisition value.
  //! The producer borrows that wait; callers cannot supply a return semaphore or value.
  [[nodiscard]] VulkanWaylandFrameStatus ClaimDirectWrite(
      VulkanWaylandSwapchain& swapchain, const VulkanWaylandAcquiredImage& acquired,
      VulkanCompletionAuthority& completion, VulkanWaylandDirectWriteTarget& target) noexcept;
  //! Return an exact, never-started claim to ordinary acquire ownership. This does
  //! not release the native image or consume its acquire semaphore. The caller must
  //! keep any wrapper native-held and must not have issued external work. A withdrawn
  //! acquisition is copy/ordinary-retirement only; it cannot be claimed again.
  [[nodiscard]] bool WithdrawUnissuedDirectWrite(
      const VulkanWaylandSwapchain& swapchain, const VulkanWaylandDirectWriteTarget& target,
      const VulkanCompletionAuthority& completion, VulkanCompletionWait ownershipReturn) noexcept;
  //! Validate the exact claimed destination, including the current acquisition and return wait.
  [[nodiscard]] bool MatchesDirectWriteTarget(
      const VulkanWaylandSwapchain& swapchain, const VulkanWaylandDirectWriteTarget& target,
      const VulkanCompletionAuthority& completion, VulkanCompletionWait ownershipReturn) const noexcept;
  //! Consume the producer's exclusive write opportunity before releasing the wrapper.
  [[nodiscard]] bool BeginDirectWriteProducer(
      const VulkanWaylandSwapchain& swapchain, const VulkanWaylandDirectWriteTarget& target,
      const VulkanCompletionAuthority& completion, VulkanCompletionWait ownershipReturn) noexcept;
  //! Bind the exact accepted joined producer receipt; no substitute marker may present it.
  [[nodiscard]] bool AcceptDirectWriteProducerCompletion(
      const VulkanWaylandSwapchain& swapchain, const VulkanWaylandDirectWriteTarget& target,
      const VulkanCompletionAuthority& completion, VulkanCompletionWait ownershipReturn,
      const VulkanGpuCompletionDependency& dependency) noexcept;
  //! An unsuccessful producer must never be presented or returned to the copy path.
  //! A recorded exact ownership-return marker can still authorize release-only settlement;
  //! without one, keep the native ownership contained.
  void ContainDirectWrite(const VulkanWaylandSwapchain& swapchain,
      const VulkanWaylandDirectWriteTarget& target,
      const VulkanCompletionAuthority& completion, VulkanCompletionWait ownershipReturn) noexcept;
  //! Retire a direct write without presenting, including failed-but-returned content.
  //! No additional GPU submission is made. The owner must first retire the exact
  //! native-held libplacebo wrapper (including host-side readiness). The swapchain owns
  //! the return timeline. Release uses only the marker already accepted by this owner;
  //! the producer's transferable presentation receipt is not required.
  [[nodiscard]] VulkanWaylandFrameStatus ReleaseCompletedDirectWrite(
      VulkanWaylandSwapchain& swapchain, const VulkanWaylandDirectWriteTarget& target,
      const VulkanCompletionAuthority& completion) noexcept;
  //! Submit an empty native command waiting on the existing producer completion marker
  //! (which covers the exact destination hold and may also cover a GUI read hold).
  //! The writer must have issued its hold in PRESENT_SRC_KHR. Signal render-finished
  //! without consuming a second ownership-return semaphore. Retain the wrapper until
  //! exact completion and wrapper readiness are observed; WSI retains the timeline.
  //! Failure after submission attempt stays contained, never falls back to copying.
  //! The command carries the presenting runtime's origin, so it is visible to the
  //! runtime's exact completion observation like any other runtime command.
  [[nodiscard]] VulkanWaylandFrameStatus SubmitDirectWriteHandoff(
      VulkanWaylandSwapchain& swapchain, const VulkanWaylandAcquiredImage& acquired,
      const VulkanGpuCompletionDependency& writerCompletion, VulkanCommandPool& commands,
      VulkanCompletionAuthority& completion, const VulkanCommandOrigin& origin,
      VulkanCommandRecording& recording, VulkanCompletionToken& token) noexcept;
  //! A native GUI command may have issued without a usable ownership marker.
  //! Preserve the exact acquisition for terminal teardown, never release or present it.
  void ContainUncertainNativeGuiSubmission(const VulkanWaylandAcquiredImage& acquired) noexcept;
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
  //! Detach the wrapper access pin only after the exact owner-recorded GPU marker.
  [[nodiscard]] bool ObserveDirectWrapperCompletion(
      VulkanWaylandSwapchain& swapchain, const VulkanWaylandAcquiredImage& acquired,
      const VulkanCompletionAuthority& completion) noexcept;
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
  //! A direct operation has lost its lawful non-terminal settlement proof. This is
  //! a request for the existing final-shutdown path, never a release authorization.
  [[nodiscard]] bool RequiresTerminalDirectWriteTeardown() const noexcept
  {
    return m_directTerminalTeardownRequired;
  }
  void ContainUncertainDirectHandoff(const VulkanWaylandAcquiredImage& acquired,
                                    const VulkanCompletionToken& token) noexcept;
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
  [[nodiscard]] bool MatchesDirectWriteIdentity(
      const VulkanWaylandSwapchain& swapchain, const VulkanWaylandDirectWriteTarget& target,
      const VulkanCompletionAuthority& completion, VulkanCompletionWait ownershipReturn) const noexcept;
  [[nodiscard]] VulkanWaylandFrameRecord* Find(uint32_t index) noexcept;
  [[nodiscard]] const VulkanWaylandFrameRecord* Find(uint32_t index) const noexcept;
  void TrackOwnerWsiObservation(uint32_t index) noexcept;
  std::vector<VulkanWaylandFrameRecord> m_records;
  // One entry per live image, populated only by accepted acquire/present operations.
  // Fixed storage avoids allocation at the native submission boundary. The record
  // remains the exact authority; this list only identifies work to observe.
  std::vector<uint32_t> m_ownerWsiObservations;
  std::size_t m_ownerWsiObservationCount{};
  bool m_directTerminalTeardownRequired{};
  std::optional<VulkanWaylandAcquiredImage> m_earlyDirectAcquire{};
  uint64_t m_generation{};
  VkSwapchainKHR m_swapchainIdentity{};
  uint64_t m_surfaceGeneration{};
  GraphicsExecutionContextIdentity m_executionContext;
};

enum class VulkanFusedOutputRecordStatus;
enum class VulkanFusedOutputEncoding : uint8_t;
struct VulkanFusedOutputPipelineResult;
struct VulkanFusedOutputRecordRequest;

//! Select the exact fused shader encoding for a native GUI-only attachment.
//! This is storage qualification only; no presentation authority is granted.
[[nodiscard]] std::optional<VulkanFusedOutputEncoding> ResolveVulkanNativeGuiOutputEncoding(
    const VulkanWaylandPresentationFormatContract& contract,
    VkFormat format,
    VkColorSpaceKHR colorSpace,
    const VulkanFusedOutputRecordRequest& request) noexcept;

//! Record a complete native GUI image into the exact ready acquisition.
//! The owner must hold the GUI read lease and descriptor, abort the command on
//! any failure, and submit only after host-observed readiness, with render-finished signal.
//! No submission, publication, or presentation permission is granted here.
[[nodiscard]] VulkanFusedOutputRecordStatus RecordVulkanNativeGuiOutput(
    VkCommandBuffer commandBuffer,
    VulkanWaylandFrameLifecycle& lifecycle,
    VulkanWaylandSwapchain& swapchain,
    const VulkanWaylandAcquiredImage& acquired,
    const VulkanFusedOutputPipelineResult& pipeline,
    VulkanFusedOutputRecordRequest request) noexcept;
} // namespace KODI::RENDERING::VULKAN
