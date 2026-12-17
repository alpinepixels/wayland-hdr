#pragma once

#include "VulkanCompletionAuthority.h"
#include "VulkanDevice.h"
#include "VulkanQueueAuthority.h"
#include "utils/FlightRecorder.h"

#include <cstddef>
#include <cstdint>
#include <vector>

#include <vulkan/vulkan.h>

namespace KODI::RENDERING::VULKAN
{

enum class VulkanCommandSlotState
{
  FREE,
  RECORDING,
  EXECUTABLE,
  SUBMITTED_PENDING,
  SUBMITTED_EVIDENCE_UNAVAILABLE,
};

enum class VulkanCommandPoolCreateStatus
{
  SUCCESS,
  INVALID_EXECUTION_DOMAIN,
  GRAPHICS_QUEUE_NOT_REGISTERED,
  INVALID_CAPACITY,
  CREATE_POOL_FAILED,
  ALLOCATE_BUFFERS_FAILED,
};

enum class VulkanCommandBeginStatus
{
  SUCCESS,
  INVALID_EXECUTION_DOMAIN,
  NOT_INITIALIZED,
  CAPACITY_EXHAUSTED,
  RESET_FAILED,
  RECORDING_ID_EXHAUSTED,
  BEGIN_FAILED,
};

enum class VulkanCommandEndStatus
{
  SUCCESS,
  INVALID_RECORDING,
  END_FAILED,
};

enum class VulkanCommandAbortStatus
{
  SUCCESS,
  INVALID_EXECUTION_DOMAIN,
  INVALID_RECORDING,
  RESET_FAILED,
};

enum class VulkanCommandSubmitStatus
{
  SUCCESS,
  INVALID_EXECUTION_DOMAIN,
  INVALID_COMMAND,
  QUEUE_NOT_REGISTERED,
  QUEUE_SUBMIT_FAILED,
  DEVICE_LOST,
  COMPLETION_MARKER_FAILED,
};

enum class VulkanCommandPollStatus
{
  PENDING,
  COMPLETE,
  INVALID_COMMAND,
  COMPLETION_EVIDENCE_UNAVAILABLE,
  DEVICE_LOST,
  WRONG_EXECUTION_DOMAIN,
  QUERY_FAILED,
  WAIT_FAILED,
};

struct VulkanCommandNativeApi
{
  PFN_vkCreateCommandPool createCommandPool{vkCreateCommandPool};
  PFN_vkDestroyCommandPool destroyCommandPool{vkDestroyCommandPool};
  PFN_vkAllocateCommandBuffers allocateCommandBuffers{vkAllocateCommandBuffers};
  PFN_vkResetCommandBuffer resetCommandBuffer{vkResetCommandBuffer};
  PFN_vkBeginCommandBuffer beginCommandBuffer{vkBeginCommandBuffer};
  PFN_vkEndCommandBuffer endCommandBuffer{vkEndCommandBuffer};
  PFN_vkQueueSubmit queueSubmit{vkQueueSubmit};
  PFN_vkCreateQueryPool createQueryPool{vkCreateQueryPool};
  PFN_vkDestroyQueryPool destroyQueryPool{vkDestroyQueryPool};
  PFN_vkCmdResetQueryPool cmdResetQueryPool{vkCmdResetQueryPool};
  PFN_vkCmdWriteTimestamp cmdWriteTimestamp{vkCmdWriteTimestamp};
  PFN_vkGetQueryPoolResults getQueryPoolResults{vkGetQueryPoolResults};
};

struct VulkanCommandRecordingIdentity
{
  uint64_t value{};

  [[nodiscard]] bool IsValid() const noexcept { return value != 0; }
  bool operator==(const VulkanCommandRecordingIdentity&) const = default;
};

//! Immutable runtime provenance captured when a command buffer begins recording.
//! An invalid origin is deliberately UNKNOWN and remains a shared-domain blocker.
struct VulkanCommandOrigin
{
  uint64_t ownerIdentity{};
  uint64_t runtimeGeneration{};
  GraphicsExecutionContextIdentity executionContext;
  //! True only when the producer's exact resource leases/graph ownership cover every
  //! resource touched by this recording. Origin alone is not a dependency proof.
  bool runtimeLocalDependenciesQualified{};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return ownerIdentity != 0 && runtimeGeneration != 0 && executionContext.IsValid();
  }
  bool operator==(const VulkanCommandOrigin&) const = default;
};

