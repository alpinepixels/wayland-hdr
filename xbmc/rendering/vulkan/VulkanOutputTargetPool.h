#pragma once

#include "VulkanCompletionAuthority.h"
#include "VulkanOffscreenTarget.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

struct pl_tex_t;

namespace KODI::RENDERING::VULKAN
{
inline constexpr VkImageUsageFlags VULKAN_OUTPUT_TARGET_REQUIRED_USAGE =
    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;

//! Physical image representations accepted by the generic offscreen output-target owner.
//! This does not assign transfer, primaries, range, or other signal semantics.
[[nodiscard]] bool IsVulkanOutputTargetFormat(VkFormat format) noexcept;
//! Legacy nonlinear 8-bit SDR publication storage. Generic FP16 storage is not presentation authority.
[[nodiscard]] bool IsVulkanSdrOutputTargetFormat(VkFormat format) noexcept;

struct VulkanOutputTargetHandle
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

  friend bool operator==(const VulkanOutputTargetHandle& a,
                         const VulkanOutputTargetHandle& b) noexcept = default;
};

struct VulkanOutputTargetView
{
  VkImage image{};
  VkImageView imageView{};
  VkFormat format{VK_FORMAT_UNDEFINED};
  VkExtent2D extent{};
  VkImageLayout layout{VK_IMAGE_LAYOUT_UNDEFINED};
  VulkanOutputTargetHandle handle;

  [[nodiscard]] bool IsValid() const noexcept
  {
    return image != VK_NULL_HANDLE && imageView != VK_NULL_HANDLE &&
           IsVulkanOutputTargetFormat(format) &&
           extent.width != 0 && extent.height != 0 && handle.IsValid();
  }
};

class VulkanOutputTarget final
{
public:
  explicit VulkanOutputTarget(std::unique_ptr<VulkanOffscreenTarget> target) noexcept
    : m_target(std::move(target))
  {
  }

  VulkanOutputTarget(const VulkanOutputTarget&) = delete;
  VulkanOutputTarget& operator=(const VulkanOutputTarget&) = delete;
  VulkanOutputTarget(VulkanOutputTarget&&) noexcept = default;
  VulkanOutputTarget& operator=(VulkanOutputTarget&&) noexcept = default;
  ~VulkanOutputTarget() = default;

  [[nodiscard]] bool IsValid() const noexcept
  {
    return m_target && m_target->State() == VulkanOffscreenTargetState::READY &&
           m_target->Image() && m_target->Image()->IsValid();
  }
  [[nodiscard]] VulkanOffscreenTarget* Resource() noexcept { return m_target.get(); }
  void SetCommandOrigin(VulkanCommandOrigin origin) noexcept
  {
    if (m_target)
      m_target->SetCommandOrigin(origin);
  }
  [[nodiscard]] const VulkanOffscreenTarget* Resource() const noexcept { return m_target.get(); }

private:
  friend class VulkanOutputTargetPool;
  void Contain() noexcept
  {
    if (m_target && m_target->Image())
      m_target->Image()->AbandonForDeviceTeardown();
  }

  std::unique_ptr<VulkanOffscreenTarget> m_target;
};

enum class VulkanOutputTargetPoolStatus
{
  ACQUIRED,
  NO_TARGET_AVAILABLE,
  INVALID_POOL,
  INVALID_HANDLE,
  INVALID_MARKER,
  PENDING,
  COMPLETE,
  RETIRED,
  CONTAINED,
};

enum class VulkanOutputTargetState
{
  FREE,
  ACQUIRED,
  PENDING,
  COMPLETE,
  RETIRING,
  // The exclusive output lease has crossed an external GPU issue boundary.
  // It cannot return to FREE as an unsubmitted native command reservation.
  EXTERNAL_WRITE,
};

//! Exact existing output allocation, not a new image owner or a colour contract.
//! The backend must separately establish wrapper lifetime and format compatibility.
struct VulkanOutputExternalWriteView
{
  VulkanOutputTargetView target;
  VkImageUsageFlags usage{};
};

