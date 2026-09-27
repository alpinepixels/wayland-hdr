#pragma once

#include "VulkanRuntimePqOutputGraph.h"
#include "VulkanRuntimeWaylandTarget.h"
#include "VulkanPqWaylandPresentationExecutor.h"

namespace KODI::RENDERING::VULKAN
{
enum class VulkanRuntimePqPresentationGraphStatus
{
  SUCCESS,
  INVALID_INPUT,
  TARGET_NOT_READY,
  NO_COMPLETED_OUTPUT,
  PENDING,
  SUBMITTED,
  COMPLETE,
  WAITING_FOR_ACQUIRE,
  FAILED,
};

struct VulkanRuntimePqPresentationGraphInput
{
  VulkanRuntimeFoundation& foundation;
  VulkanRuntimeWaylandTarget& wayland;
  VulkanRuntimePqOutputGraph& output;
  VulkanWaylandPresentationNativeApi presentationApi{};
};

//! Candidate-owned, PQ-only presentation handoff. It may be constructed while
//! the candidate is presentation-free; frame submission is possible only after
//! the matching Wayland target has been committed and is ready.
class VulkanRuntimePqPresentationGraph final
{
public:
  VulkanRuntimePqPresentationGraph(const VulkanRuntimePqPresentationGraph&) = delete;
  VulkanRuntimePqPresentationGraph& operator=(const VulkanRuntimePqPresentationGraph&) = delete;

  [[nodiscard]] static std::pair<VulkanRuntimePqPresentationGraphStatus,
                                 std::unique_ptr<VulkanRuntimePqPresentationGraph>>
  Create(const VulkanRuntimePqPresentationGraphInput& input);

  [[nodiscard]] VulkanRuntimePqPresentationGraphStatus PresentCompletedOutput(
      uint32_t semaphoreIndex = 0,
      uint64_t timeoutNanoseconds = 0) noexcept;
  [[nodiscard]] VulkanRuntimePqPresentationGraphStatus Reconcile() noexcept;
  [[nodiscard]] bool HasOutstandingOwnership() const noexcept;
  [[nodiscard]] bool IsPending() const noexcept;
  //! Exact completed output retained for a first-present retry or awaiting its initial acquire.
  //! This is distinct from Publication().Current() after ownership has moved into the executor.
  [[nodiscard]] const VulkanCompletedPqOutput* ReadyOutput() const noexcept;
  [[nodiscard]] const VulkanCompletionToken* PendingCopyCompletionToken() const noexcept
  {
    return m_executor ? &m_executor->CompletionToken() : nullptr;
  }
  [[nodiscard]] bool CanPresent() const noexcept;
  [[nodiscard]] const GraphicsExecutionContextIdentity& ExecutionContext() const noexcept
  {
    return m_identity;
  }
  [[nodiscard]] bool UsesSdrRoute() const noexcept { return false; }

private:
  VulkanRuntimePqPresentationGraph(VulkanRuntimeFoundation& foundation,
                                   VulkanRuntimeWaylandTarget& wayland,
                                   VulkanRuntimePqOutputGraph& output,
                                   VulkanWaylandPresentationNativeApi api,
                                   GraphicsExecutionContextIdentity identity) noexcept;

  VulkanRuntimeFoundation* m_foundation{};
  VulkanRuntimeWaylandTarget* m_wayland{};
  VulkanRuntimePqOutputGraph* m_output{};
  VulkanWaylandPresentationNativeApi m_api;
  GraphicsExecutionContextIdentity m_identity;
  std::unique_ptr<VulkanPqWaylandPresentationExecutor> m_executor;
};
} // namespace KODI::RENDERING::VULKAN
