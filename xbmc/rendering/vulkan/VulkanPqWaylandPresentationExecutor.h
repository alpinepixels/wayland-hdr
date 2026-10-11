#pragma once

#include "VulkanCompletedPqOutput.h"
#include "VulkanWaylandPresentationExecutor.h"
#include "VulkanWaylandOutputRealization.h"

#include <optional>

namespace KODI::RENDERING::VULKAN
{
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
                                                        uint64_t timeout = 0) noexcept;
  [[nodiscard]] VulkanWaylandPresentationStatus Reconcile() noexcept;
  [[nodiscard]] bool HasCompletedSource() const noexcept { return m_output.has_value(); }
  [[nodiscard]] const VulkanCompletedPqOutput* CompletedSource() const noexcept
  {
    return m_output ? &*m_output : nullptr;
  }
  [[nodiscard]] const VulkanWaylandAcquiredImage& AcquiredImage() const noexcept
  {
    return m_acquired;
  }
  [[nodiscard]] const VulkanCompletionToken& CompletionToken() const noexcept { return m_token; }
  [[nodiscard]] const std::optional<KODI::VIDEO::VideoPresentationPermit>& Permit() const noexcept
  {
    return m_permit;
  }
  [[nodiscard]] const VulkanCommandRecording& Recording() const noexcept { return m_recording; }
  void SetCommandOrigin(VulkanCommandOrigin origin) noexcept { m_commandOrigin = origin; }
  [[nodiscard]] VulkanWaylandPresentationStatus State() const noexcept { return m_state; }
  [[nodiscard]] bool IsWaitingForPresentRelease() const noexcept
  {
    return m_waitingForPresentRelease;
  }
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
  VulkanCompletionToken m_token;
  VulkanCommandRecording m_recording;
  VulkanCommandOrigin m_commandOrigin;
  VulkanWaylandPresentationInvalidInput m_invalidInput{
      VulkanWaylandPresentationInvalidInput::NONE};
  VulkanWaylandPresentationStatus m_state{VulkanWaylandPresentationStatus::COMPLETE};
  bool m_waitingForPresentRelease{};
};

[[nodiscard]] bool IsVulkanPqPresentationCompatible(
    const VulkanCompletedPqOutput& output,
    const VulkanWaylandOutputRealization& realization,
    const VulkanWaylandSwapchain& swapchain) noexcept;
} // namespace KODI::RENDERING::VULKAN
