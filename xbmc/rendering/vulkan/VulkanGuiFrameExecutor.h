#pragma once

#include "VulkanGuiDrawRecorder.h"
#include "VulkanGuiGeometryArena.h"
#include "VulkanDeferredRetirement.h"

#include <memory>
#include <vector>

namespace KODI::RENDERING::VULKAN
{
enum class VulkanGuiFrameExecutorState
{
  TARGET_UNAVAILABLE,
  READY,
  RECORDING,
  FRAME_PENDING,
  COMPLETED,
  CONTAINED,
};

enum class VulkanGuiFrameStatus
{
  SUCCESS,
  INVALID_EXECUTOR,
  TARGET_NOT_READY,
  INVALID_EXECUTION_DOMAIN,
  INVALID_STATE,
  UNSUPPORTED_BLEND_POLICY,
  COMMAND_BEGIN_FAILED,
  COMMAND_END_FAILED,
  SUBMISSION_FAILED,
  DRAW_FAILED,
  GEOMETRY_CAPACITY_EXHAUSTED,
  LAYOUT_TRANSITION_FAILED,
  NO_WORK,
};

struct VulkanGuiFrameTransaction
{
  VulkanCommandRecording recording;
  GraphicsExecutionContextIdentity executionContext;
  uint64_t targetGeneration{};
  VkImageLayout initialLayout{VK_IMAGE_LAYOUT_UNDEFINED};
  uint64_t sequence{};
  VulkanCompletionToken completionToken;
  [[nodiscard]] bool IsValid() const noexcept
  {
    return recording.IsValid() && executionContext.IsValid() && targetGeneration != 0 && sequence != 0;
  }
};

class VulkanGuiFrameExecutor final
{
public:
  VulkanGuiFrameExecutor(std::unique_ptr<VulkanOffscreenTarget> target,
                         std::unique_ptr<VulkanGuiPipelineSet> pipelines,
                         VkPhysicalDevice physicalDevice, VkDevice device,
                         VulkanCommandPool& commandPool, VulkanCompletionAuthority& completion,
                         GraphicsExecutionContextIdentity identity,
                         VulkanGuiGeometryNativeApi geometryApi = {},
                         VulkanGuiOffscreenDrawNativeApi api = {},
                         VulkanDeferredRetirement* retirement = nullptr);
  ~VulkanGuiFrameExecutor();

  VulkanGuiFrameExecutor(const VulkanGuiFrameExecutor&) = delete;
  VulkanGuiFrameExecutor& operator=(const VulkanGuiFrameExecutor&) = delete;

  [[nodiscard]] VulkanGuiFrameExecutorState State() const noexcept { return m_state; }
  [[nodiscard]] VulkanGuiFrameStatus BeginFrame() noexcept;
  void SetCommandOrigin(VulkanCommandOrigin origin) noexcept
  {
    m_commandOrigin = origin;
    if (m_target)
      m_target->SetCommandOrigin(origin);
  }
  //! Begins the one zero-draw frame that establishes defined initial target contents.
  //! Ordinary empty-frame suppression remains unchanged for all other frames.
  [[nodiscard]] VulkanGuiFrameStatus BeginInitialMaterializationFrame() noexcept;
  [[nodiscard]] bool LoadedExistingContent() const noexcept { return m_loadExisting; }
  [[nodiscard]] uint64_t FrameGeneration() const noexcept { return m_frameGeneration; }
  [[nodiscard]] VkExtent2D TargetExtent() const noexcept
  {
    return m_target && m_target->Image() ? m_target->Image()->Extent() : VkExtent2D{};
  }
  [[nodiscard]] VulkanGuiFrameStatus RecordDraw(const VulkanGuiDrawRequest&, VulkanGuiTextureBindingLease) noexcept;
  [[nodiscard]] VulkanGuiFrameStatus EndFrame(VulkanGuiFrameTransaction&) noexcept;
  [[nodiscard]] bool CancelFrame() noexcept;
  [[nodiscard]] std::unique_ptr<VulkanOffscreenTarget> TakeReadyTarget() noexcept;
  [[nodiscard]] bool HasRecordedDraws() const noexcept { return m_geometryDrawCount != 0; }
  void SetAbortEmptyFrame(bool enabled) noexcept { m_abortEmptyFrame = enabled; }
  [[nodiscard]] VulkanGuiOffscreenPollStatus Poll(const VulkanGuiFrameTransaction&) noexcept;
  [[nodiscard]] std::optional<VulkanCompletedDrawTarget> TakeCompletedTarget() noexcept;
  [[nodiscard]] bool InstallTarget(std::unique_ptr<VulkanOffscreenTarget>&,
                                   bool contentValid = false,
                                   uint64_t frameGeneration = 0) noexcept;

private:
  [[nodiscard]] VulkanGuiFrameStatus BeginFrame(bool allowEmpty) noexcept;
  void Contain() noexcept;
  [[nodiscard]] VulkanGuiGeometryArenaStatus ReserveGeometry(
      const VulkanGuiGeometryRequest& request,
      VulkanGuiGeometryAllocation& allocation) noexcept;
  std::unique_ptr<VulkanOffscreenTarget> m_target;
  std::unique_ptr<VulkanGuiPipelineSet> m_pipelines;
  VkPhysicalDevice m_physicalDevice{};
  VkDevice m_device{};
  VulkanCommandPool* m_commandPool{};
  VulkanCompletionAuthority* m_completion{};
  GraphicsExecutionContextIdentity m_identity;
  VulkanGuiGeometryNativeApi m_geometryApi;
  VulkanGuiOffscreenDrawNativeApi m_api;
  VulkanDeferredRetirement* m_retirement{};
  bool m_contentValid{};
  bool m_loadExisting{};
  uint64_t m_frameGeneration{};
  VulkanGuiFrameExecutorState m_state{VulkanGuiFrameExecutorState::TARGET_UNAVAILABLE};
  bool m_abortEmptyFrame{};
  bool m_allowEmptyFrame{};
  VulkanCommandRecording m_recording;
  VulkanCommandOrigin m_commandOrigin;
  VkImageLayout m_initialLayout{VK_IMAGE_LAYOUT_UNDEFINED};
  std::vector<VulkanGuiTextureBindingLease> m_leases;
  std::vector<std::unique_ptr<VulkanGuiGeometryArena>> m_geometryArenas;
  std::size_t m_geometryDrawCount{};
  uint64_t m_nextGeometryArenaGeneration{1};
  uint64_t m_sequence{};
  VulkanGuiFrameTransaction m_pending;
};
} // namespace KODI::RENDERING::VULKAN