// Read-only owner-local facts for one physical output slot. No polling, acquisition, or
// retirement is performed by this observation.
struct VulkanOutputTargetSlotObservation
{
  VulkanOutputTargetHandle handle;
  VulkanOutputTargetState state{VulkanOutputTargetState::RETIRING};
  VulkanCompletionToken completion;
  bool targetPresent{};
  bool targetValid{};
  VkImageLayout committedLayout{VK_IMAGE_LAYOUT_UNDEFINED};
};

class VulkanOutputTargetPool;

class VulkanOutputTargetLease final
{
public:
  VulkanOutputTargetLease() = default;
  ~VulkanOutputTargetLease();

  VulkanOutputTargetLease(const VulkanOutputTargetLease&) = delete;
  VulkanOutputTargetLease& operator=(const VulkanOutputTargetLease&) = delete;
  VulkanOutputTargetLease(VulkanOutputTargetLease&&) noexcept;
  VulkanOutputTargetLease& operator=(VulkanOutputTargetLease&&) noexcept;

  [[nodiscard]] bool IsValid() const noexcept { return m_pool != nullptr && m_active; }
  [[nodiscard]] const VulkanOutputTargetHandle& Handle() const noexcept { return m_handle; }
  //! Owner identity only; no additional lease or access is acquired.
  [[nodiscard]] const VulkanOutputTargetPool* Owner() const noexcept
  {
    return IsValid() ? m_pool : nullptr;
  }
  [[nodiscard]] VulkanOutputTargetView View() const noexcept { return m_view; }

  [[nodiscard]] VulkanOutputTargetPoolStatus MarkSubmitted(
      const VulkanCompletionToken& token) noexcept;
  //! Inspect the exact acquired allocation before backend registration. No GPU access granted.
  [[nodiscard]] std::optional<VulkanOutputExternalWriteView> ObserveExternalWriteTarget()
      const noexcept;
  //! Immediately before external release/issue, revoke ordinary native write/cancel access.
  //! No GPU command is issued here. On any subsequent uncertainty, contain the lease.
  [[nodiscard]] bool BeginExternalWrite() noexcept;
  //! Exclusive, lease-scoped texture access. Valid only until Finish or containment.
  [[nodiscard]] const pl_tex_t* BeginLibplaceboWrite(VulkanLibplaceboBackend& backend) noexcept;
  //! Return ownership and issue the existing pool completion marker with a GPU wait on
  //! the exact hold signal. Caller must have successfully issued the intended render.
  [[nodiscard]] VulkanOutputTargetPoolStatus FinishLibplaceboWrite() noexcept;
  [[nodiscard]] bool MatchesLibplaceboWrite(const VulkanLibplaceboBackend& backend,
                                            const VulkanCompletionAuthority& completion,
                                            const pl_tex_t* texture) const noexcept;
  [[nodiscard]] bool ReturnLibplaceboWrite() noexcept;
  [[nodiscard]] std::optional<VulkanCompletionWait> ReturnedLibplaceboWriteWait(
      const VulkanCompletionAuthority& completion) const noexcept;
  [[nodiscard]] VulkanOutputTargetPoolStatus BindLibplaceboWriteCompletion(
      const VulkanGpuCompletionDependency& dependency) noexcept;
  //! Caller must supply the existing render execution's exact accepted marker covering the
  //! external ownership return, in shader-read layout. A newer unrelated marker is not proof.
  //! Layout becomes authoritative only when this marker is observed by the pool.
  [[nodiscard]] VulkanOutputTargetPoolStatus MarkExternalWriteSubmitted(
      const VulkanGpuCompletionDependency& dependency) noexcept;
  //! Register the exact accepted producer and its recorded final layout, without observing GPU
  //! completion. Only this form is eligible for a dependent read of a pending output.
  [[nodiscard]] VulkanOutputTargetPoolStatus MarkSubmitted(
      const VulkanGpuCompletionDependency& acceptedProducer,
      VkImageLayout finalLayout) noexcept;
  //! Reserve a single transfer-read continuation on the same move-only output lease.
  //! This does not change the committed image layout or grant presentation authority.
  [[nodiscard]] bool ReserveDependentRead(
      const VulkanGpuCompletionDependency& producer) noexcept;
  [[nodiscard]] bool RecordDependentReadLayoutBarrier(const VulkanCommandRecording& recording,
                                                        VkImageLayout oldLayout,
                                                        VkImageLayout newLayout) noexcept;
  //! Only for a proven unsubmitted recording (including proven pre-issue rejection).
  [[nodiscard]] bool CancelUnsubmittedDependentRead() noexcept;
  //! Only a command-pool-issued proof of the exact recorded transfer and producer wait is
  //! accepted. Once issued, invalid evidence contains the target instead of recycling it.
  [[nodiscard]] VulkanOutputTargetPoolStatus MarkDependentReadSubmitted(
      const VulkanAcceptedTransferContinuation& accepted) noexcept;
  //! Permanently contain this exact target after queue work may have been issued but its
  //! completion/ownership marker could not be committed. The image is never returned to FREE.
  [[nodiscard]] VulkanOutputTargetPoolStatus ContainAfterIssue() noexcept;
  [[nodiscard]] VulkanOutputTargetPoolStatus ReleaseAcquired() noexcept;
  [[nodiscard]] VulkanOutputTargetPoolStatus RetireComplete() noexcept;
  //! Bind a later read/copy submission to a producer-complete target lease.
  [[nodiscard]] VulkanOutputTargetPoolStatus MarkCompletedReadSubmitted(
      const VulkanCompletionToken& token) noexcept;
  //! Observe completion of the exact later read/copy submission.
  [[nodiscard]] VulkanOutputTargetPoolStatus Poll() noexcept;
  //! Read-only observation of the exact completed libplacebo write for this lease.
  //! No timeline query, ownership transfer or presentation authority.
  [[nodiscard]] bool HasCompletedLibplaceboWrite(const VulkanCompletionToken& token) const noexcept;
  [[nodiscard]] bool RecordLayoutBarrier(VkCommandBuffer commandBuffer,
                                          VkImageLayout oldLayout,
                                          VkImageLayout newLayout) noexcept;
  [[nodiscard]] bool CommitLayout(VkImageLayout expectedOld, VkImageLayout newLayout) noexcept;
  //! Read-only source transition authority for a lease whose producer completion is COMPLETE.
  [[nodiscard]] bool RecordCompletedReadLayoutBarrier(VkCommandBuffer commandBuffer,
                                                       VkImageLayout oldLayout,
                                                       VkImageLayout newLayout) noexcept;
  [[nodiscard]] bool CommitCompletedReadLayout(VkImageLayout expectedOld,
                                                VkImageLayout newLayout) noexcept;

private:
  friend class VulkanOutputTargetPool;
  VulkanOutputTargetLease(VulkanOutputTargetPool* pool,
                          VulkanOutputTargetHandle handle,
                          VulkanOutputTargetView view) noexcept;

