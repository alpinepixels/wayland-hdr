#pragma once

#include "VulkanGuiDrawRecorder.h"
#include "VulkanGuiGeometryArena.h"
#include "VulkanDeferredRetirement.h"
#include "VulkanGuiTexturePendingDependencyLease.h"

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
  //! A texture upload this frame read was revoked while it was recording. The frame was
  //! cancelled and its target returned; the GUI must be redrawn. Not an executor fault.
  DEPENDENCY_REVOKED,
};

struct VulkanGuiFrameTransaction
{
  VulkanCommandRecording recording;
  GraphicsExecutionContextIdentity executionContext;
  uint64_t targetGeneration{};
  VkImageLayout initialLayout{VK_IMAGE_LAYOUT_UNDEFINED};
  uint64_t sequence{};
  VulkanCompletionToken completionToken;
  // Diagnostic provenance captured when this immutable draw snapshot begins. These identifiers
  // correlate GUI materialization to input; they grant no rendering or presentation authority.
  uint64_t navigationMutationIdentity{};
  uint64_t inputIdentity{};
  uint64_t applicationIteration{};
  uint64_t navigationCoalescedFromMutationIdentity{};
  uint64_t navigationCoalescedMutationCount{};
  uint64_t navigationEventWatermark{};
  uint64_t watermarkInputIdentity{};
  uint64_t watermarkApplicationIteration{};
  bool guiOnlyClearPolicy{};
  std::optional<VulkanGuiSubtitleContentStamp> subtitleContent{};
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
  [[nodiscard]] uint64_t TargetGeneration() const noexcept
  {
    return m_target ? m_target->ImageGeneration() : 0;
  }
  [[nodiscard]] uint64_t Sequence() const noexcept { return m_sequence; }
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
  [[nodiscard]] VulkanGuiFrameStatus RecordClear(uint32_t argb, bool guiOnlyClearPolicy = false) noexcept;
  [[nodiscard]] bool HasRecordedClear() const noexcept { return m_clearRecorded; }
  //! Called by the overlay owner only after complete subtitle materialization
  //! (including the empty set) into this explicitly cleared recording.
  //! This is recorded provenance, never completion or presentation authority.
  [[nodiscard]] bool RecordSubtitleContent(VulkanGuiSubtitleContentStamp stamp) noexcept;
  [[nodiscard]] bool LoadedExistingContent() const noexcept { return m_loadExisting; }
  [[nodiscard]] uint64_t FrameGeneration() const noexcept { return m_frameGeneration; }
  [[nodiscard]] VkExtent2D TargetExtent() const noexcept
  {
    return m_target && m_target->Image() ? m_target->Image()->Extent() : VkExtent2D{};
  }
  [[nodiscard]] VulkanGuiFrameStatus RecordDraw(const VulkanGuiDrawRequest&, VulkanGuiTextureBindingLease) noexcept;
  [[nodiscard]] VulkanGuiFrameStatus RecordDraw(
      const VulkanGuiDrawRequest&, VulkanGuiTexturePendingDependencyLease) noexcept;
  //! RecordDraw returns NO_WORK for a draw whose clip covers no target pixel: nothing was
  //! recorded, no lease is retained, and the draw is complete.
  //! Diffuse (mask) draws: the request must carry hasDiffuse. Both leases are
  //! retained by this frame exactly as a primary lease is, so a pending diffuse
  //! upload joins the frame's submission dependencies.
  [[nodiscard]] VulkanGuiFrameStatus RecordDraw(const VulkanGuiDrawRequest&,
                                                VulkanGuiTextureBindingLease primary,
                                                VulkanGuiTextureBindingLease diffuse) noexcept;
  [[nodiscard]] VulkanGuiFrameStatus RecordDraw(
      const VulkanGuiDrawRequest&, VulkanGuiTextureBindingLease primary,
      VulkanGuiTexturePendingDependencyLease diffuse) noexcept;
  [[nodiscard]] VulkanGuiFrameStatus RecordDraw(
      const VulkanGuiDrawRequest&, VulkanGuiTexturePendingDependencyLease primary,
      VulkanGuiTextureBindingLease diffuse) noexcept;
  [[nodiscard]] VulkanGuiFrameStatus RecordDraw(
      const VulkanGuiDrawRequest&, VulkanGuiTexturePendingDependencyLease primary,
      VulkanGuiTexturePendingDependencyLease diffuse) noexcept;
  [[nodiscard]] bool SupportsDiffuse() const noexcept
  {
    return m_pipelines && m_pipelines->SupportsDiffuse();
  }
  [[nodiscard]] VulkanGuiFrameStatus EndFrame(VulkanGuiFrameTransaction&) noexcept;
  [[nodiscard]] bool CancelFrame() noexcept;
  //! Terminal-only containment/drain before graph-owned parents are destroyed.
  void PrepareForTerminalTeardown() noexcept { Contain(); }
  [[nodiscard]] std::unique_ptr<VulkanOffscreenTarget> TakeReadyTarget() noexcept;
  [[nodiscard]] bool HasRecordedDraws() const noexcept { return m_geometryDrawCount != 0; }
  void SetAbortEmptyFrame(bool enabled) noexcept { m_abortEmptyFrame = enabled; }
  [[nodiscard]] VulkanGuiOffscreenPollStatus Poll(const VulkanGuiFrameTransaction&) noexcept;
  //! A terminal disposition of this exact submitted transaction, not a GPU-completion witness.
  [[nodiscard]] bool IsContainedTransaction(const VulkanGuiFrameTransaction& transaction) const noexcept
  {
    return m_state == VulkanGuiFrameExecutorState::CONTAINED && transaction.IsValid() &&
           transaction.completionToken.IsValid() &&
           transaction.completionToken == m_pending.completionToken &&
           transaction.executionContext == m_pending.executionContext &&
           transaction.targetGeneration == m_pending.targetGeneration &&
           transaction.sequence == m_pending.sequence &&
           transaction.recording.instance == m_pending.recording.instance &&
           transaction.recording.commandBuffer == m_pending.recording.commandBuffer;
  }
  [[nodiscard]] std::optional<VulkanCompletedDrawTarget> TakeCompletedTarget() noexcept;
  [[nodiscard]] bool InstallTarget(std::unique_ptr<VulkanOffscreenTarget>&,
                                   bool contentValid = false,
                                   uint64_t frameGeneration = 0) noexcept;

private:
  [[nodiscard]] VulkanGuiFrameStatus BeginFrame(bool allowEmpty) noexcept;
  [[nodiscard]] VulkanGuiFrameStatus RecordDrawImpl(
      const VulkanGuiDrawRequest&,
      VkDescriptorSet descriptorSet,
      const GraphicsExecutionContextIdentity&,
      bool validLease,
      VkDescriptorSet diffuseDescriptorSet = VK_NULL_HANDLE,
      const GraphicsExecutionContextIdentity* diffuseContext = nullptr) noexcept;
  template<typename Primary, typename Diffuse>
  [[nodiscard]] VulkanGuiFrameStatus RecordDiffuseDraw(const VulkanGuiDrawRequest&,
                                                       Primary primary,
                                                       Diffuse diffuse) noexcept;
  void Retain(VulkanGuiTextureBindingLease&& lease) { m_leases.push_back(std::move(lease)); }
  void Retain(VulkanGuiTexturePendingDependencyLease&& lease)
  {
    m_pendingDependencyLeases.push_back(std::move(lease));
  }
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
  bool m_clearRecorded{};
  bool m_guiOnlyClearPolicy{};
  bool m_subtitleContentAttempted{};
  std::optional<VulkanGuiSubtitleContentStamp> m_subtitleContent;
  VulkanCommandRecording m_recording;
  VulkanCommandOrigin m_commandOrigin;
  VkImageLayout m_initialLayout{VK_IMAGE_LAYOUT_UNDEFINED};
  std::vector<VulkanGuiTextureBindingLease> m_leases;
  std::vector<VulkanGuiTexturePendingDependencyLease> m_pendingDependencyLeases;
  std::vector<std::unique_ptr<VulkanGuiGeometryArena>> m_geometryArenas;
  std::size_t m_geometryDrawCount{};
  uint64_t m_nextGeometryArenaGeneration{1};
  uint64_t m_sequence{};
  uint64_t m_navigationMutationIdentity{};
  uint64_t m_inputIdentity{};
  uint64_t m_applicationIteration{};
  uint64_t m_navigationCoalescedFromMutationIdentity{};
  uint64_t m_navigationCoalescedMutationCount{};
  uint64_t m_navigationEventWatermark{};
  uint64_t m_watermarkInputIdentity{};
  uint64_t m_watermarkApplicationIteration{};
  VulkanGuiFrameTransaction m_pending;
};
} // namespace KODI::RENDERING::VULKAN
