#pragma once

#include "VulkanGuiConsumer.h"

#include <optional>

namespace KODI::RENDERING::VULKAN
{

//! Kodi-facing bridge for one native Vulkan GUI frame.
//! It forwards the existing backend-neutral draw item stream to the one
//! VulkanGuiConsumer and never owns a device, queue, target, or completion
//! authority.
class VulkanGuiFrameBridge final
{
public:
  explicit VulkanGuiFrameBridge(VulkanGuiConsumer& consumer) noexcept : m_consumer(&consumer) {}
  VulkanGuiFrameBridge(VulkanGuiConsumer& consumer, VulkanGuiTargetPool& pool) noexcept
    : m_consumer(&consumer), m_pool(&pool)
  {
  }

  VulkanGuiFrameBridge(const VulkanGuiFrameBridge&) = delete;
  VulkanGuiFrameBridge& operator=(const VulkanGuiFrameBridge&) = delete;

  [[nodiscard]] VulkanGuiFrameStatus BeginFrame() noexcept;
  //! Submit one defined clear target through the normal GUI pool/completion path.
  //! Returns NO_WORK when valid current content already exists.
  [[nodiscard]] VulkanGuiFrameStatus MaterializeInitialContent() noexcept;
  [[nodiscard]] VulkanGuiConsumerStatus ConsumeDrawItem(const GUITextureDrawItem& item) noexcept;
  [[nodiscard]] VulkanGuiFrameStatus RecordClear(uint32_t argb, bool guiOnlyClearPolicy = false) noexcept
  {
    return m_consumer ? m_consumer->RecordClear(argb, guiOnlyClearPolicy) : VulkanGuiFrameStatus::INVALID_EXECUTOR;
  }
  [[nodiscard]] bool RecordSubtitleContent(VulkanGuiSubtitleContentStamp stamp) noexcept
  {
    return m_consumer && m_consumer->RecordSubtitleContent(stamp);
  }
  [[nodiscard]] std::optional<VulkanGuiSubtitlePublication> ObserveCurrentSubtitlePublication()
      const noexcept
  {
    return m_pool ? m_pool->CurrentSubtitlePublication() : std::nullopt;
  }
  [[nodiscard]] bool HasRecordedClear() const noexcept
  {
    return m_consumer && m_consumer->HasRecordedClear();
  }
  [[nodiscard]] VulkanGuiFrameStatus EndFrame() noexcept;
  [[nodiscard]] VulkanGuiFrameStatus CancelFrame() noexcept;
  void PrepareForTerminalTeardown() noexcept;
  [[nodiscard]] VulkanGuiConsumerStatus Poll() noexcept;
  //! Reconcile only the exact accepted GUI producer transaction. No new draw or native output.
  [[nodiscard]] bool ReconcileCompletedFrame(const VulkanCompletionToken& completion) noexcept;
  [[nodiscard]] std::optional<VulkanCompletedDrawTarget> TakeCompletedTarget() noexcept;
  [[nodiscard]] std::optional<VulkanGuiCompletedTargetLease> TakeCompletedLease() noexcept;
  [[nodiscard]] VulkanGuiTargetPoolStatus ReleaseUnpresentedContentLease(
      VulkanGuiTargetSlotIdentity& releasedIdentity) noexcept;
  [[nodiscard]] std::optional<VulkanGuiCompletedTargetLease> AcquireCurrentLease() noexcept;
  [[nodiscard]] std::optional<VulkanGuiCurrentContentIdentity> ObserveCurrentContent() const noexcept;
  //! True only while a newly completed GUI target lease is waiting to be consumed by composition.
  [[nodiscard]] bool HasUnconsumedCompletedLease() const noexcept
  {
    return m_completedLease && m_completedLease->IsValid();
  }
  [[nodiscard]] std::optional<VulkanGuiRetainedContentLeaseIdentity>
  ObserveRetainableCurrentContent(
      VulkanGuiRetainedContentQualification* qualification = nullptr) const noexcept;
  [[nodiscard]] VulkanGuiTargetPoolStatus ReleaseRetainedCurrentContent(
      const VulkanGuiRetainedContentLeaseIdentity& identity) noexcept;
  [[nodiscard]] bool HasCurrentContent() const noexcept;
  [[nodiscard]] bool HasDefinedContent() const noexcept;
  [[nodiscard]] bool ConsumeFullReconstructionRequest() noexcept;
  [[nodiscard]] VulkanGuiFrameExecutorState State() const noexcept;
  void SetCommandOrigin(VulkanCommandOrigin origin) noexcept
  {
    if (m_consumer)
      m_consumer->SetCommandOrigin(origin);
  }
  [[nodiscard]] bool MaterializationComplete() const noexcept
  {
    return m_consumer && m_consumer->MaterializationComplete();
  }
  void SetAbortEmptyFrame(bool enabled) noexcept;

private:
  VulkanGuiConsumer* m_consumer{};
  VulkanGuiTargetPool* m_pool{};
  std::optional<VulkanGuiCompletedTargetLease> m_completedLease;
};

} // namespace KODI::RENDERING::VULKAN
