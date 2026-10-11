#pragma once

#include "VulkanGuiFrameExecutor.h"
#include "VulkanGuiPixelProbe.h"
#include "VulkanGuiResourceRetirement.h"
#include "cores/VideoPlayer/VideoSignalEnvelope.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace KODI::RENDERING::VULKAN
{
enum class VulkanGuiTargetPoolStatus
{
  ACQUIRED,
  NO_SLOT_AVAILABLE,
  INVALID_POOL,
  INVALID_LEASE,
  CONTENT_INCOMPLETE,
  PIXEL_PROBE_PENDING,
  CONTAINED,
};

enum class VulkanGuiTargetSlotState
{
  FREE,
  GUI_OWNED,
  GUI_PENDING,
  GUI_COMPLETE,
  CONSUMER_OWNED,
  CONSUMER_PENDING,
  CONTAINED,
  RETIRING,
};

struct VulkanGuiTargetSlotIdentity
{
  uint64_t poolGeneration{};
  std::size_t slot{};
  uint64_t slotGeneration{};
  GraphicsExecutionContextIdentity executionContext;
  uint64_t targetGeneration{};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return poolGeneration != 0 && slotGeneration != 0 && targetGeneration != 0 &&
           executionContext.IsValid();
  }
  friend bool operator==(const VulkanGuiTargetSlotIdentity& a,
                         const VulkanGuiTargetSlotIdentity& b) noexcept
  {
    return a.poolGeneration == b.poolGeneration && a.slot == b.slot &&
           a.slotGeneration == b.slotGeneration && a.executionContext == b.executionContext &&
           a.targetGeneration == b.targetGeneration;
  }
};

class VulkanGuiTargetPool;
class VulkanGuiCompletedTargetView;

class VulkanGuiCompletedTargetLease final
{
public:
  VulkanGuiCompletedTargetLease() = default;
  ~VulkanGuiCompletedTargetLease();
  VulkanGuiCompletedTargetLease(const VulkanGuiCompletedTargetLease&) = delete;
  VulkanGuiCompletedTargetLease& operator=(const VulkanGuiCompletedTargetLease&) = delete;
  VulkanGuiCompletedTargetLease(VulkanGuiCompletedTargetLease&&) noexcept;
  VulkanGuiCompletedTargetLease& operator=(VulkanGuiCompletedTargetLease&&) noexcept;

  [[nodiscard]] bool IsValid() const noexcept { return m_pool != nullptr && m_active; }
  [[nodiscard]] const VulkanGuiTargetSlotIdentity& Identity() const noexcept { return m_identity; }
  [[nodiscard]] VkExtent2D Extent() const noexcept { return m_extent; }
  [[nodiscard]] VkFormat Format() const noexcept { return m_format; }
  [[nodiscard]] VkImageLayout Layout() const noexcept { return m_layout; }
  [[nodiscard]] VulkanGuiCompletedTargetView View() const noexcept;

private:
  friend class VulkanGuiCompletedTargetView;
  friend class VulkanGuiTargetPool;
  VulkanGuiCompletedTargetLease(VulkanGuiTargetPool*,
                                VulkanGuiTargetSlotIdentity,
                                VkExtent2D,
                                VkFormat,
                                VkImageLayout) noexcept;
  VulkanGuiTargetPool* m_pool{};
  VulkanGuiTargetSlotIdentity m_identity;
  VkExtent2D m_extent{};
  VkFormat m_format{VK_FORMAT_UNDEFINED};
  VkImageLayout m_layout{VK_IMAGE_LAYOUT_UNDEFINED};
  bool m_active{};
};

class VulkanGuiCompletedTargetView final
{
public:
  VulkanGuiCompletedTargetView() = default;

  [[nodiscard]] bool IsValid() const noexcept;
  [[nodiscard]] VkImage Image() const noexcept;
  [[nodiscard]] VkImageView ImageView() const noexcept;
  [[nodiscard]] VkExtent2D Extent() const noexcept;
  [[nodiscard]] VkFormat Format() const noexcept;
  [[nodiscard]] VkImageLayout Layout() const noexcept;
  [[nodiscard]] VkImageUsageFlags Usage() const noexcept;
  [[nodiscard]] uint64_t ImageGeneration() const noexcept;
  [[nodiscard]] KODI::VIDEO::LinearSignalEnvelope SignalEnvelope() const noexcept;
  [[nodiscard]] bool PremultipliedAlpha() const noexcept;
  [[nodiscard]] const VulkanGuiTargetSlotIdentity& Identity() const noexcept { return m_identity; }

private:
  friend class VulkanGuiCompletedTargetLease;
  explicit VulkanGuiCompletedTargetView(const VulkanGuiCompletedTargetLease* lease) noexcept
    : m_lease(lease),
      m_identity(lease ? lease->m_identity : VulkanGuiTargetSlotIdentity{})
  {
  }
  const VulkanGuiCompletedTargetLease* m_lease{};
  VulkanGuiTargetSlotIdentity m_identity;
};

class VulkanGuiTargetPool final
{
public:
  friend class VulkanGuiCompletedTargetLease;
  friend class VulkanGuiCompletedTargetView;
  VulkanGuiTargetPool(std::vector<std::unique_ptr<VulkanOffscreenTarget>> targets,
                      VulkanCompletionAuthority& completion,
                      GraphicsExecutionContextIdentity executionContext,
                      VkExtent2D extent,
                      uint64_t poolGeneration,
                      VulkanDeferredRetirement* retirement = nullptr,
                      VulkanGuiPixelProbeNativeApi pixelProbeApi = {});
  ~VulkanGuiTargetPool();