  VulkanOutputTargetPool* m_pool{};
  VulkanOutputTargetHandle m_handle;
  VulkanOutputTargetView m_view;
  bool m_active{};
};

class VulkanOutputTargetPool final
{
public:
  friend class VulkanOutputTargetLease;

  VulkanOutputTargetPool(std::vector<std::unique_ptr<VulkanOffscreenTarget>> targets,
                         VulkanCompletionAuthority& completion,
                         GraphicsExecutionContextIdentity executionContext,
                         VkExtent2D extent,
                         VkFormat format,
                         uint64_t poolGeneration);
  ~VulkanOutputTargetPool();

  VulkanOutputTargetPool(const VulkanOutputTargetPool&) = delete;
  VulkanOutputTargetPool& operator=(const VulkanOutputTargetPool&) = delete;

  [[nodiscard]] bool IsValid() const noexcept { return m_valid; }
  [[nodiscard]] bool HasFreeTarget() const noexcept;
  [[nodiscard]] VulkanOutputTargetPoolStatus Acquire(
      VulkanOutputTargetLease& lease) noexcept;
  [[nodiscard]] VulkanOutputTargetPoolStatus MarkSubmitted(
      VulkanOutputTargetLease& lease, const VulkanCompletionToken& token) noexcept;
  [[nodiscard]] VulkanOutputTargetPoolStatus MarkSubmitted(
      VulkanOutputTargetLease& lease,
      const VulkanGpuCompletionDependency& acceptedProducer,
      VkImageLayout finalLayout) noexcept;
  [[nodiscard]] bool ReserveDependentRead(VulkanOutputTargetLease& lease,
                                            const VulkanGpuCompletionDependency& producer) noexcept;
  [[nodiscard]] bool RecordDependentReadLayoutBarrier(VulkanOutputTargetLease& lease,
                                                        const VulkanCommandRecording& recording,
                                                        VkImageLayout oldLayout,
                                                        VkImageLayout newLayout) noexcept;
  [[nodiscard]] bool CancelUnsubmittedDependentRead(VulkanOutputTargetLease& lease) noexcept;
  [[nodiscard]] VulkanOutputTargetPoolStatus MarkDependentReadSubmitted(
      VulkanOutputTargetLease& lease, const VulkanAcceptedTransferContinuation& accepted) noexcept;
  [[nodiscard]] VulkanOutputTargetPoolStatus ContainAfterIssue(
      VulkanOutputTargetLease& lease) noexcept;
  [[nodiscard]] VulkanOutputTargetPoolStatus ReleaseAcquired(
      VulkanOutputTargetLease& lease) noexcept;
  [[nodiscard]] VulkanOutputTargetPoolStatus Poll() noexcept;
  [[nodiscard]] bool HasOutstandingOwnership() const noexcept;
  //! Called only by an owner which has revoked this output graph. Once begun, no
  //! further leases are admitted. Ready images retire independently; busy images stay pinned.
  //! Final shutdown alone may wait for an exact released libplacebo wrapper.
  [[nodiscard]] bool PrepareForLibplaceboRetirement(
      bool waitForFinalShutdown = false) noexcept;
  [[nodiscard]] VulkanOutputTargetPoolStatus Poll(
      const VulkanOutputTargetHandle& handle) noexcept;
  [[nodiscard]] VulkanOutputTargetPoolStatus RetireComplete(
      VulkanOutputTargetLease& lease) noexcept;
  [[nodiscard]] VulkanOutputTargetPoolStatus MarkCompletedReadSubmitted(
      VulkanOutputTargetLease& lease, const VulkanCompletionToken& token) noexcept;
  [[nodiscard]] bool RecordLayoutBarrier(const VulkanOutputTargetLease& lease,
                                         VkCommandBuffer commandBuffer,
                                         VkImageLayout oldLayout,
                                         VkImageLayout newLayout) noexcept;
  [[nodiscard]] bool CommitLayout(const VulkanOutputTargetLease& lease,
                                  VkImageLayout expectedOld,
                                  VkImageLayout newLayout) noexcept;
  [[nodiscard]] bool RecordCompletedReadLayoutBarrier(const VulkanOutputTargetLease& lease,
                                                       VkCommandBuffer commandBuffer,
                                                       VkImageLayout oldLayout,
                                                       VkImageLayout newLayout) noexcept;
  [[nodiscard]] bool CommitCompletedReadLayout(VulkanOutputTargetLease& lease,
                                                VkImageLayout expectedOld,
                                                VkImageLayout newLayout) noexcept;

