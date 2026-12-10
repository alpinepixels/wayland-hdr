#pragma once

#include "VulkanGuiFrameExecutor.h"
#include "VulkanGuiLiveTextureAssociation.h"
#include "VulkanGuiTargetPool.h"

#include <array>
#include <memory>
#include <optional>
#include <vector>

namespace KODI::RENDERING::VULKAN
{
namespace TEST
{
class VulkanGuiConsumerTestAccess;
}

enum class VulkanGuiConsumerStatus
{
  RECORDED,
  INCOMPLETE,
  PENDING,
  UNSUPPORTED,
  SOURCE_UNAVAILABLE,
  FAILED,
  CONTAINED,
};

class VulkanGuiConsumer final
{
public:
  VulkanGuiConsumer(VulkanGuiTextureResolver& resolver,
                    std::unique_ptr<VulkanOffscreenTarget> target,
                    std::unique_ptr<VulkanGuiPipelineSet> pipelines,
                    VkPhysicalDevice physicalDevice,
                    VkDevice device,
                    VulkanCommandPool& commandPool,
                    VulkanCompletionAuthority& completion,
                    GraphicsExecutionContextIdentity identity,
                    VulkanGuiGeometryNativeApi geometryApi = {},
                    VulkanGuiOffscreenDrawNativeApi api = {},
                    VulkanDeferredRetirement* retirement = nullptr);
  ~VulkanGuiConsumer() = default;

  VulkanGuiConsumer(const VulkanGuiConsumer&) = delete;
  VulkanGuiConsumer& operator=(const VulkanGuiConsumer&) = delete;

  [[nodiscard]] VulkanGuiFrameStatus BeginFrame() noexcept;
  [[nodiscard]] VulkanGuiFrameStatus BeginFrame(VulkanGuiTargetPool& pool) noexcept;
  [[nodiscard]] VulkanGuiFrameStatus BeginInitialMaterializationFrame(
      VulkanGuiTargetPool& pool) noexcept;
  [[nodiscard]] VulkanGuiConsumerStatus ConsumeDrawItem(const GUITextureDrawItem&) noexcept;
  [[nodiscard]] VulkanGuiFrameStatus RecordClear(uint32_t argb, bool guiOnlyClearPolicy = false) noexcept
  {
    return m_frame.RecordClear(argb, guiOnlyClearPolicy);
  }
  [[nodiscard]] bool HasRecordedClear() const noexcept { return m_frame.HasRecordedClear(); }
  [[nodiscard]] bool RecordSubtitleContent(VulkanGuiSubtitleContentStamp stamp) noexcept
  {
    return m_frame.RecordSubtitleContent(stamp);
  }
  [[nodiscard]] VulkanGuiFrameStatus EndFrame() noexcept;
  [[nodiscard]] VulkanGuiFrameStatus EndFrame(VulkanGuiTargetPool& pool) noexcept;
  [[nodiscard]] VulkanGuiFrameStatus CancelFrame() noexcept;
  [[nodiscard]] VulkanGuiFrameStatus CancelFrame(VulkanGuiTargetPool& pool) noexcept;
  void PrepareForTerminalTeardown() noexcept
  {
    m_association.RevokeArtworkRecovery();
    m_frame.PrepareForTerminalTeardown();
  }
  [[nodiscard]] VulkanGuiConsumerStatus Poll() noexcept;
  [[nodiscard]] VulkanGuiConsumerStatus Poll(
      VulkanGuiTargetPool& pool, std::optional<VulkanGuiCompletedTargetLease>& lease) noexcept;
  [[nodiscard]] std::optional<VulkanCompletedDrawTarget> TakeCompletedTarget() noexcept;
  [[nodiscard]] VulkanGuiFrameExecutorState State() const noexcept { return m_frame.State(); }
  void SetCommandOrigin(VulkanCommandOrigin origin) noexcept
  {
    m_frame.SetCommandOrigin(origin);
  }
  [[nodiscard]] bool MaterializationComplete() const noexcept { return m_materializationComplete; }
  [[nodiscard]] std::size_t DrawItemCount() const noexcept { return m_drawItemCount; }
  [[nodiscard]] std::size_t QuadCount() const noexcept { return m_quadCount; }
  [[nodiscard]] std::size_t RecordedItemCount() const noexcept { return m_recordedItemCount; }
  [[nodiscard]] std::size_t EmptyNoOpCount() const noexcept { return m_emptyNoOpCount; }
  [[nodiscard]] const std::array<std::size_t, 7>& StatusCounts() const noexcept
  {
    return m_statusCounts;
  }
  [[nodiscard]] const VulkanGuiFrameTransaction& Transaction() const noexcept
  {
    return m_transaction;
  }
  [[nodiscard]] std::size_t AssociationCount() const noexcept
  {
    return m_association.AssociationCount();
  }
  void SetAbortEmptyFrame(bool enabled) noexcept { m_frame.SetAbortEmptyFrame(enabled); }

private:
  friend class TEST::VulkanGuiConsumerTestAccess;

  [[nodiscard]] VulkanGuiFrameStatus BeginFrame(bool initialMaterialization) noexcept;
  struct RecordedItem
  {
    std::size_t ordinal{};
    GUITextureDrawItem item;
  };
  struct PixelProbeCandidate
  {
    VulkanGuiPixelProbeSelection selection;
  };
  void SelectPixelProbeCandidate() noexcept;
  VulkanGuiConsumerStatus ResolveStatus(VulkanGuiTextureResolveStatus) const noexcept;

  VulkanGuiLiveTextureAssociation m_association;
  VulkanGuiFrameExecutor m_frame;
  VulkanGuiFrameTransaction m_transaction;
  std::uint64_t m_diagnosticFrameSequence{};
  std::size_t m_drawItemCount{};
  std::size_t m_quadCount{};
  std::size_t m_recordedItemCount{};
  std::size_t m_emptyNoOpCount{};
  std::array<std::size_t, 7> m_statusCounts{};
  std::vector<RecordedItem> m_recordedItems;
  std::vector<PixelProbeCandidate> m_pixelProbeCandidates;
  std::optional<VulkanGuiPixelProbeSelection> m_pixelProbeSelection;
  bool m_capturePixelProbe{false};
  bool m_frameEnded{false};
  bool m_materializationComplete{true};
};
} // namespace KODI::RENDERING::VULKAN
