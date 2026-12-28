#pragma once

#include "rendering/GraphicsExecutionContext.h"
#include "rendering/vulkan/VulkanQueueAuthority.h"

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>
#include <optional>

#include <vulkan/vulkan.h>

namespace KODI::RENDERING::VULKAN
{

class VulkanCompositionTargetPool;

enum class VulkanCompletionCreateStatus
{
  SUCCESS,
  INVALID_EXECUTION_DOMAIN,
  GRAPHICS_QUEUE_NOT_REGISTERED,
  SEMAPHORE_CREATION_FAILED,
};

enum class VulkanCompletionIssueStatus
{
  SUCCESS,
  INVALID_AUTHORITY,
  VALUE_EXHAUSTED,
  QUEUE_NOT_REGISTERED,
  TIMELINE_WINDOW_EXCEEDED,
  TIMELINE_QUERY_FAILED,
  QUEUE_SUBMIT_FAILED,
  DEVICE_LOST,
};

enum class VulkanCompletionPollStatus
{
  PENDING,
  COMPLETE,
  INVALID_TOKEN,
  WRONG_EXECUTION_DOMAIN,
  QUERY_FAILED,
  WAIT_FAILED,
  DEVICE_LOST,
};

struct VulkanCompletionToken
{
  GraphicsExecutionContextIdentity executionContext;
  VulkanQueueCoordinate queue;
  VkSemaphore semaphore{};
  uint64_t timelineValue{};
  uint64_t presentationGeneration{};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return executionContext.IsValid() && semaphore != VK_NULL_HANDLE && timelineValue != 0;
  }
  bool operator==(const VulkanCompletionToken&) const = default;
};

//! A wait after the ordinary dispatch may observe a strictly earlier accepted
//! producer marker on the same ordered timeline as the already-qualified frame
//! dependency. The producer wake returns to ordinary dispatch; it is not proof
//! that the frame completed, and must not grant frame continuation authority.
[[nodiscard]] inline bool CanWaitForOwnerFrameDependency(
    const VulkanCompletionToken& frame,
    const VulkanCompletionToken& observed,
    bool producerSelected,
    bool afterDispatch) noexcept
{
  if (!frame.IsValid() || !observed.IsValid())
    return false;
  if (!producerSelected)
    return frame == observed;
  return afterDispatch && observed.presentationGeneration == 0 &&
         observed.executionContext == frame.executionContext && observed.queue == frame.queue &&
         observed.semaphore == frame.semaphore && observed.timelineValue < frame.timelineValue;
}

//! Owner-thread wake bookkeeping, not a completion or ownership authority.
//! An already-completed marker can wake its owner once. If reconciliation
//! cannot consume it, retain the historical bounded maintenance wait.
class VulkanExactCompletionWakeState
{
public:
  [[nodiscard]] bool ShouldWaitForExact(
      const std::optional<VulkanCompletionToken>& pending) noexcept
  {
    if (m_completedWake != pending)
      m_completedWake.reset();
    return pending.has_value() && !m_completedWake;
  }

  void MarkCompleted(const VulkanCompletionToken& token) noexcept { m_completedWake = token; }
  [[nodiscard]] bool WasCompleted(const VulkanCompletionToken& token) const noexcept
  {
    return m_completedWake == std::optional{token};
  }

private:
  std::optional<VulkanCompletionToken> m_completedWake;
};

struct VulkanCompletionProgressObservation
{
  uint64_t counterAtEntry{};
  uint64_t awaitedCounter{};
  bool counterObserved{};
  bool waitIssued{};
};

struct VulkanCompletionWait
{
  VkSemaphore semaphore{};
  uint64_t value{};
  bool operator==(const VulkanCompletionWait&) const = default;
};
using VulkanCompletionWaits = std::array<VulkanCompletionWait, 2>;

//! Immutable proof that a completion token was minted for an accepted submission.
//! Only the completion authority and the exact producer-owner pool can create one.
class VulkanGpuCompletionDependency final
{
public:
  VulkanGpuCompletionDependency() = default;
  [[nodiscard]] bool IsValid() const noexcept { return m_token.IsValid(); }
  [[nodiscard]] const VulkanCompletionToken& Token() const noexcept { return m_token; }
  [[nodiscard]] bool WaitsFor(VulkanCompletionWait wait) const noexcept
  {
    return IsValid() && wait.semaphore != VK_NULL_HANDLE && wait.value != 0 &&
           (m_waits[0] == wait || m_waits[1] == wait);
  }
  bool operator==(const VulkanGpuCompletionDependency&) const = default;

private:
  friend class VulkanCompletionAuthority;
  explicit VulkanGpuCompletionDependency(VulkanCompletionToken token) noexcept
    : m_token(token)
  {
  }
  VulkanCompletionToken m_token;
  VulkanCompletionWaits m_waits{};
};

