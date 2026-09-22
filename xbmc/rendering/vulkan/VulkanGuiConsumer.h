#pragma once

#include "VulkanGuiFrameExecutor.h"
#include "VulkanGuiLiveTextureAssociation.h"
#include "VulkanGuiTargetPool.h"

#include <memory>
#include <optional>

namespace KODI::RENDERING::VULKAN
{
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
                    VkPhysicalDevice physicalDevice, VkDevice device,
                    VulkanCommandPool& commandPool, VulkanCompletionAuthority& completion,
                    GraphicsExecutionContextIdentity identity,
                    VulkanGuiGeometryNativeApi geometryApi = {},
                    VulkanGuiOffscreenDrawNativeApi api = {},
                    VulkanDeferredRetirement* retirement = nullptr);
  ~VulkanGuiConsumer() = default;

  VulkanGuiConsumer(const VulkanGuiConsumer&) = delete;
  VulkanGuiConsumer& operator=(const VulkanGuiConsumer&) = delete;

  [[nodiscard]] VulkanGuiFrameStatus BeginFrame() noexcept;
  [[nodiscard]] VulkanGuiFrameStatus BeginFrame(VulkanGuiTargetPool& pool) noexcept;
  [[nodiscard]] VulkanGuiConsumerStatus ConsumeDrawItem(const GUITextureDrawItem&) noexcept;
  [[nodiscard]] VulkanGuiFrameStatus EndFrame() noexcept;
  [[nodiscard]] VulkanGuiFrameStatus EndFrame(VulkanGuiTargetPool& pool) noexcept;
  [[nodiscard]] VulkanGuiFrameStatus CancelFrame() noexcept;
  [[nodiscard]] VulkanGuiFrameStatus CancelFrame(VulkanGuiTargetPool& pool) noexcept;
  [[nodiscard]] VulkanGuiConsumerStatus Poll() noexcept;
  [[nodiscard]] VulkanGuiConsumerStatus Poll(
      VulkanGuiTargetPool& pool, std::optional<VulkanGuiCompletedTargetLease>& lease) noexcept;
  [[nodiscard]] std::optional<VulkanCompletedDrawTarget> TakeCompletedTarget() noexcept;
  [[nodiscard]] VulkanGuiFrameExecutorState State() const noexcept { return m_frame.State(); }
  [[nodiscard]] bool MaterializationComplete() const noexcept { return m_materializationComplete; }
  [[nodiscard]] std::size_t AssociationCount() const noexcept { return m_association.AssociationCount(); }
  void SetAbortEmptyFrame(bool enabled) noexcept { m_frame.SetAbortEmptyFrame(enabled); }

private:
  VulkanGuiConsumerStatus ResolveStatus(VulkanGuiTextureResolveStatus) const noexcept;

  VulkanGuiLiveTextureAssociation m_association;
  VulkanGuiFrameExecutor m_frame;
  VulkanGuiFrameTransaction m_transaction;
  bool m_frameEnded{false};
  bool m_materializationComplete{true};
};
} // namespace KODI::RENDERING::VULKAN