  [[nodiscard]] VulkanOutputTargetState State(std::size_t slot) const noexcept;
  [[nodiscard]] std::optional<VulkanOutputTargetSlotObservation> ObserveSlot(
      std::size_t slot) const noexcept;
  [[nodiscard]] bool IsExactHandleCurrent(const VulkanOutputTargetHandle& handle) const noexcept;
  [[nodiscard]] std::size_t TargetCount() const noexcept { return m_targets.size(); }
  void SetCommandOrigin(VulkanCommandOrigin origin) noexcept
  {
    m_commandOrigin = origin;
    for (auto& target : m_targets)
    {
      if (target.target)
        target.target->SetCommandOrigin(origin);
    }
  }
  [[nodiscard]] VkExtent2D Extent() const noexcept { return m_extent; }
  [[nodiscard]] VkFormat Format() const noexcept { return m_format; }
  [[nodiscard]] const GraphicsExecutionContextIdentity& ExecutionContext() const noexcept
  {
    return m_executionContext;
  }
  [[nodiscard]] VulkanCompletionAuthority* CompletionAuthority() const noexcept
  {
    return m_completion;
  }

private:
  struct Target
  {
    std::unique_ptr<VulkanOutputTarget> target;
    VulkanOutputTargetState state{VulkanOutputTargetState::FREE};
    VulkanOutputTargetHandle handle;
    VulkanOutputTargetView view;
    VulkanCompletionToken token;
    uint64_t externalWriteMarkerFloor{};
    bool externalWriteLayoutPending{};
    bool externalWriteCompleted{};
    VulkanCompletionToken completedLibplaceboWrite;
    bool libplaceboWrite{};
    // Recorded (not CPU-completed) producer layout and exact accepted dependency.
    std::optional<VkImageLayout> queuedProducerLayout;
    VulkanGpuCompletionDependency acceptedProducer;
    VkImageLayout dependentReadLayout{VK_IMAGE_LAYOUT_UNDEFINED};
    VulkanCommandRecording dependentReadRecording;
    bool dependentReadReserved{};
    bool dependentReadEntered{};
    bool dependentReadSubmitted{};
  };