struct VulkanCommandRecording
{
  std::size_t slot{static_cast<std::size_t>(-1)};
  VkCommandBuffer commandBuffer{};
  GraphicsExecutionContextIdentity executionContext;
  VulkanCommandRecordingIdentity instance;
  VulkanCommandOrigin origin;
  KODI::UTILS::FlightVulkanCommandStage stage{
      KODI::UTILS::FlightVulkanCommandStage::UNCLASSIFIED};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return slot != static_cast<std::size_t>(-1) && commandBuffer != VK_NULL_HANDLE &&
           executionContext.IsValid() && instance.IsValid();
  }
};

enum class VulkanCommandShutdownAction
{
  CANCEL_RECORDING,
  DISCARD_EXECUTABLE,
  DISCARD_UNSUBMITTED_FAILURE,
  WAIT_EXACT_SUBMISSION,
  TERMINAL_FAILURE,
};

enum class VulkanCommandShutdownFailurePhase
{
  NONE,
  MARKER_RESERVATION,
  COMMAND_SUBMISSION,
  POST_SUBMISSION_MARKER,
  COMPLETION_POLL,
  COMPLETION_WAIT,
};

enum class VulkanCommandSubmissionDisposition
{
  NONE,
  NOT_SUBMITTED,
  SUBMITTED,
  UNKNOWN,
};

struct VulkanCommandShutdownFailureProvenance
{
  VulkanCommandShutdownFailurePhase phase{VulkanCommandShutdownFailurePhase::NONE};
  VulkanCommandSubmissionDisposition submission{VulkanCommandSubmissionDisposition::NONE};
  VkResult queueSubmitResult{VK_SUCCESS};
  VulkanCompletionIssueStatus markerStatus{VulkanCompletionIssueStatus::SUCCESS};
  VulkanCompletionPollStatus completionStatus{VulkanCompletionPollStatus::COMPLETE};

  bool operator==(const VulkanCommandShutdownFailureProvenance&) const = default;
};

struct VulkanCommandShutdownObligation
{
  std::size_t slot{static_cast<std::size_t>(-1)};
  VulkanCommandRecordingIdentity instance;
  VulkanCommandOrigin origin;
  VulkanCommandSlotState state{VulkanCommandSlotState::FREE};
  VulkanCommandShutdownAction action{VulkanCommandShutdownAction::TERMINAL_FAILURE};
  VulkanCompletionToken completion;
  VulkanCommandShutdownFailureProvenance failure;
};

enum class VulkanCommandShutdownObservationStatus
{
  QUIESCENT,
  PROGRESSABLE,
  TERMINAL_FAILURE,
};

struct VulkanCommandShutdownObservation
{
  VulkanCommandShutdownObservationStatus status{VulkanCommandShutdownObservationStatus::QUIESCENT};
  bool commandPoolAvailable{true};
  std::vector<VulkanCommandShutdownObligation> obligations;
};

struct VulkanRuntimeCommandObservation
{
  std::size_t runtimeOutstanding{};
  std::size_t sameOwnerOtherGenerationOutstanding{};
  std::size_t unknownOutstanding{};
  std::size_t otherRuntimeOutstanding{};

  //! Safe only when this runtime has no command and no unowned command can still
  //! reference its resources. Other exact runtime origins are reported separately.
  [[nodiscard]] bool IsLocallyComplete() const noexcept
  {
    return runtimeOutstanding == 0 && sameOwnerOtherGenerationOutstanding == 0 &&
           unknownOutstanding == 0;
  }
};

enum class VulkanCommandShutdownResolveStatus
{
  RESOLVED,
  PENDING,
  STALE_OBLIGATION,
  INVALID_OBLIGATION,
  RESET_FAILED,
  WAIT_FAILED,
  QUERY_FAILED,
  DEVICE_LOST,
  WRONG_EXECUTION_DOMAIN,
  COMPLETION_EVIDENCE_UNAVAILABLE,
  TERMINAL_FAILURE,
};

struct VulkanBinarySemaphoreWait
{
  VkSemaphore semaphore{};
  VkPipelineStageFlags stageMask{VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT};