  VulkanGuiTargetPool(const VulkanGuiTargetPool&) = delete;
  VulkanGuiTargetPool& operator=(const VulkanGuiTargetPool&) = delete;

  [[nodiscard]] VulkanGuiTargetPoolStatus AcquireForGui(VulkanGuiFrameExecutor& executor) noexcept;
  // Acquire a fresh read lease for the latest fully materialized GUI contents
  // after the prior consumer use has completed. This does not expose or mutate
  // content while its slot is owned by GUI recording or an in-flight reader.
  [[nodiscard]] std::optional<VulkanGuiCompletedTargetLease> AcquireCurrentContentLease() noexcept;
  [[nodiscard]] bool HasCurrentContent() const noexcept;
  //! True while a valid completed image exists, including while leased to a consumer.
  [[nodiscard]] bool HasDefinedContent() const noexcept;
  [[nodiscard]] bool ConsumeFullReconstructionRequest() noexcept;
  [[nodiscard]] VulkanGuiTargetPoolStatus MarkGuiPending(const VulkanGuiFrameTransaction&) noexcept;
  [[nodiscard]] VulkanGuiTargetPoolStatus CancelGuiFrame(VulkanGuiFrameExecutor& executor,
                                                         bool invalidateContent = false) noexcept;
  [[nodiscard]] VulkanGuiTargetPoolStatus CompleteGuiFrame(
      VulkanGuiFrameExecutor& executor,
      const VulkanGuiFrameTransaction& transaction,
      bool materializationComplete,
      std::optional<VulkanGuiCompletedTargetLease>& lease,
      const VulkanGuiPixelProbeSelection* pixelProbeSelection = nullptr) noexcept;
  [[nodiscard]] VulkanGuiTargetPoolStatus ReleaseUnconsumed(
      VulkanGuiCompletedTargetLease& lease) noexcept;
  [[nodiscard]] VulkanGuiTargetPoolStatus RecordConsumerUse(
      VulkanGuiCompletedTargetLease& lease, const VulkanCompletionToken& token) noexcept;
  [[nodiscard]] VulkanGuiTargetPoolStatus FinishConsumerUse(
      VulkanGuiCompletedTargetLease& lease) noexcept;
  [[nodiscard]] VulkanGuiTargetPoolStatus MarkConsumerPending(
      VulkanGuiCompletedTargetLease& lease, const VulkanCompletionToken& token) noexcept;
  [[nodiscard]] VulkanGuiTargetPoolStatus Poll() noexcept;
  [[nodiscard]] bool HasOutstandingOwnership() const noexcept;

  [[nodiscard]] std::size_t SlotCount() const noexcept { return m_slots.size(); }
  [[nodiscard]] std::optional<VulkanGuiTargetSlotIdentity> SlotIdentity(
      std::size_t slot) const noexcept;
  [[nodiscard]] VkExtent2D Extent() const noexcept { return m_extent; }
  [[nodiscard]] VulkanGuiTargetSlotState State(std::size_t slot) const noexcept;
  [[nodiscard]] uint64_t PoolGeneration() const noexcept { return m_poolGeneration; }
  [[nodiscard]] const GraphicsExecutionContextIdentity& ExecutionContext() const noexcept
  {
    return m_executionContext;
  }
  [[nodiscard]] VulkanCompletionAuthority* CompletionAuthority() const noexcept
  {
    return m_completion;
  }
  void SetCommandOrigin(VulkanCommandOrigin origin) noexcept
  {
    for (auto& slot : m_slots)
    {
      if (slot.target)
        slot.target->SetCommandOrigin(origin);
    }
  }

private:
  struct Slot
  {
    std::unique_ptr<VulkanOffscreenTarget> target;
    VulkanGuiTargetSlotState state{VulkanGuiTargetSlotState::FREE};
    uint64_t generation{};
    VulkanGuiTargetSlotIdentity identity;
    VulkanCompletionToken consumerToken;
    VulkanCompletionToken guiToken;
    bool consumerUseRecorded{};
    bool contentValid{};
    std::unique_ptr<VulkanGuiPixelProbe> pixelProbe;
    std::optional<VulkanGuiPixelProbeSelection> pixelProbeSelection;
    VulkanCompletionToken pixelProbeToken;
  };

  [[nodiscard]] Slot* Find(const VulkanGuiTargetSlotIdentity&) noexcept;
  void Contain(Slot&) noexcept;
  void AbandonLease(VulkanGuiCompletedTargetLease&) noexcept;

  VulkanCompletionAuthority* m_completion{};
  VulkanDeferredRetirement* m_retirement{};
  VulkanGuiPixelProbeNativeApi m_pixelProbeApi;
  GraphicsExecutionContextIdentity m_executionContext;
  VkExtent2D m_extent{};
  uint64_t m_poolGeneration{};
  std::vector<Slot> m_slots;
  std::optional<std::size_t> m_currentContentSlot;
  bool m_fullReconstructionRequest{};
  bool m_pixelProbeAttempted{};
};
} // namespace KODI::RENDERING::VULKAN