  [[nodiscard]] std::optional<VulkanOutputExternalWriteView> ObserveExternalWriteTarget(
      const VulkanOutputTargetLease& lease) const noexcept;
  [[nodiscard]] bool BeginExternalWrite(const VulkanOutputTargetLease& lease) noexcept;
  [[nodiscard]] const pl_tex_t* BeginLibplaceboWrite(
      const VulkanOutputTargetLease& lease, VulkanLibplaceboBackend& backend) noexcept;
  [[nodiscard]] bool MatchesLibplaceboWrite(const VulkanOutputTargetLease& lease,
                                            const VulkanLibplaceboBackend& backend,
                                            const VulkanCompletionAuthority& completion,
                                            const pl_tex_t* texture) const noexcept;
  [[nodiscard]] bool ReturnLibplaceboWrite(const VulkanOutputTargetLease& lease) noexcept;
  [[nodiscard]] std::optional<VulkanCompletionWait> ReturnedLibplaceboWriteWait(
      const VulkanOutputTargetLease& lease, const VulkanCompletionAuthority& completion) const noexcept;
  [[nodiscard]] VulkanOutputTargetPoolStatus BindLibplaceboWriteCompletion(
      VulkanOutputTargetLease& lease, const VulkanGpuCompletionDependency& dependency) noexcept;
  [[nodiscard]] VulkanOutputTargetPoolStatus FinishLibplaceboWrite(
      VulkanOutputTargetLease& lease) noexcept;
  [[nodiscard]] VulkanOutputTargetPoolStatus MarkExternalWriteSubmitted(
      VulkanOutputTargetLease& lease, const VulkanGpuCompletionDependency& dependency) noexcept;
  [[nodiscard]] Target* Find(const VulkanOutputTargetHandle& handle) noexcept;
  [[nodiscard]] const Target* Find(const VulkanOutputTargetHandle& handle) const noexcept;
  [[nodiscard]] VulkanOutputTargetPoolStatus PollTarget(Target& target) noexcept;
  void InvalidateLease(VulkanOutputTargetLease& lease) noexcept;
  void Contain(Target& target) noexcept;
  void AdvanceGeneration(Target& target) noexcept;
  void AbandonLease(VulkanOutputTargetLease& lease) noexcept;
  void RecordSlotTransition(const Target& target,
                            VulkanOutputTargetState before,
                            VulkanOutputTargetState after,
                            VulkanOutputTargetPoolStatus status,
                            uint16_t reason,
                            const VulkanCompletionToken* completion = nullptr) const noexcept;

  VulkanCompletionAuthority* m_completion{};
  GraphicsExecutionContextIdentity m_executionContext;
  VkExtent2D m_extent{};
  VkFormat m_format{VK_FORMAT_UNDEFINED};
  uint64_t m_poolGeneration{};
  VulkanCommandOrigin m_commandOrigin;
  mutable bool m_noFreeTargetsReported{};
  bool m_valid{};
  bool m_libplaceboRetiring{};
  std::vector<Target> m_targets;
};
} // namespace KODI::RENDERING::VULKAN