  [[nodiscard]] bool IsValid() const noexcept { return semaphore != VK_NULL_HANDLE && stageMask != 0; }
};

struct VulkanBinarySemaphoreSignal
{
  VkSemaphore semaphore{};

  [[nodiscard]] bool IsValid() const noexcept { return semaphore != VK_NULL_HANDLE; }
};

struct VulkanTimelineSemaphoreWait
{
  const VulkanGpuCompletionDependency* dependency{};
  VkPipelineStageFlags stageMask{VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return dependency != nullptr && dependency->IsValid() && stageMask != 0;
  }
};

struct VulkanCommandSubmitSynchronization
{
  const VulkanBinarySemaphoreWait* waits{};
  uint32_t waitCount{};
  const VulkanBinarySemaphoreSignal* signals{};
  uint32_t signalCount{};
  const VulkanTimelineSemaphoreWait* timelineWaits{};
  uint32_t timelineWaitCount{};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return (waitCount == 0 || waits != nullptr) && (signalCount == 0 || signals != nullptr) &&
           (timelineWaitCount == 0 || timelineWaits != nullptr);
  }
};

//! Proof returned only after an accepted command submission carrying the exact producer
//! timeline wait at TRANSFER. This is submission evidence, never completion evidence.
class VulkanAcceptedTransferContinuation final
{
public:
  VulkanAcceptedTransferContinuation() = default;
  [[nodiscard]] bool IsValid() const noexcept
  {
    return m_producer.IsValid() && m_consumer.IsValid() && m_recording.IsValid();
  }
  [[nodiscard]] const VulkanGpuCompletionDependency& Producer() const noexcept
  {
    return m_producer;
  }
  [[nodiscard]] const VulkanGpuCompletionDependency& Consumer() const noexcept
  {
    return m_consumer;
  }
  [[nodiscard]] const VulkanCommandRecording& Recording() const noexcept { return m_recording; }

private:
  friend class VulkanCommandPool;
  VulkanAcceptedTransferContinuation(VulkanGpuCompletionDependency producer,
                                     VulkanGpuCompletionDependency consumer,
                                     VulkanCommandRecording recording) noexcept
    : m_producer(producer), m_consumer(consumer), m_recording(recording)
  {
  }
  VulkanGpuCompletionDependency m_producer;
  VulkanGpuCompletionDependency m_consumer;
  VulkanCommandRecording m_recording;
};

class VulkanCommandPool
{
public:
  VulkanCommandPool() = default;
  VulkanCommandPool(VkDevice device,
                    VulkanQueueAuthority& queueAuthority,
                    GraphicsExecutionContextIdentity identity,
                    VulkanQueueCoordinate queue,
                    std::size_t capacity,
                    VulkanCommandNativeApi api = {});
  ~VulkanCommandPool();

  VulkanCommandPool(const VulkanCommandPool&) = delete;
  VulkanCommandPool& operator=(const VulkanCommandPool&) = delete;
  VulkanCommandPool(VulkanCommandPool&& other) noexcept;
  VulkanCommandPool& operator=(VulkanCommandPool&& other) noexcept;