struct VulkanCompletionApi
{
  PFN_vkCreateSemaphore createSemaphore{vkCreateSemaphore};
  PFN_vkDestroySemaphore destroySemaphore{vkDestroySemaphore};
  PFN_vkQueueSubmit queueSubmit{vkQueueSubmit};
  PFN_vkGetSemaphoreCounterValue getSemaphoreCounterValue{vkGetSemaphoreCounterValue};
  PFN_vkWaitSemaphores waitSemaphores{vkWaitSemaphores};
};

//! Notification transport only. The owner supplies a token from an accepted
//! transaction; the observer never grants execution or retirement authority.
//! One instance per foundation timeline. Stop must succeed before destruction.
class VulkanCompletionObserver final
{
public:
  using Notify = std::function<void(const VulkanCompletionToken&)>;
  struct Api
  {
    PFN_vkCreateSemaphore create{vkCreateSemaphore};
    PFN_vkDestroySemaphore destroy{vkDestroySemaphore};
    PFN_vkWaitSemaphores wait{vkWaitSemaphores};
    PFN_vkGetSemaphoreCounterValue counter{vkGetSemaphoreCounterValue};
    PFN_vkSignalSemaphore signal{vkSignalSemaphore};
  };

  VulkanCompletionObserver(VkDevice device, Api api) : m_device(device), m_api(api) {}
  ~VulkanCompletionObserver();
  VulkanCompletionObserver(const VulkanCompletionObserver&) = delete;
  VulkanCompletionObserver& operator=(const VulkanCompletionObserver&) = delete;
  [[nodiscard]] bool Start() noexcept;
  [[nodiscard]] bool Register(const VulkanCompletionToken& token, Notify notify) noexcept;
  [[nodiscard]] bool Cancel() noexcept;
  [[nodiscard]] std::optional<VulkanCompletionPollStatus> Result(
      const VulkanCompletionToken& token) const noexcept;
  //! The registered token while running and not yet reported: its notify will follow.
  [[nodiscard]] std::optional<VulkanCompletionToken> AwaitedToken() const noexcept;
  //! False means native wait references may remain. Retain this object and device.
  [[nodiscard]] bool Stop(bool executionDrained = false) noexcept;

private:
  [[nodiscard]] bool InterruptLocked() noexcept;
  void Run() noexcept;
  VkDevice m_device{};
  Api m_api;
  VkSemaphore m_control{};
  mutable std::mutex m_mutex;
  std::condition_variable m_changed;
  std::thread m_thread;
  std::optional<VulkanCompletionToken> m_requested;
  std::optional<VulkanCompletionPollStatus> m_result;
  Notify m_notify;
  uint64_t m_controlValue{};
  uint64_t m_revision{};
  bool m_waiting{};
  bool m_stopping{};
  bool m_failed{};
};

class VulkanCompletionAuthority
{
public:
  VulkanCompletionAuthority() = default;
  VulkanCompletionAuthority(VkDevice device,
                            VulkanQueueAuthority& queueAuthority,
                            GraphicsExecutionContextIdentity identity,
                            VulkanQueueCoordinate queue,
                            uint64_t maxTimelineSemaphoreValueDifference = UINT64_MAX,
                            VulkanCompletionApi api = {});
  ~VulkanCompletionAuthority();

  VulkanCompletionAuthority(const VulkanCompletionAuthority&) = delete;
  VulkanCompletionAuthority& operator=(const VulkanCompletionAuthority&) = delete;
  VulkanCompletionAuthority(VulkanCompletionAuthority&& other) noexcept;
  VulkanCompletionAuthority& operator=(VulkanCompletionAuthority&& other) noexcept;

