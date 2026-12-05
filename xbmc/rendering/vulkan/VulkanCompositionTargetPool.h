#pragma once

#include "VulkanCompletionAuthority.h"
#include "VulkanGuiWorkingTargetContract.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace KODI::RENDERING::VULKAN
{
enum class VulkanCompositionWorkingMode
{
  SDR_LINEAR_BT709,
  HDR_LINEAR_BT2020,
};

struct VulkanCompositionTargetIdentity
{
  uint64_t poolGeneration{};
  std::size_t slot{};
  uint64_t slotGeneration{};
  uint64_t targetGeneration{};
  uint64_t imageGeneration{};
  GraphicsExecutionContextIdentity executionContext;

  [[nodiscard]] bool IsValid() const noexcept
  {
    return poolGeneration != 0 && slotGeneration != 0 && targetGeneration != 0 &&
           imageGeneration != 0 && executionContext.IsValid();
  }
  friend bool operator==(const VulkanCompositionTargetIdentity& a,
                         const VulkanCompositionTargetIdentity& b) noexcept = default;
};

struct VulkanCompositionTargetView
{
  VkImage image{};
  VkImageView imageView{};
  VkFormat format{VK_FORMAT_UNDEFINED};
  VkExtent2D extent{};
  VkImageLayout layout{VK_IMAGE_LAYOUT_UNDEFINED};
  VulkanCompositionTargetIdentity identity;
  VulkanCompositionWorkingMode mode{VulkanCompositionWorkingMode::SDR_LINEAR_BT709};

  [[nodiscard]] bool IsStructurallyValid() const noexcept
  {
    return image != VK_NULL_HANDLE && imageView != VK_NULL_HANDLE &&
           format == VulkanGuiWorkingTargetContract::FORMAT && extent.width != 0 &&
           extent.height != 0 && identity.IsValid();
  }

  [[nodiscard]] bool IsValid() const noexcept
  {
    return IsStructurallyValid() && layout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  }
};

// Immutable pool-contract facts used by startup qualification. This observes
// the already-created physical targets without acquiring or mutating a slot.
struct VulkanCompositionTargetPreparation
{
  VkExtent2D extent{};
  VkFormat format{VK_FORMAT_UNDEFINED};
  VulkanCompositionWorkingMode mode{VulkanCompositionWorkingMode::SDR_LINEAR_BT709};
  uint64_t poolGeneration{};
  VulkanCompositionTargetIdentity target;
  VulkanCompositionTargetView view;
  VkImageLayout producedLayout{VK_IMAGE_LAYOUT_UNDEFINED};
  GraphicsExecutionContextIdentity executionContext;

  [[nodiscard]] bool IsValid() const noexcept
  {
    return extent.width != 0 && extent.height != 0 &&
           format == VulkanGuiWorkingTargetContract::FORMAT && poolGeneration != 0 &&
           executionContext.IsValid() && executionContext == target.executionContext &&
           view.IsStructurallyValid() && view.identity == target && view.extent.width == extent.width &&
           view.extent.height == extent.height && view.format == format && view.mode == mode &&
           (view.layout == VK_IMAGE_LAYOUT_UNDEFINED ||
            view.layout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL) &&
           producedLayout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  }
};

enum class VulkanCompositionTargetPoolStatus
{
  ACQUIRED,
  NO_SLOT_AVAILABLE,
  INVALID_POOL,
  INVALID_LEASE,
  PENDING,
  COMPLETE,
  CONTAINED,
};

enum class VulkanCompositionTargetSlotState
{
  FREE,
  ACQUIRED,
  PENDING,
  COMPLETE,
  CONTAINED,
};

// Read-only owner-local slot facts for admission diagnostics. This is not a lease and does not
// poll completion. The containing pool remains the sole owner of every state transition.
struct VulkanCompositionTargetSlotObservation
{
  VulkanCompositionTargetIdentity identity;
  VulkanCompositionTargetSlotState state{VulkanCompositionTargetSlotState::CONTAINED};
  VulkanCompletionToken producerCompletion;
  VulkanCompletionToken dependentCompletion;
  bool targetPresent{};
  bool targetValid{};
  bool producerComplete{};
  bool dependentReadReserved{};
  bool dependentReadSubmitted{};
  bool dependentComplete{};
};

class VulkanCompositionTargetPool;
class VulkanCompositionTargetReadLease;

class VulkanCompositionTargetLease final
{
public:
  VulkanCompositionTargetLease() = default;
  ~VulkanCompositionTargetLease();
  VulkanCompositionTargetLease(const VulkanCompositionTargetLease&) = delete;
  VulkanCompositionTargetLease& operator=(const VulkanCompositionTargetLease&) = delete;
  VulkanCompositionTargetLease(VulkanCompositionTargetLease&&) noexcept;
  VulkanCompositionTargetLease& operator=(VulkanCompositionTargetLease&&) noexcept;

  [[nodiscard]] bool IsValid() const noexcept { return m_pool != nullptr && m_active; }
  [[nodiscard]] const VulkanCompositionTargetIdentity& Identity() const noexcept { return m_identity; }
  [[nodiscard]] VulkanCompositionTargetView View() const noexcept { return m_view; }

  [[nodiscard]] VulkanCompositionTargetPoolStatus MarkPending(
      const VulkanCompletionToken& token) noexcept;
  [[nodiscard]] VulkanCompositionTargetPoolStatus MarkPending(
      const VulkanCompletionToken& token,
      const VulkanGpuCompletionDependency& acceptedSubmission) noexcept;
  [[nodiscard]] VulkanCompositionTargetPoolStatus ReleaseUnconsumed() noexcept;
  [[nodiscard]] VulkanCompositionTargetPoolStatus ReleaseCompleted() noexcept;
  [[nodiscard]] bool RecordAcquiredLayoutBarrier(VkCommandBuffer commandBuffer,
                                                 VkImageLayout oldLayout,
                                                 VkImageLayout newLayout) noexcept;
  [[nodiscard]] bool ReserveDependentRead(
      const VulkanGpuCompletionDependency& dependency,
      VulkanCompositionTargetReadLease& readLease) noexcept;

private:
  friend class VulkanCompositionTargetPool;
  VulkanCompositionTargetLease(VulkanCompositionTargetPool* pool,
                               VulkanCompositionTargetIdentity identity,
                               VulkanCompositionTargetView view) noexcept;
  VulkanCompositionTargetPool* m_pool{};
  VulkanCompositionTargetIdentity m_identity;
  VulkanCompositionTargetView m_view;
  bool m_active{};
};

//! One downstream GPU read reserved against one exact pending producer write.
//! It does not make the target generally complete or reusable.
class VulkanCompositionTargetReadLease final
{
public:
  VulkanCompositionTargetReadLease() = default;
  ~VulkanCompositionTargetReadLease();
  VulkanCompositionTargetReadLease(const VulkanCompositionTargetReadLease&) = delete;
  VulkanCompositionTargetReadLease& operator=(const VulkanCompositionTargetReadLease&) = delete;
  VulkanCompositionTargetReadLease(VulkanCompositionTargetReadLease&&) noexcept;
  VulkanCompositionTargetReadLease& operator=(VulkanCompositionTargetReadLease&&) noexcept;

  [[nodiscard]] bool IsValid() const noexcept { return m_pool != nullptr && m_active; }
  [[nodiscard]] const VulkanCompositionTargetIdentity& Identity() const noexcept
  {
    return m_identity;
  }
  [[nodiscard]] const VulkanGpuCompletionDependency& Dependency() const noexcept
  {
    return m_dependency;
  }
  [[nodiscard]] VulkanCompositionTargetPoolStatus MarkSubmitted(
      const VulkanGpuCompletionDependency& consumer) noexcept;
  [[nodiscard]] bool RecordLayoutBarrier(VkCommandBuffer commandBuffer,
                                         VkImageLayout oldLayout,
                                         VkImageLayout newLayout) noexcept;
  [[nodiscard]] bool ReleaseUnsubmitted() noexcept;
  [[nodiscard]] bool ReleaseCompleted() noexcept;
  void ContainAfterUncertainUse() noexcept;

private:
  friend class VulkanCompositionTargetPool;
  VulkanCompositionTargetReadLease(VulkanCompositionTargetPool* pool,
                                   VulkanCompositionTargetIdentity identity,
                                   VulkanGpuCompletionDependency dependency) noexcept;
  VulkanCompositionTargetPool* m_pool{};
  VulkanCompositionTargetIdentity m_identity;
  VulkanGpuCompletionDependency m_dependency;
  bool m_active{};
};

class VulkanCompositionTargetPool final
{
public:
  friend class VulkanCompositionTargetLease;
  VulkanCompositionTargetPool(std::vector<std::unique_ptr<VulkanOffscreenTarget>> targets,
                              VulkanCompletionAuthority& completion,
                              GraphicsExecutionContextIdentity executionContext,
                              VkExtent2D extent,
                              VulkanCompositionWorkingMode mode,
                              uint64_t poolGeneration);
  ~VulkanCompositionTargetPool() = default;

  VulkanCompositionTargetPool(const VulkanCompositionTargetPool&) = delete;
  VulkanCompositionTargetPool& operator=(const VulkanCompositionTargetPool&) = delete;

  [[nodiscard]] VulkanCompositionTargetPoolStatus Acquire(
      VulkanCompositionTargetLease& lease) noexcept;
  [[nodiscard]] VulkanCompositionTargetPoolStatus ReleaseUnconsumed(
      VulkanCompositionTargetLease& lease) noexcept;
  [[nodiscard]] VulkanCompositionTargetPoolStatus MarkPending(
      VulkanCompositionTargetLease& lease, const VulkanCompletionToken& token) noexcept;
  [[nodiscard]] VulkanCompositionTargetPoolStatus MarkPending(
      VulkanCompositionTargetLease& lease,
      const VulkanCompletionToken& token,
      const VulkanGpuCompletionDependency& acceptedSubmission) noexcept;
  [[nodiscard]] VulkanCompositionTargetPoolStatus Poll() noexcept;
  [[nodiscard]] bool HasOutstandingOwnership() const noexcept;
  [[nodiscard]] VulkanCompositionTargetPoolStatus ReleaseCompleted(
      VulkanCompositionTargetLease& lease) noexcept;
  //! Read-only admission observation; does not poll, acquire, or change slot ownership.
  [[nodiscard]] bool HasFreeTarget() const noexcept;
  [[nodiscard]] bool ReserveDependentRead(VulkanCompositionTargetLease& lease,
                                          const VulkanGpuCompletionDependency& dependency,
                                          VulkanCompositionTargetReadLease& readLease) noexcept;
  [[nodiscard]] VulkanCompositionTargetPoolStatus MarkDependentReadSubmitted(
      VulkanCompositionTargetReadLease& lease,
      const VulkanGpuCompletionDependency& consumer) noexcept;
  [[nodiscard]] bool RecordDependentReadLayoutBarrier(
      VulkanCompositionTargetReadLease& lease,
      VkCommandBuffer commandBuffer,
      VkImageLayout oldLayout,
      VkImageLayout newLayout) noexcept;
  [[nodiscard]] bool ReleaseUnsubmittedDependentRead(
      VulkanCompositionTargetReadLease& lease) noexcept;
  [[nodiscard]] bool ReleaseCompletedDependentRead(
      VulkanCompositionTargetReadLease& lease) noexcept;
  void ContainDependentRead(VulkanCompositionTargetReadLease& lease) noexcept;
  [[nodiscard]] bool RecordAcquiredLayoutBarrier(VulkanCompositionTargetLease& lease,
                                                 VkCommandBuffer commandBuffer,
                                                 VkImageLayout oldLayout,
                                                 VkImageLayout newLayout) noexcept;
  [[nodiscard]] bool RecordLayoutBarrier(const VulkanCompositionTargetLease& lease,
                                         VkCommandBuffer commandBuffer,
                                         VkImageLayout oldLayout,
                                         VkImageLayout newLayout) noexcept;
  [[nodiscard]] bool CommitLayout(const VulkanCompositionTargetLease& lease,
                                  VkImageLayout expectedOld,
                                  VkImageLayout newLayout) noexcept;

  [[nodiscard]] VulkanCompositionTargetSlotState State(std::size_t slot) const noexcept;
  //! Read-only snapshot of one slot, valid only as an observation by the pool's owner.
  [[nodiscard]] std::optional<VulkanCompositionTargetSlotObservation> ObserveSlot(
      std::size_t slot) const noexcept;
  //! Read-only exact-slot observation for diagnostics; does not poll or advance ownership.
  [[nodiscard]] std::optional<uint8_t> DependentReadCount(
      const VulkanCompositionTargetIdentity& identity) const noexcept;
  [[nodiscard]] std::size_t SlotCount() const noexcept { return m_slots.size(); }
  [[nodiscard]] const GraphicsExecutionContextIdentity& ExecutionContext() const noexcept
  {
    return m_executionContext;
  }
  [[nodiscard]] VulkanCompletionAuthority* CompletionAuthority() const noexcept
  {
    return m_completion;
  }
  [[nodiscard]] VulkanCompositionWorkingMode Mode() const noexcept { return m_mode; }
  [[nodiscard]] VkExtent2D Extent() const noexcept { return m_extent; }
  [[nodiscard]] uint64_t PoolGeneration() const noexcept { return m_poolGeneration; }
  //! Observe the immutable physical pool contract without acquiring a slot.
  [[nodiscard]] std::optional<VulkanCompositionTargetPreparation>
  ObservePreparation() const noexcept;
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
    VulkanCompositionTargetSlotState state{VulkanCompositionTargetSlotState::CONTAINED};
    VulkanCompositionTargetIdentity identity;
    VulkanCompositionTargetView view;
    VulkanCompletionToken token;
    VulkanGpuCompletionDependency acceptedSubmission;
    bool producerComplete{};
    VulkanCompletionToken dependentToken;
    bool dependentReadReserved{};
    bool dependentReadSubmitted{};
    bool dependentComplete{};
    bool dependentLayoutRecorded{};
    VkImageLayout dependentLayoutOld{VK_IMAGE_LAYOUT_UNDEFINED};
    VkImageLayout dependentLayoutNew{VK_IMAGE_LAYOUT_UNDEFINED};
    VkImageLayout dependentQueuedLayout{VK_IMAGE_LAYOUT_UNDEFINED};
    bool hasRecordedLayoutTransition{};
    VkImageLayout recordedOldLayout{VK_IMAGE_LAYOUT_UNDEFINED};
    VkImageLayout recordedNewLayout{VK_IMAGE_LAYOUT_UNDEFINED};
  };

  [[nodiscard]] Slot* Find(const VulkanCompositionTargetIdentity&) noexcept;
  void TraceTargetTransition(const Slot& slot,
                             KODI::UTILS::FlightVulkanResourceReason reason,
                             KODI::UTILS::FlightEvent event,
                             VulkanCompositionTargetPoolStatus status,
                             VulkanCompositionTargetSlotState before,
                             VulkanCompositionTargetSlotState after,
                             const VulkanCompletionToken* token = nullptr) const noexcept;
  void Contain(Slot&) noexcept;
  void AbandonLease(VulkanCompositionTargetLease&) noexcept;

  VulkanCompletionAuthority* m_completion{};
  GraphicsExecutionContextIdentity m_executionContext;
  VkExtent2D m_extent{};
  VulkanCompositionWorkingMode m_mode{VulkanCompositionWorkingMode::SDR_LINEAR_BT709};
  uint64_t m_poolGeneration{};
  std::vector<Slot> m_slots;
};
} // namespace KODI::RENDERING::VULKAN