  [[nodiscard]] VulkanCommandPoolCreateStatus Initialize() noexcept;
  //! Diagnostic only; may be enabled on the owner while the initialized pool is quiescent.
  //! Unsupported/failed queries never change command admission or completion authority.
  [[nodiscard]] bool EnableGpuTimestampsForDiagnostics() noexcept;
  [[nodiscard]] VulkanCommandBeginStatus Begin(
      VulkanCommandRecording& recording,
      const GraphicsExecutionContextIdentity& identity) noexcept;
  [[nodiscard]] VulkanCommandBeginStatus Begin(
      VulkanCommandRecording& recording,
      const GraphicsExecutionContextIdentity& identity,
      const VulkanCommandOrigin& origin) noexcept;
  [[nodiscard]] VulkanCommandBeginStatus Begin(
      VulkanCommandRecording& recording,
      const GraphicsExecutionContextIdentity& identity,
      const VulkanCommandOrigin& origin,
      KODI::UTILS::FlightVulkanCommandStage stage) noexcept;
  [[nodiscard]] VulkanCommandEndStatus End(
      const VulkanCommandRecording& recording,
      const GraphicsExecutionContextIdentity& identity) noexcept;
  [[nodiscard]] VulkanCommandAbortStatus Abort(
      const VulkanCommandRecording& recording,
      const GraphicsExecutionContextIdentity& identity) noexcept;
  //! Reclaim an exact recording only while its state proves it was never submitted.
  [[nodiscard]] bool DiscardUnsubmitted(
      const VulkanCommandRecording& recording,
      const GraphicsExecutionContextIdentity& identity) noexcept;
  [[nodiscard]] VulkanCommandSubmitStatus Submit(
      const VulkanCommandRecording& recording,
      const GraphicsExecutionContextIdentity& identity,
      VulkanCompletionAuthority& completion) noexcept;
  [[nodiscard]] VulkanCommandSubmitStatus Submit(
      const VulkanCommandRecording& recording,
      const GraphicsExecutionContextIdentity& identity,
      VulkanCompletionAuthority& completion,
      VulkanCompletionToken& token) noexcept;
  [[nodiscard]] VulkanCommandSubmitStatus Submit(
      const VulkanCommandRecording& recording,
      const GraphicsExecutionContextIdentity& identity,
      VulkanCompletionAuthority& completion,
      VulkanCompletionToken& token,
      VulkanGpuCompletionDependency& acceptedSubmission) noexcept;
  [[nodiscard]] VulkanCommandSubmitStatus Submit(
      const VulkanCommandRecording& recording,
      const GraphicsExecutionContextIdentity& identity,
      VulkanCompletionAuthority& completion,
      const VulkanCommandSubmitSynchronization& synchronization,
      VulkanCompletionToken& token) noexcept;
  [[nodiscard]] VulkanCommandSubmitStatus Submit(
      const VulkanCommandRecording& recording,
      const GraphicsExecutionContextIdentity& identity,
      VulkanCompletionAuthority& completion,
      const VulkanCommandSubmitSynchronization& synchronization,
      VulkanCompletionToken& token,
      VulkanGpuCompletionDependency& acceptedSubmission) noexcept;
  //! Submit an exact transfer continuation with any qualified binary WSI synchronization.
  //! No host completion observation is required and no additional timeline waits are admitted.
  [[nodiscard]] VulkanCommandSubmitStatus SubmitTransferContinuation(
      const VulkanCommandRecording& recording,
      const GraphicsExecutionContextIdentity& identity,
      VulkanCompletionAuthority& completion,
      const VulkanGpuCompletionDependency& producer,
      const VulkanCommandSubmitSynchronization& binarySynchronization,
      VulkanAcceptedTransferContinuation& accepted) noexcept;
  [[nodiscard]] VulkanCommandPollStatus Poll(
      const VulkanCommandRecording& recording,
      const GraphicsExecutionContextIdentity& identity) noexcept;
  [[nodiscard]] VulkanCommandPollStatus Wait(
      const VulkanCommandRecording& recording,
      const GraphicsExecutionContextIdentity& identity,
      uint64_t timeoutNanoseconds) noexcept;
  [[nodiscard]] VulkanCommandShutdownObservation ObserveShutdown() const;
  [[nodiscard]] VulkanRuntimeCommandObservation ObserveRuntime(
      const VulkanCommandOrigin& origin) const noexcept;
  //! Earliest accepted command dependency for this exact runtime on the shared timeline.
  //! Observation only: no GPU query, submission, command reclamation or ownership transfer.
  [[nodiscard]] std::optional<VulkanGpuCompletionDependency> ObservePendingRuntimeCompletion(
      const VulkanCommandOrigin& origin) const noexcept;
  //! Wake selection only: after the exact earliest command has already notified the
  //! owner, find the earliest accepted command whose shared timeline value is still
  //! unsignalled. Revalidate the head and query the timeline once; do not reclaim
  //! commands, change consumer ordering or grant a presentation continuation.
  [[nodiscard]] std::optional<VulkanGpuCompletionDependency> ObserveNextRuntimeWakeAfter(
      const VulkanCommandOrigin& origin, const VulkanCompletionToken& observedHead) const noexcept;
  //! Observation only. The caller must own the accepted dependent output read. Return its
  //! marker only when no other accepted command would lose independent observation.
  [[nodiscard]] std::optional<VulkanGpuCompletionDependency> ObservePendingCompositionContinuation(
      const VulkanCommandOrigin& origin,
      const VulkanCompletionToken& producer,
      const VulkanCompletionToken& consumer,
      KODI::UTILS::FlightVulkanCommandStage outputStage) const noexcept;
  [[nodiscard]] VulkanCommandShutdownResolveStatus ResolveShutdownObligation(
      const VulkanCommandShutdownObligation& obligation,
      uint64_t timeoutNanoseconds) noexcept;