  [[nodiscard]] VulkanCompletionCreateStatus Initialize() noexcept;
  [[nodiscard]] VulkanCompletionIssueStatus IssueMarker(
      VulkanCompletionToken& token,
      uint64_t* queueSubmissionSequence = nullptr,
      VulkanGpuCompletionDependency* acceptedSubmission = nullptr) noexcept;
  //! Issue a marker and mint its immutable accepted-submission dependency only on success.
  //! The dependency is not evidence that the marker has completed.
  //! Single accepted marker with up to two exact interop ownership-return waits.
  [[nodiscard]] VulkanCompletionIssueStatus IssueMarkerAfterWaits(
      VulkanGpuCompletionDependency& dependency, const VulkanCompletionWaits& waits) noexcept;
  [[nodiscard]] VulkanCompletionIssueStatus IssueMarkerWithDependency(
      VulkanGpuCompletionDependency& dependency) noexcept;
  [[nodiscard]] VulkanCompletionPollStatus Poll(const VulkanCompletionToken& token) const noexcept;
  // Diagnostic-capable form of Poll. observedCounter is written only after a
  // successful query; completion semantics are identical to Poll(token).
  [[nodiscard]] VulkanCompletionPollStatus Poll(const VulkanCompletionToken& token,
                                                uint64_t& observedCounter) const noexcept;
  [[nodiscard]] VulkanCompletionPollStatus Wait(const VulkanCompletionToken& token,
                                                uint64_t timeoutNanoseconds) const noexcept;
  //! Wait for an already-issued exact operation. If its marker is complete
  //! at entry, return immediately; do not wait for a hypothetical later marker.
  [[nodiscard]] VulkanCompletionPollStatus WaitForExactProgress(
      const VulkanCompletionToken& token,
      uint64_t timeoutNanoseconds,
      VulkanCompletionProgressObservation* observation = nullptr) const noexcept;
  // Blocks until the timeline advances past the value it holds on entry, or the timeout expires.
  // This is a progress wait for an owner that has nothing to do until some accepted GPU work
  // finishes; it proves nothing about any token, so callers must still Poll their own tokens.
  // COMPLETE means progress was observed, PENDING means the timeout expired. It reads only the
  // semaphore, never the allocation counter, so it is safe beside markers issued on other threads.
  [[nodiscard]] VulkanCompletionPollStatus WaitForProgress(
      uint64_t timeoutNanoseconds,
      VulkanCompletionProgressObservation* observation = nullptr) const noexcept;

  [[nodiscard]] const GraphicsExecutionContextIdentity& ExecutionContext() const noexcept
  {
    return m_identity;
  }
  [[nodiscard]] VulkanQueueCoordinate QueueCoordinate() const noexcept { return m_queue; }
  [[nodiscard]] VulkanQueueAuthority* QueueAuthority() const noexcept
  {
    return m_queueAuthority;
  }
  [[nodiscard]] VkSemaphore Semaphore() const noexcept { return m_semaphore; }
  [[nodiscard]] VkDevice Device() const noexcept { return m_device; }
  [[nodiscard]] uint64_t LastAllocatedValue() const noexcept
  {
    return m_lastValue.load(std::memory_order_relaxed);
  }
  [[nodiscard]] uint64_t MaxTimelineSemaphoreValueDifference() const noexcept
  {
    return m_maxTimelineSemaphoreValueDifference;
  }

  void Shutdown() noexcept;

private:
  friend class VulkanCommandPool;
  friend class VulkanOutputTargetPool;
  [[nodiscard]] VulkanCompletionIssueStatus IssueMarkerAfterWait(
      VulkanGpuCompletionDependency& dependency, VkSemaphore semaphore, uint64_t value) noexcept;
  [[nodiscard]] VulkanCompletionIssueStatus IssueMarkerImpl(
      VulkanCompletionToken& token, uint64_t* queueSubmissionSequence,
      const VulkanCompletionWaits& waits,
      VulkanGpuCompletionDependency* acceptedSubmission = nullptr) noexcept;
  // Caller must hold this authority's exact queue lock continuously from
  // reservation through submission. Failed reservations/submissions consume values.
  [[nodiscard]] VulkanCompletionIssueStatus ReserveMarker(VulkanCompletionToken& token) noexcept;
  [[nodiscard]] std::optional<VulkanGpuCompletionDependency> AcceptedSubmissionDependency(
      const VulkanCompletionToken& token) const noexcept;
  [[nodiscard]] bool ValidateToken(const VulkanCompletionToken& token,
                                   VulkanCompletionPollStatus& failure) const noexcept;

  VkDevice m_device{};
  VulkanQueueAuthority* m_queueAuthority{};
  GraphicsExecutionContextIdentity m_identity;
  VulkanQueueCoordinate m_queue;
  VulkanCompletionApi m_api;
  VkSemaphore m_semaphore{};
  std::atomic<uint64_t> m_lastValue{};
  uint64_t m_maxTimelineSemaphoreValueDifference{UINT64_MAX};
};

} // namespace KODI::RENDERING::VULKAN