  [[nodiscard]] VkCommandPool NativePool() const noexcept { return m_pool; }
  [[nodiscard]] VulkanQueueCoordinate QueueCoordinate() const noexcept { return m_queue; }
  [[nodiscard]] VulkanQueueAuthority* QueueAuthority() const noexcept { return m_queueAuthority; }
  [[nodiscard]] std::size_t Capacity() const noexcept { return m_slots.size(); }
  [[nodiscard]] std::size_t FreeSlots() const noexcept;
  [[nodiscard]] bool IsQuiescent() const noexcept;
  [[nodiscard]] bool CanDestroy() const noexcept { return IsQuiescent(); }
  [[nodiscard]] bool LastSubmitAttempted() const noexcept { return m_lastSubmitAttempted; }
  [[nodiscard]] VkResult LastSubmitResult() const noexcept { return m_lastSubmitResult; }
  [[nodiscard]] VulkanCommandSlotState State(std::size_t slot) const noexcept;

private:
  friend class VulkanRuntimeFoundation;

  struct Slot
  {
    VkCommandBuffer commandBuffer{};
    VulkanCommandSlotState state{VulkanCommandSlotState::FREE};
    VulkanCommandRecordingIdentity instance;
    VulkanCommandOrigin origin;
    KODI::UTILS::FlightVulkanCommandStage stage{
        KODI::UTILS::FlightVulkanCommandStage::UNCLASSIFIED};
    VulkanCompletionToken completion;
    VulkanCommandShutdownFailureProvenance failure;
    bool firstCompletionPollRecorded{};
    bool firstPendingCompletionRecorded{};
    uint64_t completionPollAttempts{};
    uint64_t completionPollPendingResults{};
    uint64_t firstCompletionPollNs{};
    uint64_t firstPendingCompletionPollNs{};
    uint64_t lastPendingCompletionPollNs{};
    uint64_t lastCompletionPollStartNs{};
    uint64_t maximumCompletionPollIntervalNs{};
  };

  void Reset() noexcept;
  [[nodiscard]] Slot* Find(const VulkanCommandRecording& recording) noexcept;
  [[nodiscard]] const Slot* Find(const VulkanCommandRecording& recording) const noexcept;
  [[nodiscard]] VulkanCommandPollStatus ApplyCompletion(
      Slot& slot,
      VulkanCompletionPollStatus status,
      VulkanCommandShutdownFailurePhase phase) noexcept;
  [[nodiscard]] VulkanCommandShutdownAction ShutdownAction(const Slot& slot) const noexcept;
  [[nodiscard]] bool CanConsumeTerminalAuthority(
      const VulkanTerminalDeviceTeardownAuthority& authority) const noexcept;
  void DestroyAfterTerminalAuthority() noexcept;
  [[nodiscard]] bool MatchesObligation(const Slot& slot,
                                       const VulkanCommandShutdownObligation& obligation) const noexcept;
  void ReleaseSlot(Slot& slot) noexcept;

  VkDevice m_device{};
  VulkanQueueAuthority* m_queueAuthority{};
  VulkanCompletionAuthority* m_completionAuthority{};
  GraphicsExecutionContextIdentity m_identity;
  VulkanQueueCoordinate m_queue;
  VulkanCommandNativeApi m_api;
  VkCommandPool m_pool{};
  VkQueryPool m_timestampQueryPool{};
  uint32_t m_timestampValidBits{};
  float m_timestampPeriod{};
  bool m_gpuTimestampCapture{};
  std::vector<Slot> m_slots;
  // Capacity is reserved with the pool. Only successfully accepted submissions
  // enter this list; slot reclamation removes the exact entry before reuse.
  std::vector<std::size_t> m_pendingCompletionSlots;
  bool m_abandonedForDeviceTeardown{};
  bool m_lastSubmitAttempted{};
  VkResult m_lastSubmitResult{VK_SUCCESS};
};

} // namespace KODI::RENDERING::VULKAN
